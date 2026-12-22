/* What CANary reads besides the live readings: the car's own self-test results (OBD-II service 06),
 * the conditions saved with a trouble code (service 02), battery health around engine start, and
 * on request, which identifiers a control unit answers (service 22 over a range).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Every request here is a read. Each step sends at most one request so live polling keeps flowing. */
#include "canary/core.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static int64_t now_ms(cn_engine *e) { return e->pf.mono_ms(e->pf.ctx); }
static void lock(cn_engine *e) { if (e->pf.lock) e->pf.lock(e->pf.ctx); }
static void unlock(cn_engine *e) { if (e->pf.unlock) e->pf.unlock(e->pf.ctx); }

/* ───────────── units and scaling of self-test results (SAE J1979, unit and scaling IDs) ───────────── */

typedef struct {
    double mul, add;
    const char *unit;
} uas_t;

/* Index = unit and scaling ID 0x01..0x41; IDs 0x81..0xC1 are the same scalings for signed values. */
static const uas_t k_uas[] = {
    [0x01] = {1, 0, ""},          [0x02] = {0.1, 0, ""},        [0x03] = {0.01, 0, ""},        [0x04] = {0.001, 0, ""},
    [0x05] = {0.0000305, 0, ""},  [0x06] = {0.000305, 0, ""},   [0x07] = {0.25, 0, "rpm"},     [0x08] = {0.01, 0, "km/h"},
    [0x09] = {1, 0, "km/h"},      [0x0A] = {0.000122, 0, "V"},  [0x0B] = {0.001, 0, "V"},      [0x0C] = {0.01, 0, "V"},
    [0x0D] = {0.00390625, 0, "mA"}, [0x0E] = {0.001, 0, "A"},   [0x0F] = {0.01, 0, "A"},       [0x10] = {1, 0, "ms"},
    [0x11] = {100, 0, "ms"},      [0x12] = {1, 0, "s"},         [0x13] = {0.001, 0, "Ω"},      [0x14] = {1, 0, "Ω"},
    [0x15] = {1000, 0, "Ω"},      [0x16] = {0.1, -40, "°C"},    [0x17] = {0.01, 0, "kPa"},     [0x18] = {0.0117, 0, "kPa"},
    [0x19] = {0.079, 0, "kPa"},   [0x1A] = {1, 0, "kPa"},       [0x1B] = {10, 0, "kPa"},       [0x1C] = {0.01, 0, "°"},
    [0x1D] = {0.5, 0, "°"},       [0x1E] = {0.0000305, 0, ""},  [0x1F] = {0.05, 0, ""},        [0x20] = {0.00390625, 0, ""},
    [0x21] = {0.001, 0, "Hz"},    [0x22] = {1, 0, "Hz"},        [0x23] = {1000, 0, "Hz"},      [0x24] = {1, 0, ""},
    [0x25] = {1, 0, "km"},        [0x26] = {0.1, 0, "mV/ms"},   [0x27] = {0.01, 0, "g/s"},     [0x28] = {1, 0, "g/s"},
    [0x29] = {0.25, 0, "Pa/s"},   [0x2A] = {0.001, 0, "kg/h"},  [0x2B] = {1, 0, ""},           [0x2C] = {0.01, 0, "g/cyl"},
    [0x2D] = {0.01, 0, "mg"},     [0x2E] = {1, 0, ""},          [0x2F] = {0.01, 0, "%"},       [0x30] = {0.001526, 0, "%"},
    [0x31] = {0.001, 0, "L"},     [0x32] = {0.0000305, 0, "in"}, [0x33] = {0.00024414, 0, ""}, [0x34] = {1, 0, "min"},
    [0x35] = {10, 0, "ms"},       [0x36] = {0.01, 0, "g"},      [0x37] = {0.1, 0, "g"},        [0x38] = {1, 0, "g"},
    [0x39] = {0.01, -327.68, "%"}, [0x3A] = {0.001, 0, "g"},    [0x3B] = {0.0001, 0, "g"},     [0x3C] = {0.1, 0, "µs"},
    [0x3D] = {0.01, 0, "mA"},     [0x3E] = {0.00006103516, 0, "mm²"}, [0x3F] = {0.01, 0, "L"}, [0x40] = {1, 0, "ppm"},
    [0x41] = {0.01, 0, "µA"},
};
#define UAS_N ((int)(sizeof(k_uas) / sizeof(k_uas[0])))

bool cn_uas_scale(uint8_t id, uint16_t raw, double *out, const char **unit)
{
    bool sign = id >= 0x81;
    int base = sign ? id - 0x80 : id;
    if (base < 1 || base >= UAS_N || !k_uas[base].unit) return false;
    double v = sign ? (double)(int16_t)raw : (double)raw;
    *out = v * k_uas[base].mul + k_uas[base].add;
    *unit = k_uas[base].unit;
    return true;
}

/* Which of one result's limits mean anything, by its own scaling alone. */
static int real_limits(const cn_selftest *t)
{
    bool sign = t->uas >= 0x81;
    int base = sign ? t->uas - 0x80 : t->uas;
    int real = 3;
    if (base >= 1 && base < UAS_N && k_uas[base].unit) {
        double mul = k_uas[base].mul, add = k_uas[base].add;
        double lo_end = (sign ? -32768.0 : 0.0) * mul + add, hi_end = (sign ? 32767.0 : 65535.0) * mul + add;
        double half = fabs(mul) / 2;
        if (fabs(t->min - lo_end) <= half) real &= ~1; /* "at least the smallest number it can hold" limits nothing */
        if (fabs(t->max - hi_end) <= half) real &= ~2;
    }
    return real;
}

int cn_selftest_limits(const cn_selftest *all, int n, int i, bool *close)
{
    const cn_selftest *t = &all[i];
    int real = real_limits(t);
    double lo = t->min, hi = t->max;
    int window = real;
    if (real == 1 || real == 2) {
        /* the same figure, same monitor and unit, checked against the other side: one window in two results */
        for (int j = 0; j < n; j++) {
            const cn_selftest *o = &all[j];
            if (j == i || o->mid != t->mid || strcmp(o->unit, t->unit) != 0 || o->value != t->value || real_limits(o) != 3 - real) continue;
            if (real == 1) hi = o->max;
            else lo = o->min;
            if (lo < hi) window = 3;
            else lo = t->min, hi = t->max;
            break;
        }
    }
    bool c = false;
    if (t->value >= t->min && t->value <= t->max) {
        if (window == 3) {
            double span = hi - lo;
            c = span > 0 && ((real & 1 && t->value - lo < span * 0.1) || (real & 2 && hi - t->value < span * 0.1));
        } else if (window == 1) {
            c = t->value - t->min < fabs(t->min) * 0.1;
        } else if (window == 2) {
            c = t->max - t->value < fabs(t->max) * 0.1;
        }
    }
    if (close) *close = c;
    return real;
}

/* What each standard monitor (OBDMID) tests, in words. */
const char *cn_mid_name(uint8_t mid, char *buf, size_t n)
{
    static const char *const sensor[] = {"bank 1 sensor 1", "bank 1 sensor 2", "bank 1 sensor 3", "bank 1 sensor 4",
                                         "bank 2 sensor 1", "bank 2 sensor 2", "bank 2 sensor 3", "bank 2 sensor 4",
                                         "bank 3 sensor 1", "bank 3 sensor 2", "bank 3 sensor 3", "bank 3 sensor 4",
                                         "bank 4 sensor 1", "bank 4 sensor 2", "bank 4 sensor 3", "bank 4 sensor 4"};
    if (mid >= 0x01 && mid <= 0x10) snprintf(buf, n, "Oxygen sensor, %s", sensor[mid - 0x01]);
    else if (mid >= 0x21 && mid <= 0x24) snprintf(buf, n, "Catalytic converter, bank %d", mid - 0x20);
    else if (mid >= 0x31 && mid <= 0x34) snprintf(buf, n, "EGR or variable valve timing %d", mid - 0x30);
    else if (mid >= 0x35 && mid <= 0x38) snprintf(buf, n, "Variable valve timing, bank %d", mid - 0x34);
    else if (mid == 0x39) snprintf(buf, n, "Evaporative system, fuel cap off");
    else if (mid == 0x3A) snprintf(buf, n, "Evaporative system, large leak (0.090\")");
    else if (mid == 0x3B) snprintf(buf, n, "Evaporative system, small leak (0.040\")");
    else if (mid == 0x3C) snprintf(buf, n, "Evaporative system, very small leak (0.020\")");
    else if (mid == 0x3D) snprintf(buf, n, "Evaporative system, purge flow");
    else if (mid >= 0x41 && mid <= 0x50) snprintf(buf, n, "Oxygen sensor heater, %s", sensor[mid - 0x41]);
    else if (mid >= 0x61 && mid <= 0x64) snprintf(buf, n, "Heated catalyst, bank %d", mid - 0x60);
    else if (mid >= 0x71 && mid <= 0x74) snprintf(buf, n, "Secondary air system %d", mid - 0x70);
    else if (mid >= 0x81 && mid <= 0x84) snprintf(buf, n, "Fuel system, bank %d", mid - 0x80);
    else if (mid >= 0x85 && mid <= 0x88) snprintf(buf, n, "Boost pressure control, bank %d", mid - 0x84);
    else if (mid == 0x90 || mid == 0x91) snprintf(buf, n, "NOx adsorber, bank %d", mid - 0x8F);
    else if (mid == 0x98 || mid == 0x99) snprintf(buf, n, "NOx catalyst, bank %d", mid - 0x97);
    else if (mid == 0xA1) snprintf(buf, n, "Misfire, all cylinders");
    else if (mid >= 0xA2 && mid <= 0xAD) snprintf(buf, n, "Misfire, cylinder %d", mid - 0xA1);
    else if (mid == 0xB0 || mid == 0xB1) snprintf(buf, n, "Particulate filter, bank %d", mid - 0xAF);
    else snprintf(buf, n, "Self-test %02X", mid);
    return buf;
}

/* ───────────── self-tests ───────────── */

/* Parse one service 06 reply into results. Each result is MID TID UASID value(2) min(2) max(2). */
static void parse_selftests(cn_engine *e, const uint8_t *d, int len, uint32_t src, cn_selftest *out, int *n)
{
    for (int i = 1; i + 9 <= len && *n < CN_MAX_SELFTESTS; i += 9) {
        const uint8_t *r = d + i;
        cn_selftest *t = &out[*n];
        const char *unit = "";
        double v, lo, hi;
        uint16_t rv = (uint16_t)(r[3] << 8 | r[4]), rl = (uint16_t)(r[5] << 8 | r[6]), rh = (uint16_t)(r[7] << 8 | r[8]);
        if (r[0] == 0 || (r[0] & 0x1F) == 0) continue; /* support bitmaps, not results */
        if (!cn_uas_scale(r[2], rv, &v, &unit) || !cn_uas_scale(r[2], rl, &lo, &unit) || !cn_uas_scale(r[2], rh, &hi, &unit)) continue;
        t->mid = r[0];
        t->tid = r[1];
        t->uas = r[2];
        t->src = src;
        t->value = v;
        t->min = lo;
        t->max = hi;
        cn_strlcpy(t->unit, unit, sizeof(t->unit));
        (*n)++;
    }
    (void)e;
}

bool cn_selftest_step(cn_engine *e)
{
    if (e->st_phase < 0) return false;
    static cn_isotp_msg msgs[4];
    static cn_selftest tmp[CN_MAX_SELFTESTS];
    static int ntmp;
    if (e->st_phase < 8) {
        if (e->st_phase == 0) {
            memset(e->st_mids, 0, sizeof(e->st_mids));
            ntmp = 0;
        }
        /* which tests exist: 06 00, 20, ..., E0; each bitmap's last bit says whether the next block exists */
        uint8_t req[2] = {0x06, (uint8_t)(e->st_phase * 0x20)};
        e->bus_tx++;
        int n = cn_isotp_request_multi(&e->pf, &e->obd, req, 2, msgs, 4, 300);
        bool more = false;
        for (int i = 0; i < n; i++) {
            if (msgs[i].len < 6 || msgs[i].data[1] != req[1]) continue;
            e->bus_rx++;
            uint32_t bits = (uint32_t)msgs[i].data[2] << 24 | (uint32_t)msgs[i].data[3] << 16 | (uint32_t)msgs[i].data[4] << 8 | msgs[i].data[5];
            e->st_mids[e->st_phase] |= bits;
            if (bits & 1u) more = true;
        }
        if (more && e->st_phase < 7) {
            e->st_phase++;
        } else {
            e->st_phase = 8;
            e->st_cursor = 0;
        }
        return true;
    }
    /* read the next test that exists */
    while (e->st_cursor < 256) {
        int mid = e->st_cursor++;
        if (mid == 0 || mid % 0x20 == 0) continue;
        int block = (mid - 1) / 0x20, bit = 31 - ((mid - 1) % 0x20);
        if (block >= 8 || !((e->st_mids[block] >> bit) & 1u)) continue;
        uint8_t req[2] = {0x06, (uint8_t)mid};
        e->bus_tx++;
        int n = cn_isotp_request_multi(&e->pf, &e->obd, req, 2, msgs, 4, 300);
        for (int i = 0; i < n; i++) {
            if (msgs[i].len < 10 || msgs[i].data[1] != mid) continue;
            e->bus_rx++;
            parse_selftests(e, msgs[i].data, msgs[i].len, msgs[i].id, tmp, &ntmp);
        }
        return true;
    }
    lock(e);
    memcpy(e->selftests, tmp, sizeof(cn_selftest) * (size_t)ntmp);
    e->nselftests = ntmp;
    e->selftests_wall = e->pf.wall_s(e->pf.ctx);
    unlock(e);
    e->st_phase = -1;
    e->st_read_this_drive = true;
    int failed = 0, close = 0;
    for (int i = 0; i < ntmp; i++) {
        const cn_selftest *t = &tmp[i];
        bool near;
        cn_selftest_limits(tmp, ntmp, i, &near);
        if (t->value < t->min || t->value > t->max) failed++;
        else if (near) close++;
    }
    if (ntmp) cn_log(e, failed ? 'w' : 'i', "The car's own self-tests: %d results, %d failed, %d close to a limit", ntmp, failed, close);
    if (e->trip.active && ntmp) {
        cn_buf b;
        cn_buf_init(&b);
        cn_jw w;
        cn_jw_init(&w, &b);
        cn_jw_obj(&w);
        cn_jw_key(&w, "tests");
        cn_json_selftests(e, &w);
        cn_jw_end_obj(&w);
        if (b.p) cn_trip_event(e, "selftests", b.p);
        cn_buf_free(&b);
    }
    return true;
}

void cn_json_selftests(cn_engine *e, cn_jw *w)
{
    char name[56];
    cn_jw_arr(w);
    for (int i = 0; i < e->nselftests; i++) {
        const cn_selftest *t = &e->selftests[i];
        cn_jw_obj(w);
        cn_jw_kint(w, "mid", t->mid);
        cn_jw_kint(w, "tid", t->tid);
        cn_jw_kstr(w, "name", cn_mid_name(t->mid, name, sizeof(name)));
        cn_jw_knum(w, "value", t->value, 4);
        cn_jw_knum(w, "min", t->min, 4);
        cn_jw_knum(w, "max", t->max, 4);
        cn_jw_kstr(w, "unit", t->unit);
        cn_jw_kbool(w, "passed", t->value >= t->min && t->value <= t->max);
        /* which limits mean anything (a count "allowed 0 to 65535" has none), and whether it is near one */
        bool near;
        int real = cn_selftest_limits(e->selftests, e->nselftests, i, &near);
        static const char *const limits[] = {"none", "min", "max", "both"};
        cn_jw_kint(w, "uas", t->uas);
        cn_jw_kstr(w, "limits", limits[real & 3]);
        cn_jw_kbool(w, "close", near);
        cn_jw_end_obj(w);
    }
    cn_jw_end_arr(w);
}

/* ───────────── freeze frame ───────────── */

/* The standard readings saved with the code, decoded as SAE J1979 defines them. Keys are the generic
 * profile's signal ids, so pages label and convert them like live readings. */
static const struct {
    uint8_t pid, bytes;
    const char *id;
} k_frame[CN_FRAME_PIDS] = {
    {0x04, 1, "engine_load"}, {0x05, 1, "coolant_temp"}, {0x06, 1, "stft_b1"}, {0x07, 1, "ltft_b1"},
    {0x0B, 1, "map"},         {0x0C, 2, "rpm"},          {0x0D, 1, "speed"},   {0x0E, 1, "timing_advance"},
    {0x0F, 1, "intake_air_temp"}, {0x11, 1, "throttle"}, {0x08, 1, "stft_b2"}, {0x09, 1, "ltft_b2"},
};

static double frame_decode(uint8_t pid, const uint8_t *d)
{
    switch (pid) {
    case 0x04: case 0x11: return d[0] * 100.0 / 255.0;
    case 0x05: case 0x0F: return d[0] - 40.0;
    case 0x06: case 0x07: case 0x08: case 0x09: return (d[0] - 128) * 100.0 / 128.0;
    case 0x0B: case 0x0D: return d[0];
    case 0x0C: return (d[0] * 256 + d[1]) / 4.0;
    case 0x0E: return d[0] / 2.0 - 64.0;
    }
    return NAN;
}

static const char *frame_id(uint8_t pid)
{
    for (int i = 0; i < CN_FRAME_PIDS; i++)
        if (k_frame[i].pid == pid) return k_frame[i].id;
    return "";
}

bool cn_freeze_step(cn_engine *e)
{
    if (e->ff_phase < 0) return false;
    static uint8_t resp[64];
    if (e->ff_phase == 0) {
        memset(&e->ff_tmp, 0, sizeof(e->ff_tmp));
        uint8_t req[3] = {0x02, 0x02, 0x00}; /* which code stored frame 0 */
        e->bus_tx++;
        int n = cn_isotp_request(&e->pf, &e->obd, req, 3, resp, sizeof(resp), 300, NULL);
        if (n >= 5 && resp[1] == 0x02 && (resp[3] | resp[4])) {
            e->bus_rx++;
            cn_dtc_format(resp[3], resp[4], e->ff_tmp.code);
            e->ff_phase = 1;
        } else {
            e->ff_phase = -1; /* no frame, or the car does not keep one */
        }
        return true;
    }
    int i = e->ff_phase - 1;
    if (i < CN_FRAME_PIDS) {
        uint8_t req[3] = {0x02, k_frame[i].pid, 0x00};
        e->bus_tx++;
        int n = cn_isotp_request(&e->pf, &e->obd, req, 3, resp, sizeof(resp), 300, NULL);
        if (n >= 3 + k_frame[i].bytes && resp[1] == k_frame[i].pid) {
            e->bus_rx++;
            double v = frame_decode(k_frame[i].pid, resp + 3);
            if (!isnan(v) && e->ff_tmp.n < CN_FRAME_PIDS) {
                e->ff_tmp.pid[e->ff_tmp.n] = k_frame[i].pid;
                e->ff_tmp.v[e->ff_tmp.n] = v;
                e->ff_tmp.n++;
            }
        }
        e->ff_phase++;
        return true;
    }
    lock(e);
    e->frame = e->ff_tmp;
    unlock(e);
    e->ff_phase = -1;
    if (e->frame.n) cn_log(e, 'i', "Read the conditions saved with %s", e->frame.code);
    return true;
}

void cn_json_frame(const cn_freeze *f, cn_jw *w)
{
    cn_jw_obj(w);
    for (int i = 0; i < f->n; i++) cn_jw_knum(w, frame_id(f->pid[i]), f->v[i], 1);
    cn_jw_end_obj(w);
}

/* ───────────── battery health ───────────── */

/* While the car is off the voltage is sampled several times a second into a short ring, because the
 * dip while the starter turns lasts about a second and is over before the car answers. */
void cn_battery_sample_off(cn_engine *e, float v, int64_t now)
{
    if (isnan(v)) return;
    e->bat_ring[e->bat_head] = v;
    e->bat_ring_ms[e->bat_head] = now;
    e->bat_head = (e->bat_head + 1) % 150;
    if (e->bat_n < 150) e->bat_n++;
}

/* Called when the car wakes. Finds the lowest voltage in the last 15 seconds (the start) and the
 * resting voltage a few seconds before it. Only a car that stood for 4 hours or more has a resting
 * voltage worth reporting; before that the battery still holds surface charge. */
void cn_battery_on_wake(cn_engine *e, int64_t now)
{
    int lo = -1;
    for (int k = 0; k < e->bat_n; k++) {
        int i = (e->bat_head - 1 - k + 150) % 150;
        if (now - e->bat_ring_ms[i] > 15000) break;
        if (lo < 0 || e->bat_ring[i] < e->bat_ring[lo]) lo = i;
    }
    if (lo < 0) return;
    /* the rest voltage: the highest reading in the 2 to 8 seconds before the dip */
    float rest = NAN;
    for (int k = 0; k < e->bat_n; k++) {
        int i = (e->bat_head - 1 - k + 150) % 150;
        int64_t before = e->bat_ring_ms[lo] - e->bat_ring_ms[i];
        if (before < 2000) continue;
        if (before > 8000) break;
        if (isnan(rest) || e->bat_ring[i] > rest) rest = e->bat_ring[i];
    }
    /* No start in the window yet (the ignition came on first): keep sampling; the engine start
     * calls this again. The figures from the last start stand until a new one is seen. */
    if (isnan(rest) || rest - e->bat_ring[lo] < 0.8f) return;
    e->bat_off_h = e->off_since_ms ? (float)((now - e->off_since_ms) / 3600000.0) : NAN;
    e->bat_crank_v = e->bat_ring[lo];
    e->bat_rest_v = e->bat_off_h >= 4.0f ? rest : NAN; /* before 4 hours the battery still holds surface charge */
    e->bat_n = 0;
}

/* ───────────── discovery ───────────── */

static bool hex_only(const char *t)
{
    if (!*t) return false;
    if (t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) t += 2;
    for (; *t; t++)
        if (!((*t >= '0' && *t <= '9') || (*t >= 'a' && *t <= 'f') || (*t >= 'A' && *t <= 'F'))) return false;
    return true;
}

bool cn_unit_lookup(cn_engine *e, const char *text, const char *rx_text, cn_addr *out, char *name, size_t name_len, char *why, size_t why_len)
{
    char t[40], rxs[40] = "";
    cn_strlcpy(t, text ? text : "", sizeof(t));
    cn_strlcpy(rxs, rx_text ? rx_text : "", sizeof(rxs));
    /* "714/77E" names both addresses at once */
    char *slash = strchr(t, '/');
    if (slash) {
        *slash = 0;
        if (!rxs[0]) cn_strlcpy(rxs, slash + 1, sizeof(rxs));
    }
    for (char *c = t; *c; c++)
        if (*c == ' ') memmove(c, c + 1, strlen(c));
    for (char *c = rxs; *c; c++)
        if (*c == ' ') memmove(c, c + 1, strlen(c));
    memset(out, 0, sizeof(*out));
    const cn_profile *p = e->profile;
    /* a unit of the profile in use, by its id: engine, trans, cluster */
    for (int i = 1; p && i < p->necus; i++) {
        const cn_ecu *c = &p->ecus[i];
        if (strcasecmp(c->id, t) != 0 || !c->tx) continue;
        out->tx = c->tx;
        out->rx = c->rx;
        out->ext = c->ext;
        out->ea = c->ea;
        out->ta = c->ta;
        if (c->ea) snprintf(name, name_len, "%s (%X/%02X)", c->name, (unsigned)c->tx, c->ta);
        else snprintf(name, name_len, "%s (%X)", c->name, (unsigned)c->tx);
        return true;
    }
    bool ok = false;
    uint32_t tx = hex_only(t) ? cn_parse_u32(t, 16, &ok) : 0;
    if (!ok || !tx || tx > 0x1FFFFFFF) {
        snprintf(why, why_len, "\"%s\" is neither a control unit of this profile nor an address in hex (like 7E0).", t);
        return false;
    }
    out->tx = tx;
    out->ext = tx > 0x7FF;
    if (rxs[0]) {
        bool rok = false;
        uint32_t rx = hex_only(rxs) ? cn_parse_u32(rxs, 16, &rok) : 0;
        if (!rok || !rx || rx > 0x1FFFFFFF) {
            snprintf(why, why_len, "\"%s\" is not an address in hex.", rxs);
            return false;
        }
        out->rx = rx;
    } else if (!out->ext && tx >= 0x7E0 && tx <= 0x7E7) {
        out->rx = tx + 8;
    } else if (out->ext && (tx & 0xFFFF00FFu) == 0x18DA00F1u) {
        out->rx = 0x18DAF100u | ((tx >> 8) & 0xFF);
    } else {
        /* where it answers from: the profile's unit at that address, a unit the vehicle report found, or
           found out on the first request */
        for (int i = 1; p && i < p->necus; i++)
            if (p->ecus[i].tx == tx && !p->ecus[i].ea) out->rx = p->ecus[i].rx;
        for (int i = 0; !out->rx && e->report && i < e->report->nunits; i++)
            if (e->report->units[i].tx == tx && !e->report->units[i].ea) out->rx = e->report->units[i].rx;
    }
    const char *known = NULL;
    for (int i = 1; p && i < p->necus; i++)
        if (p->ecus[i].tx == tx && !p->ecus[i].ea) known = p->ecus[i].name;
    if (known) snprintf(name, name_len, "%s (%X)", known, (unsigned)tx);
    else if (!out->ext && tx == 0x7E0) snprintf(name, name_len, "Engine (7E0)");
    else if (!out->ext && tx == 0x7E1) snprintf(name, name_len, "Transmission (7E1)");
    else snprintf(name, name_len, "The unit at %X", (unsigned)tx);
    return true;
}

const char *cn_discover_start(cn_engine *e, const cn_addr *unit, const char *name, uint16_t from, uint16_t to)
{
    cn_profile *p = e->profile;
    if (!p) return "No vehicle profile is loaded.";
    if (e->discover.running) return "A search is already running.";
    if (e->report && e->report->running) return "The vehicle test is running. Let it finish first.";
    if (e->vs != CN_VS_KOEO) return e->vs == CN_VS_RUN ? "Switch the engine off and leave the ignition on."
                                                         : "The car is not answering. Switch the ignition on (engine off).";
    if (to < from || to - from > 4095) return "Choose a range of at most 4096 identifiers (for example 1000 to 1FFF).";
    if (unit->ea && !unit->rx) return "That unit needs its reply address.";
    if (!unit->rx && (unit->ext || (e->pf.request && !e->pf.elm))) return "Give the address the unit answers from too (Reply from).";
    if (!e->discover.found) e->discover.found = calloc(CN_DISCOVER_MAX, sizeof(cn_found));
    if (!e->discover.found) return "Not enough memory.";
    lock(e);
    e->discover.running = true;
    e->discover.done = false;
    e->discover.addr = *unit;
    cn_strlcpy(e->discover.unit, name ? name : "", sizeof(e->discover.unit));
    e->discover.from = from;
    e->discover.to = to;
    e->discover.cur = from;
    e->discover.nfound = 0;
    e->discover.refused = e->discover.timeouts = 0;
    e->discover.stopped[0] = 0;
    e->discover.started_ms = now_ms(e);
    unlock(e);
    cn_log(e, 'i', "Asking %s which identifiers %04X to %04X it answers", e->discover.unit, from, to);
    return NULL;
}

static void discover_end(cn_engine *e, const char *why)
{
    cn_discover *d = &e->discover;
    lock(e);
    if (why) cn_strlcpy(d->stopped, why, sizeof(d->stopped));
    d->running = false;
    d->done = true;
    int nfound = d->nfound;
    unlock(e);
    cn_log(e, 'i', "Search %s: %d identifiers answered", why ? "stopped" : "finished", nfound);
}

bool cn_discover_step(cn_engine *e)
{
    cn_discover *d = &e->discover;
    if (!d->running) return false;
    if (e->vs != CN_VS_KOEO) {
        discover_end(e, e->vs == CN_VS_RUN ? "the engine was started" : "the car stopped answering");
        return false;
    }
    static uint8_t resp[CN_ISOTP_MAX];
    uint8_t req[3] = {0x22, (uint8_t)(d->cur >> 8), (uint8_t)d->cur};
    int n;
    if (!d->addr.rx) {
        /* the reply address is not known yet: the first answer from any diagnostic address tells it */
        uint32_t from = 0;
        n = cn_request_any(e, &d->addr, req, 3, resp, sizeof(resp), 150, &from);
        if (from) {
            lock(e);
            d->addr.rx = from;
            snprintf(d->unit + strlen(d->unit), sizeof(d->unit) - strlen(d->unit), ", answers from %X", (unsigned)from);
            unlock(e);
        } else if (d->cur - d->from >= 15) {
            discover_end(e, "nothing answered at that address");
            return true;
        }
    } else {
        e->bus_tx++;
        n = cn_isotp_request(&e->pf, &d->addr, req, 3, resp, sizeof(resp), 120, NULL);
    }
    lock(e);
    if (n >= 3 && resp[0] == 0x62 && resp[1] == req[1] && resp[2] == req[2]) {
        e->bus_rx++;
        e->last_response_ms = now_ms(e);
        if (d->nfound < CN_DISCOVER_MAX) {
            cn_found *f = &d->found[d->nfound++];
            f->did = d->cur;
            f->len = (uint8_t)(n - 3 > 255 ? 255 : n - 3);
            memcpy(f->data, resp + 3, (size_t)(n - 3 < 24 ? n - 3 : 24));
        }
    } else if (CN_IS_NRC(n)) {
        e->last_response_ms = now_ms(e); /* a refusal proves the unit is awake */
        d->refused++;
    } else if (n == CN_ERR_TIMEOUT) {
        d->timeouts++;
    }
    bool full = d->nfound >= CN_DISCOVER_MAX, end = d->cur >= d->to;
    if (!end && !full) d->cur++;
    unlock(e);
    if (full) discover_end(e, "stopped: the list is full");
    else if (end) discover_end(e, NULL);
    return true;
}
