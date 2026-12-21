/* Diagnostic helpers: read-only service allow-list, trouble codes, bit extraction.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "canary/core.h"

#include <stdlib.h>
#include <string.h>

/* CANary only ever reads. Anything that could change state in the vehicle
 * (clear codes, sessions, security access, actuator tests, writes, resets)
 * is refused here, below every other layer, so no profile or API call can
 * put it on the bus. */
bool cn_diag_sid_allowed(uint8_t sid)
{
    switch (sid) {
    case 0x01: /* current data */
    case 0x02: /* freeze frame */
    case 0x03: /* stored trouble codes */
    case 0x06: /* on-board monitor results */
    case 0x07: /* pending trouble codes */
    case 0x09: /* vehicle information */
    case 0x0A: /* permanent trouble codes */
    case 0x19: /* UDS read DTC information */
    case 0x22: /* UDS read data by identifier */
        return true;
    default:
        return false;
    }
}

void cn_dtc_format(uint8_t hi, uint8_t lo, char out[8])
{
    static const char letters[] = "PCBU";
    static const char hex[] = "0123456789ABCDEF";
    out[0] = letters[hi >> 6];
    out[1] = (char)('0' + ((hi >> 4) & 3));
    out[2] = hex[hi & 0x0F];
    out[3] = hex[lo >> 4];
    out[4] = hex[lo & 0x0F];
    out[5] = 0;
}

int cn_dtc_parse_obd(const uint8_t *resp, int len, uint8_t kind, uint32_t src, cn_dtc *out, int max)
{
    if (len < 2) return 0;
    int declared = resp[1];
    int avail = (len - 2) / 2;
    if (declared < avail) avail = declared;
    int n = 0;
    for (int i = 0; i < avail && n < max; i++) {
        uint8_t hi = resp[2 + i * 2], lo = resp[3 + i * 2];
        if (!hi && !lo) continue;
        if (hi == 0xFF && lo == 0xFF) continue; /* filler, not a code (it would read U3FFF) */
        memset(&out[n], 0, sizeof(out[n]));
        cn_dtc_format(hi, lo, out[n].code);
        out[n].kind = kind;
        out[n].ecu = 0xFF;
        out[n].src = src;
        n++;
    }
    return n;
}

int cn_dtc_parse_uds(const uint8_t *resp, int len, uint32_t src, uint8_t ecu, cn_dtc *out, int max)
{
    if (len < 3 || resp[0] != 0x59) return 0;
    int n = 0;
    for (int i = 3; i + 3 < len && n < max; i += 4) {
        uint8_t hi = resp[i], mid = resp[i + 1], ftb = resp[i + 2], st = resp[i + 3];
        if (!hi && !mid && !ftb) continue;
        /* FFFFxx is no trouble code: a 2018 Tiguan's instrument cluster reports one on every drive
           ("U3FFF"), with the check-engine light off and nothing in the engine's own list */
        if (hi == 0xFF && mid == 0xFF) continue;
        memset(&out[n], 0, sizeof(out[n]));
        cn_dtc_format(hi, mid, out[n].code);
        out[n].ftb = ftb;
        out[n].status = st;
        /* bit 3 confirmed, bit 2 pending */
        out[n].kind = (st & 0x08) ? CN_DTC_STORED : CN_DTC_PENDING;
        out[n].ecu = ecu;
        out[n].src = src;
        n++;
    }
    return n;
}

/* Control units answer "no value right now" with all bits set (0xFF, 0xFFFF, ...), or for a signed
 * figure with its largest or smallest number. Read through a profile's scaling those become 3276.7 °C,
 * 655.35 % or 65535 Nm, so readings of a byte or more drop them. A flag or a few bits keeps every value. */
bool cn_raw_unavailable(double raw, int nbits, bool sign)
{
    if (nbits < 8 || nbits > 32) return false;
    if (!sign) return raw == (double)((1ull << nbits) - 1);
    return raw == (double)((1ll << (nbits - 1)) - 1) || raw == -(double)(1ll << (nbits - 1));
}

bool cn_extract_bits(const uint8_t *data, int data_len, int bit, int nbits, bool sign, bool lsb, double *out)
{
    if (nbits < 1 || nbits > 64 || bit < 0) return false;
    if (bit + nbits > data_len * 8) return false;
    uint64_t v = 0;
    if (lsb && (bit % 8) == 0 && (nbits % 8) == 0) {
        int first = bit / 8, bytes = nbits / 8;
        for (int i = bytes - 1; i >= 0; i--) v = (v << 8) | data[first + i];
    } else {
        for (int i = 0; i < nbits; i++) {
            int b = bit + i;
            v = (v << 1) | ((data[b / 8] >> (7 - (b % 8))) & 1u);
        }
    }
    if (sign && nbits < 64 && (v & (1ull << (nbits - 1)))) {
        int64_t sv = (int64_t)(v | ~((1ull << nbits) - 1));
        *out = (double)sv;
    } else if (sign) {
        *out = (double)(int64_t)v;
    } else {
        *out = (double)v;
    }
    return true;
}

/* ───────────── the one write: clearing trouble codes ─────────────
 *
 * Adam approved one exception to "only reads" (2026-12-16): clearing the stored emissions trouble
 * codes, from the Glovebox phone app only, with the ignition on and the engine off, after the person
 * confirmed. It is OBD service 04 to the functional address and nothing else; manufacturer codes in
 * other control units are not touched. The request is built in cn_isotp_clear_codes, not passed
 * through the allow-list above, which stays as it is. */
int cn_clear_codes(cn_engine *e, char *why, size_t why_len, cn_buf *cleared)
{
    if (e->pf.lock) e->pf.lock(e->pf.ctx);
    bool koeo = e->vs == CN_VS_KOEO;
    cn_jw w;
    cn_jw_init(&w, cleared);
    cn_jw_arr(&w);
    char list[160] = "";
    for (int i = 0; i < e->ndtcs; i++) {
        if (e->dtcs[i].kind == CN_DTC_PERMANENT) continue;
        cn_jw_str(&w, e->dtcs[i].code);
        if (strlen(list) + 10 < sizeof(list)) {
            if (list[0]) strcat(list, " ");
            strcat(list, e->dtcs[i].code);
        }
    }
    cn_jw_end_arr(&w);
    if (e->pf.unlock) e->pf.unlock(e->pf.ctx);
    if (!koeo) {
        cn_strlcpy(why, "Turn the ignition on with the engine off first.", why_len);
        return -1;
    }
    int ok = cn_isotp_clear_codes(&e->pf, 1500);
    if (ok <= 0) {
        cn_strlcpy(why, ok == 0 ? "The engine computer did not accept it. Some cars only clear with the engine off and the ignition on for a few seconds."
                                : "The car did not answer.", why_len);
        cn_log(e, 'w', "clearing trouble codes failed (%d)", ok);
        return -1;
    }
    cn_log(e, 'w', "trouble codes cleared from the phone app: %s", list[0] ? list : "none were stored");
    if (e->pf.lock) e->pf.lock(e->pf.ctx);
    e->codes_cleared_wall = e->pf.wall_s(e->pf.ctx);
    if (e->trip.active) {
        cn_buf ev;
        cn_buf_init(&ev);
        cn_buf_puts(&ev, "{\"codes\":");
        cn_buf_put(&ev, cleared->p ? cleared->p : "[]", cleared->len);
        cn_buf_puts(&ev, "}");
        char *json = cn_buf_take(&ev);
        if (json) cn_trip_event(e, "codes_cleared", json);
        free(json);
    }
    e->dtc_phase = 0; /* read them again, to show what is left */
    if (e->pf.unlock) e->pf.unlock(e->pf.ctx);
    return 0;
}
