/* Where drives are kept. An SD card (FAT over 4-bit SDMMC, /sdcard/canary) when one is in at start-up;
 * otherwise the 6 MB "storage" partition of the device's own flash (wear-levelled FAT, /flash/canary),
 * which holds a few drives until they are uploaded. Without a card, CANary still records.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "app.h"

#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "wear_levelling.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#if BOARD_HAS_SD
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"

#define MOUNT "/sdcard"
static const char *TAG = "sd";
static sdmmc_card_t *s_card;
static char s_name[24];

bool sd_mount(void)
{
    if (s_card) return true;
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 4;
    slot.clk = BOARD_SD_CLK;
    slot.cmd = BOARD_SD_CMD;
    slot.d0 = BOARD_SD_D0;
    slot.d1 = BOARD_SD_D1;
    slot.d2 = BOARD_SD_D2;
    slot.d3 = BOARD_SD_D3;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    /* Never format behind the owner's back: an unreadable card is reported and can be formatted from the web UI. */
    /* open at once: the drive being recorded, an upload, the device log, summaries, and a few downloads or charts */
    esp_vfs_fat_sdmmc_mount_config_t cfg = {.format_if_mount_failed = false, .max_files = 16, .allocation_unit_size = 32 * 1024};
    esp_err_t err = esp_vfs_fat_sdmmc_mount(MOUNT, &host, &slot, &cfg, &s_card);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "no usable SD card (%s)", esp_err_to_name(err));
        s_card = NULL;
        return false;
    }
    snprintf(s_name, sizeof(s_name), "%.8s", s_card->cid.name);
    mkdir(MOUNT "/canary", 0775);
    ESP_LOGI(TAG, "SD card %s mounted, %llu MB", s_name, (unsigned long long)s_card->csd.capacity * s_card->csd.sector_size / (1024 * 1024));
    return true;
}

void sd_unmount(void)
{
    if (!s_card) return;
    esp_vfs_fat_sdcard_unmount(MOUNT, s_card);
    s_card = NULL;
}

bool sd_mounted(void) { return s_card != NULL; }

bool sd_healthy(void) { return s_card && sdmmc_get_status(s_card) == ESP_OK; }

int sd_info(uint64_t *total, uint64_t *free_bytes)
{
    if (!s_card) return -1;
    return esp_vfs_fat_info(MOUNT, total, free_bytes) == ESP_OK ? 0 : -1;
}

bool sd_format(void)
{
    if (!s_card) {
        /* a card that would not mount (exFAT, blank): mount with formatting allowed */
        sdmmc_host_t host = SDMMC_HOST_DEFAULT();
        sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
        slot.width = 4;
        slot.clk = BOARD_SD_CLK;
        slot.cmd = BOARD_SD_CMD;
        slot.d0 = BOARD_SD_D0;
        slot.d1 = BOARD_SD_D1;
        slot.d2 = BOARD_SD_D2;
        slot.d3 = BOARD_SD_D3;
        slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
        esp_vfs_fat_sdmmc_mount_config_t cfg = {.format_if_mount_failed = true, .max_files = 16, .allocation_unit_size = 32 * 1024};
        if (esp_vfs_fat_sdmmc_mount(MOUNT, &host, &slot, &cfg, &s_card) != ESP_OK) {
            s_card = NULL;
            return false;
        }
    } else if (esp_vfs_fat_sdcard_format(MOUNT, s_card) != ESP_OK) {
        return false;
    }
    mkdir(MOUNT "/canary", 0775);
    return true;
}

const char *sd_card_name(void) { return s_card ? s_name : ""; }

#else
bool sd_mount(void) { return false; }
void sd_unmount(void) {}
bool sd_mounted(void) { return false; }
bool sd_healthy(void) { return false; }
int sd_info(uint64_t *total, uint64_t *free_bytes)
{
    (void)total;
    (void)free_bytes;
    return -1;
}
bool sd_format(void) { return false; }
const char *sd_card_name(void) { return ""; }
#endif

/* ───────── the device's own flash, when there is no card ───────── */

#define FLASH_MOUNT "/flash"
static wl_handle_t s_wl = WL_INVALID_HANDLE;

bool flash_mount(void)
{
    if (s_wl != WL_INVALID_HANDLE) return true;
    /* The partition is CANary's own (the stock firmware's files, if any, are not needed by CANary;
       putting stock back rewrites what it needs). Formatted the first time it doesn't mount. */
    esp_vfs_fat_mount_config_t cfg = {.format_if_mount_failed = true, .max_files = 12, .allocation_unit_size = 4096};
    if (esp_vfs_fat_spiflash_mount_rw_wl(FLASH_MOUNT, "storage", &cfg, &s_wl) != ESP_OK) {
        s_wl = WL_INVALID_HANDLE;
        ESP_LOGW("flash", "internal storage did not mount");
        return false;
    }
    mkdir(FLASH_MOUNT "/canary", 0775);
    return true;
}

bool flash_mounted(void) { return s_wl != WL_INVALID_HANDLE; }

static bool flash_format(void)
{
    if (esp_vfs_fat_spiflash_format_rw_wl(FLASH_MOUNT, "storage") != ESP_OK) return false;
    mkdir(FLASH_MOUNT "/canary", 0775);
    return true;
}

const char *store_dir(void)
{
    if (sd_mounted()) return "/sdcard/canary";
    if (flash_mounted()) return FLASH_MOUNT "/canary";
    return NULL;
}

int store_info(uint64_t *total, uint64_t *free_bytes)
{
    if (sd_mounted()) return sd_info(total, free_bytes);
    if (flash_mounted()) return esp_vfs_fat_info(FLASH_MOUNT, total, free_bytes) == ESP_OK ? 0 : -1;
    return -1;
}

const char *store_kind(void) { return sd_mounted() ? "sd" : "internal"; }

bool store_format(void)
{
    if (sd_mounted() || !flash_mounted()) return sd_format();
    return flash_format();
}
