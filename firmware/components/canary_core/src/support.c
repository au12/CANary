/* Files for a problem report that a person may share in public: what is in them is said where they are
 * offered, and anything that names the person, their network or their server is taken out here.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "canary/core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void lock(cn_engine *e) { if (e->pf.lock) e->pf.lock(e->pf.ctx); }
static void unlock(cn_engine *e) { if (e->pf.unlock) e->pf.unlock(e->pf.ctx); }

/* Every copy of needle in b becomes with. Needles shorter than four characters are left alone: they would
 * match ordinary words. */
static void replace_all(cn_buf *b, const char *needle, const char *with)
{
    size_t nl = needle ? strlen(needle) : 0;
    if (nl < 4 || !b->p) return;
    if (!strstr(b->p, needle)) return;
    cn_buf out;
    cn_buf_init(&out);
    const char *p = b->p;
    for (const char *hit; (hit = strstr(p, needle));) {
        cn_buf_put(&out, p, (size_t)(hit - p));
        cn_buf_puts(&out, with);
        p = hit + nl;
    }
    cn_buf_puts(&out, p);
    cn_buf_free(b);
    *b = out;
}

/* The host of a URL: "https://glovebox.example.com:8443/x" gives "glovebox.example.com". */
static void url_host(const char *url, char *out, size_t n)
{
    const char *p = strstr(url, "://");
    p = p ? p + 3 : url;
    size_t k = strcspn(p, ":/?#");
    if (k >= n) k = n - 1;
    memcpy(out, p, k);
    out[k] = 0;
}

void cn_support_log(cn_engine *e, cn_buf *out)
{
    const char *dir = e->pf.data_dir ? e->pf.data_dir(e->pf.ctx) : NULL;
    cn_buf b;
    cn_buf_init(&b);
    if (dir) {
        static const char *const files[] = {"device.log.1", "device.log"};
        for (int i = 0; i < 2; i++) {
            char path[200];
            snprintf(path, sizeof(path), "%s/%s", dir, files[i]);
            size_t n = 0;
            lock(e); /* the log is written under the engine lock, so it is never read half-rotated */
            char *text = cn_read_file(path, &n);
            unlock(e);
            if (text) cn_buf_put(&b, text, n);
            free(text);
        }
    }
    if (!b.len) {
        /* no storage: the events kept in memory are the log */
        lock(e);
        for (int k = e->ev_count - 1; k >= 0; k--) {
            const cn_event *ev = &e->events[(e->ev_head - 1 - k + CN_EVENTS * 2) % CN_EVENTS];
            char ts[24] = "-";
            if (ev->t_wall > 0) cn_iso8601(ev->t_wall, ts);
            cn_buf_printf(&b, "%s +%llds %c %s\n", ts, (long long)(ev->t_mono / 1000), ev->level, ev->text);
        }
        unlock(e);
    }
    cn_redact_text(e, &b);
    if (b.p) cn_buf_put(out, b.p, b.len);
    cn_buf_free(&b);
}

void cn_crash_keep(cn_engine *e, const char *text)
{
    if (!text || !*text) return;
    cn_log(e, 'e', "%.*s", (int)strcspn(text, "\n"), text);
    for (const char *p = text + strcspn(text, "\n"); *p;) {
        size_t n = strcspn(++p, "\n");
        if (n) cn_trace(e, "crash", "%.*s", (int)n, p);
        p += n;
    }
    const char *dir = e->pf.data_dir ? e->pf.data_dir(e->pf.ctx) : NULL;
    if (!dir) return;
    char path[200], old[200];
    snprintf(path, sizeof(path), "%s/crash.txt", dir);
    snprintf(old, sizeof(old), "%s/crash.txt.1", dir);
    lock(e);
    remove(old);
    rename(path, old);
    FILE *f = fopen(path, "wb");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
    unlock(e);
}

void cn_crash_text(cn_engine *e, cn_buf *out)
{
    const char *dir = e->pf.data_dir ? e->pf.data_dir(e->pf.ctx) : NULL;
    if (!dir) return;
    cn_buf b;
    cn_buf_init(&b);
    static const char *const files[] = {"crash.txt", "crash.txt.1"};
    for (int i = 0; i < 2; i++) {
        char path[200];
        snprintf(path, sizeof(path), "%s/%s", dir, files[i]);
        size_t n = 0;
        lock(e);
        char *text = cn_file_size(path) < 16 * 1024 ? cn_read_file(path, &n) : NULL;
        unlock(e);
        if (text && n) {
            cn_buf_put(&b, text, n);
            if (text[n - 1] != '\n') cn_buf_puts(&b, "\n");
        }
        free(text);
    }
    cn_redact_text(e, &b);
    if (b.p) cn_buf_put(out, b.p, b.len);
    cn_buf_free(&b);
}

void cn_redact_text(cn_engine *e, cn_buf *bp)
{
    cn_buf b = *bp;
    char vin[18], host[96] = "", nets[CN_MAX_WIFI][33];
    int nnets;
    lock(e);
    cn_strlcpy(vin, e->vin, sizeof(vin));
    if (e->cfg.gb_url[0]) url_host(e->cfg.gb_url, host, sizeof(host));
    nnets = e->cfg.nwifi;
    for (int i = 0; i < nnets; i++) cn_strlcpy(nets[i], e->cfg.wifi[i].ssid, sizeof(nets[i]));
    unlock(e);
    if (b.p) cn_redact_vin(b.p, b.len, vin);
    for (int i = 0; i < nnets; i++) replace_all(&b, nets[i], "[network]");
    replace_all(&b, host, "[server]");
    /* "Wi-Fi connected to X (address)": the network's name whatever it is, even a short one, and the address */
    if (b.p && strstr(b.p, "Wi-Fi connected to ")) {
        cn_buf o;
        cn_buf_init(&o);
        const char *p = b.p;
        for (const char *hit; (hit = strstr(p, "Wi-Fi connected to "));) {
            hit += strlen("Wi-Fi connected to ");
            cn_buf_put(&o, p, (size_t)(hit - p));
            /* the network and the address it gave: the rest of the line */
            const char *nl = strchr(hit, '\n');
            cn_buf_puts(&o, "[network]");
            p = nl ? nl : hit + strlen(hit);
        }
        cn_buf_puts(&o, p);
        cn_buf_free(&b);
        b = o;
    }
    *bp = b;
}
