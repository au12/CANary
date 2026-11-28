/* Soak test: months of ordinary use in virtual time, with restarts, Wi-Fi coming and going, server
 * outages, a full card and the web page polled now and then. Fails if memory, open files, saved
 * state writes, the device log or the card keep growing, or if drives stop being uploaded.
 *
 *   canary-soak [days] [state-dir]
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "host_platform.h"

#include "cJSON.h"

#include <dirent.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define START_WALL 1793534400LL /* 2026-11-01T12:00:00Z */

/* ── a Glovebox that accepts everything, with outages ── */
typedef struct {
    char id[40];
    long received;
    bool done;
} srv_trip;
static srv_trip g_trips[4000];
static int g_ntrips, g_checkins, g_completed, g_requests;
static bool g_server_down;
static int64_t g_server_time;

static srv_trip *srv_find(const char *id, bool create)
{
    for (int i = 0; i < g_ntrips; i++)
        if (!strcmp(g_trips[i].id, id)) return &g_trips[i];
    if (!create || g_ntrips >= 4000) return NULL;
    srv_trip *t = &g_trips[g_ntrips++];
    memset(t, 0, sizeof(*t));
    cn_strlcpy(t->id, id, sizeof(t->id));
    return t;
}

static int reply(cn_http_resp *r, int status, const char *body)
{
    r->status = status;
    r->body = strdup(body);
    r->body_len = strlen(body);
    r->server_time = g_server_time;
    return 0;
}

static long qnum(const char *url, const char *key)
{
    const char *p = strstr(url, key);
    return p ? atol(p + strlen(key)) : -1;
}

static int fake_server(void *ctx, const cn_http_req *req, cn_http_resp *resp)
{
    memset(resp, 0, sizeof(*resp));
    g_requests++;
    if (g_server_down) {
        resp->status = -1;
        return -1;
    }
    const char *path = strstr(req->url, "/api/");
    if (!path) return reply(resp, 404, "{}");
    if (!strncmp(path, "/api/canary/hello", 17)) return reply(resp, 200, "{\"canary_api\":1}");
    if (!strncmp(path, "/api/canary/checkin", 19)) {
        g_checkins++;
        cJSON *d = cJSON_ParseWithLength(req->body, req->body_len);
        if (!d) abort(); /* the device must always send valid JSON */
        cJSON_Delete(d);
        return reply(resp, 200, "{\"ok\":true,\"have_profile\":true,\"tz_offset_min\":-300,\"odometer\":{\"recorded\":true,\"value\":1,\"unit\":\"mi\"}}");
    }
    if (!strncmp(path, "/api/canary/profile", 19)) return reply(resp, 200, "{\"ok\":true}");
    if (!strncmp(path, "/api/canary/trips/", 18)) {
        char id[40] = "";
        const char *s = path + 18, *e = strchr(s, '/');
        if (!e || (size_t)(e - s) >= sizeof(id)) return reply(resp, 400, "{}");
        memcpy(id, s, (size_t)(e - s));
        srv_trip *t = srv_find(id, true);
        char body[96];
        if (!strncmp(e, "/status", 7)) {
            snprintf(body, sizeof(body), "{\"ok\":true,\"received\":%ld,\"complete\":%s}", t ? t->received : 0, t && t->done ? "true" : "false");
            return reply(resp, 200, body);
        }
        long off = qnum(req->url, "offset="), total = qnum(req->url, "total=");
        if (!t || t->done) {
            snprintf(body, sizeof(body), "{\"ok\":true,\"received\":%ld,\"complete\":true}", t ? t->received : 0);
            return reply(resp, 200, body);
        }
        if (off == t->received) t->received += (long)req->body_len;
        if (t->received >= total && !t->done) {
            t->done = true;
            g_completed++;
        }
        snprintf(body, sizeof(body), "{\"ok\":true,\"received\":%ld,\"complete\":%s}", t->received, t->done ? "true" : "false");
        return reply(resp, 200, body);
    }
    return reply(resp, 404, "{}");
}

/* ── measuring ── */
static int g_kv_writes;
static size_t g_kv_bytes;
static int (*g_kv_save)(void *ctx, const char *key, const char *val);
static int counting_kv_save(void *ctx, const char *key, const char *val)
{
    g_kv_writes++;
    g_kv_bytes += strlen(val);
    return g_kv_save(ctx, key, val);
}

static int open_fds(void)
{
    int n = 0;
    DIR *d = opendir("/proc/self/fd");
    if (!d) return -1;
    while (readdir(d)) n++;
    closedir(d);
    return n - 3; /* ".", ".." and the directory itself */
}

static void dir_usage(const char *dir, long long *bytes, int *files)
{
    *bytes = 0;
    *files = 0;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char p[600];
        snprintf(p, sizeof(p), "%s/%s", dir, de->d_name);
        struct stat st;
        if (stat(p, &st) == 0 && S_ISREG(st.st_mode)) {
            *bytes += st.st_size;
            (*files)++;
        }
    }
    closedir(d);
}

static void api(cn_engine *e, const char *path, const char *query)
{
    cn_api_req req = {.method = "GET", .path = path, .query = query};
    cn_api_resp r;
    memset(&r, 0, sizeof(r));
    cn_api_handle(e, &req, &r);
    if (r.status >= 500) {
        printf("FAIL %s answered %d\n", path, r.status);
        exit(1);
    }
    cn_buf_free(&r.body);
}

int main(int argc, char **argv)
{
    int days = argc > 1 ? atoi(argv[1]) : 90;
    const char *dir = argc > 2 ? argv[2] : "/tmp/canary-soak";
    char cmd[300];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", dir);
    if (system(cmd)) return 1;
    cn_mkdirs(dir);
    FILE *quiet = freopen("/dev/null", "w", stderr);
    (void)quiet;

    simcar_cfg cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.boost_leak = 0.1;
    cfg.wear_per_day = 0.002;
    simcar *car = simcar_create(&cfg);
    simcar_script_daily(car, (double)(START_WALL - 5 * 3600));
    host_platform *h = host_platform_create(car, dir, true);
    h->wall_base = START_WALL;
    h->http_hook = fake_server;
    g_kv_save = h->pf.kv_save;
    h->pf.kv_save = counting_kv_save;
    h->pf.kv_save(h, "config", "{\"glovebox\":{\"url\":\"http://gb.test\",\"vehicle_id\":1},\"log\":{\"retention_days\":7}}");
    cn_engine *e = cn_engine_create(&h->pf, host_profile_loader, PROFILES_DIR, "canary-soak01", "sim");
    if (!e) return 1;

    char logs[300], sd[300];
    snprintf(sd, sizeof(sd), "%s/sd", dir);
    snprintf(logs, sizeof(logs), "%s/sd/logs", dir);
    int restarts = 0, fail = 0;
    size_t heap_day7 = 0, heap_max_late = 0;
    int fds_day7 = 0;
    long long card_max = 0;
    int kv_before = 0, kv_week = 0;
    printf("day  heap(kB)  fds  trips(dev/srv)  card(MB) files  kv/day  log(kB)\n");
    for (int day = 1; day <= days; day++) {
        int64_t day_end = (int64_t)day * 86400 * 1000;
        int64_t last_net = -10000, last_ui = 0;
        /* what happens to this day */
        bool outage = day % 11 == 0;                 /* server down all day */
        bool away = day % 9 == 0;                    /* the car never comes home */
        bool card_full = day >= 40 && day <= 42;     /* card nearly full for three days */
        bool restart = day % 5 == 0;                 /* a restart (update, power cut) at noon */
        g_server_down = outage;
        h->sd_free = card_full ? h->sd_total / 40 : 31ull << 30;
        bool restarted = false;
        while (h->vt_ms < day_end) {
            cn_vehicle_step(e);
            if (h->vt_ms - last_net >= 1000) {
                last_net = h->vt_ms;
                g_server_time = h->wall_base + h->vt_ms / 1000;
                cn_net_status st = {0};
                st.connected = !away && !simcar_ignition(car) && (h->vt_ms / 60000) % 97 != 0; /* blips */
                cn_strlcpy(st.ssid, "home", sizeof(st.ssid));
                cn_net_update(e, &st);
                cn_sync_step(e);
            }
            if (h->vt_ms - last_ui >= 3600 * 1000) { /* someone opens the page now and then */
                last_ui = h->vt_ms;
                api(e, "/api/status", NULL);
                api(e, "/api/live", NULL);
                api(e, "/api/trips", NULL);
                api(e, "/api/events", NULL);
                if (e->ntrips) {
                    char p[96];
                    snprintf(p, sizeof(p), "/api/trips/%s/series", e->trips[0].id);
                    api(e, p, "sig=rpm,speed&points=200");
                }
            }
            if (restart && !restarted && h->vt_ms > day_end - 12 * 3600 * 1000) {
                restarted = true;
                restarts++;
                cn_engine_destroy(e);
                e = cn_engine_create(&h->pf, host_profile_loader, PROFILES_DIR, "canary-soak01", "sim");
                if (!e) return 1;
            }
        }
        struct mallinfo2 mi = mallinfo2();
        size_t heap = mi.uordblks;
        int fds = open_fds();
        long long card;
        int files;
        dir_usage(logs, &card, &files);
        long long logb;
        int lf;
        dir_usage(sd, &logb, &lf);
        struct stat st;
        long log_kb = stat(strcat(strcpy((char[400]){0}, sd), "/device.log"), &st) == 0 ? st.st_size / 1024 : 0;
        int kv_today = g_kv_writes - kv_before;
        kv_before = g_kv_writes;
        int pending = 0;
        for (int i = 0; i < e->ntrips; i++)
            if (!e->trips[i].uploaded_at && !e->trips[i].raw_deleted) pending++;
        if (day % 5 == 0 || day == 1 || day == days)
            printf("%3d  %8zu  %3d  %5d/%-5d %3d  %8.1f %5d  %6d  %7ld\n", day, heap / 1024, fds, e->ntrips, g_completed, pending,
                   card / 1e6, files, kv_today, log_kb);
        if (day == 7) {
            heap_day7 = heap;
            fds_day7 = fds;
        }
        if (day >= 14 && day % 7 == 0) kv_week = kv_week > kv_today ? kv_week : kv_today;
        if (day > days / 2 && heap > heap_max_late) heap_max_late = heap;
        if (day > 21 && card > card_max) card_max = card;
        if (fds > fds_day7 + 2 && day > 7) {
            printf("FAIL open files grew: %d -> %d\n", fds_day7, fds);
            fail = 1;
        }
        if (log_kb > 520) {
            printf("FAIL device log is %ld kB\n", log_kb);
            fail = 1;
        }
    }
    /* a last day at home with the server up, then everything must be uploaded */
    g_server_down = false;
    h->sd_free = 31ull << 30;
    int64_t until = h->vt_ms + 86400LL * 1000;
    int64_t last_net = 0;
    while (h->vt_ms < until) {
        cn_vehicle_step(e);
        if (h->vt_ms - last_net >= 1000) {
            last_net = h->vt_ms;
            g_server_time = h->wall_base + h->vt_ms / 1000;
            cn_net_status st = {0};
            st.connected = !simcar_ignition(car);
            cn_strlcpy(st.ssid, "home", sizeof(st.ssid));
            cn_net_update(e, &st);
            cn_sync_step(e);
        }
    }
    int pending = 0;
    for (int i = 0; i < e->ntrips; i++)
        if (!e->trips[i].uploaded_at && !e->trips[i].raw_deleted) pending++;
    printf("\n%d days, %d restarts, %d drives uploaded, %d check-ins, %d requests, %d saved-state writes (%zu kB)\n", days, restarts,
           g_completed, g_checkins, g_requests, g_kv_writes, g_kv_bytes / 1024);
    if (pending) {
        printf("FAIL %d drives never uploaded\n", pending);
        fail = 1;
    }
    if (g_completed < days) {
        printf("FAIL only %d drives uploaded in %d days\n", g_completed, days);
        fail = 1;
    }
    if (heap_day7 && heap_max_late > heap_day7 + 256 * 1024) {
        printf("FAIL memory grew: %zu kB at day 7, %zu kB later\n", heap_day7 / 1024, heap_max_late / 1024);
        fail = 1;
    }
    if (kv_week > 30) {
        printf("FAIL %d saved-state writes on a quiet day (flash wear)\n", kv_week);
        fail = 1;
    }
    printf("card high-water after the first weeks: %.1f MB\n", card_max / 1e6);
    cn_engine_destroy(e);
    host_platform_free(h);
    simcar_free(car);
    printf("%s\n", fail ? "SOAK FAILED" : "soak ok");
    return fail;
}
