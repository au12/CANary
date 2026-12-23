/* Shared declarations for the ESP32 firmware. SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "board.h"
#include "canary/core.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <stdbool.h>
#include <stdint.h>

extern cn_engine *g_engine;
extern bool g_recovery;      /* started in recovery mode: Wi-Fi access point and firmware update only */
extern char g_device_id[20]; /* canary-xxxxxx, from the MAC address */
extern volatile bool g_ota_active; /* a firmware upload is being received */

/* rest.c: the vehicle, network and link tasks have a place at the top of their loops where they can be made to wait:
 * there they hold no lock and have no file open. Letting go of the card under a task that is reading or writing it
 * is a crash (0.8.0 did when a drive was being packed as it restarted or went to sleep), so before that they are
 * all brought to a stop. app_rest gives the ones that did not get there in time: one hangs, or waits for a server.
 * app_resume lets them go on. */
typedef enum { APP_VEHICLE = 1, APP_SYNC = 2, APP_LINK = 4 } app_task;
void app_rest_point(app_task who);
uint32_t app_rest(uint32_t who, int max_ms, void (*tick)(void));
void app_resume(void);

/* hal.c */
void bsp_init(void);
float bsp_vbat(void);
bool bsp_button_pressed(void);
void bsp_led(uint8_t r, uint8_t g, uint8_t b);
/* The clock chip's date as Unix seconds. bsp_rtc_read is strict (a real date, kept since 2024: believed);
 * bsp_rtc_read_raw reads whatever the chip counts, even after it lost power and came back with a date
 * like 2110, which still serves to date drives relative to each other (cn_platform.rel_s). */
bool bsp_rtc_read(int64_t *unix_s);
bool bsp_rtc_read_raw(int64_t *unix_s);
void bsp_rtc_write(int64_t unix_s);
void bsp_chip_init(void);
void bsp_chip_sleep(void);
const char *bsp_chip_version(void);
void bsp_prepare_sleep(void);

/* sdcard.c */
bool sd_mount(void);
void sd_unmount(void);
bool sd_mounted(void);
bool sd_healthy(void); /* mounted and still answering (not pulled out) */
int sd_info(uint64_t *total, uint64_t *free_bytes);
bool sd_format(void);
const char *sd_card_name(void);
/* the device's own flash, used for drives when no card was in at start-up */
bool flash_mount(void);
bool flash_mounted(void);
const char *store_dir(void); /* where drives go: the card, the flash, or NULL */
int store_info(uint64_t *total, uint64_t *free_bytes);
const char *store_kind(void);
bool store_format(void);

/* plat.c */
void plat_fill(cn_platform *pf);

/* Bluetooth LE link to the Glovebox phone app (ble.c) */
void ble_start(void);
void ble_stop(const char *why); /* "sleep" or "restart": tells the phones, hangs up, stops the radio */
bool ble_relay_ready(void);     /* a phone is there that makes the device's uploads for it */
int ble_http(const cn_http_req *req, cn_http_resp *resp);
bool ble_phone_here(void);      /* the phone that has CANary is connected */
bool ble_moving_data(void);     /* and something is being sent to it */
void ble_trace(void);
TaskHandle_t ble_task(void);
bool net_wifi_connected(void);
void plat_can_shutdown(void);

/* profiles (generated at build time from /profiles) */
char *fw_profile_loader(void *ctx, const char *id);

/* net.c */
void net_init(void);
void net_poll(void); /* once a second: keeps Wi-Fi in line with the settings and reports status */
void net_ap_enable(int minutes);
void net_stop(void);
int net_ap_clients(void); /* devices on CANary's own access point */
char *net_scan_json(void);

/* web.c */
void web_start(void);
void web_stop(void);
/* cn_platform.api: system details, Wi-Fi scan, the access point, firmware updates */
bool fw_api(void *ctx, const cn_api_req *req, cn_api_resp *resp);

/* update.c: firmware from GitHub, or in pieces from the phone app */
void update_init(void);
void update_tick(void); /* about once a second, from the network task */
bool update_api(const cn_api_req *req, cn_api_resp *resp);

/* generated web assets */
typedef struct {
    const char *path;
    const char *type;
    const uint8_t *data;
    uint32_t len;
    uint8_t gzip; /* 0 for files that are already compressed (fonts, PNG) */
} web_asset;
extern const web_asset g_web_assets[];
extern const int g_web_asset_count;
extern const char g_web_build[];
