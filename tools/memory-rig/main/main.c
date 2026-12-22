/* What the engine's work takes from the internal memory, on the chip itself (emulated). In the car the radios and
 * the tasks leave about 45 KB of it; when it runs out, Bluetooth and Wi-Fi fail first and CANary restarts. The rig
 * takes the same share away, does what a phone and a drive make the engine do, and prints the lowest point of each.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sys/stat.h"
#include "wear_levelling.h"

#include "app.h"
#include "cn_mem.h"

#define LEFT (45 * 1024) /* free internal memory in the car with a phone connected: 45,647 bytes on 2026-12-22 */

cn_engine *g_engine;
bool sd_mounted(void) { return false; }

static SemaphoreHandle_t s_lock;
static int64_t p_mono(void *c) { return esp_timer_get_time() / 1000; }
static int64_t p_wall(void *c) { return 1797919300 + esp_timer_get_time() / 1000000; }
static void p_set(void *c, int64_t t) {}
static void p_delay(void *c, int ms) { vTaskDelay(pdMS_TO_TICKS(ms) + 1); }
static int p_open(void *c, int b) { return 0; }
static void p_close(void *c) {}
static int p_send(void *c, const cn_can_frame *f) { return -1; }
static int p_recv(void *c, cn_can_frame *f, int ms) { return 0; }
static float p_vbat(void *c) { return 12.1f; }
static int p_http(void *c, const cn_http_req *q, cn_http_resp *r) { memset(r, 0, sizeof(*r)); return -1; }
static char *p_load(void *c, const char *k) { return NULL; }
static int p_save(void *c, const char *k, const char *v) { return 0; }
static void p_take(void *c) { xSemaphoreTakeRecursive(s_lock, portMAX_DELAY); }
static void p_give(void *c) { xSemaphoreGiveRecursive(s_lock); }
static const char *p_dir(void *c) { return "/flash/canary"; }
static uint32_t p_rand(void *c) { return 4; }

static size_t s_worst = SIZE_MAX;
static int64_t s_t0;
static size_t s_free0;
static void begin(void)
{
    s_free0 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    heap_caps_monitor_local_minimum_free_size_start();
    s_t0 = esp_timer_get_time();
}
static void end(const char *what)
{
    int ms = (int)((esp_timer_get_time() - s_t0) / 1000);
    size_t low = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL), now = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    heap_caps_monitor_local_minimum_free_size_stop();
    if (low < s_worst) s_worst = low;
    printf("RIG %-34s lowest=%6u before=%6u after=%6u %6d ms\n", what, (unsigned)low, (unsigned)s_free0, (unsigned)now, ms);
}

static int ask(const char *method, const char *path, const char *query, const char *body, const char *what)
{
    cn_api_req q = {.method = method, .path = path, .query = query, .body = body, .body_len = body ? strlen(body) : 0, .phone_app = true};
    cn_api_resp r;
    memset(&r, 0, sizeof(r));
    begin();
    cn_api_handle(g_engine, &q, &r);
    char line[64];
    snprintf(line, sizeof(line), "%s (%d, %u B)", what, r.status, (unsigned)r.body.len);
    cn_buf_free(&r.body);
    end(line);
    return r.status;
}

/* A recording of the size of a long motorway drive's first part, with its summary beside it. */
static void make_drive(const char *id, int kb)
{
    char path[96];
    snprintf(path, sizeof(path), "/flash/canary/logs/%s.cnl", id);
    FILE *f = fopen(path, "wb");
    if (!f) { printf("RIG no file %s\n", path); return; }
    fputs("#canary 1\n", f);
    long n = 10;
    for (int t = 0; n < (long)kb * 1024; t += 37) n += fprintf(f, "%d %d %d.%d\n", t, t / 37 % 60, 800 + t % 1931, t % 10);
    fclose(f);
    snprintf(path, sizeof(path), "/flash/canary/logs/%s.json", id);
    f = fopen(path, "wb");
    fprintf(f, "{\"id\":\"%s\",\"start\":1797901670,\"duration_s\":830,\"distance_km\":12.1,\"bytes\":%ld,\"signals\":[", id, n);
    for (int i = 0; i < 300; i++) fprintf(f, "%s{\"id\":\"reading_%d\",\"min\":%d,\"max\":%d,\"mean\":%d.5,\"n\":%d}", i ? "," : "", i, i, i * 3, i * 2, i * 7);
    fputs("]}", f);
    fclose(f);
}

static volatile int s_rounds;
/* The network task as it is in the car: always busy with a drive. */
static void packs(void *arg)
{
    for (;;) {
        app_rest_point(APP_SYNC);
        s_rounds++;
        cn_packer *k = cn_pack_open("/flash/canary/logs/20261221T222027Z-d143.cnl", "/flash/canary/logs/x.cnz");
        if (k) {
            cn_pack_step(k, 24 * 1024);
            cn_pack_close(k, true);
        }
    }
}

static void work(void *arg)
{
    static wl_handle_t wl;
    esp_vfs_fat_mount_config_t mc = {.format_if_mount_failed = true, .max_files = 12, .allocation_unit_size = 4096};
    ESP_ERROR_CHECK(esp_vfs_fat_spiflash_mount_rw_wl("/flash", "storage", &mc, &wl));
    mkdir("/flash/canary", 0775);
    mkdir("/flash/canary/logs", 0775);
    make_drive("20261222T010750Z-8e7f", 3300);
    s_lock = xSemaphoreCreateRecursiveMutex();
    cn_platform pf = {.mono_ms = p_mono, .wall_s = p_wall, .set_wall_s = p_set, .delay_ms = p_delay, .can_open = p_open, .can_close = p_close,
                      .can_send = p_send, .can_recv = p_recv, .vbat = p_vbat, .http = p_http, .kv_load = p_load, .kv_save = p_save, .lock = p_take,
                      .unlock = p_give, .data_dir = p_dir, .random32 = p_rand};
    cn_mem_init();

    /* what the radios and the other tasks have in the car */
    void *held[64];
    int nheld = 0;
    while (nheld < 64) {
        size_t free_now = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        if (free_now < LEFT + 1024) break;
        size_t want = free_now - LEFT, big = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
        if (want > 16384) want = 16384;
        if (want > big) want = big;
        held[nheld] = heap_caps_malloc(want, MALLOC_CAP_INTERNAL);
        if (!held[nheld]) break;
        nheld++;
    }
    printf("RIG start free=%u psram=%u\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    begin();
    g_engine = cn_engine_create(&pf, fw_profile_loader, NULL, "canary-rig", "rig");
    end("start");
    if (!g_engine) { printf("RIG no engine\n"); goto done; }
    cn_strlcpy(g_engine->vin, "3VV2B7AX5JM012345", sizeof(g_engine->vin));
    begin();
    cn_engine_reload_profile(g_engine);
    end("the car's profile by its VIN");
    printf("RIG profile %s %s\n", g_engine->profile->id, g_engine->profile->hash);
    bool ok = !strcmp(g_engine->profile->id, "vw-tiguan-mk2");
    ok &= ask("GET", "/api/config", NULL, NULL, "settings") == 200;
    ok &= ask("POST", "/api/config", NULL, "{\"debug\":{\"on\":true,\"until\":1798521886}}", "settings, debug mode on") == 200;
    ok &= ask("GET", "/api/checkin", NULL, NULL, "check-in") == 200;
    ok &= ask("GET", "/api/profile", "offset=0&length=32768", NULL, "profile, a part") == 200;
    ok &= ask("GET", "/api/status", NULL, NULL, "status") == 200;
    ok &= ask("GET", "/api/signals", NULL, NULL, "every reading") > 0;
    cn_outbox_want(g_engine);
    begin();
    cn_trip_info ti;
    for (int i = 0; i < 20000 && !cn_outbox_packed(g_engine, "20261222T010750Z-8e7f", &ti); i++) {
        cn_outbox_step(g_engine);
        vTaskDelay(1);
    }
    end("packing a 3.3 MB drive");
    ok &= ask("GET", "/api/outbox", NULL, NULL, "the list of drives") == 200;
    ok &= ask("GET", "/api/outbox/file", "id=20261222T010750Z-8e7f&from=0&max=32768&by=rig", NULL, "a piece of a drive") == 200;
    ok &= ask("POST", "/api/outbox/ack", NULL, "{\"by\":\"rig\",\"drives\":[{\"id\":\"20261222T010750Z-8e7f\",\"state\":\"held\"}]}", "a drive taken") == 200;
    ok &= ask("POST", "/api/outbox/ack", NULL, "{\"by\":\"rig\",\"drives\":[{\"id\":\"20261222T010750Z-8e7f\",\"state\":\"delivered\"}]}", "a drive delivered") == 200;

    /* a restart, or going to sleep, while a drive is being packed: the storage is let go of under nobody */
    make_drive("20261221T222027Z-d143", 40);
    int away = 0;
    while (nheld) free(held[--nheld]);
    if (xTaskCreate(packs, "sync", 16384, NULL, 6, NULL) != pdPASS) printf("RIG no task\n");
    for (int i = 0; i < 25; i++) {
        vTaskDelay(pdMS_TO_TICKS(237 + i * 13));
        if (app_rest(APP_SYNC, 15000, NULL) != 0) break;
        if (esp_vfs_fat_spiflash_unmount_rw_wl("/flash", wl) != ESP_OK) break;
        if (esp_vfs_fat_spiflash_mount_rw_wl("/flash", "storage", &mc, &wl) != ESP_OK) break;
        app_resume();
        away++;
    }
    printf("RIG let go of the storage while packing: %d of 25, %d packings\n", away, s_rounds);
    ok &= away == 25 && s_rounds > 25;
    printf("RIG worst=%u answers=%s\n", (unsigned)s_worst, ok ? "good" : "bad");
done:
    printf("RIG done\n");
    vTaskDelete(NULL);
}

void app_main(void) { xTaskCreate(work, "work", 16384, NULL, 5, NULL); }
