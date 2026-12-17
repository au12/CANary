/* Bluetooth LE for the Glovebox phone app: one service, two characteristics, carrying cn_link.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The phone writes pieces to RX; the device notifies pieces on TX. What the pieces mean (pairing, the
 * API, uploads made through the phone) is cn_link's business, in canary_core. Pieces are handed to a
 * task of their own so the API never runs on the Bluetooth host task. The link is encrypted (LE
 * Secure Connections, bonded); on top of that nothing but pairing is accepted until the phone shows
 * the device's code or a key it was given.
 */
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#include "app.h"

static const char *TAG = "ble";

void ble_store_config_init(void);

/* 6e1c0001-a0b2-4d4e-9c1f-ca0a1e000000 and friends: CANary link service, RX, TX */
static const ble_uuid128_t SVC = BLE_UUID128_INIT(0x00, 0x00, 0x00, 0x1e, 0x0a, 0xca, 0x1f, 0x9c, 0x4e, 0x4d, 0xb2, 0xa0, 0x01, 0x00, 0x1c, 0x6e);
static const ble_uuid128_t RX = BLE_UUID128_INIT(0x00, 0x00, 0x00, 0x1e, 0x0a, 0xca, 0x1f, 0x9c, 0x4e, 0x4d, 0xb2, 0xa0, 0x02, 0x00, 0x1c, 0x6e);
static const ble_uuid128_t TX = BLE_UUID128_INIT(0x00, 0x00, 0x00, 0x1e, 0x0a, 0xca, 0x1f, 0x9c, 0x4e, 0x4d, 0xb2, 0xa0, 0x03, 0x00, 0x1c, 0x6e);

typedef struct {
    uint16_t len;
    uint8_t data[512];
} piece_t;

static cn_link s_link;
static QueueHandle_t s_rx;
static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static uint16_t s_tx_handle;
static uint8_t s_addr_type;
static volatile bool s_subscribed;
static char s_name[24];

static SemaphoreHandle_t s_tx_mutex;

static void advertise(void);

/* An API reply (link task) and an upload through the phone (sync task) can be sent at the same time;
   their pieces must not mix. */
static void tx_lock(void *ctx, int take)
{
    (void)ctx;
    if (take) xSemaphoreTake(s_tx_mutex, portMAX_DELAY);
    else xSemaphoreGive(s_tx_mutex);
}

static int tx_piece(void *ctx, const uint8_t *data, int len)
{
    (void)ctx;
    for (int tries = 0; tries < 200; tries++) {
        if (s_conn == BLE_HS_CONN_HANDLE_NONE || !s_subscribed) return -1;
        struct os_mbuf *om = ble_hs_mbuf_from_flat(data, (uint16_t)len);
        if (om) {
            int rc = ble_gatts_notify_custom(s_conn, s_tx_handle, om);
            if (rc == 0) return 0;
            if (rc != BLE_HS_ENOMEM && rc != BLE_HS_EBUSY) return -1;
        }
        vTaskDelay(pdMS_TO_TICKS(5)); /* the controller's buffers are full: let them drain */
    }
    return -1;
}

static int access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)attr;
    (void)arg;
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_UNLIKELY;
    piece_t p;
    uint16_t n = OS_MBUF_PKTLEN(ctxt->om);
    if (n == 0 || n > sizeof(p.data)) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    if (ble_hs_mbuf_to_flat(ctxt->om, p.data, sizeof(p.data), &p.len) != 0) return BLE_ATT_ERR_UNLIKELY;
    if (xQueueSend(s_rx, &p, pdMS_TO_TICKS(200)) != pdTRUE) return BLE_ATT_ERR_PREPARE_QUEUE_FULL;
    return 0;
}

static const struct ble_gatt_svc_def s_services[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &SVC.u,
        .characteristics = (struct ble_gatt_chr_def[]){
            {.uuid = &RX.u, .access_cb = access, .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE_ENC},
            {.uuid = &TX.u, .access_cb = access, .flags = BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_READ_ENC, .val_handle = &s_tx_handle},
            {0},
        },
    },
    {0},
};

static int gap_event(struct ble_gap_event *ev, void *arg)
{
    (void)arg;
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status == 0) {
            s_conn = ev->connect.conn_handle;
            s_subscribed = false;
            cn_link_connected(&s_link, ble_att_mtu(s_conn));
            ESP_LOGI(TAG, "phone connected");
            if (g_engine) g_engine->last_ui_ms = esp_timer_get_time() / 1000;
        } else {
            advertise();
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "phone disconnected (%d)", ev->disconnect.reason);
        s_conn = BLE_HS_CONN_HANDLE_NONE;
        s_subscribed = false;
        cn_link_disconnected(&s_link);
        advertise();
        break;
    case BLE_GAP_EVENT_MTU:
        s_link.mtu = ev->mtu.value > 3 ? ev->mtu.value - 3 : 20;
        break;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (ev->subscribe.attr_handle == s_tx_handle) s_subscribed = ev->subscribe.cur_notify;
        break;
    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        /* the phone forgot its bond: drop ours and pair again */
        struct ble_gap_conn_desc d;
        if (ble_gap_conn_find(ev->repeat_pairing.conn_handle, &d) == 0) ble_store_util_delete_peer(&d.peer_id_addr);
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }
    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        break;
    default:
        break;
    }
    return 0;
}

static void advertise(void)
{
    if (s_conn != BLE_HS_CONN_HANDLE_NONE) return;
    struct ble_hs_adv_fields f;
    memset(&f, 0, sizeof(f));
    f.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    f.uuids128 = &SVC;
    f.num_uuids128 = 1;
    f.uuids128_is_complete = 1;
    if (ble_gap_adv_set_fields(&f) != 0) return;
    struct ble_hs_adv_fields sr;
    memset(&sr, 0, sizeof(sr));
    sr.name = (const uint8_t *)s_name;
    sr.name_len = (uint8_t)strlen(s_name);
    sr.name_is_complete = 1;
    ble_gap_adv_rsp_set_fields(&sr);
    struct ble_gap_adv_params p;
    memset(&p, 0, sizeof(p));
    p.conn_mode = BLE_GAP_CONN_MODE_UND;
    p.disc_mode = BLE_GAP_DISC_MODE_GEN;
    p.itvl_min = BLE_GAP_ADV_ITVL_MS(200); /* a phone in the car finds it within a second or two */
    p.itvl_max = BLE_GAP_ADV_ITVL_MS(300);
    int rc = ble_gap_adv_start(s_addr_type, NULL, BLE_HS_FOREVER, &p, gap_event, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) ESP_LOGW(TAG, "advertising failed (%d)", rc);
}

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_addr_type);
    advertise();
}

static void on_reset(int reason) { ESP_LOGW(TAG, "host reset (%d)", reason); }

static void host_task(void *arg)
{
    (void)arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static void link_task(void *arg)
{
    (void)arg;
    piece_t p;
    int64_t last_poll = 0;
    for (;;) {
        if (xQueueReceive(s_rx, &p, pdMS_TO_TICKS(2000)) == pdTRUE) {
            cn_link_feed(&s_link, p.data, p.len);
            if (g_engine) g_engine->last_ui_ms = esp_timer_get_time() / 1000;
        }
        int64_t now = esp_timer_get_time() / 1000;
        if (now - last_poll >= 2000) { /* critical findings to the phone, once each per drive */
            last_poll = now;
            cn_link_poll(&s_link);
        }
    }
}

bool ble_relay_ready(void) { return cn_link_can_relay(&s_link); }

int ble_http(const cn_http_req *req, cn_http_resp *resp) { return cn_link_http(&s_link, req, resp); }

void ble_start(void)
{
    if (!g_engine) return;
    s_rx = xQueueCreate(24, sizeof(piece_t));
    cn_link_init(&s_link, g_engine, tx_piece, NULL);
    s_tx_mutex = xSemaphoreCreateMutex();
    s_link.tx_lock = tx_lock;
    if (nimble_port_init() != ESP_OK) {
        cn_log(g_engine, 'w', "Bluetooth did not start; the phone app can't connect");
        return;
    }
    snprintf(s_name, sizeof(s_name), "CANary-%s", g_engine->device_id + (strlen(g_engine->device_id) > 4 ? strlen(g_engine->device_id) - 4 : 0));
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_name_set(s_name);
    if (ble_gatts_count_cfg(s_services) != 0 || ble_gatts_add_svcs(s_services) != 0) {
        cn_log(g_engine, 'w', "Bluetooth service could not be registered");
        return;
    }
    ble_att_set_preferred_mtu(247);
    ble_store_config_init();
    xTaskCreate(link_task, "link", 12288, NULL, 4, NULL);
    nimble_port_freertos_init(host_task);
    ESP_LOGI(TAG, "advertising as %s", s_name);
}
