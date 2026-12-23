/* Bluetooth LE for the Glovebox phone app: one service, two characteristics, carrying cn_link.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The phone writes pieces to RX; the device notifies pieces on TX. What the pieces mean (pairing, the
 * API, what a phone collects) is cn_link's business, in canary_core. The connection is encrypted (LE
 * Secure Connections, bonded); on top of that nothing but pairing is accepted until the phone shows the
 * device's code or a key it was given.
 *
 * One phone has CANary at a time (cn_seat, in canary_core/link.c). There are three slots all the same: a
 * second phone has to be able to ask, and to take over when its owner says so. It is hung up on within
 * seconds unless it gets the seat.
 *
 * Who does what: the Bluetooth host's callbacks only note what happened and put it in a queue. The link
 * task takes everything out of that queue in order and is the only one that touches a cn_link, so a
 * phone that goes away in the middle of a request cannot free what is being worked on.
 */
#include <string.h>

#include "esp_heap_caps.h"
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

#define SLOTS CONFIG_BT_NIMBLE_MAX_CONNECTIONS
/* NimBLE takes every outgoing packet, the answers to the phone's own writes included, from one pool. Left
 * to fill it, a long reply made the phone's writes fail with "insufficient resources": the last few stay free. */
#define BUFFERS_KEPT (CONFIG_BT_NIMBLE_MSYS_2_BLOCK_COUNT + 12)
#define TX_STALL_MS 12000     /* no room for this long while connected: the connection is dead weight */
#define SIGN_IN_MS 90000      /* a phone gets this long to pair (the person may have to agree to it) */
#define FAST_AFTER_BYTES 4096 /* moving data: ask an iPhone for a shorter interval */

typedef enum { EV_PIECE, EV_UP, EV_DOWN, EV_MTU, EV_NOTE } ev_kind;

typedef struct {
    uint8_t kind, slot;
    uint16_t len;
    int arg;
    void *data; /* EV_PIECE: the bytes; EV_NOTE: a line for the trace. Freed by the link task. */
} ev_t;

typedef struct {
    cn_link link;
    SemaphoreHandle_t tx_mutex;
    volatile uint16_t conn; /* BLE_HS_CONN_HANDLE_NONE = free */
    volatile uint16_t gen;  /* goes up with every connection made in this slot */
    volatile uint16_t live; /* the connection the link knows about: equal to gen once EV_UP was handled */
    volatile bool subscribed;
    int64_t since_ms;
    volatile int64_t sent_ms; /* when something was last sent */
    volatile uint32_t sent;   /* bytes sent since the last look */
    uint32_t stalls, stall_ms;
    bool asked_phy, fast;
    uint8_t odd; /* seconds the two sides have disagreed about being connected */
} slot_t;

static slot_t *s_slots;
static QueueHandle_t s_q;
static uint16_t s_tx_handle;
static uint8_t s_addr_type;
static char s_name[24];
static volatile uint32_t s_dropped; /* pieces refused because the queue was full */
static volatile bool s_running, s_stopping;
static TaskHandle_t s_task;

static void advertise(void);

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

static slot_t *slot_of(uint16_t conn)
{
    for (int i = 0; i < SLOTS; i++)
        if (s_slots[i].conn == conn) return &s_slots[i];
    return NULL;
}

/* ───────────── sending ───────────── */

/* An API reply (link task) and an upload through the phone (sync task) can be sent at the same time;
   their pieces must not mix. */
static void tx_lock(void *ctx, int take)
{
    slot_t *s = ctx;
    if (take) xSemaphoreTake(s->tx_mutex, portMAX_DELAY);
    else xSemaphoreGive(s->tx_mutex);
}

static int tx_piece(void *ctx, const uint8_t *data, int len)
{
    slot_t *s = ctx;
    int64_t t0 = 0;
    for (;;) {
        /* gone, or already someone else's connection in the same slot */
        if (s->conn == BLE_HS_CONN_HANDLE_NONE || !s->subscribed || s->live != s->gen) return -1;
        if (os_msys_num_free() > BUFFERS_KEPT) {
            struct os_mbuf *om = ble_hs_mbuf_from_flat(data, (uint16_t)len);
            if (om) {
                int rc = ble_gatts_notify_custom(s->conn, s_tx_handle, om);
                if (rc == 0) {
                    s->sent += (uint32_t)len;
                    s->sent_ms = now_ms();
                    if (t0) {
                        s->stalls++;
                        s->stall_ms += (uint32_t)(s->sent_ms - t0);
                    }
                    return 0;
                }
                if (rc != BLE_HS_ENOMEM && rc != BLE_HS_EBUSY && rc != BLE_HS_EAGAIN) return -1;
            }
        }
        int64_t now = now_ms();
        if (!t0) t0 = now;
        else if (now - t0 > TX_STALL_MS) {
            s->link.broken = true;
            return -1;
        }
        vTaskDelay(pdMS_TO_TICKS(4)); /* the radio is behind: let it drain */
    }
}

/* ───────────── the Bluetooth host's side: note it, queue it ───────────── */

static bool put(ev_kind kind, const slot_t *s, int arg, const void *data, uint16_t len)
{
    ev_t ev = {.kind = (uint8_t)kind, .slot = (uint8_t)(s - s_slots), .arg = arg, .len = len};
    if (data) {
        ev.data = heap_caps_malloc_prefer(len ? len : 1, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_8BIT);
        if (!ev.data) return false;
        memcpy(ev.data, data, len);
    }
    /* room is kept for the connection events, which must never be lost */
    if (kind == EV_PIECE || kind == EV_NOTE) {
        if (uxQueueSpacesAvailable(s_q) <= 8) {
            free(ev.data);
            return false;
        }
    }
    if (xQueueSend(s_q, &ev, kind == EV_UP || kind == EV_DOWN ? pdMS_TO_TICKS(200) : 0) == pdTRUE) return true;
    free(ev.data);
    return false;
}

static void note(const slot_t *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void note(const slot_t *s, const char *fmt, ...)
{
    if (!g_engine || !g_engine->trace.on || !s) return;
    char line[120];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n > (int)sizeof(line) - 1) n = sizeof(line) - 1;
    if (n > 0) put(EV_NOTE, s, 0, line, (uint16_t)(n + 1));
}

static int access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)attr;
    (void)arg;
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_UNLIKELY;
    slot_t *s = slot_of(conn);
    uint8_t buf[512];
    uint16_t n = OS_MBUF_PKTLEN(ctxt->om), got = 0;
    if (!s) return BLE_ATT_ERR_UNLIKELY;
    if (n == 0 || n > sizeof(buf)) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    if (ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof(buf), &got) != 0) return BLE_ATT_ERR_UNLIKELY;
    if (put(EV_PIECE, s, 0, buf, got)) return 0;
    s_dropped++;
    return BLE_ATT_ERR_INSUFFICIENT_RES; /* the phone sends that piece again */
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
    slot_t *s;
    struct ble_gap_conn_desc d;
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status == 0) {
            s = slot_of(BLE_HS_CONN_HANDLE_NONE);
            if (!s) {
                ble_gap_terminate(ev->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
                break;
            }
            s->subscribed = false;
            s->gen++;
            s->conn = ev->connect.conn_handle;
            put(EV_UP, s, ble_att_mtu(s->conn), NULL, 0);
            if (ble_gap_conn_find(s->conn, &d) == 0)
                note(s, "connect slot=%d int=%d lat=%d to=%d bonded=%d", (int)(s - s_slots), d.conn_itvl, d.conn_latency, d.supervision_timeout, d.sec_state.bonded);
        }
        advertise(); /* for the next phone, while there is a slot */
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        s = slot_of(ev->disconnect.conn.conn_handle);
        if (s) {
            s->conn = BLE_HS_CONN_HANDLE_NONE; /* sending stops here and now */
            s->subscribed = false;
            /* the host's numbers carry the radio's own reason 0x200 up */
            put(EV_DOWN, s, ev->disconnect.reason >= 0x200 ? ev->disconnect.reason - 0x200 : ev->disconnect.reason, NULL, 0);
        }
        advertise();
        break;
    case BLE_GAP_EVENT_MTU:
        if ((s = slot_of(ev->mtu.conn_handle))) put(EV_MTU, s, ev->mtu.value, NULL, 0);
        break;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if ((s = slot_of(ev->subscribe.conn_handle)) && ev->subscribe.attr_handle == s_tx_handle) {
            s->subscribed = ev->subscribe.cur_notify;
            note(s, "subscribed=%d", s->subscribed);
        }
        break;
    case BLE_GAP_EVENT_ENC_CHANGE:
        note(slot_of(ev->enc_change.conn_handle), "encryption status=%d", ev->enc_change.status);
        break;
    case BLE_GAP_EVENT_CONN_UPDATE:
        if (ble_gap_conn_find(ev->conn_update.conn_handle, &d) == 0)
            note(slot_of(ev->conn_update.conn_handle), "parameters status=%d int=%d lat=%d to=%d", ev->conn_update.status, d.conn_itvl, d.conn_latency, d.supervision_timeout);
        break;
    case BLE_GAP_EVENT_PHY_UPDATE_COMPLETE:
        note(slot_of(ev->phy_updated.conn_handle), "phy status=%d tx=%d rx=%d", ev->phy_updated.status, ev->phy_updated.tx_phy, ev->phy_updated.rx_phy);
        break;
    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        /* the phone forgot its bond: drop ours and pair again */
        if (ble_gap_conn_find(ev->repeat_pairing.conn_handle, &d) == 0) ble_store_util_delete_peer(&d.peer_id_addr);
        note(slot_of(ev->repeat_pairing.conn_handle), "the phone lost its bond; pairing again");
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
    if (s_stopping || !slot_of(BLE_HS_CONN_HANDLE_NONE)) return;
    bool alone = true;
    for (int i = 0; i < SLOTS; i++)
        if (s_slots[i].conn != BLE_HS_CONN_HANDLE_NONE) alone = false;
    if (ble_gap_adv_active()) ble_gap_adv_stop(); /* the interval may change */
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
    /* 152.5 ms and 546.25 ms are among the intervals an iPhone in someone's pocket finds soonest */
    p.itvl_min = p.itvl_max = alone ? 244 : 874; /* in units of 0.625 ms */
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

/* ───────────── the link task: everything about a phone, in order ───────────── */

static void hang_up(slot_t *s, const char *why)
{
    cn_trace(g_engine, "ble", "slot=%d hanging up: %s", (int)(s - s_slots), why);
    if (s->conn != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(s->conn, BLE_ERR_REM_USER_CONN_TERM);
}

/* The phone decides how often the two talk. Android's app asks for what it needs; iOS has no such call
 * and takes the device's wishes, within Apple's rules (multiples of 15 ms, timeout 2 to 6 s). */
static void set_pace(slot_t *s, bool fast)
{
    if (s->fast == fast || strcmp(s->link.os, "ios") != 0) return;
    struct ble_gap_upd_params p = fast ? (struct ble_gap_upd_params){.itvl_min = 12, .itvl_max = 24, .latency = 0, .supervision_timeout = 500}
                                       : (struct ble_gap_upd_params){.itvl_min = 96, .itvl_max = 120, .latency = 2, .supervision_timeout = 600};
    int rc = ble_gap_update_params(s->conn, &p);
    if (rc == 0 || rc == BLE_HS_EALREADY) s->fast = fast;
    cn_trace(g_engine, "ble", "slot=%d asked for %s intervals rc=%d", (int)(s - s_slots), fast ? "short" : "long", rc);
}

static void look_after(slot_t *s, int64_t now)
{
    bool there = s->conn != BLE_HS_CONN_HANDLE_NONE;
    /* The queue keeps room for "connected" and "gone", so neither should ever be lost. If one was, the two
     * sides would disagree for good and the slot with them: put that right. */
    if (there ? s->live != s->gen : s->link.connected) {
        if (++s->odd > 8) {
            s->odd = 0;
            if (there) {
                hang_up(s, "the start of this connection was missed");
            } else {
                tx_lock(s, 1);
                cn_link_disconnected(&s->link, 0);
                tx_lock(s, 0);
            }
        }
        return;
    }
    s->odd = 0;
    if (!there) return;
    if (s->link.broken) {
        s->link.broken = false;
        hang_up(s, "out of step, starting over");
        return;
    }
    if (!s->link.authed && now - s->since_ms > SIGN_IN_MS) {
        hang_up(s, "never signed in");
        s->since_ms = now;
        return;
    }
    cn_link_poll(&s->link);
    if (cn_link_unwanted(&s->link)) {
        hang_up(s, "another phone has CANary");
        return;
    }
    if (s->link.v2 && !s->asked_phy && now - s->since_ms > 4000) {
        /* half the airtime for the same bytes; asked once things are quiet, some phones trip over it earlier */
        s->asked_phy = true;
        ble_gap_set_prefered_le_phy(s->conn, BLE_GAP_LE_PHY_2M_MASK, BLE_GAP_LE_PHY_2M_MASK, BLE_GAP_LE_PHY_CODED_ANY);
    }
    uint32_t sent = s->sent;
    s->sent = 0;
    if (sent > FAST_AFTER_BYTES) set_pace(s, true);
    else if (now - s->sent_ms > 20000) set_pace(s, false);
}

static void link_task(void *arg)
{
    (void)arg;
    ev_t ev;
    int64_t last = 0;
    for (;;) {
        app_rest_point(APP_LINK);
        if (xQueueReceive(s_q, &ev, pdMS_TO_TICKS(500)) == pdTRUE) {
            slot_t *s = &s_slots[ev.slot];
            switch (ev.kind) {
            case EV_UP:
                cn_link_connected(&s->link, ev.arg);
                s->since_ms = s->sent_ms = now_ms();
                s->sent = s->stalls = s->stall_ms = 0;
                s->asked_phy = s->fast = false;
                s->live = s->gen;
                break;
            case EV_DOWN:
                /* an upload of the sync task that is still sending through this slot stops by itself; wait for it
                   to let go of the link before it is cleared */
                tx_lock(s, 1);
                cn_trace(g_engine, "ble", "slot=%d disconnect reason=0x%02x stalls=%u stalled=%ums refused=%u", ev.slot, (unsigned)ev.arg, (unsigned)s->stalls,
                         (unsigned)s->stall_ms, (unsigned)s_dropped);
                cn_link_disconnected(&s->link, ev.arg);
                tx_lock(s, 0);
                break;
            case EV_MTU:
                s->link.mtu = ev.arg > 3 ? ev.arg - 3 : 20;
                cn_trace(g_engine, "ble", "slot=%d mtu=%d", ev.slot, ev.arg);
                break;
            case EV_PIECE:
                if (s->link.connected) cn_link_feed(&s->link, ev.data, ev.len);
                break;
            case EV_NOTE:
                cn_trace(g_engine, "ble", "%s", (const char *)ev.data);
                break;
            }
            free(ev.data);
        }
        int64_t now = now_ms();
        if (now - last >= 1000) {
            last = now;
            for (int i = 0; i < SLOTS; i++) look_after(&s_slots[i], now);
        }
    }
}

/* ───────────── for the rest of the firmware ───────────── */

/* A phone that makes the device's uploads for it: an app from before 0.12. */
static cn_link *relay(void)
{
    for (int i = 0; s_running && i < SLOTS; i++)
        if (cn_link_can_relay(&s_slots[i].link)) return &s_slots[i].link;
    return NULL;
}

bool ble_relay_ready(void) { return relay() != NULL; }

int ble_http(const cn_http_req *req, cn_http_resp *resp)
{
    cn_link *l = relay();
    if (!l) {
        memset(resp, 0, sizeof(*resp));
        return -1;
    }
    return cn_link_http(l, req, resp);
}

bool ble_phone_here(void)
{
    for (int i = 0; s_running && i < SLOTS; i++)
        if (s_slots[i].link.seated) return true;
    return false;
}

bool ble_moving_data(void)
{
    int64_t now = now_ms();
    for (int i = 0; s_running && i < SLOTS; i++)
        if (s_slots[i].conn != BLE_HS_CONN_HANDLE_NONE && s_slots[i].link.authed && now - s_slots[i].sent_ms < 3000) return true;
    return false;
}

/* One line per connected phone for debug mode. */
void ble_trace(void)
{
    for (int i = 0; s_running && i < SLOTS; i++) {
        slot_t *s = &s_slots[i];
        struct ble_gap_conn_desc d;
        int8_t rssi = 0;
        if (s->conn == BLE_HS_CONN_HANDLE_NONE || ble_gap_conn_find(s->conn, &d) != 0) continue;
        ble_gap_conn_rssi(s->conn, &rssi);
        cn_trace(g_engine, "ble", "slot=%d phone=%s rssi=%d int=%d lat=%d to=%d mtu=%d enc=%d stalls=%u stalled=%ums free=%d refused=%u", i,
                 s->link.phone[0] ? s->link.phone : "?", rssi, d.conn_itvl, d.conn_latency, d.supervision_timeout, s->link.mtu + 3, d.sec_state.encrypted,
                 (unsigned)s->stalls, (unsigned)s->stall_ms, os_msys_num_free(), (unsigned)s_dropped);
    }
}

TaskHandle_t ble_task(void) { return s_task; }

/* Before sleep or a restart: tell the phones, hang up properly and stop the radio, so that a phone knows
 * the car is off instead of finding out by a timeout, and the chip does not doze with the radio running. */
void ble_stop(const char *why)
{
    if (!s_running) return;
    char json[80];
    snprintf(json, sizeof(json), "{\"ev\":\"bye\",\"why\":\"%s\"}", why);
    s_stopping = true;
    if (ble_gap_adv_active()) ble_gap_adv_stop();
    for (int i = 0; i < SLOTS; i++)
        if (s_slots[i].conn != BLE_HS_CONN_HANDLE_NONE) cn_link_event(&s_slots[i].link, json);
    vTaskDelay(pdMS_TO_TICKS(300));
    for (int i = 0; i < SLOTS; i++)
        if (s_slots[i].conn != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(s_slots[i].conn, BLE_ERR_RD_CONN_TERM_PWROFF);
    vTaskDelay(pdMS_TO_TICKS(400));
    s_running = false;
    if (nimble_port_stop() == 0) nimble_port_deinit();
}

void ble_start(void)
{
    if (!g_engine) return;
    s_slots = heap_caps_calloc(SLOTS, sizeof(slot_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    s_q = xQueueCreate(96, sizeof(ev_t));
    if (!s_slots || !s_q) {
        cn_log(g_engine, 'w', "Bluetooth did not start: out of memory; the phone app can't connect");
        return;
    }
    for (int i = 0; i < SLOTS; i++) {
        slot_t *s = &s_slots[i];
        s->conn = BLE_HS_CONN_HANDLE_NONE;
        s->tx_mutex = xSemaphoreCreateMutex();
        cn_link_init(&s->link, g_engine, tx_piece, s);
        s->link.tx_lock = tx_lock;
    }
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
    s_running = true;
    xTaskCreate(link_task, "link", 14336, NULL, 5, &s_task);
    nimble_port_freertos_init(host_task);
    ESP_LOGI(TAG, "advertising as %s", s_name);
}
