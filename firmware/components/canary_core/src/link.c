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
 * Protocol 2 (from 0.8.0), used once the phone has sent POST /api/link/hello:
 *
 *   'Q' phone → device  an API request with a number: "<id>\n<method>\n<path>\n<query>\n\n<body>"
 *   'q' device → phone  its reply:                    "<id>\n<status>\n<content type>\n\n<body>"
 *   'E' device → phone  something changed (a drive is ready, the car went off): a JSON object
 *
 * The number is what makes the link dependable: without it a reply that comes after the phone stopped
 * waiting is taken for the answer to its next question, and every answer after that is one behind.
 *
 * Nothing but 'P' is accepted until the phone has signed in with the device's pairing code or a key
 * it was given before. The phone keeps that key; the device keeps the eight used last.
 *
 * One phone at a time (from 0.10): the first that signs in has CANary to itself until it has been gone for
 * a minute. Another one is told who has it, leaves, and asks again later; its owner can also take CANary
 * over. Until 0.9 up to three stayed connected and shared the drives out between them, which kept the radio
 * busy with all of them for a whole drive and left nobody sure which phone had what.
 */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "canary/core.h"

#include "cJSON.h"

#define MAX_MSG (64 * 1024 + 512) /* the largest message either side accepts */
#define KV_KEYS "link_keys"
#define MAX_KEYS 8  /* as many as the radio keeps bonds for (CONFIG_BT_NIMBLE_MAX_BONDS) */
#define TURNED_LEAVE_MS 3000 /* a phone that was told another one has CANary gets this long to hang up by itself */
#define ASK_AGAIN_MS 120000  /* and is asked to come back after this, while the other one is there */

static void lock(cn_engine *e) { if (e->pf.lock) e->pf.lock(e->pf.ctx); }
static void unlock(cn_engine *e) { if (e->pf.unlock) e->pf.unlock(e->pf.ctx); }

static int64_t now_ms(cn_engine *e) { return e->pf.mono_ms(e->pf.ctx); }
static int64_t stamp(cn_engine *e) { return now_ms(e) ? now_ms(e) : 1; } /* where 0 means "no" */

void cn_link_init(cn_link *l, cn_engine *e, int (*tx)(void *ctx, const uint8_t *data, int len), void *tx_ctx)
{
    memset(l, 0, sizeof(*l));
    l->e = e;
    l->tx = tx;
    l->tx_ctx = tx_ctx;
    l->mtu = 20;
    l->session = -1;
}

/* ───────────── the record of connections (always kept, it is small) ───────────── */

static cn_link_session *session(cn_link *l) { return l->session >= 0 ? &l->e->link.s[l->session] : NULL; }

static void session_start(cn_link *l)
{
    cn_engine *e = l->e;
    lock(e);
    cn_link_stats *st = &e->link;
    l->session = st->head;
    st->head = (st->head + 1) % CN_LINK_SESSIONS;
    if (st->count < CN_LINK_SESSIONS) st->count++;
    st->connects++;
    cn_link_session *s = &st->s[l->session];
    memset(s, 0, sizeof(*s));
    s->wall = e->pf.wall_s(e->pf.ctx);
    s->mono = now_ms(e);
    s->stage = 1;
    unlock(e);
}

static void collectors(cn_engine *e, int by)
{
    lock(e);
    e->outbox.phones += by;
    if (e->outbox.phones < 0) e->outbox.phones = 0;
    e->outbox.phone_ms = now_ms(e);
    unlock(e);
}

/* ───────────── one phone at a time ───────────── */

static bool has_seat(const cn_link *l) { return l->authed && l->e->seat.link == l; }

/* Gone for less than a minute: a dead spot, a phone that restarts its Bluetooth. Its place is kept. */
static bool seat_kept(const cn_engine *e, int64_t now)
{
    return e->seat.who && !e->seat.link && !e->phones_forgotten && now - e->seat.lost_ms < CN_SEAT_KEPT_MS;
}

bool cn_seat_taken(const cn_engine *e)
{
    return e->seat.local || e->seat.link || seat_kept(e, e->pf.mono_ms(e->pf.ctx));
}

void cn_seat_local(cn_engine *e, const char *phone)
{
    lock(e);
    e->seat.local = true;
    e->seat.who = 1;
    cn_strlcpy(e->seat.phone, phone ? phone : "", sizeof(e->seat.phone));
    cn_utf8_clean(e->seat.phone);
    cn_trip_phone(e);
    unlock(e);
}

/* Gives the phone on this link the seat, if it may have it: nobody has it, it had it itself a moment ago, or its
 * owner takes it (engine lock held). */
static bool seat_ask(cn_link *l, bool take)
{
    cn_engine *e = l->e;
    cn_seat *s = &e->seat;
    int64_t now = now_ms(e);
    if (has_seat(l)) return true;
    bool mine = !s->local && s->who == l->who;
    if (s->local || (!mine && !take && (s->link || seat_kept(e, now)))) {
        if (!l->turned_ms) {
            l->turned_ms = stamp(e);
            s->turned++;
            cn_trace(e, "link", "turned away: %s has CANary", s->phone[0] ? s->phone : "another phone");
        }
        return false;
    }
    if (!mine) {
        if (s->who) s->changes++;
        s->phone[0] = 0;
        s->since_ms = now;
    }
    s->who = l->who;
    s->link = l; /* a connection of the same phone from before notices by itself (cn_link_poll) */
    s->lost_ms = 0;
    l->seated = true;
    l->turned_ms = 0;
    return true;
}

/* It lets go: the next phone need not wait (engine lock held). */
static void seat_leave(cn_link *l)
{
    if (l->e->seat.link == l) memset(&l->e->seat, 0, offsetof(cn_seat, changes));
    l->seated = false;
    l->turned_ms = stamp(l->e);
}

static void seat_json(cn_link *l, cn_jw *w)
{
    const cn_seat *s = &l->e->seat;
    int64_t now = now_ms(l->e), kept = CN_SEAT_KEPT_MS - (now - s->lost_ms);
    bool yours = has_seat(l);
    cn_jw_key(w, "seat");
    cn_jw_obj(w);
    cn_jw_kbool(w, "yours", yours);
    if (!yours) {
        cn_jw_kstr(w, "phone", s->phone);
        cn_jw_kbool(w, "here", s->link != NULL || s->local);
        cn_jw_kint(w, "wait_s", (s->link || s->local ? ASK_AGAIN_MS : kept > 0 ? kept + 999 : 0) / 1000);
    }
    cn_jw_end_obj(w);
}

/* It was told that another phone has CANary and stays anyway (an app from before 0.14), or CANary was taken from it. */
bool cn_link_unwanted(const cn_link *l)
{
    return l->connected && l->authed && l->turned_ms && l->e->seat.link != l && now_ms(l->e) - l->turned_ms > TURNED_LEAVE_MS;
}

void cn_link_connected(cn_link *l, int mtu)
{
    l->connected = true;
    l->authed = false;
    l->mtu = mtu > 3 ? mtu - 3 : 20;
    l->rx_len = l->rx_want = 0;
    l->relay_waiting = l->relay_done = false;
    l->broken = false;
    l->v2 = l->courier = false;
    l->phone[0] = l->app[0] = l->os[0] = 0;
    l->who = 0;
    l->seated = l->said_bye = false;
    l->turned_ms = 0;
    l->told_rev = l->e->outbox.rev - 1;
    l->told_vs = -1;
    session_start(l);
    cn_trace(l->e, "link", "connected mtu=%d session=%d", mtu, l->session);
}

void cn_link_disconnected(cn_link *l, int reason)
{
    if (!l->connected) return;
    cn_link_session *s = session(l);
    if (s) {
        s->secs = (uint32_t)((now_ms(l->e) - s->mono) / 1000);
        s->reason = (int16_t)(reason ? reason : -1);
    }
    cn_trace(l->e, "link", "disconnected reason=%d after=%us phone=%s rx=%u tx=%u reqs=%u", reason, s ? (unsigned)s->secs : 0u, l->phone[0] ? l->phone : "?",
             s ? (unsigned)s->rx : 0u, s ? (unsigned)s->tx : 0u, s ? (unsigned)s->reqs : 0u);
    if (l->courier) collectors(l->e, -1);
    lock(l->e);
    if (l->e->seat.link == l) {
        l->e->seat.link = NULL;
        l->e->seat.lost_ms = now_ms(l->e);
    }
    unlock(l->e);
    l->seated = false;
    l->turned_ms = 0;
    l->connected = false;
    l->authed = false;
    l->v2 = l->courier = false;
    l->session = -1;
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
    int64_t t0 = now_ms(l->e);
    if (l->tx_lock) l->tx_lock(l->tx_ctx, 1);
    int64_t t1 = now_ms(l->e);
    for (size_t off = 0; off < total && rc == 0; off += (size_t)piece) {
        size_t n = total - off < (size_t)piece ? total - off : (size_t)piece;
        buf[0] = off == 0 ? 0x80 : 0x00;
        memcpy(buf + 1, msg + off, n);
        rc = l->tx(l->tx_ctx, buf, (int)n + 1);
    }
    if (l->tx_lock) l->tx_lock(l->tx_ctx, 0);
    free(msg);
    cn_link_session *s = session(l);
    if (s && rc == 0) s->tx += (uint32_t)total;
    if (rc != 0) l->e->link.tx_fails++;
    cn_trace(l->e, "link", "tx %c len=%u waited=%lld took=%lld%s", kind, (unsigned)len, (long long)(t1 - t0), (long long)(now_ms(l->e) - t1), rc ? " FAILED" : "");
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

/* The keys are stored one per line, the one used last first: when there are too many, the phone that has not been
 * here for longest is forgotten. *first: it is at the front already. */
static bool known_key(cn_engine *e, const char *key, bool *first)
{
    char *all = e->pf.kv_load ? e->pf.kv_load(e->pf.ctx, KV_KEYS) : NULL;
    bool found = false;
    *first = true;
    for (char *line = all; line && *line && !found;) {
        if (line != all) *first = false;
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
    e->phones_forgotten = true; /* which also ends any place kept for one of them */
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
    const char *with = NULL; /* the key it signed in with */
    if (!strncmp(p, "key ", 4)) {
        bool first;
        with = p + 4;
        ok = key_ok(with) && known_key(e, with, &first);
        if (ok && !first) remember_key(e, with);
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
            with = key;
            ok = true;
            l->code_fails = 0;
            cn_log(e, 'i', "phone paired over Bluetooth");
        } else {
            l->code_fails++;
            l->code_fail_ms = now;
        }
    } else if (!strncmp(p, "setup\n", 6)) {
        /* First-time setup without the code, for as long as no phone is paired: CANary is only awake while
         * its owner is in the car, and a time limit mostly caught owners who opened the app a little later.
         * Every later phone needs the code (Glovebox hands it out once CANary has checked in). When the
         * phones were forgotten on purpose (one was lost, say), it stays shut until the next start. */
        const char *key = p + 6;
        if (!key_ok(key)) {
            why = "bad key";
        } else if (cn_link_phone_count(e) > 0) {
            why = "a phone is already paired; pair with the code from CANary's Device page";
        } else if (e->phones_forgotten) {
            why = "the paired phones were just forgotten; pair with the code from CANary's page, or restart CANary";
        } else {
            remember_key(e, key);
            with = key;
            ok = true;
            l->code_fails = 0;
            cn_log(e, 'i', "first phone paired over Bluetooth (no code needed during setup)");
        }
    }
    char reply[160];
    if (ok) snprintf(reply, sizeof(reply), "ok %s\n%s", e->device_id, e->cfg.device_name);
    if (ok) e->link.signins++;
    else e->link.refused++;
    cn_link_session *s = session(l);
    if (ok && s) s->stage = 2;
    if (!ok && e->seat.link == l) seat_leave(l);
    l->authed = ok;
    if (ok) {
        l->who = cn_fnv1a(with, strlen(with), 0) | 1u;
        seat_ask(l, false); /* its hello says whether it got it */
    }
    unlock(e);
    if (l->courier && !ok) collectors(e, -1);
    if (!ok) l->courier = l->v2 = false;
    cn_trace(e, "link", "sign-in %s%s%s", ok ? "ok" : "refused", ok ? "" : ": ", ok ? "" : why);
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

/* The phone says who it is and that it speaks protocol 2. One that collects drives itself (outbox.c) gets
 * no uploads to make for the device. Everything here is for the record and the support files but "courier". */
static void hello(cn_link *l, const char *body, cn_buf *out)
{
    cn_engine *e = l->e;
    cJSON *d = cJSON_Parse(body ? body : "");
    const cJSON *v;
    if (cJSON_IsString(v = cJSON_GetObjectItemCaseSensitive(d, "phone"))) cn_strlcpy(l->phone, v->valuestring, sizeof(l->phone));
    if (cJSON_IsString(v = cJSON_GetObjectItemCaseSensitive(d, "app"))) cn_strlcpy(l->app, v->valuestring, sizeof(l->app));
    if (cJSON_IsString(v = cJSON_GetObjectItemCaseSensitive(d, "os"))) cn_strlcpy(l->os, v->valuestring, sizeof(l->os));
    cn_utf8_clean(l->phone);
    cn_utf8_clean(l->app);
    cn_utf8_clean(l->os);
    bool courier = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(d, "courier"));
    bool take = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(d, "take")); /* "Use this phone instead" */
    cJSON_Delete(d);
    l->v2 = true;
    lock(e);
    char before[24];
    bool someone = cn_seat_taken(e) && e->seat.who != l->who;
    cn_strlcpy(before, e->seat.phone, sizeof(before));
    bool yours = seat_ask(l, take);
    courier = courier && yours;
    cn_link_session *s = session(l);
    if (s) {
        s->stage = yours ? 3 : 4;
        cn_strlcpy(s->phone, l->phone, sizeof(s->phone));
    }
    if (yours) {
        cn_strlcpy(e->seat.phone, l->phone, sizeof(e->seat.phone));
        cn_strlcpy(e->outbox.phone, l->phone, sizeof(e->outbox.phone));
        cn_trip_phone(e);
    }
    unlock(e);
    if (courier != l->courier) collectors(e, courier ? 1 : -1);
    l->courier = courier;
    if (courier) cn_outbox_want(e);
    const char *name = l->phone[0] ? l->phone : "Phone app";
    if (yours && someone) cn_log(e, 'i', "%s took over from %s", name, before[0] ? before : "another phone");
    else if (yours) cn_log(e, 'i', "%s connected over Bluetooth%s", name, courier ? "; it collects the drives" : "");
    cn_trace(e, "link", "hello phone=%s app=%s os=%s courier=%d take=%d seat=%s", l->phone, l->app, l->os, courier, take, yours ? "yours" : "taken");
    cn_jw w;
    cn_jw_init(&w, out);
    cn_jw_obj(&w);
    cn_jw_kbool(&w, "ok", true);
    cn_jw_kint(&w, "v", 2);
    cn_jw_key(&w, "features");
    cn_jw_arr(&w);
    cn_jw_str(&w, "ids");
    cn_jw_str(&w, "courier");
    cn_jw_str(&w, "events");
    cn_jw_str(&w, "trace");
    cn_jw_str(&w, "one-phone");
    cn_jw_end_arr(&w);
    lock(e);
    seat_json(l, &w);
    unlock(e);
    cn_jw_kstr(&w, "device", e->device_id);
    cn_jw_kstr(&w, "name", e->cfg.device_name);
    cn_jw_kstr(&w, "fw", CN_FW_VERSION);
    cn_jw_kint(&w, "boot", e->boot_count);
    cn_jw_kint(&w, "uptime_s", (now_ms(e) - e->boot_mono) / 1000);
    cn_jw_kint(&w, "mtu", l->mtu + 3);
    cn_jw_kbool(&w, "debug", e->cfg.debug);
    cn_jw_end_obj(&w);
}

/* Answers one API request. id is the phone's number for it (protocol 2), or NULL. */
static void handle_api(cn_link *l, char *p, size_t len, const char *id)
{
    char *end = p + len;
    *end = 0;
    char *cur = p;
    int64_t t0 = now_ms(l->e);
    char *method = line(&cur, end), *path = line(&cur, end), *query = line(&cur, end);
    line(&cur, end); /* the blank line before the body */
    cn_api_req req = {.method = method, .path = path, .query = *query ? query : NULL, .body = cur < end ? cur : NULL,
                      .body_len = cur < end ? (size_t)(end - cur) : 0, .phone_app = true};
    bool quiet = !strcmp(path, "/api/trace"); /* reading the trace must not fill it */
    if (!quiet) cn_trace(l->e, "link", "rx %s %.8s %.80s %.60s body=%u", id ? id : "A", method, path, query, (unsigned)req.body_len);
    cn_link_session *s = session(l);
    if (s) s->reqs++;
    cn_api_resp resp;
    memset(&resp, 0, sizeof(resp));
    cn_buf out;
    cn_buf_init(&out);
    if (id) cn_buf_printf(&out, "%s\n", id);
    char head[160];
    int status = 200;
    static const char too_big[] = "{\"ok\":false,\"error\":\"That is too big for one Bluetooth message. The Glovebox app asks for it in "
                                  "parts once it is up to date; until then, open CANary's page over Wi-Fi.\"}";
    if (!strcmp(path, "/api/link/hello") && !strcmp(method, "POST")) {
        cn_buf_puts(&out, "200\napplication/json\n\n");
        hello(l, req.body, &out);
    } else if (!strcmp(path, "/api/link/leave") && !strcmp(method, "POST")) {
        lock(l->e);
        seat_leave(l);
        unlock(l->e);
        if (l->courier) collectors(l->e, -1);
        l->courier = false;
        cn_buf_puts(&out, "200\napplication/json\n\n{\"ok\":true}");
    } else if (!has_seat(l)) {
        status = 423;
        cn_jw w;
        cn_buf_puts(&out, "423\napplication/json\n\n");
        cn_jw_init(&w, &out);
        cn_jw_obj(&w);
        cn_jw_kbool(&w, "ok", false);
        cn_jw_kstr(&w, "code", "taken");
        cn_jw_kstr(&w, "error", "Another phone has CANary right now. It talks to one phone at a time.");
        lock(l->e);
        seat_json(l, &w);
        unlock(l->e);
        cn_jw_end_obj(&w);
    } else if (!cn_api_handle(l->e, &req, &resp)) {
        status = 404;
        cn_buf_puts(&out, "404\napplication/json\n\n");
        cn_buf_puts(&out, "{\"ok\":false,\"error\":\"This CANary does not know that request. Is its firmware older than the app?\"}");
    } else if (resp.send_file[0]) {
        /* a file goes whole when it fits one message, else in the part that was asked for */
        long size = cn_file_size(resp.send_file);
        long from = resp.file_length ? resp.file_offset : 0;
        long want = resp.file_length < 0 ? 0 : resp.file_length ? resp.file_length : size;
        if (size < 0) {
            status = 404;
            cn_buf_puts(&out, "404\napplication/json\n\n");
            cn_buf_puts(&out, "{\"ok\":false,\"error\":\"That file is not on the device any more.\"}");
        } else if (want > CN_LINK_REPLY_MAX) {
            status = 413;
            cn_buf_puts(&out, "413\napplication/json\n\n");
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
        status = 413;
        cn_buf_puts(&out, "413\napplication/json\n\n");
        cn_buf_puts(&out, too_big);
    } else {
        /* a part of a bigger answer says how big the whole is, so the page can show how far along it is */
        status = resp.status;
        if (resp.total) snprintf(head, sizeof(head), "%d\n%s; total=%ld\n\n", resp.status, resp.content_type ? resp.content_type : "application/json", resp.total);
        else snprintf(head, sizeof(head), "%d\n%s\n\n", resp.status, resp.content_type ? resp.content_type : "application/json");
        cn_buf_puts(&out, head);
        if (resp.body.p) cn_buf_put(&out, resp.body.p, resp.body.len);
    }
    cn_buf_free(&resp.body);
    int64_t made = now_ms(l->e);
    if (!quiet) cn_trace(l->e, "link", "ans %s status=%d len=%u made=%lldms", id ? id : "A", status, (unsigned)out.len, (long long)(made - t0));
    send_msg(l, id ? 'q' : 'a', out.p, out.len);
    cn_buf_free(&out);
}

static void handle_request(cn_link *l, char *p, size_t len)
{
    char *end = p + len, *cur = p;
    *end = 0;
    char *first = line(&cur, end), id[12];
    size_t n = strlen(first);
    if (n < 1 || n >= sizeof(id) || strspn(first, "0123456789") != n) return; /* not a request of ours */
    memcpy(id, first, n + 1);
    handle_api(l, cur, (size_t)(end - cur), id);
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
    return l && l->connected && has_seat(l) && !l->courier;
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
    /* the app gives its own request 45 s: waiting less here would leave its answer to be taken for the next one's */
    int64_t until = l->e->pf.mono_ms(l->e->pf.ctx) + (req->timeout_ms > 45000 ? req->timeout_ms : 45000) + 5000;
    while (!l->relay_done && l->e->pf.mono_ms(l->e->pf.ctx) < until) l->e->pf.delay_ms(l->e->pf.ctx, 20);
    l->relay_waiting = false;
    if (!l->relay_done && l->connected) l->broken = true; /* its answer may still come: only a fresh connection is in step again */
    const char *at = strstr(req->url, "/api/");
    l->e->link.relays++;
    if (!l->relay_done || l->relay_status <= 0) l->e->link.relay_fails++;
    cn_trace(l->e, "link", "upload through the phone %s %.90s body=%u -> %s%d", req->method, at ? at : "?", (unsigned)req->body_len,
             l->relay_done ? "" : "no answer ", l->relay_done ? l->relay_status : 0);
    if (!l->relay_done || l->relay_status <= 0) return -1;
    resp->status = l->relay_status;
    resp->server_time = l->relay_time;
    cn_strlcpy(resp->location, l->relay_location, sizeof(resp->location));
    resp->body = l->relay_body;
    resp->body_len = l->relay_body_len;
    l->relay_body = NULL;
    return 0;
}

/* ───────────── what the phone is told unasked ───────────── */

void cn_link_event(cn_link *l, const char *json)
{
    if (l->connected && l->authed && l->v2) send_msg(l, 'E', json, strlen(json));
}

/* A phone app in the background only runs when something arrives: tell it when there is something to
 * collect, or when the car stops or starts, instead of waiting for it to ask. */
static void tell_changes(cn_link *l)
{
    cn_engine *e = l->e;
    uint32_t rev = e->outbox.rev;
    int vs = e->vs;
    bool trip = e->trip.active;
    if (!l->v2 || (rev == l->told_rev && vs == l->told_vs && trip == l->told_trip)) return;
    l->told_rev = rev;
    l->told_vs = vs;
    l->told_trip = trip;
    char json[140];
    snprintf(json, sizeof(json), "{\"ev\":\"changed\",\"rev\":%u,\"car\":\"%s\",\"driving\":%s,\"waiting\":%d}", (unsigned)rev, cn_vs_name(vs),
             trip ? "true" : "false", cn_outbox_waiting(e));
    cn_link_event(l, json);
}

void cn_link_poll(cn_link *l)
{
    if (!l->connected || !l->authed) return;
    cn_engine *e = l->e;
    if (!has_seat(l)) {
        if (l->seated) { /* taken over by another phone, or by this one on a newer connection */
            l->seated = false;
            l->turned_ms = stamp(e);
            if (l->courier) collectors(e, -1);
            l->courier = false;
        }
        if (l->turned_ms && !l->said_bye && e->seat.who != l->who) {
            /* an app from before 0.14 takes this for CANary going to sleep and stays away for a while, too */
            cn_buf b;
            cn_buf_init(&b);
            cn_jw w;
            cn_jw_init(&w, &b);
            cn_jw_obj(&w);
            cn_jw_kstr(&w, "ev", "bye");
            cn_jw_kstr(&w, "why", "taken");
            cn_jw_kstr(&w, "by", e->seat.phone);
            cn_jw_end_obj(&w);
            l->said_bye = true;
            if (b.p) cn_link_event(l, b.p);
            cn_buf_free(&b);
        }
        return;
    }
    tell_changes(l);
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
    } else if (kind == 'Q') {
        handle_request(l, payload, len);
    } else if (kind == 'A') {
        handle_api(l, payload, len, NULL);
    } else if (kind == 'h') {
        handle_relay_reply(l, payload, len);
    }
}

void cn_link_feed(cn_link *l, const uint8_t *data, int len)
{
    if (len < 1) return;
    cn_link_session *s = session(l);
    if (s) s->rx += (uint32_t)len;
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
