/* CANary core — portable vehicle-health engine.
 * Copyright (C) 2026 CANary contributors. SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Everything in canary_core is plain C11 with no hardware dependencies. A
 * platform (ESP32 firmware, desktop simulator, unit tests) plugs in through
 * cn_platform. The core never writes to the vehicle: only read services are
 * ever placed on the bus (see cn_diag_sid_allowed).
 */
#pragma once
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef CN_FW_VERSION
#define CN_FW_VERSION "0.0.0-dev"
#endif

/* ───────────────────────────── util ───────────────────────────── */

typedef struct {
    char *p;
    size_t len, cap;
    bool oom;
} cn_buf;

void cn_buf_init(cn_buf *b);
void cn_buf_free(cn_buf *b);
void cn_buf_put(cn_buf *b, const char *s, size_t n);
void cn_buf_puts(cn_buf *b, const char *s);
void cn_buf_printf(cn_buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
char *cn_buf_take(cn_buf *b); /* caller frees; never NULL unless oom */

/* Minimal streaming JSON writer on top of cn_buf. */
typedef struct {
    cn_buf *b;
    uint32_t first; /* bit per depth: no comma needed yet */
    int depth;
} cn_jw;

void cn_jw_init(cn_jw *w, cn_buf *b);
void cn_jw_obj(cn_jw *w);
void cn_jw_end_obj(cn_jw *w);
void cn_jw_arr(cn_jw *w);
void cn_jw_end_arr(cn_jw *w);
void cn_jw_key(cn_jw *w, const char *k);
void cn_jw_str(cn_jw *w, const char *s);
void cn_jw_num(cn_jw *w, double v, int decimals); /* NaN/inf → null */
void cn_jw_int(cn_jw *w, long long v);
void cn_jw_bool(cn_jw *w, bool v);
void cn_jw_null(cn_jw *w);
void cn_jw_raw(cn_jw *w, const char *json);
/* key + value shorthands */
void cn_jw_kstr(cn_jw *w, const char *k, const char *s);
void cn_jw_knum(cn_jw *w, const char *k, double v, int decimals);
void cn_jw_kint(cn_jw *w, const char *k, long long v);
void cn_jw_kbool(cn_jw *w, const char *k, bool v);

void cn_strlcpy(char *dst, const char *src, size_t n);
int cn_parse_hex(const char *s, uint8_t *out, int cap); /* returns bytes, <0 on error */
uint32_t cn_parse_u32(const char *s, int base, bool *ok);
/* A number from outside (JSON, a log line) as an integer in [lo, hi]; NaN gives lo. Converting an
 * out-of-range double straight to an integer is undefined behaviour in C. */
int cn_clamp_int(double v, int lo, int hi);
/* Drops bytes that are not part of a well-formed UTF-8 character, in place. */
void cn_utf8_clean(char *s);
uint32_t cn_crc32(uint32_t crc, const void *data, size_t len);
uint32_t cn_fnv1a(const void *data, size_t len, uint32_t seed);
void cn_iso8601(int64_t unix_s, char out[24]);
void cn_compact_time(int64_t unix_s, char out[20]); /* 20261122T233355Z */
bool cn_glob(const char *pattern, const char *s);   /* '?' any char, '*' any run */
char *cn_read_file(const char *path, size_t *len);  /* malloc'd, NUL terminated */
int cn_write_file(const char *path, const char *data, size_t len); /* atomic via .tmp */
int cn_mkdirs(const char *path);

/* ───────────────────────── platform interface ───────────────────────── */

struct cn_api_req;
struct cn_api_resp;

typedef struct {
    uint32_t id;
    uint8_t ext; /* 29-bit identifier */
    uint8_t dlc;
    uint8_t data[8];
} cn_can_frame;

typedef struct {
    const char *method; /* "GET", "POST", "PUT" */
    const char *url;
    const char *api_key;      /* sent as x-api-key when set */
    const char *content_type; /* for body */
    const void *body;
    size_t body_len;
    int timeout_ms;
} cn_http_req;

typedef struct {
    int status;  /* HTTP status, or <0 on transport error */
    char *body;  /* malloc'd, NUL terminated (may be NULL) */
    size_t body_len;
    int64_t server_time; /* from Date header when available, else 0 */
    char location[96];   /* where a redirect points; redirects are reported, never followed */
} cn_http_resp;

typedef struct cn_platform {
    void *ctx;
    int64_t (*mono_ms)(void *ctx);
    int64_t (*wall_s)(void *ctx); /* unix seconds; 0 when the clock is not set */
    void (*set_wall_s)(void *ctx, int64_t unix_s);
    void (*delay_ms)(void *ctx, int ms);
    /* CAN */
    int (*can_open)(void *ctx, int bitrate);
    void (*can_close)(void *ctx);
    int (*can_send)(void *ctx, const cn_can_frame *f);           /* 0 ok, <0 error */
    int (*can_recv)(void *ctx, cn_can_frame *f, int timeout_ms); /* 1 frame, 0 timeout, <0 error */
    /* supply voltage at the OBD port; NaN when the board cannot measure it */
    float (*vbat)(void *ctx);
    /* outbound HTTP; returns 0 when a response was received */
    int (*http)(void *ctx, const cn_http_req *req, cn_http_resp *resp);
    /* small persistent key/value store (NVS on the device) */
    char *(*kv_load)(void *ctx, const char *key);
    int (*kv_save)(void *ctx, const char *key, const char *val);
    /* recursive lock protecting engine state */
    void (*lock)(void *ctx);
    void (*unlock)(void *ctx);
    /* bulk storage (SD card). data_dir may be NULL when no card is mounted. */
    const char *(*data_dir)(void *ctx);
    int (*storage_info)(void *ctx, uint64_t *total, uint64_t *free_bytes);
    /* optional: "sd" (the default) or "internal" when drives go to the device's own flash */
    const char *(*storage_kind)(void *ctx);
    uint32_t (*random32)(void *ctx);
    /* Optional: an adapter that does ISO-TP itself (an ELM327 in the phone app). When set, requests go
     * here instead of being framed on can_send/can_recv; the read-only check runs first either way.
     * request returns the reply's length (a negative reply 7F sid nrc is returned as data, after any
     * 0x78 "pending" has been waited out) or a CN_ERR_*. request_multi returns how many replies. */
    int (*request)(void *ctx, const void *addr, const uint8_t *req, int req_len, uint8_t *resp, int resp_cap,
                   int timeout_ms, uint32_t *resp_id);
    int (*request_multi)(void *ctx, const void *addr, const uint8_t *req, int req_len, void *out, int max,
                         int timeout_ms);
    /* Optional: a clock that keeps counting through restarts and sleep but may never have been set (the
     * board's real-time clock after it lost power). Drives recorded before the real time is known are
     * dated from it once the time arrives (cn_trips_redate). 0 when there is no such clock. */
    int64_t (*rel_s)(void *ctx);
    /* Optional: API routes the platform serves itself (system details, Wi-Fi scan, firmware updates).
     * cn_api_handle calls it for any /api/ path it does not know, so these routes answer the same over
     * Wi-Fi and over the phone link. Returns true when it handled the request. */
    bool (*api)(void *ctx, const struct cn_api_req *req, struct cn_api_resp *resp);
    /* Optional: an OBD dongle with an ELM327 command set (elm.c), instead of a CAN controller of our own. Every
     * request goes through it, after the read-only check, and polling is paced for it (vehicle.c, "slow"). */
    struct cn_elm *elm;
    /* Optional: true when the device had no power before this start (pulled out of the socket, or the car's battery
     * was off), so it may sit in another car now. Waking from sleep and restarting are no such thing. */
    bool (*lost_power)(void *ctx);
} cn_platform;

/* The clock is believed only between these (2024-01-01 and 2040-01-01, UTC). A real-time clock that lost
 * its power can come back with any date at all; one device's said 2110. */
#define CN_TIME_MIN 1704067200LL
#define CN_TIME_MAX 2208988800LL
static inline bool cn_time_plausible(int64_t t) { return t >= CN_TIME_MIN && t < CN_TIME_MAX; }

/* ───────────────────────────── ISO-TP ───────────────────────────── */

#define CN_ERR_TIMEOUT (-1)
#define CN_ERR_BUS (-2)
#define CN_ERR_PROTO (-3)
#define CN_ERR_OVERFLOW (-4)
#define CN_ERR_DENIED (-5)
#define CN_ERR_NRC(n) (-(0x100 + (int)(n)))
#define CN_IS_NRC(e) ((e) <= -0x100)
#define CN_NRC_OF(e) ((-(e)) - 0x100)

#define CN_ISOTP_MAX 1024

typedef struct {
    uint32_t tx; /* request identifier */
    uint32_t rx; /* expected response identifier, 0 = any OBD responder */
    bool ext;    /* 29-bit identifiers */
    bool ea;     /* ISO 15765-2 extended addressing: one address byte ahead of every frame's data (BMW) */
    uint8_t ta;  /* with ea: the control unit's address, sent first in every frame we transmit */
} cn_addr;

/* With extended addressing, replies carry the tester's address in their first byte. */
#define CN_TESTER_ADDRESS 0xF1

typedef struct {
    uint32_t id;
    int len;
    uint8_t data[CN_ISOTP_MAX];
} cn_isotp_msg;

/* One request, one response. Returns response length or a CN_ERR_*.
 * Negative responses come back as CN_ERR_NRC(code); 0x78 (pending) is waited out. */
int cn_isotp_request(const cn_platform *pf, const cn_addr *a, const uint8_t *req, int req_len, uint8_t *resp,
                     int resp_cap, int timeout_ms, uint32_t *resp_id);
/* Functional request collecting every responder for timeout_ms. Returns count. */
/* The one request that is not a read: OBD service 04, clear emissions trouble codes, to the functional
 * address. Only cn_clear_codes calls it; see there for the conditions. Returns how many units answered 44. */
int cn_isotp_clear_codes(const cn_platform *pf, int timeout_ms);
int cn_isotp_request_multi(const cn_platform *pf, const cn_addr *a, const uint8_t *req, int req_len,
                           cn_isotp_msg *out, int max, int timeout_ms);

/* ───────────────────────────── OBD dongles with an ELM327 command set (elm.c) ───────────────────────────── */

/* The byte pipe to a dongle: Bluetooth LE, classic Bluetooth or Wi-Fi, whatever the app connected. Both calls
 * return <0 once the connection is gone. read waits up to timeout_ms for something, 0 = nothing came. */
typedef struct {
    void *ctx;
    int (*write)(void *ctx, const char *data, int n);
    int (*read)(void *ctx, char *buf, int cap, int timeout_ms);
    int64_t (*mono_ms)(void *ctx);
    void (*delay_ms)(void *ctx, int ms);
} cn_serial;

#define CN_ELM_BUF 4096
#define CN_ELM_KNOWN 256

/* Protocol numbers are the ELM327's own (AT SP): 1-5 the older buses, 6-9 CAN, 0 not known yet. */
enum { CN_ELM_AUTO = 0, CN_ELM_J1850_PWM, CN_ELM_J1850_VPW, CN_ELM_ISO9141, CN_ELM_KWP_SLOW, CN_ELM_KWP_FAST,
       CN_ELM_CAN11_500, CN_ELM_CAN29_500, CN_ELM_CAN11_250, CN_ELM_CAN29_250 };

typedef struct cn_elm {
    cn_serial io;
    /* what it says it is */
    char id[40];     /* AT I: "ELM327 v1.5" */
    char device[40]; /* AT @1 */
    char stn[40];    /* ST I, only on OBDLink's own chips */
    bool started;    /* reset and set up on this connection */
    /* the car's bus */
    int proto;       /* the last protocol that worked (kept between connections by the app), 0 = none */
    bool bus_ok;     /* it answered on this connection */
    int bus_fails;   /* searches in a row nobody answered */
    int64_t last_search_ms;
    /* what this dongle cannot do, found out as it goes or given beforehand */
    bool no_count, no_cea, no_fc, no_volt, no_filter;
    uint8_t obd_phys; /* standard readings on the engine's own address: 0 not tried, 1 works, 2 only the broadcast works */
    /* the set-up it has now, to send only what changes; "" = not known */
    char sh[12], cp[4], filt[24], cea[4], fcsh[12], fcsd[12];
    int fcsm, st, sp;
    bool sh_default;
    /* replies: how many frames each request brings, so the dongle need not wait for more */
    struct { uint32_t key; uint8_t lines; } known[CN_ELM_KNOWN];
    /* pace: a running average of what one request takes, link included, and counts */
    float ms;
    uint32_t requests, no_data, errors, timeouts;
    int paced;       /* requests the average is made of, up to 20 */
    int last_ms;
    float vbat;
    int64_t vbat_ms;
    char buf[CN_ELM_BUF];
    int len;
    /* optional: sees every command with its answer and how long it took (debug mode, the dongle test) */
    void (*tap)(void *ctx, const char *cmd, const char *reply, int ms);
    void *tap_ctx;
} cn_elm;

void cn_elm_init(cn_elm *d, const cn_serial *io);
/* A new connection, or someone else used the dongle meanwhile (then what it answered before still holds). */
void cn_elm_connected(cn_elm *d);
void cn_elm_forget_setup(cn_elm *d);
/* Puts the dongle's timing back to its usual, before someone else uses it. */
void cn_elm_release(cn_elm *d);
/* Sends one command and waits for the prompt. The answer is in d->buf, lines separated by '\n'. Returns its
 * length, CN_ERR_TIMEOUT when no prompt came, CN_ERR_BUS when the connection is gone. */
int cn_elm_cmd(cn_elm *d, const char *cmd, int timeout_ms);
/* Resets and sets up the dongle if this connection has not yet. 0, or CN_ERR_*. */
int cn_elm_start(cn_elm *d);
/* Finds the car's bus. Returns the protocol number, 0 when nobody answered (the car is asleep), CN_ERR_*. */
int cn_elm_find_bus(cn_elm *d);
bool cn_elm_is_can(int proto);
bool cn_elm_is_29bit(int proto);
int cn_elm_bitrate(int proto);
const char *cn_elm_proto_name(int proto);
/* The supply voltage it measures, at most max_age_ms old. NaN when it cannot. Causes no traffic on the car's bus. */
float cn_elm_voltage(cn_elm *d, int max_age_ms);
/* The same contracts as cn_isotp_request and cn_isotp_request_multi, which call these. */
int cn_elm_request(cn_elm *d, const cn_addr *a, const uint8_t *req, int req_len, uint8_t *resp, int resp_cap, int timeout_ms,
                   uint32_t *resp_id);
int cn_elm_request_multi(cn_elm *d, const cn_addr *a, const uint8_t *req, int req_len, cn_isotp_msg *out, int max, int timeout_ms);
/* Puts the messages in an answer together: CAN frames with headers, or the older buses' lines. For elm.c and the tests. */
int cn_elm_parse(const char *text, int proto, const cn_addr *a, const uint8_t *req, cn_isotp_msg *out, int max, int *lines);
/* NULL when the text is data; else the dongle's error in it ("NO DATA", "CAN ERROR", "?"). */
const char *cn_elm_error(const char *text);

/* ───────────────────────────── recognising a dongle, and testing one (dongle.c) ───────────────────────────── */

/* How likely a Bluetooth device is an OBD dongle, from the name and services it advertises: 3 = one of the known
 * ones, 2 = named like one, 1 = has a service such dongles use, 0 = no. label gets what to call it. known is
 * dongles/known.json. services are UUIDs separated by commas or spaces, may be NULL. */
int cn_dongle_likely(const char *known, const char *name, const char *services, char *label, size_t label_len);
/* Which characteristics to talk through, best first, as JSON: [{"service":..,"notify":..,"write":..,"response":bool,"why":..}].
 * services: [{"uuid":"FFF0","chars":[{"uuid":"FFF1","props":["notify"]}, ...]}, ...]. The caller frees it. */
char *cn_dongle_pick(const char *known, const char *name, const char *services);

/* A full test of a dongle: what it is, which commands it knows, how quick it is and, with a car behind it and the
 * ignition on, which bus it finds and how it copes with real answers. One command per step. Reads only. */
typedef struct cn_dongle_test cn_dongle_test;
/* connection: JSON from the app about how it is connected (kind, name, services, MTU...), kept in the report as it is. */
cn_dongle_test *cn_dongle_test_new(const cn_serial *io, const char *connection, const char *app, bool car);
bool cn_dongle_test_step(cn_dongle_test *t); /* false when it is over */
void cn_dongle_test_status(const cn_dongle_test *t, char *doing, size_t n, int *percent);
/* {"format":"canary-dongle", ...}: summary in words, what it can do, times, every command with its answer. The caller frees it. */
char *cn_dongle_test_report(cn_dongle_test *t);
void cn_dongle_test_free(cn_dongle_test *t);

/* ───────────────────────────── diagnostics ───────────────────────────── */

/* Read-only allow-list of service identifiers. */
bool cn_diag_sid_allowed(uint8_t sid);

typedef struct {
    char code[8];   /* P0299 */
    uint8_t ftb;    /* UDS failure type byte, 0 for OBD-II modes */
    uint8_t status; /* UDS status byte, 0 for OBD-II modes */
    uint8_t kind;   /* CN_DTC_* */
    uint8_t ecu;    /* index into profile ecus, 0xFF = by responder id */
    uint32_t src;   /* responder CAN id */
} cn_dtc;

enum { CN_DTC_STORED = 1, CN_DTC_PENDING = 2, CN_DTC_PERMANENT = 3 };

void cn_dtc_format(uint8_t hi, uint8_t lo, char out[8]);
/* Parse an OBD-II mode 03/07/0A positive response (CAN format). */
int cn_dtc_parse_obd(const uint8_t *resp, int len, uint8_t kind, uint32_t src, cn_dtc *out, int max);
/* Parse UDS 0x59 0x02 response. */
int cn_dtc_parse_uds(const uint8_t *resp, int len, uint32_t src, uint8_t ecu, cn_dtc *out, int max);
/* Extract bits (MSB-first numbering) from a payload. Returns false when out of range. */
bool cn_extract_bits(const uint8_t *data, int data_len, int bit, int nbits, bool sign, bool lsb, double *out);
/* True for a raw value that is a control unit's "no value" marker (all bits set; for a signed figure, the
 * largest or smallest number). Only for readings of 8 to 32 bits. */
bool cn_raw_unavailable(double raw, int nbits, bool sign);

/* ───────────────────────────── expressions ───────────────────────────── */

typedef struct cn_expr cn_expr;
/* Resolves an identifier to a variable index; return <0 for unknown names. */
typedef int (*cn_expr_resolver)(void *ctx, const char *name);

cn_expr *cn_expr_compile(const char *src, cn_expr_resolver resolve, void *ctx, char *err, size_t err_len);
void cn_expr_free(cn_expr *e);
/* vars[i] may be NaN for "not available"; the result is then NaN. */
double cn_expr_eval(const cn_expr *e, const double *vars);
/* Calls fn for every variable index the expression references. */
void cn_expr_vars(const cn_expr *e, void (*fn)(void *ctx, int var), void *ctx);

/* ───────────────────────────── profile model ───────────────────────────── */

#define CN_ID_LEN 28
#define CN_MAX_ECUS 16
#define CN_MAX_SRC 6
#define CN_MAX_SIGNALS 1200
#define CN_MAX_REQUESTS 1200
#define CN_MAX_MONITORS 64
#define CN_MAX_LEVELS 6
#define CN_MAX_CAUSES 6
#define CN_HIST 90
#define CN_HIST_STEP_MS 2000
#define CN_RESERVOIR 128
#define CN_MAX_DTCS 48

enum { CN_RATE_FAST = 0, CN_RATE_MED, CN_RATE_SLOW, CN_RATE_RARE, CN_RATE_ONCE, CN_RATE__N };
enum { CN_SRC_OBD = 1, CN_SRC_UDS, CN_SRC_DEVICE, CN_SRC_CALC };
enum { CN_SUP_UNKNOWN = 0, CN_SUP_OK, CN_SUP_NO };
enum { CN_DEV_VBAT = 1, CN_DEV_TRIP_TIME, CN_DEV_REST_V, CN_DEV_CRANK_V };
enum { CN_SEV_OK = 0, CN_SEV_ADVISORY, CN_SEV_WARNING, CN_SEV_CRITICAL, CN_SEV_NODATA = 0xFF };
enum {
    CN_STAT_MEAN = 0, CN_STAT_MIN, CN_STAT_MAX, CN_STAT_P50, CN_STAT_P90, CN_STAT_P95, CN_STAT_P99,
    CN_STAT_LAST, CN_STAT_FIRST, CN_STAT_DELTA, CN_STAT_RANGE, CN_STAT_TIME, CN_STAT_FRACTION,
    CN_STAT_TIME_TO, CN_STAT_COUNT, CN_STAT__N
};
enum { CN_OP_GT = 0, CN_OP_GE, CN_OP_LT, CN_OP_LE };

extern const int cn_rate_period_ms[CN_RATE__N];
extern const int cn_rate_stale_ms[CN_RATE__N];
const char *cn_rate_name(int rate);
const char *cn_sev_name(int sev);
const char *cn_stat_name(int stat);

typedef struct {
    char id[16];
    char name[40];
    uint32_t tx, rx;
    bool ext;
    bool ea;    /* extended addressing, see cn_addr */
    uint8_t ta;
    bool dtc; /* include in UDS trouble-code sweeps */
} cn_ecu;

typedef struct {
    uint8_t kind;
    uint8_t ecu;
    uint8_t mode;  /* OBD mode, or 0x22 for UDS */
    uint8_t len;   /* bits */
    uint16_t code; /* PID, DID or CN_DEV_* */
    uint16_t bit;
    bool sign, lsb;
    bool full;     /* "full": every raw value is a reading, all bits set too (a duty that can reach 100 %) */
    double mul, div, add;
    cn_expr *calc;
    int16_t req; /* index into requests, -1 for device/calc */
    bool has_range; /* "min"/"max" on the source: a reply outside it means this source is not the one */
    bool rejected;  /* answered, but implausibly; the next source is used instead */
    uint8_t bad;    /* implausible replies so far */
    double lo, hi;
} cn_source;

typedef struct {
    char id[CN_ID_LEN];
    char name[52];
    char unit[12];
    char group[16];
    uint8_t rate, dec, nsrc;
    int8_t active; /* selected source, -1 none yet */
    bool log;
    bool extended; /* "tier": "extended": recorded and shown, used by no check */
    char service[12];      /* "service": {"item": ...}: a service counter of the car's own, e.g. "oil" */
    char service_name[32];
    uint8_t service_measures; /* 1 distance left (km), 2 days left, 3 counts up since the service (a reset drops it to 0) */
    bool verified;            /* the profile names cars this reading was confirmed on */
    bool moves;               /* "moves": true: a live measurement that cannot sit on one exact value for a whole
                                 drive; a check measuring it waits until it has changed (see cn_monitors_tick) */
    bool has_range;
    double lo, hi; /* plausibility range; outside is discarded */
    cn_source src[CN_MAX_SRC];
    /* runtime */
    bool valid;
    double value;
    int64_t t_ms;
    uint32_t n;
    double sum, vmin, vmax;
    float hist[CN_HIST];
    uint8_t hist_n, hist_head;
    bool twin;        /* an imported reading decoded exactly like a reading listed before it, from the same reply:
                         kept for the live view, left out of recordings (a 2018 Tiguan's boost was written twice) */
    bool logged;      /* written to the current trip's log at least once */
    double log_value; /* the value last written, and when */
    int64_t log_t;
    /* "moves": the first value seen this drive (as recorded, to six significant digits) and whether a
       different one has been seen since. Reset with the checks at the start of each drive. */
    bool mv_has, mv_moved;
    double mv_first;
    float mv_run_s; /* seconds this drive it had a value: enough of them without a change and it is frozen */
} cn_signal;

typedef struct {
    uint8_t ecu, mode, rate, sup;
    uint16_t code;
    uint8_t fails;
    bool needed;
    bool ext; /* only feeds "extended" readings: asked for within a small budget */
    int64_t next_ms;
    int64_t last_ok_ms;
    uint32_t ok_count, err_count;
    int16_t last_err;
    int16_t group;  /* on a dongle: requests whose readings are compared with each other share a number, -1 = none */
    bool odo;       /* the odometer's */
    uint8_t skews;  /* on a group's first request: readings in a row that took too long to count as one moment */
    uint32_t round; /* on a dongle: the last group reading it was asked in */
    uint8_t dlen;   /* on a dongle: how many data bytes its answer has, once seen; 0 = not known yet, 255 = varies */
    uint8_t frozen; /* drives in a row its "moves" reading answered one exact figure; at 3 it is taken as not reported */
} cn_request;

typedef struct {
    uint8_t sev, op;
    double thr;
} cn_level;

/* What a check says when it trips. A check that can fail in two directions (too lean or too rich)
 * carries one set for each direction. */
typedef struct {
    char *alert;   /* headline while failing; NULL = the check's title */
    char *summary; /* "{value}" is replaced with the result */
    char *detail;
    char *causes[CN_MAX_CAUSES];
    uint8_t ncauses;
} cn_mon_text;

typedef struct {
    char id[CN_ID_LEN];
    char title[64]; /* names the check, not the fault: "Fuel mixture at idle" */
    char category[16];
    char unit[12];
    uint8_t stat, dec, nlevels;
    float min_time_s;
    float settle_s; /* the gate must have held this long before samples count (skips turbo spool-up and the like) */
    cn_level levels[CN_MAX_LEVELS];
    cn_expr *when, *value;
    cn_mon_text says[2]; /* [0] the default and the "too high" side; [1] the "too low" side of a two-sided check */
    bool two_sided;      /* the profile gave a "low" set */
    bool watch;          /* "watch": a figure followed drive by drive, never judged and not counted among the checks */
    char *ok_text;
    char *needs; /* the driving this check waits for, completing "needs N of ..." */
    bool enabled;
    char why_disabled[48];
    bool unavailable;        /* a signal it needs is not reported by this car */
    char missing[CN_ID_LEN]; /* that signal */
    int16_t mv[4];           /* signals with "moves" that its value reads directly */
    uint8_t nmv;
    int16_t fresh[8];        /* quick readings its value uses: on a dongle one counts only when read after the conditions held */
    uint8_t nfresh;
    int64_t open_ms;         /* when they began to hold */
    float stuck_s;           /* time its conditions held while one of those had not changed yet this drive */
    int16_t stuck_sig;       /* which one, -1 none */
    /* accumulators (reset per trip) */
    uint32_t n, n_true, edges, gate_run;
    bool prev_true, reached;
    bool skip; /* does not apply to this trip (a "time to" that was already true as the trip began) */
    double sum, vmin, vmax, first, last;
    float time_to_s;
    float res[CN_RESERVOIR];
    uint32_t res_seen, rng;
    /* result */
    uint8_t status;
    uint8_t side; /* which of says[] applies to the current result */
    bool has_result;
    double result;
} cn_monitor;

typedef struct {
    char id[40];
    char name[64];
    char hash[12];
    int can_bitrate; /* 0 = auto */
    int can_id_bits; /* 0 = auto, 11 or 29 */
    int necus, nsignals, nrequests, nmonitors;
    cn_ecu ecus[CN_MAX_ECUS];
    cn_signal *signals;   /* [CN_MAX_SIGNALS] */
    cn_request *requests; /* [CN_MAX_REQUESTS] */
    cn_monitor *monitors; /* [CN_MAX_MONITORS] */
    bool slow;            /* read through a dongle: see cn_monitors_tick */
    int64_t tick_ms;      /* the time of the tick being taken, on the clock of the signals' t_ms */
    char *resolved_json;  /* merged profile, uploaded to the server for report generation */
} cn_profile;

/* Source of profile documents by id (built-in table, SD card, tests…). Returns malloc'd JSON or NULL. */
typedef char *(*cn_profile_loader)(void *ctx, const char *id);

cn_profile *cn_profile_load(const char *id, cn_profile_loader load, void *ctx, char *err, size_t err_len);
/* The same, for a tuned engine: each check's "tuned" keys replace its own. The resolved profile then says
 * "tuned": true, so whoever analyses its drives again (Glovebox) judges them the same way. */
cn_profile *cn_profile_load_ex(const char *id, cn_profile_loader load, void *ctx, bool tuned, char *err, size_t err_len);
void cn_profile_free(cn_profile *p);
int cn_profile_signal_index(const cn_profile *p, const char *id);
/* Does a profile document's "match" block accept this VIN? Returns a score (0 = no match). */
int cn_profile_match_vin(const char *profile_json, const char *vin);
struct cJSON;
int cn_profile_match(const struct cJSON *profile, const char *vin); /* the same for one already parsed */

/* ───────────────────────────── configuration ───────────────────────────── */

#define CN_MAX_WIFI 4

typedef struct {
    char ssid[33];
    char pass[65];
} cn_wifi_net;

typedef struct {
    char device_name[32];
    cn_wifi_net wifi[CN_MAX_WIFI];
    int nwifi;
    char ap_pass[65];
    int ap_mode; /* 0 = only when no Wi-Fi is configured or on button press, 1 = always */
    char ui_password[40];
    /* Glovebox / LubeLogger */
    char gb_url[128];
    char gb_api_key[80];
    int gb_vehicle_id;
    char gb_vin[18];     /* the car that number is for; empty = whichever car this is */
    bool gb_upload_logs;
    char odo_unit[4]; /* "mi" or "km": used when talking to a plain LubeLogger server */
    double odo_offset;
    /* vehicle */
    char profile[40]; /* "auto" or a profile id */
    /* power */
    bool sleep_enabled;
    double sleep_voltage, wake_voltage;
    int sleep_delay_s;
    /* logging */
    bool log_enabled;
    int retention_days;
    bool units_imperial;
    bool tuned; /* the engine runs a tune: checks use their "tuned" limits where the profile gives them */
    bool send_odometer; /* report the odometer to the server; off where something else already does (the phone app) */
    int tz_offset_min; /* local time = UTC + this; kept current by the web UI */
    bool update_check; /* look for a new firmware on GitHub by itself, once a day on Wi-Fi (off unless switched on) */
    bool debug;          /* debug mode (trace.c): off unless switched on */
    int64_t debug_until; /* unix time it switches itself off, 0 = only by hand */
} cn_config;

void cn_config_defaults(cn_config *c);
bool cn_config_from_json(cn_config *c, const char *json);  /* missing keys keep current values */
char *cn_config_to_json(const cn_config *c, bool redact); /* redact hides secrets for the UI */

/* ───────────────────────────── engine ───────────────────────────── */

enum { CN_VS_INIT = 0, CN_VS_DETECT, CN_VS_IDENT, CN_VS_RUN, CN_VS_KOEO, CN_VS_OFF };
const char *cn_vs_name(int vs);

typedef struct {
    int64_t t_wall, t_mono;
    char level; /* 'i', 'w', 'e' */
    char text[112];
} cn_event;

#define CN_EVENTS 160

typedef struct {
    char id[36];
    int64_t start_wall;
    int duration_s;
    double distance_km, odo_start_km, odo_end_km, max_speed, fuel_l;
    uint32_t samples;
    uint64_t bytes, uploaded_bytes;
    int64_t uploaded_at;
    uint8_t worst;      /* worst finding severity */
    uint8_t nfindings;  /* findings above ok */
    bool raw_deleted;
    int64_t end_mono;   /* this boot only: lets a trip recorded before the clock was set be dated later */
    int64_t start_rel;  /* undated drive: its start on the platform's relative clock (rel_s), 0 = unknown */
    int64_t held_at;    /* a phone has all of it and will deliver it (unix time, 1 = clock unknown); 0 = no */
    char held_by[24];   /* that phone's name */
    char vin[18];       /* the car it was recorded in, empty when the car didn't say */
    char phone[24];     /* the phone that had CANary during it, for the longest part */
    bool unsure;        /* recorded after the device had been unplugged, in a car that gave no VIN although the one before did */
    int64_t busy_ms;    /* this boot only: the server said someone else is sending it; not before this moment again */
    /* its packed copy (outbox.c), known once looked at */
    uint8_t pack;       /* CN_PACK_* */
    uint32_t raw_crc, z_crc;
    uint32_t z_size;
} cn_trip_info;

enum { CN_PACK_UNKNOWN = 0, CN_PACK_READY, CN_PACK_PLAIN /* cannot be packed: it goes as it was recorded */ };

#define CN_TRIP_CACHE 240

typedef struct {
    bool active;
    char id[36];
    int64_t start_mono, start_wall, start_rel;
    FILE *f;
    char path[160];
    uint32_t samples;
    uint64_t bytes;
    int64_t last_flush_ms, last_tick_ms, last_dist_ms;
    double distance_km, odo_start_km, max_speed, fuel_l;
    int64_t rpm_zero_since;
    bool dtc_logged;
    bool fuel_checked;   /* the first fuel level of this drive was compared with the last drive's */
    double fuel_now;     /* the latest fuel level this drive (NAN until read) */
    int marks;           /* "mark this moment" taps this drive */
    char phone[24];      /* the phone last noted in the recording, and since when */
    int64_t phone_ms;
    char phone_most[24]; /* the one that was there longest */
    int64_t phone_most_ms;
    char vin[18];        /* the car, as far as the recording says it */
} cn_trip;

typedef struct {
    bool connected;
    bool via_phone; /* no Wi-Fi: the phone app's Bluetooth link carries uploads */
    char ssid[33];
    char ip[20];
    int rssi;
    bool ap_active;
    char ap_ssid[33];
} cn_net_status;

enum { CN_SYNC_NONE = 0, CN_SYNC_LUBELOGGER, CN_SYNC_CANARY };

typedef struct {
    int mode;
    bool busy, force;
    int64_t last_attempt_ms, last_ok_wall, connected_since_ms;
    bool did_connect_sync; /* one sync per Wi-Fi connection */
    char last_error[96];
    char uploading[36];
    uint64_t up_done, up_total;
    double last_odo_sent_km;
    int64_t last_odo_sent_wall;
    int pending_trips;
    char server_profile_hash[12];
    int64_t last_activity_ms; /* last request finished: lets a watchdog tell a long upload from a hung one */
    int failures;             /* syncs failed in a row, for backing off */
    bool server_packs;        /* the server takes packed drives ("packed_uploads" in its check-in reply) */
    bool profile_skipped; /* too big for the phone app that is there; said once */
    bool pack_refused;        /* a packed drive did not unpack there: send them as they are until restart */
} cn_sync;

/* ───────────────────────────── the car's own self-tests (OBD-II service 06) ───────────────────────────── */

#define CN_MAX_SELFTESTS 96
typedef struct {
    uint8_t mid, tid, uas;
    uint32_t src;      /* responder */
    double value, min, max;
    char unit[10];
} cn_selftest;

/* ───────────────────────────── conditions when a code was stored (service 02) ───────────────────────────── */

#define CN_FRAME_PIDS 12
typedef struct {
    char code[8];               /* the code that stored the frame; empty = none read */
    uint8_t n;
    uint8_t pid[CN_FRAME_PIDS];
    double v[CN_FRAME_PIDS];
} cn_freeze;

/* ───────────────────────────── finding out what a control unit answers ───────────────────────────── */

#define CN_DISCOVER_MAX 512
typedef struct {
    uint16_t did;
    uint8_t len;
    uint8_t data[24];
} cn_found;

typedef struct {
    bool running, done;
    cn_addr addr;     /* the control unit asked */
    char unit[40];    /* and its name, for the page: "Engine (7E0)" */
    uint16_t from, to, cur;
    int nfound;
    cn_found *found; /* [CN_DISCOVER_MAX], allocated when a run starts */
    char stopped[64]; /* why it stopped early, if it did */
    int64_t started_ms;
    uint32_t refused, timeouts; /* identifiers refused (any reason) and not answered at all */
} cn_discover;

typedef struct {
    bool pending, done;
    cn_addr addr;
    uint8_t req[8];
    int req_len;
    int result;
    uint32_t resp_id;
    uint8_t resp[256];
    int elapsed_ms;
    bool any_rx; /* "reply from: automatic" on an address outside 7E0-7E7: take the first reply that answers this request */
} cn_adhoc;

/* ───────────────────────── the vehicle report: everything a car answers (report.c) ───────────────────────── */

#define CN_RPT_UNITS 40
#define CN_RPT_OBD 6
#define CN_RPT_RANGES 17 /* identifier ranges searched per unit, in order */

enum { CN_RPT_QUICK = 0, CN_RPT_STANDARD, CN_RPT_THOROUGH, CN_RPT_EVERYTHING };

typedef struct {
    uint32_t tx, rx;
    bool ext, ea;
    uint8_t ta;
    int8_t pecu;     /* the profile's control unit at this address, -1 none */
    uint8_t role;    /* 1 engine, 2 transmission, 0 other: decides which identifiers are searched first */
    bool silent;     /* stopped answering during the search */
    uint16_t quiet;  /* requests in a row it did not answer */
    uint32_t asked, answered, nrc31, nrc_other;
    uint32_t searched; /* bit n: identifiers n×1000–n×1000+FFF searched in full (bit 15 also F100–F1FF) */
    uint16_t ident_from, ident_to;
} cn_rpt_unit;

typedef struct {
    bool running, done, complete;
    int plan;
    int phase;
    char doing[128];  /* what it is asking now, in words */
    char stopped[100]; /* why it ended early, if it did */
    int64_t started_ms, finished_ms, started_wall, finished_wall, budget_ms;
    int64_t sweep_ms;    /* time spent searching identifiers, for the estimate */
    uint32_t swept;      /* identifiers asked during the search */
    /* where it is */
    int ci, cj;
    uint32_t cur;
    int task, ntasks;
    uint16_t tasks[CN_RPT_UNITS * CN_RPT_RANGES]; /* unit << 8 | rank, in the order they are searched */
    /* standard OBD-II: the units that answer, their support lists */
    uint32_t obd_rx[CN_RPT_OBD];
    int nobd;
    uint32_t pid_bits[CN_RPT_OBD][8], info_bits[CN_RPT_OBD], mon_bits[CN_RPT_OBD][8];
    /* control units found on the bus */
    cn_rpt_unit units[CN_RPT_UNITS];
    int nunits;
    /* every answer kept, as records: kind, obd or unit index, id (2), length (2), data */
    uint8_t *arena;
    size_t arena_len, arena_cap;
    uint32_t ndids, nnrc, nreadings;
    bool full;
    /* the finished report */
    char file[160];     /* on storage, when there is storage */
    char *mem;          /* otherwise in memory */
    size_t size;
    char name[64];      /* the name it downloads as */
} cn_report;

/* ───────────────────────────── what a phone collects (outbox.c) ───────────────────────────── */

struct cn_packer;
typedef struct {
    /* The drive being recorded is packed as it grows, so that it is ready the moment it ends; drives from
     * before are packed in between, newest first. */
    struct cn_packer *live, *back;
    char live_id[36], back_id[36];
    bool live_failed;
    int64_t live_step_ms;
    bool wanted;        /* a phone that collects, or a server that takes packed drives, has been seen (kept in NVS) */
    uint32_t rev;       /* goes up whenever the list changes, which is pushed to the phone */
    char reading[36];   /* the drive a phone is reading right now: retention leaves it alone */
    int64_t reading_ms;
    int phones;         /* signed-in phones that collect, right now */
    char phone[24];     /* the last one's name, and when it was last heard */
    int64_t phone_ms;
    /* who is copying which drive, so that two phones in the car take different ones */
    struct {
        char id[36], by[24];
        int64_t ms;
    } copying[3];
} cn_outbox;

/* ───────────────────────────── how the phone link has been doing (always kept) ───────────────────────────── */

#define CN_LINK_SESSIONS 16
typedef struct {
    int64_t wall, mono;      /* when it connected */
    uint32_t secs;
    int16_t reason;          /* the Bluetooth reason it ended with, 0 while connected */
    uint8_t stage;           /* 1 connected, 2 signed in, 3 collecting (protocol 2) */
    uint32_t rx, tx, reqs;   /* bytes from and to the phone, requests answered */
    char phone[24];
} cn_link_session;

/* One phone at a time (link.c): the first that signs in has CANary to itself for the drive. */
typedef struct {
    uint32_t who;       /* the phone that has it: a hash of its key, 0 = nobody */
    char phone[24];     /* what it calls itself; empty until it said hello */
    const void *link;   /* the connection it has it on, NULL while it is gone */
    int64_t since_ms;   /* when it got it */
    int64_t lost_ms;    /* when its connection ended: its place is kept for a minute */
    uint32_t changes;   /* times it went from one phone to another since the start */
    uint32_t turned;    /* times another phone was told it is taken */
    bool local;         /* the engine runs inside this very phone (a dongle): nobody can take it */
} cn_seat;
#define CN_SEAT_KEPT_MS 60000

typedef struct {
    uint32_t connects, signins, refused, tx_fails, relays, relay_fails;
    cn_link_session s[CN_LINK_SESSIONS];
    int head, count;
} cn_link_stats;

/* ───────────────────────────── debug mode (trace.c) ───────────────────────────── */

typedef struct {
    bool on;             /* what every cn_trace() checks first */
    char *ring;          /* the newest text, cap bytes of it */
    size_t cap;
    uint64_t total;      /* bytes ever written: positions in the trace are counted from the start of this run */
    uint64_t saved;      /* up to here it is on storage */
    int64_t last_save_ms;
    uint32_t lost;       /* lines that did not make it to storage before the ring came round */
} cn_trace_state;

/* An answer kept for a while because its later parts are asked for one by one. */
#define CN_PARTS_KEPT 3
#define CN_PARTS_KEPT_MS 120000
typedef struct {
    char *body;
    size_t len;
    char key[200];
    int64_t ms; /* last asked for */
} cn_kept_answer;

typedef struct cn_engine {
    cn_platform pf;
    cn_config cfg;
    cn_profile *profile;
    cn_profile_loader loader;
    void *loader_ctx;
    char device_id[20];
    char board[24];

    /* vehicle */
    int vs;
    int64_t vs_since_ms;
    cn_addr obd;      /* functional addressing in use */
    int can_bitrate;
    bool can_ext;
    bool can_open;
    char vin[18];
    /* Since that VIN was read the device had no power, or the dongle was connected anew: until the car has said its
     * VIN again it may be in another one. Kept across restarts. */
    bool unplugged;
    bool vin_read;         /* the car has said it since it came on */
    bool odo_here;         /* last_odo_km was read in the car the device is in now */
    uint8_t vin_tries;     /* since it came on */
    int64_t vin_next_ms;
    bool profile_stale;    /* another car: what the loaded profile holds is of the one before, even if the profile fits both */
    uint32_t pid_support[7]; /* mode 01 bitmaps for 0x01-0xE0 */
    bool pid_support_known;
    uint32_t obd_rx;          /* the unit whose bitmaps those are (the engine, normally 7E8); standard readings ask it */
    uint32_t obd_seen[4];     /* every unit that answered 01 00, for the log */
    int obd_nseen, support_logged;
    int rpm_sig, speed_sig, odo_sig, fuel_rate_sig, fuel_level_sig;
    double fuel_last; /* fuel level at the end of the last drive (%), NAN when unknown */
    int probe_pending;
    int rr_cursor;
    int consecutive_timeouts;
    int64_t last_response_ms, last_probe_ms, last_dtc_ms, off_since_ms;
    float vbat, vbat_min_off;
    int64_t vbat_ms;
    bool wake_armed;
    double *vars; /* latest values for expressions, NaN when stale */
    double last_odo_km;
    int64_t last_odo_wall;

    cn_dtc dtcs[CN_MAX_DTCS];
    int ndtcs;
    bool mil;
    int64_t dtc_read_wall;
    uint32_t dtc_sig; /* hash of the last set, to detect changes */

    cn_trip trip;
    cn_trip_info trips[CN_TRIP_CACHE];
    int ntrips;
    char last_trip_id[36];

    cn_net_status net;
    cn_sync sync;
    cn_outbox outbox;
    cn_link_stats link;
    cn_seat seat;
    cn_trace_state trace;
    cn_adhoc adhoc;
    cn_discover discover;
    cn_report *report; /* the vehicle report, allocated when one is first started */
    /* bodies made for requests asked for in parts (cn_api_handle), kept for their later parts */
    cn_kept_answer parts[CN_PARTS_KEPT];
    /* something the platform is doing that must not be cut short by sleep (a firmware update) */
    int64_t busy_until_ms;
    char busy_why[48];

    /* the car's own self-tests, read once per drive */
    cn_selftest selftests[CN_MAX_SELFTESTS];
    int nselftests;
    int64_t selftests_wall;
    int st_phase;       /* -1 idle; 0..7 asking which tests exist; 8+ reading them */
    uint32_t st_mids[8];
    int st_cursor;
    bool st_read_this_drive;
    /* conditions when the first stored code was set */
    cn_freeze frame;
    int ff_phase; /* -1 idle */
    cn_freeze ff_tmp;
    /* battery health: voltage sampled while the car is off, to catch the start */
    float bat_ring[150];
    int64_t bat_ring_ms[150];
    int bat_head, bat_n;
    float bat_rest_v, bat_crank_v; /* NaN when not known for this drive */
    float bat_off_h;
    int64_t last_ext_ms;

    /* pace for a dongle (vehicle.c, "slow"): what is being read together, and its values until all are in */
    struct {
        int hold_ms[CN_RATE__N]; /* how long a reading counts; also in the recording's header, for Glovebox */
        bool groups_stale;
        int group;               /* the one being read, -1 none */
        uint32_t round;
        int64_t started, t0;     /* when it was begun, and its first reading */
        int nvals;
        bool news;               /* readings came in since the calculated ones were last worked out */
        int saved_proto;         /* the bus the car was found on last, as kept */
        bool odo_now;            /* the odometer is wanted before anything else */
        struct { int16_t sig; double v; } vals[48];
        uint32_t last_tx; int run; /* the unit asked last, and how many times in a row */
        uint32_t skewed, batches;
        uint16_t no_batch;       /* bit per control unit: does not answer several identifiers at once; bit 15: standard readings */
        uint8_t batch_fails[CN_MAX_ECUS + 1];
    } slow;

    cn_event events[CN_EVENTS];
    int ev_head, ev_count;
    FILE *ev_file;

    int64_t boot_mono, last_ui_ms;
    bool reboot_requested, format_requested;
    uint32_t state_sig; /* checksum of the last saved state, to skip writes that change nothing */
    char link_code[8];  /* the 6-digit code that pairs a phone over Bluetooth (made on first start) */
    bool phones_forgotten; /* since the start: then the next phone needs the code although none is paired */
    int64_t codes_cleared_wall;
    uint32_t bus_tx, bus_rx, bus_err;

    /* internals */
    int dtc_phase;
    cn_dtc dtc_tmp[CN_MAX_DTCS];
    int ndtc_tmp;
    uint32_t pick_count, boot_count, extra_tick;
    bool has_vbat, wake_request, support_dirty, heartbeat_logged;
    bool frozen_dirty; /* the frozen-reading counts changed and are saved with the support file */
    int mil_sig, detect_fails;
    int64_t last_derived_ms, last_eval_ms, last_retention_ms, last_state_save_ms, last_can_open_ms, last_hist_ms;
    char state_profile[40]; /* profile used last time, so the right one loads before the VIN is read */
    uint32_t cfg_gen;       /* bumped when settings change; the platform re-reads Wi-Fi settings */
    bool profile_change_pending;
} cn_engine;

/* True when requests go through a dongle instead of our own CAN controller. */
static inline bool cn_adapter(const cn_engine *e) { return e->pf.elm || e->pf.request; }
/* How long a reading of this rate counts after it was read, in ms; 0 = for good. */
int cn_hold_ms(const cn_engine *e, int rate);

void cn_json_dongle(cn_engine *e, cn_jw *w);
int cn_dtc_severity(const cn_engine *e);
void cn_json_findings(cn_engine *e, cn_jw *w); /* monitors with a result */
void cn_json_dtcs(cn_engine *e, cn_jw *w);
/* Lists the profiles a loader knows: load(ctx, "@index") returns [{"id":..,"name":..}, …]. */
#define CN_PROFILE_INDEX "@index"
/* Optional: which car each is for, [{"id":..,"match":{"vin":[..],"priority":n}}, …]. NULL from a loader without
 * it: then every profile is read for that. */
#define CN_PROFILE_MATCHES "@matches"
void cn_engine_reload_profile(cn_engine *e);

cn_engine *cn_engine_create(const cn_platform *pf, cn_profile_loader loader, void *loader_ctx, const char *device_id,
                            const char *board);
void cn_engine_destroy(cn_engine *e);
void cn_engine_save_config(cn_engine *e);
/* Vehicle side: call in a loop from one task. Blocks at most a few hundred ms. */
void cn_vehicle_step(cn_engine *e);
/* The app knows the car is awake (its Bluetooth came up, the dongle just connected): look for it now. */
void cn_engine_wake(cn_engine *e);
/* The device had no power, or the dongle was connected anew: it may sit in another car now. Until the car has given
 * its VIN again (or clearly gives none), nothing read from it is put down to the car before. */
void cn_engine_unplugged(cn_engine *e);
/* 17 characters a VIN can be made of (no I, O or Q), and no filler such as all ones. */
bool cn_vin_ok(const char *vin);
/* The VIN of the car the device is in now, "" when it isn't known; and whether that is because the device was
 * unplugged and this car says none, although the one before did. */
const char *cn_car_vin(const cn_engine *e);
bool cn_car_unsure(const cn_engine *e);
/* The odometer of that car, 0 when it isn't known. */
double cn_car_odo_km(const cn_engine *e);
/* The drive is about to end: the odometer before anything else (through a dongle). */
void cn_engine_want_odometer(cn_engine *e);
/* What the app that hosts the engine wants to know every few seconds, without reading JSON for it. */
typedef struct {
    int state;          /* CN_VS_* */
    bool driving;       /* a drive is being recorded */
    double rpm;         /* NaN when not known right now */
    double odo_km;      /* the last reading, 0 = none yet */
    int64_t odo_wall;   /* when it was taken (unix time) */
    bool has_odo;       /* this car's odometer can be read */
    double vbat, distance_km;
} cn_now;
void cn_engine_now(cn_engine *e, cn_now *out);
/* Sets the hold times for the pace the dongle has shown so far. At the start of each drive, before its header. */
void cn_slow_holds(cn_engine *e);
/* Server side: call every second or so from another task. */
void cn_sync_step(cn_engine *e);
void cn_net_update(cn_engine *e, const cn_net_status *st);
void cn_log(cn_engine *e, char level, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

/* Power advice for the platform: true when it is safe and sensible to sleep now. */
bool cn_power_can_sleep(cn_engine *e, char *why, size_t why_len);
/* While sleeping, the platform samples the supply voltage and asks whether to wake. */
bool cn_power_should_wake(const cn_config *cfg, float vbat, float vbat_min_asleep);

/* extras.c: self-tests, freeze frames, battery health, discovery */
bool cn_selftest_step(cn_engine *e);      /* one request; false when there is nothing to do */
bool cn_freeze_step(cn_engine *e);        /* one request; false when there is nothing to do */
void cn_battery_sample_off(cn_engine *e, float v, int64_t now);
void cn_battery_on_wake(cn_engine *e, int64_t now);
bool cn_discover_step(cn_engine *e);      /* one request of a discovery run; false when none is running */
/* Starts asking one control unit for every identifier from..to. NULL = started, else why not, in words. */
const char *cn_discover_start(cn_engine *e, const cn_addr *unit, const char *name, uint16_t from, uint16_t to);
/* A control unit from what a person typed: a profile unit's id ("engine"), or an address in hex ("7E0",
 * "714/77E", "18DA10F1"). False with why when it is neither. */
bool cn_unit_lookup(cn_engine *e, const char *text, const char *rx_text, cn_addr *out, char *name, size_t name_len, char *why, size_t why_len);
void cn_json_selftests(cn_engine *e, cn_jw *w);
void cn_json_service(cn_engine *e, cn_jw *w);
char *cn_sync_checkin_json(cn_engine *e); /* the check-in body; the caller frees it */
void cn_json_frame(const cn_freeze *f, cn_jw *w);
const char *cn_mid_name(uint8_t mid, char *buf, size_t n);
/* Which of result i's limits are real (bit 0 the lower, bit 1 the upper): a limit at the end of what the
 * result's scaling can hold is no limit at all (a misfire count allowed 0 to 65535). *close is set when the
 * result passes but sits near a real limit: within 10 % of the span between its two real limits, or of the
 * only one's own size. A car often splits one window into two results, the same figure checked once
 * against an upper and once against a lower limit; such a pair is judged against the window they make. */
int cn_selftest_limits(const cn_selftest *all, int n, int i, bool *close);

/* signals / monitors */
void cn_signal_update(cn_engine *e, int idx, double value, int64_t now_ms);
/* False when this car can never supply the signal: no source answered, or a calculation lacks an input. */
bool cn_signal_available(cn_engine *e, int idx);
void cn_monitors_reset(cn_profile *p);
void cn_monitors_tick(cn_profile *p, const double *vars, double trip_time_s, double dt_s);
void cn_monitors_evaluate(cn_profile *p, double trip_time_s);
double cn_monitor_stat(const cn_monitor *m, double trip_time_s, bool *ok);
void cn_monitor_text(const cn_monitor *m, char *out, size_t n);
/* Texts for the current result. A missing "low" text falls back to the default one. */
const char *cn_monitor_headline(const cn_monitor *m); /* the alert while failing, otherwise the title */
const char *cn_monitor_template(const cn_monitor *m); /* sentence with "{value}", or NULL without a result */
const char *cn_monitor_detail(const cn_monitor *m);
int cn_monitor_causes(const cn_monitor *m, char *const **list);
int cn_worst_severity(const cn_engine *e, int *count_above_ok);

/* trips */
void cn_trip_begin(cn_engine *e);
void cn_trip_sample(cn_engine *e, int sig, double value, int64_t now_ms);
void cn_trip_event(cn_engine *e, const char *kind, const char *json);
/* "Mark this moment": puts a marker in the drive being recorded, with an optional note (the person
   noticed something). Returns the seconds into the drive, or -1 when no drive is being recorded. */
double cn_trip_mark(cn_engine *e, const char *note);
/* Notes in the drive being recorded which phone has CANary, and which car this is once that is known. */
void cn_trip_phone(cn_engine *e);
void cn_trip_car(cn_engine *e);
void cn_trip_end(cn_engine *e, const char *reason);
void cn_trips_scan(cn_engine *e);
void cn_trips_retention(cn_engine *e);
char *cn_trip_path(cn_engine *e, const char *trip_id, const char *ext);
int cn_trip_mark_uploaded(cn_engine *e, const char *trip_id, uint64_t bytes, bool complete);
/* A phone has taken the whole drive and will deliver it: it stays here until the phone or the server says it arrived. */
int cn_trip_mark_held(cn_engine *e, const char *trip_id, const char *by);
void cn_trips_fix_clock(cn_engine *e); /* call once the wall clock becomes known */
/* Dates the drives recorded before the real time was known. rel_before is the platform's relative clock
 * (rel_s) read just before the real time was set, 0 if unknown; wall_now the real time now. */
void cn_trips_redate(cn_engine *e, int64_t rel_before, int64_t wall_now);
/* Sets the clock from a source that knows the real time (server, phone, browser, network time) and dates
   any drives recorded before it. Returns true when the clock changed. */
bool cn_engine_set_clock(cn_engine *e, int64_t unix_s, const char *source);
/* At the end of a drive: counts, per "moves" reading, the drives in a row it never changed, and drops
 * its identifier as not reported by this car after three (engine lock held). */
void cn_frozen_note(cn_engine *e);
/* Packs a drive's recording for upload (pack.c): data-line times as steps, deflated as gzip members.
 * Gives the recording's own CRC-32 and size, which the server checks after unpacking. False when the
 * memory is not there or the recording has a line the format does not know; send it as it is then. */
bool cn_pack_recording(const char *src, const char *dst, uint32_t *raw_crc, long *raw_size, void (*tick)(void *), void *ctx);
/* The same a slice at a time, also for a recording that is still growing. Open; step until it returns 0
 * (nothing more in the file for now); finish once the recording is complete. */
typedef struct cn_packer cn_packer;
cn_packer *cn_pack_open(const char *src, const char *dst); /* NULL without the memory or the file */
int cn_pack_step(cn_packer *k, long max_bytes);            /* bytes of the recording taken, 0 = caught up, -1 = cannot be packed */
bool cn_pack_finish(cn_packer *k, uint32_t *raw_crc, long *raw_size, uint32_t *z_crc, long *z_size); /* frees k */
void cn_pack_close(cn_packer *k, bool discard);            /* gives up; discard removes what was written */
long cn_pack_taken(const cn_packer *k);
long cn_pack_made(const cn_packer *k);

/* ───────────────────────────── outbox: drives and the check-in, for a phone to collect ───────────────────────────── */

/* Packs a slice of whatever wants packing. Call every second or so from the sync task; takes well under a second. */
void cn_outbox_step(cn_engine *e);
/* Drives still here that nobody has: not delivered, and not held by a phone. */
int cn_outbox_waiting(cn_engine *e);
int cn_outbox_undelivered(cn_engine *e); /* drives Glovebox does not have yet, held by a phone or not */
/* Whether the drive's packed copy is there, with its figures filled in. Reads the note beside it the first time. */
bool cn_outbox_packed(cn_engine *e, const char *trip_id, cn_trip_info *out);
/* Someone who can use packed drives exists: pack ahead from now on (remembered across restarts). */
void cn_outbox_want(cn_engine *e);
void cn_outbox_changed(cn_engine *e);
/* A drive or its packed copy is about to be deleted: lets go of it first (engine lock held). False while a phone is reading it. */
bool cn_outbox_release(cn_engine *e, const char *trip_id);
/* /api/outbox, /api/outbox/file, /api/outbox/ack and /api/checkin. False when the path is none of them. */
bool cn_outbox_api(cn_engine *e, const struct cn_api_req *req, struct cn_api_resp *r);
void cn_outbox_free(cn_engine *e);

/* ───────────────────────────── trace ───────────────────────────── */

/* One line of debug mode's record: "+<ms since start> <category> <text>". Off, it costs one test. Never call it
 * from an interrupt or a radio callback: it takes the engine's lock. */
#define cn_trace(e, cat, ...) \
    do { \
        if ((e) && (e)->trace.on) cn_trace_put((e), (cat), __VA_ARGS__); \
    } while (0)
void cn_trace_put(cn_engine *e, const char *cat, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
/* Switches it on or off to match the settings, and off once its time is up. Call every few seconds. */
void cn_trace_apply(cn_engine *e);
/* Writes what is new to storage (trace.log, one older generation kept). From the sync task, not from the hooks. */
void cn_trace_save(cn_engine *e, bool now);
/* /api/trace and the trace as a support file. */
bool cn_trace_api(cn_engine *e, const struct cn_api_req *req, struct cn_api_resp *r);
void cn_trace_text(cn_engine *e, cn_buf *out);
void cn_trace_free(cn_engine *e);

/* ───────────────────────────── HTTP API ───────────────────────────── */

typedef struct cn_api_req {
    const char *method;
    const char *path;  /* without query string */
    const char *query; /* may be NULL */
    const char *body;  /* NUL terminated, may be NULL */
    size_t body_len;
    bool phone_app; /* from the Glovebox phone app (over the Bluetooth link, or the engine inside the app) */
} cn_api_req;

typedef struct cn_api_resp {
    int status;
    const char *content_type;
    cn_buf body;
    char send_file[160]; /* when set the platform streams this file instead of body */
    char download_name[64]; /* offered as the file's name (Content-Disposition), for a body or a file */
    /* A part of send_file: from file_offset, at most file_length bytes (0 = to the end). Set by
       cn_api_handle when the request asked for "offset" and "length". */
    long file_offset, file_length;
    long total;      /* with a part (of a file or a body): the size of the whole, else 0 */
    bool redact_vin; /* streaming send_file: pass every chunk through cn_redact_vin first (drive recordings) */
} cn_api_resp;

/* Any GET may ask for a part of its answer with "offset" and "length" (bytes). The phone link carries at
 * most one 64 KB message, so the pages fetch big answers (the support table, a drive, a report) in parts
 * of CN_API_PART. A body is made once, at offset 0, and the later parts come from that copy, so the parts
 * always fit together even while readings change. */
#define CN_API_PART (48 * 1024)
/* The largest answer the phone link sends in one message; anything bigger has to be asked for in parts. */
#define CN_LINK_REPLY_MAX (60 * 1024)

/* Returns false when the path is not an API route (platform serves static files). */
bool cn_api_handle(cn_engine *e, const cn_api_req *req, cn_api_resp *resp);
/* Replaces the serial part (last six characters) of every copy of vin in buf with '*'. */
void cn_redact_vin(char *buf, size_t n, const char *vin);
/* Reads bytes [off, off + len) of an open file into buf with the VIN's serial part masked wherever it is.
 * The read reaches CN_REDACT_MARGIN bytes either side, so a VIN across the window's edge is found too:
 * buf needs room for len + 2 * CN_REDACT_MARGIN. Returns where the window starts in buf; *got is how
 * many of its bytes the file has (0 at the end). */
#define CN_REDACT_MARGIN 32
char *cn_file_window(FILE *f, long off, size_t len, char *buf, size_t *got, const char *vin);
/* The size of a file in bytes, -1 when it cannot be read. */
long cn_file_size(const char *path);
bool cn_query_get(const char *query, const char *key, char *out, size_t n);
bool cn_ct_equal(const char *a, const char *b, size_t n);

/* ───────────────────────────── the vehicle report (report.c) ───────────────────────────── */

/* Asks a physical address whose reply address is not known: the first answer to this request from any
 * diagnostic address counts (positive, or a refusal as CN_ERR_NRC). *from is where it came from, 0 if
 * none answered. Needs the raw CAN bus (not an adapter that frames for us). */
int cn_request_any(cn_engine *e, const cn_addr *a, const uint8_t *req, int req_len, uint8_t *resp, int resp_cap, int timeout_ms,
                   uint32_t *from);
/* Offers a report left on storage from before a restart. */
void cn_report_scan(cn_engine *e);
/* Starts a report with one of CN_RPT_*. NULL when it started, else why not, in words. */
const char *cn_report_start(cn_engine *e, int plan);
/* Ends a report early; what it found so far is kept and can be downloaded. */
void cn_report_stop(cn_engine *e, const char *why);
/* One request of a running report, from the vehicle task. False when none is running. */
bool cn_report_step(cn_engine *e);
/* Why a report could not start now, or NULL when it could. */
const char *cn_report_blocked(cn_engine *e);
void cn_json_report_status(cn_engine *e, cn_jw *w);
/* Decodes an OBD-II self-test result's units and scaling (SAE J1979 unit and scaling ID). */
bool cn_uas_scale(uint8_t id, uint16_t raw, double *out, const char **unit);

/* ───────────────────────────── firmware updates (helpers; the download is the platform's) ───────────────────────────── */

/* Compares two versions like 0.6.0 and 0.10.0-rc1: <0, 0 or >0. A version with a suffix comes before
 * the same version without one. */
int cn_version_cmp(const char *a, const char *b);

typedef struct {
    char version[24];    /* "0.7.0", from the tag "v0.7.0" */
    char name[64];       /* "CANary 0.7.0" */
    char published[24];  /* ISO 8601 */
    char *notes;         /* the release notes (markdown), malloc'd; the caller frees */
    char asset_url[256]; /* the firmware for the update page */
    char sums_url[256];  /* SHA256SUMS */
    char page_url[160];  /* the release's page on GitHub */
    long asset_size;
    bool prerelease;
} cn_release;

/* Reads a GitHub release (the API's JSON) and finds the asset named <asset_prefix><version>.bin. */
bool cn_release_parse(const char *json, const char *asset_prefix, cn_release *out, char *why, size_t why_len);
/* Finds a file's SHA-256 in a SHA256SUMS text ("<hex>  <name>" per line). */
bool cn_sums_find(const char *sums, const char *name, char hex[65]);

/* ───────────────────────────── support files ───────────────────────────── */

/* The device log (device.log.1 then device.log) with the VIN's serial part, the Wi-Fi network names and
 * the Glovebox address taken out, for sending with a problem report. */
void cn_support_log(cn_engine *e, cn_buf *out);
/* The last crash, in the words the firmware put it in at the next start (firmware/main/crash.c): kept on storage beside
 * the one before it, said in the log, and part of debug mode's record. The other gives both back, newest first. */
void cn_crash_keep(cn_engine *e, const char *text);
void cn_crash_text(cn_engine *e, cn_buf *out);
/* The same, for any text: the VIN's serial part, network names, the Glovebox address. */
void cn_redact_text(cn_engine *e, cn_buf *b);

/* Clears the stored emissions trouble codes (OBD service 04): the one write CANary may make. Only for
 * the Glovebox phone app, with the ignition on and the engine off, after the person confirmed. Writes
 * what it did to the device log and the drive. Returns 0, or a reason in why. */
int cn_clear_codes(cn_engine *e, char *why, size_t why_len, cn_buf *cleared_json);

/* ───────────────────────────── phone link ───────────────────────────── */

typedef struct {
    cn_engine *e;
    int (*tx)(void *ctx, const uint8_t *data, int len);
    /* Optional: keeps one message's pieces together when two tasks send at once (an API reply and an
       upload through the phone). take = 1 to take it, 0 to give it back. */
    void (*tx_lock)(void *ctx, int take);
    void *tx_ctx;
    int mtu;
    bool connected, authed;
    uint8_t rx_head[5];
    char *rx;
    size_t rx_len, rx_want, rx_cap;
    int code_fails;
    int64_t code_fail_ms;
    /* the phone, from its hello: one that collects drives itself needs no uploads made through it */
    bool v2, courier;
    char phone[24], app[16], os[16];
    uint32_t who;         /* a hash of its key */
    bool seated;          /* it had the seat on this connection */
    bool said_bye;        /* it was told that it hasn't any more, or yet */
    int64_t turned_ms;    /* it was told that another phone has CANary, and should be gone in a moment; 0 = no */
    volatile bool relay_waiting, relay_done;
    volatile bool broken; /* the two sides may be out of step: the radio side should end the connection */
    int relay_status;
    int64_t relay_time;
    char relay_location[160];
    char *relay_body;
    size_t relay_body_len;
    /* critical findings already sent to the phone during this drive (one bit per monitor) */
    char alert_trip[40];
    uint64_t alerted;
    /* what the phone was last told ('E'): the outbox's revision and the car's state */
    uint32_t told_rev;
    int told_vs;
    bool told_trip;
    int session; /* index into e->link.s, -1 none */
} cn_link;

void cn_link_init(cn_link *l, cn_engine *e, int (*tx)(void *ctx, const uint8_t *data, int len), void *tx_ctx);
void cn_link_connected(cn_link *l, int mtu);
void cn_link_disconnected(cn_link *l, int reason); /* reason: the radio's own number for it, for the record */
void cn_link_feed(cn_link *l, const uint8_t *data, int len);
bool cn_link_can_relay(const cn_link *l);
/* Sends the phone each finding that turned critical during this drive, once ('N', a JSON array of
   {trip, id, title, headline, text}), so the app can alert with sound even in the background.
   Call every few seconds; it does nothing unless a signed-in phone is connected and a drive is on. */
void cn_link_poll(cn_link *l);
/* Makes an HTTP request through the phone (blocks until it answers). 0 or -1, like cn_platform.http. */
int cn_link_http(cn_link *l, const cn_http_req *req, cn_http_resp *resp);
/* Tells a phone that understands it (protocol 2) that something happened: an 'E' message, JSON. */
void cn_link_event(cn_link *l, const char *json);
void cn_link_forget_phones(cn_engine *e);
/* True when the radio side should hang up on this phone: another one has CANary, and it was told so a moment ago. */
bool cn_link_unwanted(const cn_link *l);
/* The engine runs inside a phone app (with a dongle): that phone has it, and the recordings say so. */
void cn_seat_local(cn_engine *e, const char *phone);
/* Whether a phone has CANary: connected, or gone for less than a minute. */
bool cn_seat_taken(const cn_engine *e);
void cn_link_new_code(cn_engine *e);
void cn_link_load_code(cn_engine *e);
int cn_link_phone_count(cn_engine *e);
void cn_link_free(cn_link *l);

#ifdef __cplusplus
}
#endif
