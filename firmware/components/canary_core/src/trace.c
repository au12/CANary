/* Debug mode: what the radio, the phone link, the uploads, the car's bus and the board are doing,
 * line by line, for finding out why something went wrong. Off unless switched on in Settings > Help and
 * support (or from the Glovebox app, which switches its own on with it), and it switches itself off again.
 *
 * Off, every hook is one test and nothing is allocated. On, lines go into a ring in memory, and the sync
 * task copies them to storage a few times a minute, so the trace of a run that crashed is still there after
 * the restart and logging never waits for the card. The phone reads the newest lines over Bluetooth with
 * /api/trace?from=N and puts them in its own debug report, beside its own side of the same moments.
 *
 *   # canary-trace boot=12 fw=0.8.0 board=... wall=2026-12-21T22:05:01Z at=+3
 *   +12345 ble connect slot=0 int=36 lat=0 to=500 mtu=23
 *   +12790 link rx Q id=4 GET /api/outbox
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "canary/core.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define RING_BYTES (192 * 1024)
#define FILE_MAX (2 * 1024 * 1024)          /* on a card; one older file of the same size is kept */
#define FILE_MAX_INTERNAL (96 * 1024)       /* on the device's own 6 MB */
#define SAVE_EVERY_MS 10000
#define SAVE_AT_BYTES (24 * 1024)
#define RUNS_FOR_S (7 * 86400)              /* it ends by itself, whoever switched it on and however */

static int64_t now_ms(cn_engine *e) { return e->pf.mono_ms(e->pf.ctx); }
static void lock(cn_engine *e) { if (e->pf.lock) e->pf.lock(e->pf.ctx); }
static void unlock(cn_engine *e) { if (e->pf.unlock) e->pf.unlock(e->pf.ctx); }

static void ring_put(cn_trace_state *t, const char *s, size_t n)
{
    while (n) {
        size_t at = (size_t)(t->total % t->cap), take = t->cap - at < n ? t->cap - at : n;
        memcpy(t->ring + at, s, take);
        t->total += take;
        s += take;
        n -= take;
    }
}

void cn_trace_put(cn_engine *e, const char *cat, const char *fmt, ...)
{
    char line[300];
    int n = snprintf(line, sizeof(line), "+%lld %s ", (long long)(now_ms(e) - e->boot_mono), cat);
    va_list ap;
    va_start(ap, fmt);
    int m = vsnprintf(line + n, sizeof(line) - (size_t)n - 1, fmt, ap);
    va_end(ap);
    if (m < 0) return;
    n += m;
    if (n > (int)sizeof(line) - 2) n = (int)sizeof(line) - 2;
    for (int i = 0; i < n; i++)
        if ((unsigned char)line[i] < 0x20) line[i] = ' '; /* one line stays one line, whatever a phone sent */
    line[n++] = '\n';
    lock(e);
    if (e->trace.ring) ring_put(&e->trace, line, (size_t)n);
    unlock(e);
}

static void head_line(cn_engine *e)
{
    char when[24] = "unknown", line[200];
    int64_t wall = e->pf.wall_s(e->pf.ctx);
    if (wall > 0) cn_iso8601(wall, when);
    int n = snprintf(line, sizeof(line), "# canary-trace boot=%u fw=%s board=%s device=%s wall=%s at=+%lld\n", (unsigned)e->boot_count, CN_FW_VERSION,
                     e->board, e->device_id, when, (long long)(now_ms(e) - e->boot_mono));
    ring_put(&e->trace, line, (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1);
}

void cn_trace_apply(cn_engine *e)
{
    int64_t wall = e->pf.wall_s(e->pf.ctx);
    bool expired = false, dated = false;
    lock(e);
    if (e->cfg.debug && wall > 0 && (e->cfg.debug_until <= 0 || e->cfg.debug_until > wall + 4 * RUNS_FOR_S)) {
        e->cfg.debug_until = wall + RUNS_FOR_S; /* no end given, or one set while the clock was wrong */
        dated = true;
    } else if (e->cfg.debug && wall > e->cfg.debug_until && e->cfg.debug_until > 0) {
        e->cfg.debug = false;
        e->cfg.debug_until = 0;
        expired = true;
    }
    bool want = e->cfg.debug;
    if (want && !e->trace.on) {
        if (!e->trace.ring) {
            e->trace.ring = malloc(RING_BYTES);
            e->trace.cap = e->trace.ring ? RING_BYTES : 0;
        }
        if (e->trace.ring) {
            head_line(e);
            e->trace.on = true;
        }
    } else if (!want && e->trace.on) {
        e->trace.on = false; /* the ring stays: what was recorded can still be read */
    }
    unlock(e);
    if (expired || dated) cn_engine_save_config(e);
    if (expired) cn_log(e, 'i', "Debug mode switched itself off");
}

static const char *trace_path(cn_engine *e, bool old, char *out, size_t n)
{
    const char *dir = e->pf.data_dir ? e->pf.data_dir(e->pf.ctx) : NULL;
    if (!dir) return NULL;
    snprintf(out, n, "%s/trace.log%s", dir, old ? ".1" : "");
    return out;
}

void cn_trace_save(cn_engine *e, bool now)
{
    cn_trace_state *t = &e->trace;
    if (!t->ring || t->total == t->saved) return;
    int64_t at = now_ms(e);
    if (!now && t->total - t->saved < SAVE_AT_BYTES && at - t->last_save_ms < SAVE_EVERY_MS) return;
    t->last_save_ms = at;
    char path[200], old[200];
    if (!trace_path(e, false, path, sizeof(path))) {
        t->saved = t->total; /* no storage: the ring is all there is */
        return;
    }
    /* copy out under the lock in small bites, write without it: the hooks must not wait for the card */
    char *bite = malloc(8192);
    FILE *f = bite ? fopen(path, "ab") : NULL;
    long size = 0;
    if (f) {
        fseek(f, 0, SEEK_END);
        size = ftell(f);
    }
    while (f) {
        lock(e);
        if (t->total - t->saved > t->cap) {
            t->lost++;
            t->saved = t->total - t->cap;
        }
        size_t from = (size_t)(t->saved % t->cap), n = (size_t)(t->total - t->saved);
        if (n > 8192) n = 8192;
        if (n > t->cap - from) n = t->cap - from;
        memcpy(bite, t->ring + from, n);
        t->saved += n;
        unlock(e);
        if (!n) break;
        if (fwrite(bite, 1, n, f) != n) break;
        size += (long)n;
    }
    if (f) {
        fflush(f);
        fsync(fileno(f));
        fclose(f);
    }
    free(bite);
    bool internal = e->pf.storage_kind && !strcmp(e->pf.storage_kind(e->pf.ctx), "internal");
    if (size > (internal ? FILE_MAX_INTERNAL : FILE_MAX) && trace_path(e, true, old, sizeof(old))) {
        lock(e); /* cn_trace_text reads both under the lock */
        remove(old);
        rename(path, old);
        unlock(e);
    }
}

/* Everything there is, oldest first: the older file, the newer one, and what is not on storage yet. */
void cn_trace_text(cn_engine *e, cn_buf *out)
{
    cn_buf b;
    cn_buf_init(&b);
    char path[200];
    for (int i = 0; i < 2; i++) {
        if (!trace_path(e, i == 0, path, sizeof(path))) break;
        size_t n = 0;
        lock(e);
        long size = cn_file_size(path);
        char *text = NULL;
        if (size > 0) {
            /* a report over Bluetooth is no place for megabytes: the newest 700 kB of each file */
            long from = size > 700 * 1024 ? size - 700 * 1024 : 0;
            FILE *f = fopen(path, "rb");
            text = malloc((size_t)(size - from) + 1);
            if (f && text && fseek(f, from, SEEK_SET) == 0) n = fread(text, 1, (size_t)(size - from), f);
            if (f) fclose(f);
        }
        unlock(e);
        if (text && n) cn_buf_put(&b, text, n);
        free(text);
    }
    lock(e);
    const cn_trace_state *t = &e->trace;
    if (t->ring) {
        uint64_t from = b.len ? t->saved : t->total > t->cap ? t->total - t->cap : 0;
        if (t->total - from > t->cap) from = t->total - t->cap;
        while (from < t->total) {
            size_t at = (size_t)(from % t->cap), n = (size_t)(t->total - from);
            if (n > t->cap - at) n = t->cap - at;
            cn_buf_put(&b, t->ring + at, n);
            from += n;
        }
    }
    unlock(e);
    cn_redact_text(e, &b);
    if (b.p) cn_buf_put(out, b.p, b.len);
    cn_buf_free(&b);
}

/* GET /api/trace?from=N&max=M: this run's lines from position N on, whole lines only, behind a line that
 * says where they stand:  # from=N next=N2 total=T boot=B now=+MS wall=UNIX on=1 */
bool cn_trace_api(cn_engine *e, const cn_api_req *req, cn_api_resp *r)
{
    if (strcmp(req->path, "/api/trace") != 0 || strcmp(req->method, "GET") != 0) return false;
    char v[24];
    uint64_t from = cn_query_get(req->query, "from", v, sizeof(v)) ? strtoull(v, NULL, 10) : 0;
    long max = cn_query_get(req->query, "max", v, sizeof(v)) ? atol(v) : 24 * 1024;
    if (max < 1024) max = 1024;
    if (max > 48 * 1024) max = 48 * 1024;
    cn_buf body;
    cn_buf_init(&body);
    lock(e);
    const cn_trace_state *t = &e->trace;
    uint64_t oldest = t->total > t->cap ? t->total - t->cap : 0;
    if (from > t->total) from = t->total; /* a position from an earlier run */
    bool gap = from < oldest;
    if (gap) from = oldest;
    uint64_t at = from, end = t->total - from > (uint64_t)max ? from + (uint64_t)max : t->total;
    while (t->ring && at < end) {
        size_t i = (size_t)(at % t->cap), n = (size_t)(end - at);
        if (n > t->cap - i) n = t->cap - i;
        cn_buf_put(&body, t->ring + i, n);
        at += n;
    }
    uint64_t total = t->total;
    bool on = t->on;
    unlock(e);
    size_t skip = 0;
    if (gap && body.p) { /* the ring came round in the middle of a line */
        char *nl = memchr(body.p, '\n', body.len);
        skip = nl ? (size_t)(nl - body.p) + 1 : body.len;
    }
    while (body.len > skip && body.p[body.len - 1] != '\n') body.len--; /* and stop at the end of one */
    if (body.p) body.p[body.len] = 0;
    uint64_t next = from + body.len;
    cn_buf_printf(&r->body, "# from=%llu next=%llu total=%llu boot=%u now=+%lld wall=%lld on=%d\n", (unsigned long long)(from + skip),
                  (unsigned long long)next, (unsigned long long)total, (unsigned)e->boot_count, (long long)(now_ms(e) - e->boot_mono),
                  (long long)e->pf.wall_s(e->pf.ctx), on);
    if (body.len > skip) {
        cn_buf part;
        cn_buf_init(&part);
        cn_buf_put(&part, body.p + skip, body.len - skip);
        cn_redact_text(e, &part);
        if (part.p) cn_buf_put(&r->body, part.p, part.len);
        cn_buf_free(&part);
    }
    cn_buf_free(&body);
    r->content_type = "text/plain; charset=utf-8";
    return true;
}

void cn_trace_free(cn_engine *e)
{
    cn_trace_save(e, true);
    free(e->trace.ring);
    memset(&e->trace, 0, sizeof(e->trace));
}
