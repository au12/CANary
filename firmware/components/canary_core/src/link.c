/* The phone link: CANary's API and its uploads carried over Bluetooth LE by the Glovebox app.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The radio side (NimBLE on the WiCAN Pro) only moves bytes: everything the phone writes goes into
 * cn_link_feed, and the link sends through the tx callback in pieces no bigger than the MTU. On top
 * of those bytes this file carries whole messages:
 *
 *   piece:    [flags][bytes...]          flags bit 7: first piece of a message
 *   message:  [kind][length, 4 bytes, big endian][payload]
 *
 *   'P' phone → device  pair or sign in:  "code <6 digits>\n<key>" the first time, "key <key>" after
 *   'p' device → phone  "ok <device id>\n<device name>" or "no <reason>"
 *   'A' phone → device  an API request:  "<method>\n<path>\n<query>\n\n<body>"
 *   'a' device → phone  its reply:       "<status>\n<content type>\n\n<body>"
 *   'H' device → phone  an HTTP request for the phone to make to Glovebox (the device's uploads
 *                       when it has no Wi-Fi): "<method>\n<url>\n<api key>\n<content type>\n\n<body>"
 *   'h' phone → device  its result:      "<status>\n<server time>\n<location>\n\n<body>"
 *   'N' device → phone  findings that just turned critical, once each per drive: a JSON array
 *
 * Nothing but 'P' is accepted until the phone has signed in with the device's pairing code or a key
 * it was given before. The phone keeps that key; the device keeps up to four.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "canary/core.h"

#define MAX_MSG (64 * 1024 + 512) /* the largest message either side accepts */
#define KV_KEYS "link_keys"
#define MAX_KEYS 4

static void lock(cn_engine *e) { if (e->pf.lock) e->pf.lock(e->pf.ctx); }
static void unlock(cn_engine *e) { if (e->pf.unlock) e->pf.unlock(e->pf.ctx); }

void cn_link_init(cn_link *l, cn_engine *e, int (*tx)(void *ctx, const uint8_t *data, int len), void *tx_ctx)
{
    memset(l, 0, sizeof(*l));
    l->e = e;
    l->tx = tx;
    l->tx_ctx = tx_ctx;
    l->mtu = 20;
}

void cn_link_connected(cn_link *l, int mtu)
{
    l->connected = true;
    l->authed = false;
    l->mtu = mtu > 3 ? mtu - 3 : 20;
    l->rx_len = l->rx_want = 0;
    l->relay_waiting = l->relay_done = false;
}

void cn_link_disconnected(cn_link *l)
{
    l->connected = false;
    l->authed = false;
    free(l->rx);
    l->rx = NULL;
    l->rx_len = l->rx_want = 0;
    l->rx_cap = 0;
    if (l->relay_waiting) {
        l->relay_status = -1;
        l->relay_done = true;
    }
}

/* Sends one whole message in MTU-sized pieces. */
static int send_msg(cn_link *l, char kind, const void *payload, size_t len)
{
    if (!l->connected || !l->tx) return -1;
    size_t total = 5 + len;
    uint8_t *msg = malloc(total);
    if (!msg) return -1;
    msg[0] = (uint8_t)kind;
    msg[1] = (uint8_t)(len >> 24);
    msg[2] = (uint8_t)(len >> 16);
    msg[3] = (uint8_t)(len >> 8);
    msg[4] = (uint8_t)len;
    if (len) memcpy(msg + 5, payload, len);
    int piece = l->mtu - 1;
    if (piece < 8) piece = 8;
    if (piece > 509) piece = 509;
    uint8_t buf[512];
    int rc = 0;
    if (l->tx_lock) l->tx_lock(l->tx_ctx, 1);
    for (size_t off = 0; off < total && rc == 0; off += (size_t)piece) {
        size_t n = total - off < (size_t)piece ? total - off : (size_t)piece;
        buf[0] = off == 0 ? 0x80 : 0x00;
        memcpy(buf + 1, msg + off, n);
        rc = l->tx(l->tx_ctx, buf, (int)n + 1);
    }
    if (l->tx_lock) l->tx_lock(l->tx_ctx, 0);
    free(msg);
    return rc;
}

/* ───────────── pairing ───────────── */

static bool key_ok(const char *k)
{
    size_t n = strlen(k);
    if (n < 16 || n > 64) return false;
    for (const char *c = k; *c; c++)
        if (!((*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z'))) return false;
    return true;
}

/* The keys are stored one per line, newest first. */
static bool known_key(cn_engine *e, const char *key)
{
    char *all = e->pf.kv_load ? e->pf.kv_load(e->pf.ctx, KV_KEYS) : NULL;
    bool found = false;
    for (char *line = all; line && *line && !found;) {
        char *nl = strchr(line, '\n');
        size_t n = nl ? (size_t)(nl - line) : strlen(line);
        found = n == strlen(key) && cn_ct_equal(line, key, n);
        line = nl ? nl + 1 : NULL;
    }
    free(all);
    return found;
}

static void remember_key(cn_engine *e, const char *key)
{
    char *all = e->pf.kv_load ? e->pf.kv_load(e->pf.ctx, KV_KEYS) : NULL;
    cn_buf b;
    cn_buf_init(&b);
    cn_buf_puts(&b, key);
    int kept = 1;
    for (char *line = all; line && *line && kept < MAX_KEYS;) {
        char *nl = strchr(line, '\n');
        size_t n = nl ? (size_t)(nl - line) : strlen(line);
        if (n && !(n == strlen(key) && !memcmp(line, key, n))) {
            cn_buf_put(&b, "\n", 1);
            cn_buf_put(&b, line, n);
            kept++;
        }
        line = nl ? nl + 1 : NULL;
    }
    free(all);
    char *text = cn_buf_take(&b);
    if (text && e->pf.kv_save) e->pf.kv_save(e->pf.ctx, KV_KEYS, text);
    free(text);
}

void cn_link_forget_phones(cn_engine *e)
{
    if (e->pf.kv_save) e->pf.kv_save(e->pf.ctx, KV_KEYS, "");
}

/* A new pairing code; phones paired before keep working until forgotten. */
void cn_link_new_code(cn_engine *e)
{
    uint32_t r = e->pf.random32 ? e->pf.random32(e->pf.ctx) : (uint32_t)e->pf.mono_ms(e->pf.ctx) * 2654435761u;
    snprintf(e->link_code, sizeof(e->link_code), "%06u", (unsigned)(r % 1000000u));
    if (e->pf.kv_save) e->pf.kv_save(e->pf.ctx, "link_code", e->link_code);
}

void cn_link_load_code(cn_engine *e)
{
    char *c = e->pf.kv_load ? e->pf.kv_load(e->pf.ctx, "link_code") : NULL;
    if (c && strlen(c) == 6) cn_strlcpy(e->link_code, c, sizeof(e->link_code));
    free(c);
    if (!e->link_code[0]) cn_link_new_code(e);
}

int cn_link_phone_count(cn_engine *e)
{
    char *all = e->pf.kv_load ? e->pf.kv_load(e->pf.ctx, KV_KEYS) : NULL;
    int n = 0;
    for (char *line = all; line && *line;) {
        char *nl = strchr(line, '\n');
        if ((nl ? nl - line : (long)strlen(line)) > 0) n++;
        line = nl ? nl + 1 : NULL;
    }
    free(all);
    return n;
}

static void handle_pair(cn_link *l, char *p, size_t len)
{
    cn_engine *e = l->e;
    p[len] = 0;
    bool ok = false;
    const char *why = "wrong pairing code";
    lock(e);
    if (!strncmp(p, "key ", 4)) {
        ok = key_ok(p + 4) && known_key(e, p + 4);
        if (!ok) why = "this phone isn't paired; pair it again with the code";
    } else if (!strncmp(p, "code ", 5)) {
        char *nl = strchr(p, '\n');
        const char *key = nl ? nl + 1 : "";
        if (nl) *nl = 0;
        int64_t now = e->pf.mono_ms(e->pf.ctx);
        if (l->code_fails >= 5 && now - l->code_fail_ms < 60000) {
            why = "too many wrong codes; wait a minute";
        } else if (!key_ok(key)) {
            why = "bad key";
        } else if (strlen(p + 5) == 6 && cn_ct_equal(p + 5, e->link_code, 6) && e->link_code[0]) {
            remember_key(e, key);
            ok = true;
            l->code_fails = 0;
            cn_log(e, 'i', "phone paired over Bluetooth");
        } else {
            l->code_fails++;
            l->code_fail_ms = now;
        }
    } else if (!strncmp(p, "setup\n", 6)) {
        /* First-time setup without the code: only while no phone has ever been paired (or all were
         * forgotten), and only in the first minutes after the device starts, when its owner has just
         * switched the car on. Every later phone needs the code (Glovebox hands it out once CANary
         * has checked in). */
        const char *key = p + 6;
        if (!key_ok(key)) {
            why = "bad key";
        } else if (cn_link_phone_count(e) > 0) {
            why = "a phone is already paired; pair with the code from CANary's Device page";
        } else if (e->pf.mono_ms(e->pf.ctx) > CN_LINK_OPEN_MS) {
            why = "pairing without a code is open for 15 minutes after CANary starts; restart the car or use the code";
        } else {
            remember_key(e, key);
            ok = true;
            l->code_fails = 0;
            cn_log(e, 'i', "first phone paired over Bluetooth (no code needed during setup)");
        }
    }
    char reply[160];
    if (ok) snprintf(reply, sizeof(reply), "ok %s\n%s", e->device_id, e->cfg.device_name);
    unlock(e);
    l->authed = ok;
    if (ok) send_msg(l, 'p', reply, strlen(reply));
    else {
        snprintf(reply, sizeof(reply), "no %s", why);
        send_msg(l, 'p', reply, strlen(reply));
    }
}

/* ───────────── API over the link ───────────── */

static char *line(char **p, char *end)
{
    char *s = *p;
    char *nl = memchr(s, '\n', (size_t)(end - s));
    if (!nl) {
        *p = end;
        return s;
    }
    *nl = 0;
    *p = nl + 1;
    return s;
}

static void handle_api(cn_link *l, char *p, size_t len)
{
    char *end = p + len;
    *end = 0;
    char *cur = p;
    char *method = line(&cur, end), *path = line(&cur, end), *query = line(&cur, end);
    line(&cur, end); /* the blank line before the body */
    cn_api_req req = {.method = method, .path = path, .query = *query ? query : NULL, .body = cur < end ? cur : NULL,
                      .body_len = cur < end ? (size_t)(end - cur) : 0, .phone_app = true};
    cn_api_resp resp;
    memset(&resp, 0, sizeof(resp));
    cn_buf out;
    cn_buf_init(&out);
    char head[160];
    static const char too_big[] = "{\"ok\":false,\"error\":\"That is too big for one Bluetooth message. The Glovebox app asks for it in "
                                  "parts once it is up to date; until then, open CANary's page over Wi-Fi.\"}";
    if (!cn_api_handle(l->e, &req, &resp)) {
        snprintf(head, sizeof(head), "404\napplication/json\n\n");
        cn_buf_puts(&out, head);
        cn_buf_puts(&out, "{\"ok\":false,\"error\":\"This CANary does not know that request. Is its firmware older than the app?\"}");
    } else if (resp.send_file[0]) {
        /* a file goes whole when it fits one message, else in the part that was asked for */
        long size = cn_file_size(resp.send_file);
        long from = resp.file_length ? resp.file_offset : 0;
        long want = resp.file_length < 0 ? 0 : resp.file_length ? resp.file_length : size;
        if (size < 0) {
            snprintf(head, sizeof(head), "404\napplication/json\n\n");
            cn_buf_puts(&out, head);
            cn_buf_puts(&out, "{\"ok\":false,\"error\":\"That file is not on the device any more.\"}");
        } else if (want > CN_LINK_REPLY_MAX) {
            snprintf(head, sizeof(head), "413\napplication/json\n\n");
            cn_buf_puts(&out, head);
            cn_buf_puts(&out, too_big);
        } else {
            if (from > size) from = size;
            if (want > size - from) want = size - from;
            char *data = want > 0 ? malloc((size_t)want + 2 * CN_REDACT_MARGIN) : NULL, *at = data;
            FILE *f = want > 0 ? fopen(resp.send_file, "rb") : NULL;
            size_t got = 0;
            if (f && data && resp.redact_vin) at = cn_file_window(f, from, (size_t)want, data, &got, l->e->vin);
            else if (f && data && fseek(f, from, SEEK_SET) == 0) got = fread(data, 1, (size_t)want, f);
            if (f) fclose(f);
            if (resp.file_length) snprintf(head, sizeof(head), "200\n%s; total=%ld\n\n", resp.content_type ? resp.content_type : "application/octet-stream", size);
            else snprintf(head, sizeof(head), "200\n%s\n\n", resp.content_type ? resp.content_type : "application/octet-stream");
            cn_buf_puts(&out, head);
            if (data) cn_buf_put(&out, at, got);
            free(data);
        }
    } else if (resp.body.len > CN_LINK_REPLY_MAX) {
        snprintf(head, sizeof(head), "413\napplication/json\n\n");
        cn_buf_puts(&out, head);
        cn_buf_puts(&out, too_big);
    } else {
        /* a part of a bigger answer says how big the whole is, so the page can show how far along it is */
        if (resp.total) snprintf(head, sizeof(head), "%d\n%s; total=%ld\n\n", resp.status, resp.content_type ? resp.content_type : "application/json", resp.total);
        else snprintf(head, sizeof(head), "%d\n%s\n\n", resp.status, resp.content_type ? resp.content_type : "application/json");
        cn_buf_puts(&out, head);
        if (resp.body.p) cn_buf_put(&out, resp.body.p, resp.body.len);
    }
    cn_buf_free(&resp.body);
    send_msg(l, 'a', out.p, out.len);
    cn_buf_free(&out);
}

/* ───────────── uploads through the phone ───────────── */

static void handle_relay_reply(cn_link *l, char *p, size_t len)
{
    if (!l->relay_waiting) return;
    char *end = p + len;
    *end = 0;
    char *cur = p;
    l->relay_status = atoi(line(&cur, end));
    l->relay_time = atoll(line(&cur, end));
    cn_strlcpy(l->relay_location, line(&cur, end), sizeof(l->relay_location));
    line(&cur, end);
    size_t n = (size_t)(end - cur);
    free(l->relay_body);
    l->relay_body = malloc(n + 1);
    if (l->relay_body) {
        memcpy(l->relay_body, cur, n);
        l->relay_body[n] = 0;
        l->relay_body_len = n;
    }
    l->relay_done = true;
}

bool cn_link_can_relay(const cn_link *l)
{
    return l && l->connected && l->authed;
}

int cn_link_http(cn_link *l, const cn_http_req *req, cn_http_resp *resp)
{
    memset(resp, 0, sizeof(*resp));
    if (!cn_link_can_relay(l)) return -1;
    cn_buf b;
    cn_buf_init(&b);
    char head[640];
    snprintf(head, sizeof(head), "%s\n%s\n%s\n%s\n\n", req->method, req->url, req->api_key ? req->api_key : "",
             req->content_type ? req->content_type : "");
    cn_buf_puts(&b, head);
    if (req->body && req->body_len) cn_buf_put(&b, req->body, req->body_len);
    l->relay_done = false;
    l->relay_waiting = true;
    free(l->relay_body);
    l->relay_body = NULL;
    int rc = send_msg(l, 'H', b.p, b.len);
    cn_buf_free(&b);
    if (rc != 0) {
        l->relay_waiting = false;
        return -1;
    }
    int64_t until = l->e->pf.mono_ms(l->e->pf.ctx) + (req->timeout_ms > 0 ? req->timeout_ms : 20000) + 5000;
    while (!l->relay_done && l->e->pf.mono_ms(l->e->pf.ctx) < until) l->e->pf.delay_ms(l->e->pf.ctx, 20);
    l->relay_waiting = false;
    if (!l->relay_done || l->relay_status <= 0) return -1;
    resp->status = l->relay_status;
    resp->server_time = l->relay_time;
    cn_strlcpy(resp->location, l->relay_location, sizeof(resp->location));
    resp->body = l->relay_body;
    resp->body_len = l->relay_body_len;
    l->relay_body = NULL;
    return 0;
}

/* ───────────── critical findings, pushed to the phone ───────────── */

void cn_link_poll(cn_link *l)
{
    if (!cn_link_can_relay(l)) return;
    cn_engine *e = l->e;
    cn_buf b;
    cn_buf_init(&b);
    cn_jw w;
    cn_jw_init(&w, &b);
    int n = 0;
    lock(e);
    cn_profile *p = e->profile;
    if (e->trip.active && p) {
        if (strcmp(l->alert_trip, e->trip.id)) {
            cn_strlcpy(l->alert_trip, e->trip.id, sizeof(l->alert_trip));
            l->alerted = 0;
        }
        cn_jw_arr(&w);
        for (int i = 0; i < p->nmonitors && i < 64; i++) {
            cn_monitor *m = &p->monitors[i];
            if (m->status != CN_SEV_CRITICAL || (l->alerted & (1ull << i))) continue;
            l->alerted |= 1ull << i;
            char text[220];
            cn_monitor_text(m, text, sizeof(text));
            cn_jw_obj(&w);
            cn_jw_kstr(&w, "trip", e->trip.id);
            cn_jw_kstr(&w, "id", m->id);
            cn_jw_kstr(&w, "title", m->title);
            cn_jw_kstr(&w, "headline", cn_monitor_headline(m));
            cn_jw_kstr(&w, "text", text);
            cn_jw_end_obj(&w);
            n++;
        }
        cn_jw_end_arr(&w);
    }
    unlock(e);
    if (n) send_msg(l, 'N', b.p, b.len);
    cn_buf_free(&b);
}

/* ───────────── receiving ───────────── */

static void dispatch(cn_link *l, char kind, char *payload, size_t len)
{
    if (kind == 'P') {
        handle_pair(l, payload, len);
    } else if (!l->authed) {
        const char *no = "no sign in first";
        send_msg(l, 'p', no, strlen(no));
    } else if (kind == 'A') {
        handle_api(l, payload, len);
    } else if (kind == 'h') {
        handle_relay_reply(l, payload, len);
    }
}

void cn_link_feed(cn_link *l, const uint8_t *data, int len)
{
    if (len < 1) return;
    if (data[0] & 0x80) l->rx_len = l->rx_want = 0; /* a new message */
    else if (!l->rx_want && l->rx_len == 0) return; /* a stray piece */
    for (int i = 1; i < len; i++) {
        if (l->rx_len < 5) {
            l->rx_head[l->rx_len++] = data[i];
            if (l->rx_len == 5) {
                size_t want = ((size_t)l->rx_head[1] << 24) | ((size_t)l->rx_head[2] << 16) | ((size_t)l->rx_head[3] << 8) | l->rx_head[4];
                if (want > MAX_MSG) {
                    l->rx_len = l->rx_want = 0;
                    return;
                }
                l->rx_want = want;
                if (l->rx_cap < want + 1) {
                    char *n = realloc(l->rx, want + 1);
                    if (!n) {
                        l->rx_len = l->rx_want = 0;
                        return;
                    }
                    l->rx = n;
                    l->rx_cap = want + 1;
                }
                if (want == 0) {
                    if (!l->rx) { l->rx = malloc(1); l->rx_cap = l->rx ? 1 : 0; }
                    if (l->rx) dispatch(l, (char)l->rx_head[0], l->rx, 0);
                    l->rx_len = l->rx_want = 0;
                    return;
                }
            }
            continue;
        }
        size_t at = l->rx_len - 5;
        l->rx[at] = (char)data[i];
        l->rx_len++;
        if (at + 1 == l->rx_want) {
            dispatch(l, (char)l->rx_head[0], l->rx, l->rx_want);
            l->rx_len = l->rx_want = 0;
            return;
        }
    }
}

void cn_link_free(cn_link *l)
{
    free(l->rx);
    free(l->relay_body);
    memset(l, 0, sizeof(*l));
}
