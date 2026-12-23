/* The phone link without a radio: each TCP connection plays one Bluetooth connection, carrying the same
 * pieces the radio would. Used to run the Glovebox apps' own link and courier code against the real engine
 * (glovebox: tools/link-rig), with the radio's bad habits on request: a slow connection, pieces that
 * arrive late, connections that drop in the middle of things.
 *
 *   on the wire, both ways:  [length, 2 bytes, big endian][piece]
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "host_platform.h"

#include <arpa/inet.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "link_server.h"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define SLOTS 3

typedef struct {
    cn_link link;
    int fd; /* -1 = free */
    pthread_mutex_t tx;
    double drop_at; /* when this connection is cut, 0 = never */
    double tx_free; /* when the radio has sent what it was given */
} slot;

static slot g_slots[SLOTS];
static link_opts g_opt;
static cn_engine *g_e;
static unsigned g_seed = 12345;

static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static void lock_tx(void *ctx, int take)
{
    slot *s = ctx;
    if (take) pthread_mutex_lock(&s->tx);
    else pthread_mutex_unlock(&s->tx);
}

static int all(int fd, const uint8_t *p, size_t n)
{
    while (n) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w <= 0) return -1;
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static int tx_piece(void *ctx, const uint8_t *d, int len)
{
    slot *s = ctx;
    if (s->fd < 0 || (s->drop_at > 0 && now_s() > s->drop_at)) return -1;
    if (g_opt.kbps > 0) { /* bytes leave at the radio's speed; a few pieces fit its buffers */
        double t = now_s(), cost = len / (g_opt.kbps * 1000.0);
        if (s->tx_free < t) s->tx_free = t;
        s->tx_free += cost;
        double ahead = s->tx_free - t - 0.03;
        if (ahead > 0) usleep((useconds_t)(ahead * 1e6));
    }
    if (g_opt.stall_ms > 0 && rand_r(&g_seed) % 400 == 0) usleep((useconds_t)(rand_r(&g_seed) % g_opt.stall_ms) * 1000);
    uint8_t buf[600];
    buf[0] = (uint8_t)(len >> 8);
    buf[1] = (uint8_t)len;
    memcpy(buf + 2, d, (size_t)len);
    return all(s->fd, buf, (size_t)len + 2);
}

static void *serve_slot(void *arg)
{
    slot *s = arg;
    uint8_t in[4096];
    size_t have = 0;
    cn_link_connected(&s->link, g_opt.mtu);
    s->drop_at = g_opt.drop_s > 0 ? now_s() + g_opt.drop_s * (0.3 + 1.4 * (rand_r(&g_seed) % 1000) / 1000.0) : 0;
    int reason = 0x13; /* the phone hung up */
    double polled = 0;
    for (;;) {
        if ((s->drop_at > 0 && now_s() > s->drop_at) || s->link.broken) {
            reason = 0x08; /* supervision timeout: out of range */
            break;
        }
        struct pollfd pfd = {.fd = s->fd, .events = POLLIN};
        int rc = poll(&pfd, 1, 200);
        if (rc < 0 && errno != EINTR) break;
        if (rc > 0) {
            ssize_t n = recv(s->fd, in + have, sizeof(in) - have, 0);
            if (n <= 0) break;
            have += (size_t)n;
            size_t at = 0;
            while (have - at >= 2) {
                size_t len = ((size_t)in[at] << 8) | in[at + 1];
                if (len > 512) goto out;
                if (have - at < 2 + len) break;
                if (g_opt.latency_ms > 0) usleep((useconds_t)g_opt.latency_ms * 1000);
                cn_link_feed(&s->link, in + at + 2, (int)len);
                at += 2 + len;
            }
            memmove(in, in + at, have - at);
            have -= at;
        }
        if (now_s() - polled > 0.5) {
            polled = now_s();
            cn_link_poll(&s->link);
            if (cn_link_unwanted(&s->link)) {
                reason = 0x16; /* CANary hung up: another phone has it */
                break;
            }
        }
    }
out:
    pthread_mutex_lock(&s->tx); /* let an upload that is sending finish its piece before the socket goes */
    cn_link_disconnected(&s->link, reason);
    pthread_mutex_unlock(&s->tx);
    shutdown(s->fd, SHUT_RDWR);
    close(s->fd);
    s->fd = -1;
    return NULL;
}

static void *accept_loop(void *arg)
{
    int srv = *(int *)arg;
    for (;;) {
        int fd = accept(srv, NULL, NULL);
        if (fd < 0) continue;
        slot *s = NULL;
        for (int i = 0; i < SLOTS && !s; i++)
            if (g_slots[i].fd < 0) s = &g_slots[i];
        if (!s) {
            close(fd); /* no free connection, like the device */
            continue;
        }
        s->fd = fd;
        s->tx_free = 0;
        pthread_t t;
        if (pthread_create(&t, NULL, serve_slot, s) == 0) pthread_detach(t);
        else {
            close(fd);
            s->fd = -1;
        }
    }
    return NULL;
}

cn_link *link_relay(void)
{
    for (int i = 0; i < SLOTS; i++)
        if (g_slots[i].fd >= 0 && cn_link_can_relay(&g_slots[i].link)) return &g_slots[i].link;
    return NULL;
}

int link_serve(cn_engine *e, const link_opts *opt)
{
    g_e = e;
    g_opt = *opt;
    static int srv;
    srv = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)opt->port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    if (srv < 0 || bind(srv, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(srv, 8) != 0) return -1;
    for (int i = 0; i < SLOTS; i++) {
        g_slots[i].fd = -1;
        pthread_mutex_init(&g_slots[i].tx, NULL);
        cn_link_init(&g_slots[i].link, e, tx_piece, &g_slots[i]);
        g_slots[i].link.tx_lock = lock_tx;
    }
    pthread_t t;
    if (pthread_create(&t, NULL, accept_loop, &srv) != 0) return -1;
    fprintf(stderr, "phone link on 127.0.0.1:%d (mtu %d, %g kB/s, drops about every %g s)\n", opt->port, opt->mtu, opt->kbps, opt->drop_s);
    return 0;
}
