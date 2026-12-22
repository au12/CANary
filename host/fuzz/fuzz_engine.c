/* The whole engine on the simulator platform, one entry point at a time:
 *   FZ_API   requests to the device's web API
 *   FZ_SYNC  whatever a server might answer during a sync
 *   FZ_TRIPS files found on the SD card (trip logs and summaries), then listed and charted
 * Every frame sent on the bus is checked against the read-only allow-list. */
#include "fuzz_common.h"
#include "host_platform.h"

#include "cJSON.h"

#include <stdio.h>
#include <unistd.h>

static host_platform *g_h;
static cn_engine *g_e;
static simcar *g_car;
static int (*g_send)(void *ctx, const cn_can_frame *f);
static fz_in g_in;
static char g_logs[300];

static int checked_send(void *ctx, const cn_can_frame *f)
{
    fz_check_frame(f);
    return g_send(ctx, f);
}

/* Server replies come from the input, one part per request. */
static int fz_http(void *ctx, const cn_http_req *req, cn_http_resp *resp)
{
    memset(resp, 0, sizeof(*resp));
    if (!g_in.n) {
        resp->status = -1;
        return -1;
    }
    static const int codes[] = {200, 200, 200, 200, 401, 404, 500, 302, -1, 200, 400, 413};
    resp->status = codes[fz_u8(&g_in) % 12];
    if (resp->status == 302) cn_strlcpy(resp->location, "http://gb.test/Login", sizeof(resp->location));
    if (fz_u8(&g_in) & 1) resp->server_time = 1795478400 + fz_u8(&g_in) * 1000;
    char *b = fz_part(&g_in);
    resp->body = b;
    resp->body_len = strlen(b);
    return resp->status < 0 ? -1 : 0;
}

static int sink(void *ctx, const uint8_t *d, int n)
{
    (void)ctx;
    if (n < 1 || n > 512 || !d) abort();
    return 0;
}

int LLVMFuzzerInitialize(int *argc, char ***argv)
{
    char dir[200];
    snprintf(dir, sizeof(dir), "/tmp/canary-fuzz-%d", (int)getpid());
    char cmd[260];
    snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
    if (system(cmd)) abort();
    cn_mkdirs(dir);
    g_car = simcar_create(NULL);
    simcar_script_commute(g_car, 8, false);
    g_h = host_platform_create(g_car, dir, true);
    g_send = g_h->pf.can_send;
    g_h->pf.can_send = checked_send;
    g_h->http_hook = fz_http;
    g_h->pf.kv_save(g_h, "config",
                    "{\"glovebox\":{\"url\":\"http://gb.test\",\"api_key\":\"k\",\"vehicle_id\":3,\"odometer_unit\":\"mi\"}}");
    FILE *quiet = freopen("/dev/null", "w", stderr);
    (void)quiet;
    g_e = cn_engine_create(&g_h->pf, host_profile_loader, PROFILES_DIR, "canary-fuzz01", "sim");
    if (!g_e) abort();
    /* one real drive, so there is a trip to upload and chart */
    while (g_h->vt_ms < 9 * 60 * 1000) cn_vehicle_step(g_e);
    snprintf(g_logs, sizeof(g_logs), "%s/sd/logs", dir);
    return 0;
}

static void api(const char *method, const char *path, const char *query, const char *body)
{
    cn_api_req req = {.method = method, .path = path, .query = query, .body = body, .body_len = body ? strlen(body) : 0};
    cn_api_resp resp;
    memset(&resp, 0, sizeof(resp));
    if (cn_api_handle(g_e, &req, &resp)) {
        if (!resp.content_type) abort();
        /* every JSON answer parses and is valid UTF-8 */
        if (!resp.send_file[0] && !strcmp(resp.content_type, "application/json") && !resp.body.oom) {
            const char *body = resp.body.p ? resp.body.p : "";
            cJSON *j = cJSON_ParseWithLength(body, resp.body.len);
            if (!j) {
                fprintf(stdout, "invalid JSON from %s %s: %.300s\n", method, path, body);
                abort();
            }
            cJSON_Delete(j);
            if (!fz_utf8_ok((const unsigned char *)body, resp.body.len)) {
                fprintf(stdout, "invalid UTF-8 from %s %s\n", method, path);
                abort();
            }
        }
        if (!memchr(resp.send_file, 0, sizeof(resp.send_file)) || !memchr(resp.download_name, 0, sizeof(resp.download_name))) abort();
    }
    cn_buf_free(&resp.body);
}

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n)
{
    g_in = (fz_in){d, n};
#if defined(FZ_API)
    static const char *const paths[] = {"/api/status", "/api/live", "/api/signals", "/api/findings", "/api/dtcs", "/api/trips",
                                        "/api/config", "/api/profile", "/api/events", "/api/support", "/api/sync", "/api/time",
                                        "/api/diag/request", "/api/wake", "/api/trips/x/series", "/api/support/bundle",
                                        "/api/support/debug", "/api/support/snapshot", "/api/support/log", "/api/units",
                                        "/api/report", "/api/report/start", "/api/report/stop", "/api/report/file",
                                        "/api/discover", "/api/devicelog", "/api/trips/x/log", NULL,
                                        "/api/outbox", "/api/outbox/file", "/api/outbox/ack", "/api/checkin", "/api/trace",
                                        "/api/support/trace", "/api/link", "/api/mark"};
    enum { NPATHS = sizeof(paths) / sizeof(paths[0]) };
    uint8_t sel = fz_u8(&g_in), which = fz_u8(&g_in);
    char *path = fz_part(&g_in), *query = fz_part(&g_in), *body = fz_part(&g_in);
    const char *p = paths[which % NPATHS];
    if (!p || (sel & 0x80)) p = path;
    char full[300];
    if (which % NPATHS == 26 && g_e->ntrips) {
        snprintf(full, sizeof(full), "/api/trips/%s/log", g_e->trips[0].id);
        p = full;
    }
    if (which % NPATHS == 14 && g_e->ntrips) {
        snprintf(full, sizeof(full), "/api/trips/%s/series", g_e->trips[0].id);
        p = full;
    }
    if (which % NPATHS == 29 && g_e->ntrips && (sel & 1)) {
        snprintf(full, sizeof(full), "id=%s&%.200s", g_e->trips[0].id, query);
        cn_outbox_step(g_e);
        api("GET", p, full, NULL);
    } else {
        api(sel & 0x40 ? "POST" : "GET", p, query, body);
    }
    g_e->cfg.debug = sel & 0x08; /* the detailed log on and off, whatever the input set it to */
    cn_trace_apply(g_e);
    g_e->reboot_requested = g_e->format_requested = false;
    if ((sel & 0x30) == 0x30)
        for (int i = 0; i < 1 + (sel & 0x0F); i++) cn_vehicle_step(g_e); /* lets a started report or search take steps */
    free(path);
    free(query);
    free(body);
#elif defined(FZ_LINK)
    /* Bytes from a phone over Bluetooth, signed in or not. Writes still never reach the car: the
     * engine is never in "ignition on, engine off" here, which clearing codes needs. */
    static cn_link l;
    static bool ready;
    if (!ready) {
        cn_link_init(&l, g_e, sink, NULL);
        ready = true;
    }
    uint8_t sel = fz_u8(&g_in);
    cn_link_connected(&l, 23 + (sel & 0x3F) * 8);
    l.authed = sel & 0x80;
    if (sel & 0x40) {
        /* a whole message of a kind the link knows, so that what is inside gets looked at */
        static const char kinds[] = "PAQhaqp?";
        uint32_t len = (uint32_t)(g_in.n > 481 ? 480 : g_in.n ? g_in.n - 1 : 0);
        uint8_t msg[6 + 480] = {0x80, (uint8_t)kinds[fz_u8(&g_in) % 8], 0, 0, (uint8_t)(len >> 8), (uint8_t)len};
        memcpy(msg + 6, g_in.d, len);
        cn_link_feed(&l, msg, (int)(6 + len));
        g_in.d += len;
        g_in.n -= len;
    }
    while (g_in.n > 0) {
        uint8_t len = fz_u8(&g_in);
        size_t take = len % 64 + 1;
        if (take > g_in.n) take = g_in.n;
        cn_link_feed(&l, g_in.d, (int)take);
        g_in.d += take;
        g_in.n -= take;
    }
    cn_link_disconnected(&l, 0);
    if (g_e->vs == CN_VS_KOEO) abort(); /* would make the clear-codes path reachable; keep the fuzzer honest */
#elif defined(FZ_SYNC)
    for (int i = 0; i < g_e->ntrips; i++) {
        g_e->trips[i].uploaded_at = 0;
        g_e->trips[i].uploaded_bytes = 0;
        g_e->trips[i].raw_deleted = false;
    }
    cn_net_status st = {0};
    cn_net_update(g_e, &st);
    st.connected = true;
    cn_strlcpy(st.ssid, "home", sizeof(st.ssid));
    cn_net_update(g_e, &st);
    g_h->vt_ms += 4000;
    g_e->sync.force = true;
    g_e->sync.last_attempt_ms = 0;
    cn_sync_step(g_e);
    if (g_e->sync.busy || g_e->sync.uploading[0]) abort();
    if (!memchr(g_e->sync.last_error, 0, sizeof(g_e->sync.last_error))) abort();
#elif defined(FZ_TRIPS)
    uint8_t sel = fz_u8(&g_in);
    const char *id = sel & 1 ? "20261124T101010Z-f00d" : "nt-0000beef";
    char path[400];
    snprintf(path, sizeof(path), "%s/%s.%s", g_logs, id, sel & 2 ? "json" : "cnl");
    FILE *f = fopen(path, "wb");
    fwrite(g_in.d, 1, g_in.n, f);
    fclose(f);
    if (sel & 4) { /* a log with a summary that is fine, or a summary with a log that is junk */
        snprintf(path, sizeof(path), "%s/%s.%s", g_logs, id, sel & 2 ? "cnl" : "json");
        f = fopen(path, "wb");
        fprintf(f, sel & 2 ? "#CNL 1\n#trip %s\n0 0 800\n" : "{\"id\":\"%s\",\"start\":1795500000,\"duration_s\":60,\"bytes\":30}", id);
        fclose(f);
    }
    cn_trips_scan(g_e);
    api("GET", "/api/trips", NULL, NULL);
    char url[200];
    snprintf(url, sizeof(url), "/api/trips/%s/series", id);
    api("GET", url, "sig=rpm,speed,coolant_temp&points=50", NULL);
    api("GET", url, "sig=rpm&points=-3", NULL);
    snprintf(url, sizeof(url), "%s/%s.cnl", g_logs, id);
    unlink(url);
    snprintf(url, sizeof(url), "%s/%s.json", g_logs, id);
    unlink(url);
#endif
    return 0;
}
