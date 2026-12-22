/* CANary firmware entry point: bring the board up, start the engine and the
 * tasks around it, and decide when to sleep. SPDX-License-Identifier: GPL-3.0-or-later */
#include "app.h"
#include "cn_mem.h"
#include "crash.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_ota_ops.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include <math.h>
#include <string.h>
#include <sys/time.h>

static const char *TAG = "canary";

cn_engine *g_engine;
bool g_recovery;
char g_device_id[20];
volatile bool g_ota_active;

/* Heartbeats: each long-running task notes the time it last went round its loop. */
static volatile int64_t s_beat_vehicle, s_beat_sync;
static volatile uint32_t s_step_max; /* the vehicle task's longest step since the last look, in ms */
static TaskHandle_t s_t_vehicle, s_t_sync, s_t_house;
static bool s_recovery_auto; /* entered after repeated crashes, not by the button */

static int64_t uptime_ms(void) { return esp_timer_get_time() / 1000; }

/* Survives software resets but not power loss: counts boots that never got as far as "running fine". */
static RTC_NOINIT_ATTR uint32_t s_boot_magic;
static RTC_NOINIT_ATTR uint32_t s_unstable_boots;
/* Notes left for the next start about how this one ended, so its log can say why it woke, or where a
 * watchdog caught it: asleep, or restarting after waking. */
#define SLEEP_MAGIC 0x51EE9000u
#define WAKE_MAGIC 0x3A4E0000u
static RTC_NOINIT_ATTR uint32_t s_sleep_note; /* SLEEP_MAGIC while asleep */
static RTC_NOINIT_ATTR uint32_t s_wake_note;  /* WAKE_MAGIC | 1 button, | 2 voltage, set just before restarting */
static RTC_NOINIT_ATTR float s_wake_v, s_wake_vmin;
/* The same, about the start before: it was recovery mode, or it ended because the memory ran out. */
#define RECOVERY_MAGIC 0x4EC0E4ABu
#define LOW_MEMORY_MAGIC 0x10C4E44Cu
static RTC_NOINIT_ATTR uint32_t s_recovery_note, s_memory_note;
static bool s_memory_restarted; /* this start follows a restart for want of memory */
static int64_t s_rtc_lost; /* the clock chip's raw reading when it held no believable date, else 0 */
static int s_led_flash;    /* half-seconds left of the "button seen" flash */

/* Housekeeping task only: brings the others to a stop (rest.c). False when one did not get there in time. */
static void fed(void) { esp_task_wdt_reset(); }

static bool all_rest(int max_ms)
{
    uint32_t busy = app_rest((s_t_vehicle ? APP_VEHICLE : 0) | (s_t_sync ? APP_SYNC : 0) | (ble_task() ? APP_LINK : 0), max_ms, fed);
    if (busy) cn_trace(g_engine, "sys", "still busy after %d ms:%s%s%s", max_ms, busy & APP_VEHICLE ? " vehicle" : "", busy & APP_SYNC ? " sync" : "", busy & APP_LINK ? " link" : "");
    return !busy;
}

static void all_resume(void)
{
    s_beat_vehicle = s_beat_sync = uptime_ms(); /* waiting on request is not hanging */
    app_resume();
}

static void vehicle_task(void *arg)
{
    for (;;) {
        app_rest_point(APP_VEHICLE);
        s_beat_vehicle = uptime_ms();
        cn_vehicle_step(g_engine);
        uint32_t took = (uint32_t)(uptime_ms() - s_beat_vehicle);
        if (took > s_step_max) s_step_max = took;
    }
}

static void sync_task(void *arg)
{
    for (;;) {
        app_rest_point(APP_SYNC);
        s_beat_sync = uptime_ms();
        net_poll();
        if (g_engine) cn_sync_step(g_engine);
        if (g_engine) update_tick();
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

static void set_status_led(void)
{
    if (s_led_flash > 0) {
        s_led_flash--;
        if (s_led_flash & 1) bsp_led(0, 16, 16);
        else bsp_led(0, 0, 0);
        return;
    }
    if (!g_engine) {
        bsp_led(10, 0, 10); /* recovery: purple */
        return;
    }
    int worst = cn_worst_severity(g_engine, NULL);
    bool awake = g_engine->vs == CN_VS_RUN || g_engine->vs == CN_VS_KOEO;
    if (worst >= CN_SEV_CRITICAL)
        bsp_led(22, 0, 0);
    else if (worst == CN_SEV_WARNING)
        bsp_led(18, 8, 0);
    else if (awake)
        bsp_led(0, 10, 0);
    else
        bsp_led(0, 0, 4); /* parked, waiting to sleep */
}

/* The end of every planned restart: stop the others, finish the drive being recorded, say goodbye to the phones, let
 * go of the card. Never gets stuck: whatever does not stop is restarted under. */
static void go_down(void)
{
    bool quiet = all_rest(12000);
    if (g_engine) {
        if (g_engine->trip.active) cn_trip_end(g_engine, "restart");
        if (quiet) cn_outbox_free(g_engine);
        cn_trace_save(g_engine, true);
    }
    esp_task_wdt_reset();
    ble_stop("restart");
    web_stop();
    if (quiet) sd_unmount(); /* otherwise someone may be using it; what matters is written */
    esp_restart();
}

/* Restart because something is wrong: note why, and where the task stands that made it necessary. */
static void restart_cleanly(const char *why, TaskHandle_t stopped)
{
    if (g_engine) {
        char *text = crash_stopped_text(why, stopped);
        cn_crash_keep(g_engine, text);
        free(text);
    }
    go_down();
}

/* Internal memory: the radios, the stacks and the drivers live in it, and a leak would end in a crash sooner or
 * later, so CANary restarts first, once parked if it can wait. A short dip is no leak: it has to last. And a restart
 * that did not help is not tried again soon, or CANary would never stay up long enough to do anything. */
static void watch_memory(int64_t up)
{
    static int low, gone;
    size_t free_int = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    low = free_int < 20 * 1024 ? low + 1 : 0;
    gone = free_int < 8 * 1024 ? gone + 1 : 0;
    if (s_memory_restarted && up < 20 * 60) return;
    if (gone < 20 && !(low > 120 && g_engine->vs == CN_VS_OFF)) return; /* two looks a second */
    char why[96];
    snprintf(why, sizeof(why), "internal memory is running out (%u bytes free, %u at the lowest)", (unsigned)free_int,
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    s_memory_note = LOW_MEMORY_MAGIC;
    restart_cleanly(why, NULL);
}

/* Memory that was asked for and not there: how often, and the last time how much. Kept, not reported on the spot:
 * it can happen anywhere, an interrupt included. */
static volatile uint32_t s_refused, s_refused_size;
static void on_refused(size_t size, uint32_t caps, const char *function)
{
    (void)caps;
    (void)function;
    s_refused++;
    s_refused_size = (uint32_t)size;
}

/* In debug mode: how the board is doing, every ten seconds. */
static void trace_board(void)
{
    static uint32_t tx0, rx0, err0;
    cn_engine *e = g_engine;
    cn_trace(e, "sys", "heap=%u min=%u block=%u refused=%u/%uB psram=%u stacks vehicle=%u sync=%u link=%u house=%u step=%ums", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)s_refused, (unsigned)s_refused_size,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM), (unsigned)(s_t_vehicle ? uxTaskGetStackHighWaterMark(s_t_vehicle) : 0),
             (unsigned)(s_t_sync ? uxTaskGetStackHighWaterMark(s_t_sync) : 0), (unsigned)(ble_task() ? uxTaskGetStackHighWaterMark(ble_task()) : 0),
             (unsigned)(s_t_house ? uxTaskGetStackHighWaterMark(s_t_house) : 0), (unsigned)s_step_max);
    s_step_max = 0;
    cn_trace(e, "car", "%s battery=%.2fV bus tx=%u rx=%u err=%u drive=%s %ukB", cn_vs_name(e->vs), (double)e->vbat, (unsigned)(e->bus_tx - tx0),
             (unsigned)(e->bus_rx - rx0), (unsigned)(e->bus_err - err0), e->trip.active ? e->trip.id : "-", (unsigned)(e->trip.bytes / 1024));
    tx0 = e->bus_tx;
    rx0 = e->bus_rx;
    err0 = e->bus_err;
    char why[48];
    bool can = cn_power_can_sleep(e, why, sizeof(why));
    cn_trace(e, "pwr", "%s: %s; waiting=%d phones=%d wifi=%d ap=%d sync=%s%s%s", can ? "may sleep" : "awake", why, cn_outbox_waiting(e), e->outbox.phones,
             net_wifi_connected(), e->net.ap_active, e->sync.busy ? "busy" : "idle", e->sync.last_error[0] ? " last error: " : "", e->sync.last_error);
    ble_trace();
}

/* Car is off and everything is uploaded: stop the radios, put the board's parts to
 * sleep and doze, looking at the battery voltage every couple of seconds. The
 * device restarts cleanly when the engine starts (voltage rises) or the button is pressed. */
static void sleep_until_engine_start(const char *why)
{
    static int busy;
    /* a task that is just now waiting for a server or a big file: look again in a while, but not for ever */
    bool quiet = all_rest(15000);
    if (!quiet && ++busy < 4) {
        all_resume();
        return;
    }
    cn_config cfg = g_engine->cfg;
    cn_log(g_engine, 'i', "Going to sleep (%s), battery %.2f V", why, (double)g_engine->vbat);
    esp_task_wdt_delete(NULL); /* this loop dozes on purpose */
    if (quiet) cn_outbox_free(g_engine); /* a drive half packed is started over */
    cn_trace_save(g_engine, true);
    ble_stop("sleep");
    web_stop();
    net_stop();
    vTaskDelay(pdMS_TO_TICKS(200));
    plat_can_shutdown();
    if (quiet) sd_unmount();
    bsp_prepare_sleep();
    float vmin = bsp_vbat();
    gpio_wakeup_enable(BOARD_BUTTON, GPIO_INTR_LOW_LEVEL);
    esp_sleep_enable_gpio_wakeup();
    s_unstable_boots = 0; /* it got as far as going to sleep: nothing wrong with this start */
    s_sleep_note = SLEEP_MAGIC;
    s_wake_note = 0;
    for (;;) {
        esp_sleep_enable_timer_wakeup(2 * 1000000ULL);
        esp_light_sleep_start();
        float v = bsp_vbat();
        if (!isnan(v) && (isnan(vmin) || v < vmin)) vmin = v;
        bool button = bsp_button_pressed();
        if (button || cn_power_should_wake(&cfg, v, vmin)) {
            s_wake_note = WAKE_MAGIC | (button ? 1u : 2u);
            s_wake_v = v;
            s_wake_vmin = vmin;
            break;
        }
    }
    esp_restart();
}

static void housekeeping_task(void *arg)
{
    int sleepy = 0, held = 0;
    bool was_pressed = false;
    /* The hardware watchdog restarts the chip if this loop stops for a minute (sdkconfig.defaults); this loop in
     * turn watches the others. */
    crash_watched(xTaskGetCurrentTaskHandle());
    esp_task_wdt_add(NULL);
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(500));
        esp_task_wdt_reset();
        int64_t up = esp_timer_get_time() / 1000000, now = uptime_ms();
        if (g_engine) crash_clock(g_engine->pf.wall_s(g_engine->pf.ctx));
        if (up > 90 && s_unstable_boots) s_unstable_boots = 0; /* this boot is fine */

        /* Recovery entered on its own (several crashes in a row, or a power supply that browned out while
         * cranking) must not become a permanent state, and no phone can connect in it: try again after 5
         * minutes, or 15 when someone has joined the access point and may be about to upload a firmware. */
        if (g_recovery && s_recovery_auto && up > (net_ap_clients() ? 15 : 5) * 60 && !g_ota_active) {
            s_recovery_note = RECOVERY_MAGIC;
            esp_restart();
        }

        if (g_engine && !g_ota_active) {
            /* a task that stopped going round its loop is stuck: say so and start over */
            if (s_beat_vehicle && now - s_beat_vehicle > 3 * 60 * 1000) restart_cleanly("the vehicle task stopped responding", s_t_vehicle);
            bool uploading = g_engine->sync.busy && now - g_engine->sync.last_activity_ms < 3 * 60 * 1000;
            if (s_beat_sync && now - s_beat_sync > 10 * 60 * 1000 && !uploading) restart_cleanly("the network task stopped responding", s_t_sync);
            watch_memory(up);
        }

        /* button: a press opens the access point for 15 minutes; holding it 10 s resets the settings */
        bool pressed = bsp_button_pressed();
        if (pressed) {
            held++;
            if (held == 20) {
                /* CANary's own settings only: the stock firmware keeps its data in the same flash area,
                   and someone who goes back to it should find it as they left it */
                ESP_LOGW(TAG, "button held: settings reset");
                nvs_handle_t h;
                if (nvs_open("canary", NVS_READWRITE, &h) == ESP_OK) {
                    nvs_erase_all(h);
                    nvs_commit(h);
                    nvs_close(h);
                }
                esp_restart();
            }
        } else {
            if (was_pressed && held < 20) {
                bool already = g_engine && g_engine->net.ap_active;
                net_ap_enable(15);
                s_led_flash = 6; /* three cyan blinks: the press was seen */
                if (g_engine) {
                    g_engine->last_ui_ms = esp_timer_get_time() / 1000;
                    if (!already) cn_log(g_engine, 'i', "Button pressed: access point on for 15 minutes");
                }
            }
            held = 0;
        }
        was_pressed = pressed;
        set_status_led();
        if (!g_engine) continue;
        static int64_t looked;
        if (g_engine->trace.on && now - looked >= 10000) {
            looked = now;
            trace_board();
        }

        if (g_engine->reboot_requested) {
            esp_task_wdt_reset();
            vTaskDelay(pdMS_TO_TICKS(1200));
            s_unstable_boots = 0; /* asked for, not a crash */
            go_down();
        }
        if (g_engine->format_requested) {
            g_engine->format_requested = false;
            /* close every file first: formatting under an open one corrupts the card */
            bool quiet = all_rest(15000);
            if (quiet) cn_outbox_free(g_engine);
            g_engine->pf.lock(g_engine->pf.ctx);
            if (g_engine->trip.active) cn_trip_end(g_engine, "SD card formatted");
            esp_task_wdt_delete(NULL); /* formatting a large card takes longer than the watchdog allows */
            bool ok = quiet && store_format();
            esp_task_wdt_add(NULL);
            g_engine->pf.unlock(g_engine->pf.ctx);
            cn_trips_scan(g_engine);
            all_resume();
            cn_log(g_engine, ok ? 'i' : 'e', ok ? "Storage erased" : quiet ? "Erasing the storage failed" : "The storage was in use, so it was not erased; try again in a minute");
        }
        if (sd_mounted() && (up % 30) == 0 && !sd_healthy()) {
            /* Pulled out, or failing: let go of it cleanly so a card put back in is mounted fresh,
             * instead of every write failing until the next restart. */
            bool quiet = all_rest(15000);
            if (quiet) {
                cn_outbox_free(g_engine);
                g_engine->pf.lock(g_engine->pf.ctx);
                if (g_engine->trip.active && g_engine->trip.f) {
                    fclose(g_engine->trip.f);
                    g_engine->trip.f = NULL;
                }
                sd_unmount();
                g_engine->pf.unlock(g_engine->pf.ctx);
            }
            all_resume();
            if (quiet) cn_log(g_engine, 'w', "SD card removed or not answering; recording stopped until it is back");
        } else if (!sd_mounted() && !flash_mounted() && (up % 30) == 0 && sd_mount()) {
            cn_trips_scan(g_engine);
            cn_log(g_engine, 'i', "SD card inserted");
        }
        /* Started without a card, so drives are on the internal flash: a card put in now is used
           after the next restart, so a drive is never split between the two. */
        char why[48];
        if (cn_power_can_sleep(g_engine, why, sizeof(why)) && !pressed) {
            if (++sleepy >= 4) sleep_until_engine_start(why);
        } else {
            sleepy = 0;
        }
    }
}

void app_main(void)
{
    cn_mem_init();
    heap_caps_register_failed_alloc_callback(on_refused);
    if (s_boot_magic != 0xCA7A121E) {
        s_boot_magic = 0xCA7A121E;
        s_unstable_boots = 0;
    }
    s_unstable_boots++;
    s_memory_restarted = s_memory_note == LOW_MEMORY_MAGIC;
    s_memory_note = 0;
    bool recovered = s_recovery_note == RECOVERY_MAGIC;
    s_recovery_note = 0;

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    bsp_init();
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(g_device_id, sizeof(g_device_id), "canary-%02x%02x%02x", mac[3], mac[4], mac[5]);
    ESP_LOGI(TAG, "CANary %s on %s (%s)", CN_FW_VERSION, BOARD_NAME, g_device_id);
    bsp_led(6, 6, 6);

    /* Recovery: button held through power-up, or several crashes in a row. Only Wi-Fi and firmware update run. */
    if (bsp_button_pressed()) {
        vTaskDelay(pdMS_TO_TICKS(1500));
        if (bsp_button_pressed()) g_recovery = true;
    }
    if (s_unstable_boots >= 5) {
        ESP_LOGE(TAG, "%u unstable boots in a row: starting in recovery mode", (unsigned)s_unstable_boots);
        g_recovery = true;
        s_recovery_auto = true;
        s_unstable_boots = 0;
    }

    /* Clock: the battery-backed RTC first, if it holds a believable date; network time refines it later.
     * A chip that lost its power can come back with any date (one said 2110): then the time is unknown
     * until the phone, a browser or the server gives it, and drives are dated from the chip's count. */
    int64_t rtc;
    if (bsp_rtc_read(&rtc)) {
        struct timeval tv = {.tv_sec = (time_t)rtc};
        settimeofday(&tv, NULL);
    } else if (bsp_rtc_read_raw(&rtc)) {
        s_rtc_lost = rtc;
    }

    net_init();
    if (g_recovery) {
        bsp_led(10, 0, 10);
        web_start();
        xTaskCreate(sync_task, "net", 6144, NULL, 4, NULL);
        xTaskCreate(housekeeping_task, "house", 4096, NULL, 3, NULL);
        return;
    }

    if (!sd_mount()) flash_mount();
    bsp_chip_init();

    cn_platform pf;
    plat_fill(&pf);
    g_engine = cn_engine_create(&pf, fw_profile_loader, NULL, g_device_id, BOARD_NAME);
    if (!g_engine) {
        ESP_LOGE(TAG, "engine failed to start; recovery mode");
        g_recovery = true;
        s_recovery_auto = true;
        web_start();
        xTaskCreate(sync_task, "net", 6144, NULL, 4, NULL);
        xTaskCreate(housekeeping_task, "house", 4096, NULL, 3, NULL);
        return;
    }
    esp_reset_reason_t rr = esp_reset_reason();
    bool woke = (s_wake_note & 0xFFFF0000u) == WAKE_MAGIC, slept = s_sleep_note == SLEEP_MAGIC;
    bool watchdog = rr == ESP_RST_INT_WDT || rr == ESP_RST_TASK_WDT || rr == ESP_RST_WDT;
    if (woke && (s_wake_note & 1u))
        cn_log(g_engine, 'i', "Woke from sleep: button pressed");
    else if (woke)
        cn_log(g_engine, 'i', "Woke from sleep: battery at %.2f V (lowest while asleep %.2f V)", (double)s_wake_v, (double)s_wake_vmin);
    char *crash = crash_text();
    if (crash) {
        cn_crash_keep(g_engine, crash);
        crash_clear();
    }
    if (watchdog && woke)
        cn_log(g_engine, 'w', "The restart after waking hung and the watchdog finished it (reset reason %d)", (int)rr);
    else if (watchdog && slept)
        cn_log(g_engine, 'e', "The watchdog restarted the device while it was asleep (reset reason %d)", (int)rr);
    else if (!crash && (rr == ESP_RST_PANIC || watchdog || rr == ESP_RST_BROWNOUT))
        cn_log(g_engine, 'e', "Previous run ended abnormally (reset reason %d)", (int)rr);
    free(crash);
    if (recovered) cn_log(g_engine, 'w', "Back from recovery mode, which it went into after five crashes in a row; no phone could connect meanwhile");
    s_sleep_note = 0;
    s_wake_note = 0;
    if (s_rtc_lost) {
        char when[24];
        cn_iso8601(s_rtc_lost, when);
        cn_log(g_engine, 'w', "The clock had lost the time (it said %.10s); drives are dated once the phone, a browser or Glovebox gives it", when);
    }
    if (!sd_mounted()) cn_log(g_engine, 'i', flash_mounted() ? "No SD card: drives are kept in the device's own storage until they are uploaded"
                                                              : "No SD card: trips are analysed but not recorded");
    if (bsp_chip_version()[0]) cn_log(g_engine, 'i', "OBD chip %s (idle; CANary uses the direct CAN connection)", bsp_chip_version());

    /* A freshly installed image is confirmed once it has got this far (matters with rollback-enabled bootloaders). */
    esp_ota_mark_app_valid_cancel_rollback();
    update_init();

    web_start();
    ble_start();
    xTaskCreate(vehicle_task, "vehicle", 12288, NULL, 6, &s_t_vehicle);
    xTaskCreate(sync_task, "sync", 16384, NULL, 4, &s_t_sync);
    xTaskCreate(housekeeping_task, "house", 6144, NULL, 3, &s_t_house);
}
