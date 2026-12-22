/* Firmware updates: from GitHub over Wi-Fi when asked (or once a day when switched on), and from the
 * phone app in pieces when CANary has no Wi-Fi. SPDX-License-Identifier: GPL-3.0-or-later
 *
 * GitHub's newest full release is read from its API; its firmware for this board is checked against the
 * release's SHA256SUMS and must be a CANary image (the app description's project name) before it is made
 * the one to start. The firmware in use stays where it is until the new one has passed every check. */
#include "app.h"

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"
#include "mbedtls/sha256.h"

#include <stdlib.h>
#include <string.h>

static const char *TAG = "update";

#define REPO "au12/CANary"
#define API_URL "https://api.github.com/repos/" REPO "/releases/latest"
#define ASSET_PREFIX "canary-" BOARD_NAME "-"
#define PIECE_MAX 24576 /* bytes a piece from the phone carries, before base64 */
#define DAY_S (24 * 3600)

enum { U_IDLE = 0, U_CHECKING, U_DOWNLOADING, U_RECEIVING, U_RESTARTING, U_FAILED };
static const char *const k_states[] = {"idle", "checking", "downloading", "receiving", "restarting", "failed"};

static struct {
    volatile int state;
    char error[160];
    cn_release rel; /* the newest release found; notes malloc'd */
    bool have;
    int64_t checked_at; /* wall seconds */
    int64_t tried_ms;   /* when the last check was tried, for the daily one */
    volatile long done, total;
    volatile int job; /* 1 check, 2 install */
    /* receiving pieces from the phone */
    esp_ota_handle_t ota;
    const esp_partition_t *part;
    mbedtls_sha256_context sha;
    char want_sha[65];
    int64_t last_piece_ms;
} s_u;

static void ulock(void) { if (g_engine) g_engine->pf.lock(g_engine->pf.ctx); }
static void uunlock(void) { if (g_engine) g_engine->pf.unlock(g_engine->pf.ctx); }
static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

static void fail_with(const char *msg)
{
    ulock();
    s_u.state = U_FAILED;
    cn_strlcpy(s_u.error, msg, sizeof(s_u.error));
    if (g_engine) g_engine->busy_until_ms = 0;
    uunlock();
    if (g_engine) cn_log(g_engine, 'w', "Firmware update: %s", msg);
}

static void hold_awake(int minutes)
{
    if (!g_engine) return;
    ulock();
    g_engine->busy_until_ms = now_ms() + minutes * 60000LL;
    cn_strlcpy(g_engine->busy_why, "installing a firmware update", sizeof(g_engine->busy_why));
    uunlock();
}

/* ───────────── talking to GitHub ───────────── */

typedef struct {
    cn_buf body;
    size_t cap;
} grab_t;

static esp_err_t grab_event(esp_http_client_event_t *ev)
{
    grab_t *g = ev->user_data;
    /* only the final answer's body: a redirect's is skipped */
    if (ev->event_id == HTTP_EVENT_ON_DATA && ev->data_len > 0 && esp_http_client_get_status_code(ev->client) == 200 && g->body.len < g->cap)
        cn_buf_put(&g->body, ev->data, (size_t)ev->data_len);
    return ESP_OK;
}

/* A small GET (the release, its checksums), following GitHub's redirects. Returns the body or NULL. */
static char *get_text(const char *url, size_t cap, int *status)
{
    grab_t g = {.cap = cap};
    cn_buf_init(&g.body);
    esp_http_client_config_t cfg = {.url = url, .timeout_ms = 20000, .event_handler = grab_event, .user_data = &g,
                                    .crt_bundle_attach = esp_crt_bundle_attach, .buffer_size = 4096, .buffer_size_tx = 2048,
                                    .max_redirection_count = 5};
    esp_http_client_handle_t cl = esp_http_client_init(&cfg);
    if (!cl) return NULL;
    esp_http_client_set_header(cl, "User-Agent", "CANary/" CN_FW_VERSION);
    esp_http_client_set_header(cl, "Accept", "application/vnd.github+json");
    esp_http_client_set_header(cl, "X-GitHub-Api-Version", "2022-11-28");
    esp_err_t err = esp_http_client_perform(cl);
    *status = err == ESP_OK ? esp_http_client_get_status_code(cl) : -1;
    esp_http_client_cleanup(cl);
    if (err != ESP_OK || *status != 200) {
        ESP_LOGW(TAG, "GET %s: %s, status %d", url, esp_err_to_name(err), *status);
        cn_buf_free(&g.body);
        return NULL;
    }
    return cn_buf_take(&g.body);
}

static void save_seen(void)
{
    if (!g_engine || !g_engine->pf.kv_save) return;
    char text[96];
    snprintf(text, sizeof(text), "{\"version\":\"%s\",\"checked\":%lld}", s_u.have ? s_u.rel.version : "", (long long)s_u.checked_at);
    g_engine->pf.kv_save(g_engine->pf.ctx, "update", text);
}

static void do_check(void)
{
    int status = 0;
    char *json = get_text(API_URL, 64 * 1024, &status);
    if (!json) {
        fail_with(status == 404 ? "GitHub has no release of CANary yet." : status == 403 || status == 429
                                      ? "GitHub is asking CANary to wait (too many checks from this network). Try again in an hour."
                                      : "Could not reach GitHub. Is there internet on this Wi-Fi?");
        return;
    }
    cn_release rel;
    char why[160] = "";
    bool ok = cn_release_parse(json, ASSET_PREFIX, &rel, why, sizeof(why));
    free(json);
    if (!ok) {
        free(rel.notes);
        fail_with(why);
        return;
    }
    ulock();
    free(s_u.rel.notes);
    s_u.rel = rel;
    s_u.have = true;
    s_u.checked_at = g_engine ? g_engine->pf.wall_s(g_engine->pf.ctx) : 0;
    s_u.state = U_IDLE;
    s_u.error[0] = 0;
    uunlock();
    save_seen();
    if (g_engine) cn_log(g_engine, 'i', "Newest firmware on GitHub: %s (this is %s)", rel.version, CN_FW_VERSION);
}

/* The SHA-256 of what was written to the partition, to compare with the release's checksum. */
static bool partition_sha(const esp_partition_t *part, size_t len, char hex[65])
{
    uint8_t *buf = malloc(4096);
    if (!buf) return false;
    mbedtls_sha256_context c;
    mbedtls_sha256_init(&c);
    mbedtls_sha256_starts(&c, 0);
    bool ok = true;
    for (size_t off = 0; off < len && ok; off += 4096) {
        size_t n = len - off < 4096 ? len - off : 4096;
        ok = esp_partition_read(part, off, buf, n) == ESP_OK;
        if (ok) mbedtls_sha256_update(&c, buf, n);
    }
    uint8_t sum[32];
    mbedtls_sha256_finish(&c, sum);
    mbedtls_sha256_free(&c);
    free(buf);
    for (int i = 0; i < 32; i++) snprintf(hex + i * 2, 3, "%02x", sum[i]);
    return ok;
}

static void do_install(void)
{
    cn_release rel;
    ulock();
    bool have = s_u.have;
    rel = s_u.rel;
    rel.notes = NULL; /* the copy does not own them */
    uunlock();
    if (!have) {
        fail_with("Check for updates first.");
        return;
    }
    hold_awake(15);
    int status = 0;
    char *sums = get_text(rel.sums_url, 8192, &status);
    char want[65], name[96];
    snprintf(name, sizeof(name), ASSET_PREFIX "%s.bin", rel.version);
    if (!sums || !cn_sums_find(sums, name, want)) {
        free(sums);
        fail_with("Could not read the release's checksums from GitHub, so nothing was installed.");
        return;
    }
    free(sums);
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part) {
        fail_with("This device has no room for a second firmware.");
        return;
    }
    if (g_engine && g_engine->trip.active) cn_trip_end(g_engine, "firmware update");
    esp_http_client_config_t http = {.url = rel.asset_url, .timeout_ms = 30000, .crt_bundle_attach = esp_crt_bundle_attach,
                                     .buffer_size = 4096, .buffer_size_tx = 2048, .keep_alive_enable = true, .max_redirection_count = 5};
    esp_https_ota_config_t cfg = {.http_config = &http};
    cfg.partition.staging = part;
    esp_https_ota_handle_t h = NULL;
    g_ota_active = true;
    esp_err_t err = esp_https_ota_begin(&cfg, &h);
    if (err != ESP_OK) {
        g_ota_active = false;
        fail_with("Could not download the firmware from GitHub.");
        return;
    }
    esp_app_desc_t desc;
    if (esp_https_ota_get_img_desc(h, &desc) != ESP_OK || strcmp(desc.project_name, "canary") != 0) {
        esp_https_ota_abort(h);
        g_ota_active = false;
        fail_with("The file on GitHub is not CANary firmware, so it was not installed.");
        return;
    }
    s_u.total = esp_https_ota_get_image_size(h);
    if (s_u.total <= 0) s_u.total = rel.asset_size;
    while ((err = esp_https_ota_perform(h)) == ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
        s_u.done = esp_https_ota_get_image_len_read(h);
        hold_awake(15);
    }
    s_u.done = esp_https_ota_get_image_len_read(h);
    if (err != ESP_OK || !esp_https_ota_is_complete_data_received(h)) {
        esp_https_ota_abort(h);
        g_ota_active = false;
        fail_with("The download stopped before the end. The firmware in use is untouched; try again.");
        return;
    }
    char got[65];
    if (!partition_sha(part, (size_t)s_u.done, got) || strcmp(got, want) != 0) {
        esp_https_ota_abort(h);
        g_ota_active = false;
        fail_with("The download does not match the release's checksum, so it was not installed.");
        return;
    }
    err = esp_https_ota_finish(h); /* checks the image and makes it the one to start */
    g_ota_active = false;
    if (err != ESP_OK) {
        fail_with("The new firmware did not pass the device's own check, so it was not installed.");
        return;
    }
    ulock();
    s_u.state = U_RESTARTING;
    uunlock();
    if (g_engine) {
        cn_log(g_engine, 'i', "Firmware %s from GitHub installed to %s; restarting", rel.version, part->label);
        g_engine->reboot_requested = true;
    }
}

static void update_task(void *arg)
{
    int job = s_u.job;
    if (job == 1) do_check();
    else if (job == 2) do_install();
    s_u.job = 0;
    vTaskDelete(NULL);
}

static const char *start_job(int job)
{
    if (!net_wifi_connected()) return "CANary is not on Wi-Fi, so it cannot reach GitHub. On your home Wi-Fi it can; or let the phone app fetch the update.";
    if (s_u.job || s_u.state == U_CHECKING || s_u.state == U_DOWNLOADING || s_u.state == U_RECEIVING) return "An update is already under way.";
    if (job == 2 && g_engine && g_engine->vs == CN_VS_RUN) return "Install it when the car is parked: CANary restarts to finish.";
    if (job == 2 && g_engine && g_engine->report && g_engine->report->running) return "The vehicle test is running. Let it finish first.";
    ulock();
    s_u.state = job == 1 ? U_CHECKING : U_DOWNLOADING;
    s_u.error[0] = 0;
    s_u.done = s_u.total = 0;
    s_u.job = job;
    s_u.tried_ms = now_ms();
    uunlock();
    if (xTaskCreate(update_task, "update", 10240, NULL, 3, NULL) != pdPASS) {
        s_u.job = 0;
        s_u.state = U_FAILED;
        return "Not enough memory to start.";
    }
    return NULL;
}

/* Called about once a second: the daily look for a new release, when switched on. */
void update_tick(void)
{
    if (!g_engine || !g_engine->cfg.update_check || !net_wifi_connected() || s_u.job) return;
    int64_t now = now_ms(), wall = g_engine->pf.wall_s(g_engine->pf.ctx);
    if (now < 2 * 60 * 1000 || (s_u.tried_ms && now - s_u.tried_ms < 60 * 60 * 1000)) return; /* settle first; at most hourly tries */
    if (s_u.checked_at && wall && wall - s_u.checked_at < DAY_S) return;
    if (g_engine->vs == CN_VS_RUN || (g_engine->report && g_engine->report->running)) return;
    start_job(1);
}

void update_init(void)
{
    char *text = g_engine && g_engine->pf.kv_load ? g_engine->pf.kv_load(g_engine->pf.ctx, "update") : NULL;
    cJSON *d = text ? cJSON_Parse(text) : NULL;
    free(text);
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(d, "version"), *c = cJSON_GetObjectItemCaseSensitive(d, "checked");
    if (cJSON_IsString(v) && v->valuestring[0]) {
        /* the last check's answer, so a newer version can be pointed out before the next check */
        cn_strlcpy(s_u.rel.version, v->valuestring, sizeof(s_u.rel.version));
        snprintf(s_u.rel.name, sizeof(s_u.rel.name), "CANary %s", s_u.rel.version);
        s_u.have = false; /* its files are not known until checked again */
    }
    if (cJSON_IsNumber(c)) s_u.checked_at = (int64_t)c->valuedouble;
    cJSON_Delete(d);
}

/* ───────────── pieces from the phone ───────────── */

static void reply(cn_api_resp *r, int status, const char *json)
{
    r->status = status;
    r->content_type = "application/json";
    cn_buf_puts(&r->body, json);
}

static void reply_error(cn_api_resp *r, int status, const char *msg)
{
    r->status = status;
    r->content_type = "application/json";
    cn_jw w;
    cn_jw_init(&w, &r->body);
    cn_jw_obj(&w);
    cn_jw_kbool(&w, "ok", false);
    cn_jw_kstr(&w, "error", msg);
    cn_jw_end_obj(&w);
}

static void receive_abort(void)
{
    if (s_u.state == U_RECEIVING && s_u.ota) esp_ota_abort(s_u.ota);
    s_u.ota = 0;
    mbedtls_sha256_free(&s_u.sha);
    g_ota_active = false;
}

static void piece_begin(const cn_api_req *req, cn_api_resp *r)
{
    cJSON *d = cJSON_Parse(req->body ? req->body : "");
    const cJSON *size = cJSON_GetObjectItemCaseSensitive(d, "size"), *sha = cJSON_GetObjectItemCaseSensitive(d, "sha256");
    long n = cJSON_IsNumber(size) ? (long)size->valuedouble : 0;
    char want[65] = "";
    if (cJSON_IsString(sha)) cn_strlcpy(want, sha->valuestring, sizeof(want));
    cJSON_Delete(d);
    if (s_u.job || s_u.state == U_CHECKING || s_u.state == U_DOWNLOADING) return reply_error(r, 409, "An update is already under way.");
    if (g_engine && g_engine->vs == CN_VS_RUN) return reply_error(r, 409, "Install it when the car is parked: CANary restarts to finish.");
    if (strlen(want) != 64) return reply_error(r, 400, "The firmware's SHA-256 is needed, to check what arrives.");
    if (s_u.state == U_RECEIVING) receive_abort();
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part || n < 64 * 1024 || (size_t)n > part->size) return reply_error(r, 400, "That is not a firmware image this device can take.");
    if (g_engine && g_engine->trip.active) cn_trip_end(g_engine, "firmware update");
    if (esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &s_u.ota) != ESP_OK) return reply_error(r, 500, "Could not start the update.");
    s_u.part = part;
    mbedtls_sha256_init(&s_u.sha);
    mbedtls_sha256_starts(&s_u.sha, 0);
    for (int i = 0; i < 64; i++) want[i] = (char)((want[i] >= 'A' && want[i] <= 'F') ? want[i] + 32 : want[i]);
    cn_strlcpy(s_u.want_sha, want, sizeof(s_u.want_sha));
    ulock();
    s_u.state = U_RECEIVING;
    s_u.error[0] = 0;
    s_u.done = 0;
    s_u.total = n;
    s_u.last_piece_ms = now_ms();
    uunlock();
    g_ota_active = true;
    hold_awake(10);
    char buf[64];
    snprintf(buf, sizeof(buf), "{\"ok\":true,\"chunk\":%d}", PIECE_MAX);
    reply(r, 200, buf);
}

static void piece_add(const cn_api_req *req, cn_api_resp *r)
{
    char off[24] = "";
    cn_query_get(req->query, "offset", off, sizeof(off));
    if (s_u.state != U_RECEIVING) return reply_error(r, 409, "No update is being received. Start again.");
    if (atol(off) != s_u.done) return reply_error(r, 409, "That piece is out of order. Start the update again.");
    size_t n = 0;
    uint8_t *bin = malloc(PIECE_MAX + 16);
    if (!bin) return reply_error(r, 500, "Not enough memory.");
    if (mbedtls_base64_decode(bin, PIECE_MAX + 16, &n, (const unsigned char *)(req->body ? req->body : ""), req->body_len) != 0 || !n) {
        free(bin);
        return reply_error(r, 400, "That piece could not be read.");
    }
    if (s_u.done == 0 && bin[0] != 0xE9) {
        free(bin);
        receive_abort();
        fail_with("That is not an ESP32 firmware image.");
        return reply_error(r, 400, s_u.error);
    }
    if (s_u.done + (long)n > s_u.total || esp_ota_write(s_u.ota, bin, n) != ESP_OK) {
        free(bin);
        receive_abort();
        fail_with("Writing the firmware to flash failed. The firmware in use is untouched.");
        return reply_error(r, 500, s_u.error);
    }
    mbedtls_sha256_update(&s_u.sha, bin, n);
    free(bin);
    s_u.done += (long)n;
    s_u.last_piece_ms = now_ms();
    hold_awake(10);
    char buf[64];
    snprintf(buf, sizeof(buf), "{\"ok\":true,\"next\":%ld}", s_u.done);
    reply(r, 200, buf);
}

static void piece_finish(cn_api_resp *r)
{
    if (s_u.state != U_RECEIVING) return reply_error(r, 409, "No update is being received.");
    if (s_u.done != s_u.total) return reply_error(r, 409, "Not all of the firmware has arrived yet.");
    uint8_t sum[32];
    char got[65];
    mbedtls_sha256_finish(&s_u.sha, sum);
    mbedtls_sha256_free(&s_u.sha);
    for (int i = 0; i < 32; i++) snprintf(got + i * 2, 3, "%02x", sum[i]);
    if (strcmp(got, s_u.want_sha) != 0) {
        esp_ota_abort(s_u.ota);
        s_u.ota = 0;
        g_ota_active = false;
        fail_with("What arrived does not match the release's checksum, so it was not installed.");
        return reply_error(r, 400, s_u.error);
    }
    esp_err_t err = esp_ota_end(s_u.ota);
    s_u.ota = 0;
    esp_app_desc_t desc;
    if (err == ESP_OK && (esp_ota_get_partition_description(s_u.part, &desc) != ESP_OK || strcmp(desc.project_name, "canary") != 0)) err = ESP_FAIL;
    if (err == ESP_OK) err = esp_ota_set_boot_partition(s_u.part);
    g_ota_active = false;
    if (err != ESP_OK) {
        fail_with("The new firmware did not pass the device's own check, so it was not installed.");
        return reply_error(r, 400, s_u.error);
    }
    ulock();
    s_u.state = U_RESTARTING;
    uunlock();
    if (g_engine) {
        cn_log(g_engine, 'i', "Firmware %s from the phone installed to %s; restarting", desc.version, s_u.part->label);
        g_engine->reboot_requested = true;
    }
    reply(r, 200, "{\"ok\":true}");
}

/* ───────────── the API ───────────── */

static void status_json(cn_api_resp *r)
{
    /* a transfer from the phone that stopped half way gives up after five minutes: until then the phone goes on
     * from where it was once it has connected again */
    if (s_u.state == U_RECEIVING && now_ms() - s_u.last_piece_ms > 5 * 60000) {
        receive_abort();
        fail_with("The phone stopped sending the firmware. The firmware in use is untouched.");
    }
    r->status = 200;
    r->content_type = "application/json";
    cn_jw w;
    cn_jw_init(&w, &r->body);
    ulock();
    cn_jw_obj(&w);
    cn_jw_kstr(&w, "current", CN_FW_VERSION);
    cn_jw_kstr(&w, "repo", REPO);
    cn_jw_kstr(&w, "asset_prefix", ASSET_PREFIX);
    cn_jw_kstr(&w, "state", k_states[s_u.state]);
    cn_jw_kstr(&w, "error", s_u.error);
    cn_jw_kbool(&w, "online", net_wifi_connected());
    cn_jw_kbool(&w, "parked", !g_engine || g_engine->vs != CN_VS_RUN);
    cn_jw_kbool(&w, "auto", g_engine && g_engine->cfg.update_check);
    cn_jw_kint(&w, "checked_at", s_u.checked_at);
    cn_jw_kint(&w, "done", s_u.done);
    cn_jw_kint(&w, "total", s_u.total);
    cn_jw_kint(&w, "chunk", PIECE_MAX);
    if (s_u.rel.version[0]) {
        cn_jw_key(&w, "latest");
        cn_jw_obj(&w);
        cn_jw_kstr(&w, "version", s_u.rel.version);
        cn_jw_kstr(&w, "name", s_u.rel.name);
        cn_jw_kstr(&w, "published", s_u.rel.published);
        cn_jw_kint(&w, "size", s_u.rel.asset_size);
        cn_jw_kstr(&w, "notes", s_u.rel.notes ? s_u.rel.notes : "");
        cn_jw_kstr(&w, "page", s_u.rel.page_url);
        cn_jw_kbool(&w, "files_known", s_u.have);
        cn_jw_end_obj(&w);
        cn_jw_kbool(&w, "newer", cn_version_cmp(s_u.rel.version, CN_FW_VERSION) > 0);
    } else {
        cn_jw_key(&w, "latest");
        cn_jw_null(&w);
        cn_jw_kbool(&w, "newer", false);
    }
    cn_jw_end_obj(&w);
    uunlock();
}

bool update_api(const cn_api_req *req, cn_api_resp *r)
{
    bool post = !strcmp(req->method, "POST");
    const char *p = req->path;
    if (!post && !strcmp(p, "/api/update")) {
        status_json(r);
    } else if (post && (!strcmp(p, "/api/update/check") || !strcmp(p, "/api/update/install"))) {
        bool check = !strcmp(p, "/api/update/check");
        if (!check && !s_u.have) {
            reply_error(r, 409, "Check for updates first.");
            return true;
        }
        if (!check && cn_version_cmp(s_u.rel.version, CN_FW_VERSION) <= 0) {
            reply_error(r, 409, "There is no newer version to install.");
            return true;
        }
        const char *why = start_job(check ? 1 : 2);
        if (why) reply_error(r, 409, why);
        else reply(r, 200, "{\"ok\":true}");
    } else if (post && !strcmp(p, "/api/update/begin")) {
        piece_begin(req, r);
    } else if (post && !strcmp(p, "/api/update/chunk")) {
        piece_add(req, r);
    } else if (post && !strcmp(p, "/api/update/finish")) {
        piece_finish(r);
    } else if (post && !strcmp(p, "/api/update/abort")) {
        if (s_u.state == U_RECEIVING) receive_abort();
        ulock();
        s_u.state = U_IDLE;
        s_u.done = s_u.total = 0;
        if (g_engine) g_engine->busy_until_ms = 0;
        uunlock();
        reply(r, 200, "{\"ok\":true}");
    } else {
        return false;
    }
    return true;
}
