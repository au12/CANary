/* OBD dongles with an ELM327 command set: Veepeak, vLinker, OBDLink and the many clones.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * One driver for every way a dongle can be connected (the app gives it a byte pipe) and for every bus
 * an ELM327 knows: CAN with 11- and 29-bit identifiers, and the older J1850, ISO 9141 and KWP2000.
 * What a dongle cannot do is found out by asking it and seeing it refuse, never by its version number:
 * clones answer "ELM327 v1.5" or "v2.1" whatever they implement.
 *
 * It sends only: AT commands that set up the dongle itself, and the requests the engine hands it after
 * its own read-only check. Speed comes from three things: sending only the set-up that changes, saying
 * how many frames a reply has (so the dongle does not wait for more), and staying on one control unit.
 */
#include "canary/core.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define ST_SHORT 0x19 /* 100 ms: addresses that mostly do not answer */
#define ST_USUAL 0x32 /* 200 ms, the ELM327's own default */
#define ST_LONG 0xFF  /* about a second */
#define SEARCH_MS 20000

static int64_t ms_now(cn_elm *d) { return d->io.mono_ms(d->io.ctx); }

bool cn_elm_is_can(int p) { return p >= CN_ELM_CAN11_500 && p <= CN_ELM_CAN29_250; }
bool cn_elm_is_29bit(int p) { return p == CN_ELM_CAN29_500 || p == CN_ELM_CAN29_250; }
int cn_elm_bitrate(int p) { return !cn_elm_is_can(p) ? 0 : p <= CN_ELM_CAN29_500 ? 500000 : 250000; }

const char *cn_elm_proto_name(int p)
{
    static const char *const n[] = {"not known", "SAE J1850 PWM", "SAE J1850 VPW", "ISO 9141-2", "ISO 14230-4 KWP (slow start)",
                                    "ISO 14230-4 KWP (fast start)", "CAN 500 kbit/s, 11-bit", "CAN 500 kbit/s, 29-bit",
                                    "CAN 250 kbit/s, 11-bit", "CAN 250 kbit/s, 29-bit"};
    return p >= 0 && p <= CN_ELM_CAN29_250 ? n[p] : "another protocol";
}

void cn_elm_init(cn_elm *d, const cn_serial *io)
{
    memset(d, 0, sizeof(*d));
    d->io = *io;
    d->vbat = NAN;
    cn_elm_forget_setup(d);
}

void cn_elm_forget_setup(cn_elm *d)
{
    d->sh[0] = d->cp[0] = d->filt[0] = d->fcsh[0] = d->fcsd[0] = 0;
    cn_strlcpy(d->cea, "?", sizeof(d->cea));
    d->fcsm = d->st = d->sp = -1;
    d->sh_default = false;
}

void cn_elm_connected(cn_elm *d)
{
    d->started = false;
    d->bus_ok = false;
    d->bus_fails = 0;
    d->last_search_ms = 0;
    d->vbat = NAN;
    d->vbat_ms = 0;
    d->paced = 0; /* its pace is measured anew: the connection makes most of it */
    cn_elm_forget_setup(d);
}

/* ───────────── one command ───────────── */

/* A dongle that is busy stops at any character and gives its prompt back. A space is safe when it is not:
 * a bare return would repeat the last command. */
static void resync(cn_elm *d)
{
    char tmp[64];
    if (d->io.write(d->io.ctx, " ", 1) < 0) return;
    int64_t until = ms_now(d) + 600;
    while (ms_now(d) < until) {
        int n = d->io.read(d->io.ctx, tmp, sizeof(tmp), 100);
        if (n < 0) return;
        if (memchr(tmp, '>', (size_t)n)) return;
    }
}

int cn_elm_cmd(cn_elm *d, const char *cmd, int timeout_ms)
{
    char line[80], tmp[256];
    d->len = 0;
    d->buf[0] = 0;
    d->last_ms = 0;
    int n = snprintf(line, sizeof(line), "%s\r", cmd);
    if (n <= 1 || n >= (int)sizeof(line)) return CN_ERR_PROTO;
    for (int i = 0; i < 32; i++) { /* leftovers of an answer that came too late */
        int k = d->io.read(d->io.ctx, tmp, sizeof(tmp), 0);
        if (k < 0) return CN_ERR_BUS;
        if (k == 0) break;
    }
    int64_t t0 = ms_now(d);
    if (d->io.write(d->io.ctx, line, n) < 0) return CN_ERR_BUS;
    bool prompt = false;
    int rc = 0;
    while (!prompt) {
        int left = (int)(timeout_ms - (ms_now(d) - t0));
        if (left <= 0) {
            rc = CN_ERR_TIMEOUT;
            break;
        }
        int k = d->io.read(d->io.ctx, tmp, sizeof(tmp), left);
        if (k < 0) {
            rc = CN_ERR_BUS;
            break;
        }
        for (int i = 0; i < k && !prompt; i++) {
            char c = tmp[i];
            if (c == '>') {
                prompt = true;
            } else if (c == '\r' || c == '\n') {
                if (d->len && d->buf[d->len - 1] != '\n' && d->len < CN_ELM_BUF - 1) d->buf[d->len++] = '\n';
            } else if (c >= 0x20 && c < 0x7F && d->len < CN_ELM_BUF - 1) { /* some send zeros and worse in between */
                d->buf[d->len++] = c;
            }
        }
    }
    while (d->len && (d->buf[d->len - 1] == '\n' || d->buf[d->len - 1] == ' ')) d->len--;
    d->buf[d->len] = 0;
    /* the command itself, echoed back until ATE0 has been understood */
    size_t cl = strlen(cmd);
    if (cl && !strncasecmp(d->buf, cmd, cl) && (d->buf[cl] == '\n' || !d->buf[cl])) {
        size_t skip = cl + (d->buf[cl] == '\n');
        memmove(d->buf, d->buf + skip, (size_t)d->len - skip + 1);
        d->len -= (int)skip;
    }
    d->last_ms = (int)(ms_now(d) - t0);
    if (d->tap) d->tap(d->tap_ctx, cmd, rc == CN_ERR_BUS ? "(connection gone)" : rc ? "(no answer)" : d->buf, d->last_ms);
    if (rc == CN_ERR_TIMEOUT) {
        d->timeouts++;
        resync(d);
        cn_elm_forget_setup(d); /* it may have started over by itself */
    }
    if (rc == CN_ERR_BUS) d->started = false;
    return rc ? rc : d->len;
}

const char *cn_elm_error(const char *text)
{
    static const char *const words[] = {"UNABLE TO CONNECT", "NO DATA", "CAN ERROR", "BUS ERROR", "BUS BUSY", "FB ERROR", "DATA ERROR",
                                        "BUFFER FULL", "STOPPED", "LV RESET", "ACT ALERT", "LP ALERT", "ERR", "ERROR", "?"};
    for (const char *line = text; *line;) {
        const char *end = strchr(line, '\n');
        size_t len = end ? (size_t)(end - line) : strlen(line);
        while (len && *line == ' ') line++, len--;
        for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
            size_t w = strlen(words[i]);
            if (len >= w && !strncmp(line, words[i], w)) return words[i];
            /* "BUS INIT: ...ERROR", "SEARCHING...UNABLE TO CONNECT", glued to what was being done */
            if (w > 4 && len > w && !strncmp(line + len - w, words[i], w) && !isxdigit((unsigned char)line[0])) return words[i];
            if (w > 4 && len > w && (!strncmp(line, "SEARCH", 6) || !strncmp(line, "BUS INIT", 8)))
                for (size_t k = 0; k + w <= len; k++)
                    if (!strncmp(line + k, words[i], w)) return words[i];
        }
        if (!end) break;
        line = end + 1;
    }
    return NULL;
}

/* A setting for the dongle itself. 1 = accepted, 0 = it does not know it, CN_ERR_*. */
static int set(cn_elm *d, const char *cmd)
{
    int n = cn_elm_cmd(d, cmd, 2500);
    if (n < 0) return n;
    return strstr(d->buf, "OK") ? 1 : 0;
}

static int set_text(cn_elm *d, const char *prefix, char *cur, size_t cap, const char *want)
{
    if (!strcmp(cur, want)) return 1;
    char cmd[48];
    snprintf(cmd, sizeof(cmd), "%s%s", prefix, want);
    int rc = set(d, cmd);
    if (rc == 1) cn_strlcpy(cur, want, cap);
    return rc;
}

static int set_num(cn_elm *d, const char *fmt, int *cur, int want)
{
    if (*cur == want) return 1;
    char cmd[24];
    snprintf(cmd, sizeof(cmd), fmt, want);
    int rc = set(d, cmd);
    if (rc == 1) *cur = want;
    return rc;
}

/* ───────────── getting to know the dongle ───────────── */

static void first_line(char *out, size_t n, const char *text)
{
    size_t o = 0;
    while (*text == ' ' || *text == '\n') text++;
    for (; *text && *text != '\n' && o + 1 < n; text++) out[o++] = *text;
    while (o && out[o - 1] == ' ') o--;
    out[o] = 0;
}

static int base_setup(cn_elm *d)
{
    /* echo, linefeeds and spaces off, headers on, adaptive timing, and the dongle doing the CAN framing */
    static const char *const cmds[] = {"ATE0", "ATL0", "ATS0", "ATH1", "ATAT1", "ATCAF1"};
    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        int rc = set(d, cmds[i]);
        if (rc == CN_ERR_BUS) return rc;
        if (rc == CN_ERR_TIMEOUT && i == 0) return rc;
        /* a refusal is lived with: answers are read with or without spaces, and headers are checked below */
    }
    return 0;
}

int cn_elm_start(cn_elm *d)
{
    if (d->started) return 0;
    int n = cn_elm_cmd(d, "ATZ", 6000);
    if (n == CN_ERR_BUS) return n;
    if (n <= 0 || !strstr(d->buf, "ELM")) {
        /* some answer nothing to a reset, some need a moment after it, and a few are still busy from before */
        n = cn_elm_cmd(d, "ATI", 2500);
        if (n == CN_ERR_BUS) return n;
        if (n <= 0 || cn_elm_error(d->buf)) n = cn_elm_cmd(d, "ATI", 2500);
        if (n < 0) return n;
        if (n == 0) return CN_ERR_PROTO;
    }
    cn_elm_forget_setup(d);
    int rc = base_setup(d);
    if (rc) return rc;
    if (cn_elm_cmd(d, "ATI", 2500) > 0 && !cn_elm_error(d->buf)) first_line(d->id, sizeof(d->id), d->buf);
    if (cn_elm_cmd(d, "AT@1", 2500) > 0 && !cn_elm_error(d->buf)) first_line(d->device, sizeof(d->device), d->buf);
    d->stn[0] = 0;
    if (cn_elm_cmd(d, "STI", 2500) > 0 && !cn_elm_error(d->buf)) first_line(d->stn, sizeof(d->stn), d->buf);
    d->sh_default = true; /* straight after a reset */
    cn_strlcpy(d->cea, "", sizeof(d->cea));
    d->fcsm = 0;
    d->started = true;
    return 0;
}

void cn_elm_release(cn_elm *d)
{
    if (d->started && d->st != -1 && d->st != 0x96) set_num(d, "ATST%02X", &d->st, 0x96);
}

float cn_elm_voltage(cn_elm *d, int max_age_ms)
{
    int64_t now = ms_now(d);
    if (d->no_volt) return NAN;
    if (d->vbat_ms && now - d->vbat_ms < max_age_ms) return d->vbat;
    if (cn_elm_start(d) != 0) return NAN;
    d->vbat = NAN;
    d->vbat_ms = ms_now(d);
    if (cn_elm_cmd(d, "ATRV", 2500) <= 0) return NAN;
    if (!isdigit((unsigned char)d->buf[0])) {
        d->no_volt = true;
        return NAN;
    }
    float v = (float)atof(d->buf);
    if (v > 3 && v < 40) d->vbat = v; /* 0.0V: it has no divider to measure with */
    return d->vbat;
}

/* ───────────── the car's bus ───────────── */

/* Back to the headers each protocol starts with; there is no command for just that. */
static int default_headers(cn_elm *d)
{
    if (d->sh_default) return 0;
    int rc = set(d, "ATD");
    if (rc == CN_ERR_BUS) return rc;
    cn_elm_forget_setup(d);
    rc = base_setup(d);
    if (rc) return rc;
    d->sh_default = true;
    return 0;
}

/* Asks which standard readings the car has. 1 = someone answered. */
static int probe(cn_elm *d, int timeout_ms)
{
    int n = cn_elm_cmd(d, "0100", timeout_ms);
    if (n < 0) return n;
    return n > 0 && !cn_elm_error(d->buf) && strstr(d->buf, "41") ? 1 : 0;
}

int cn_elm_find_bus(cn_elm *d)
{
    int rc = cn_elm_start(d);
    if (rc) return rc;
    rc = default_headers(d);
    if (rc) return rc;
    d->last_search_ms = ms_now(d);
    if (d->proto) {
        rc = set_num(d, "ATSP%X", &d->sp, d->proto);
        if (rc < 0) return rc;
        rc = probe(d, cn_elm_is_can(d->proto) ? 3000 : 12000);
        if (rc == 1) {
            d->bus_ok = true;
            d->bus_fails = 0;
            return d->proto;
        }
        if (rc == CN_ERR_BUS) return rc;
        /* this car's bus is known and nobody is on it: asleep. Only now and then is it worth asking whether the
         * dongle has moved to another car, because that search speaks on every bus there is. */
        if (++d->bus_fails % 4 != 2) {
            d->bus_ok = false;
            return 0;
        }
    }
    rc = set(d, "ATSP0");
    if (rc < 0) return rc;
    d->sp = -1;
    rc = probe(d, SEARCH_MS);
    if (rc != 1) {
        d->bus_ok = false;
        if (!d->proto) d->bus_fails++;
        return rc < 0 && rc != CN_ERR_TIMEOUT ? rc : 0;
    }
    int n = cn_elm_cmd(d, "ATDPN", 2500);
    if (n < 0) return n;
    const char *p = d->buf;
    if (*p == 'A' && isxdigit((unsigned char)p[1])) p++; /* "A6": found by itself */
    int proto = isxdigit((unsigned char)*p) ? (int)strtol((char[]){*p, 0}, NULL, 16) : 0;
    if (proto < 1 || proto > CN_ELM_CAN29_250) proto = CN_ELM_CAN11_500; /* a clone that does not say: by far the likeliest */
    if (d->proto != proto) {
        memset(d->known, 0, sizeof(d->known));
        d->obd_phys = 0;
    }
    d->proto = proto;
    d->bus_ok = true;
    d->bus_fails = 0;
    rc = set_num(d, "ATSP%X", &d->sp, proto); /* no more searching in the middle of a drive */
    return rc < 0 ? rc : proto;
}

/* ───────────── reading answers ───────────── */

typedef struct {
    uint32_t id;
    int need, got, seq;
    bool active, bad;
    cn_isotp_msg *m;
} asm_t;

static int hexv(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }

/* The hexadecimal digits of a line without its spaces; -1 when it is something else. */
static int line_digits(const char *s, size_t len, char *out, int cap)
{
    int n = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] == ' ') continue;
        if (s[i] == '<') break; /* "<RX ERROR", "<DATA ERROR" behind a frame */
        if (hexv(s[i]) < 0 || n >= cap) return -1;
        out[n++] = s[i];
    }
    return n;
}

static bool wanted(const cn_addr *a, uint32_t id, bool ext)
{
    if (a->rx) return id == a->rx;
    if (ext) return (id & 0xFFFFFF00u) == 0x18DAF100u;
    return a->tx == 0x7DF ? id >= 0x7E8 && id <= 0x7EF : id >= 0x600 && id != a->tx;
}

static int parse_can(const char *text, bool ext, const cn_addr *a, cn_isotp_msg *out, int max, int *lines)
{
    asm_t slot[8];
    memset(slot, 0, sizeof(slot));
    int count = 0;
    const int idn = ext ? 8 : 3, lead = a->ea ? 1 : 0;
    for (const char *line = text; *line;) {
        const char *end = strchr(line, '\n');
        size_t len = end ? (size_t)(end - line) : strlen(line);
        char h[40];
        int n = line_digits(line, len, h, (int)sizeof(h));
        line += len + (end ? 1 : 0);
        if (n < idn + 4 || (n - idn) % 2) continue;
        uint32_t id = 0;
        for (int i = 0; i < idn; i++) id = id << 4 | (uint32_t)hexv(h[i]);
        if (!wanted(a, id, ext)) continue;
        uint8_t d[12];
        int dn = 0;
        for (int i = idn; i + 1 < n && dn < 8; i += 2) d[dn++] = (uint8_t)(hexv(h[i]) << 4 | hexv(h[i + 1]));
        (*lines)++;
        if (lead && d[0] != CN_TESTER_ADDRESS) continue;
        const uint8_t *p = d + lead;
        int room = dn - lead;
        if (room < 2) continue;
        int kind = p[0] >> 4;
        if (kind == 0) {
            int k = p[0] & 0x0F;
            if (k < 1 || k > room - 1 || count >= max) continue;
            out[count].id = id;
            out[count].len = k;
            memcpy(out[count].data, p + 1, (size_t)k);
            count++;
            continue;
        }
        asm_t *s = NULL;
        for (int i = 0; i < 8 && !s; i++)
            if (slot[i].active && slot[i].id == id) s = &slot[i];
        if (kind == 1) {
            for (int i = 0; i < 8 && !s; i++)
                if (!slot[i].active) s = &slot[i];
            int total = (p[0] & 0x0F) << 8 | p[1];
            if (!s || total < 7 - lead || total > CN_ISOTP_MAX || count >= max) continue;
            /* messages under construction sit behind the finished ones, so the array stays dense */
            memset(s, 0, sizeof(*s));
            s->active = true;
            s->id = id;
            s->need = total;
            s->m = calloc(1, sizeof(*s->m));
            if (!s->m) {
                s->active = false;
                continue;
            }
            s->m->id = id;
            s->m->len = total;
            s->got = room - 2 < total ? room - 2 : total;
            memcpy(s->m->data, p + 2, (size_t)s->got);
            s->seq = 1;
        } else if (kind == 2 && s && !s->bad) {
            if ((p[0] & 0x0F) != (s->seq & 0x0F)) {
                s->bad = true; /* a frame was lost on the way: half an answer is no answer */
                continue;
            }
            s->seq++;
            int k = room - 1;
            if (k > s->need - s->got) k = s->need - s->got;
            memcpy(s->m->data + s->got, p + 1, (size_t)k);
            s->got += k;
        }
        if (s && s->active && !s->bad && s->got >= s->need && count < max) {
            memcpy(&out[count++], s->m, sizeof(*s->m));
            free(s->m);
            s->m = NULL;
            s->active = false;
        }
    }
    for (int i = 0; i < 8; i++) free(slot[i].m);
    return count;
}

/* The older buses: three header bytes, the data, a checksum. What CAN puts into one long message comes as
 * several short ones here; they are put together into the CAN form, which is all the engine knows. */
static int parse_old(const char *text, const uint8_t *req, cn_isotp_msg *out, int max, int *lines)
{
    int count = 0;
    for (const char *line = text; *line;) {
        const char *end = strchr(line, '\n');
        size_t len = end ? (size_t)(end - line) : strlen(line);
        char h[80];
        int n = line_digits(line, len, h, (int)sizeof(h));
        line += len + (end ? 1 : 0);
        if (n < 12 || n % 2) continue;
        uint8_t d[40];
        int dn = 0;
        for (int i = 0; i + 1 < n; i += 2) d[dn++] = (uint8_t)(hexv(h[i]) << 4 | hexv(h[i + 1]));
        (*lines)++;
        const uint8_t *p = d + 3;
        int k = dn - 4;
        uint8_t src = d[2];
        uint32_t id = src == 0x10 || src == 0x11 || src == 0x12 || src == 0x01 ? 0x7E8 : src == 0x18 || src == 0x1A ? 0x7E9 : 0x7EA;
        if (k < 1 || (p[0] != req[0] + 0x40 && p[0] != 0x7F)) continue;
        cn_isotp_msg *m = NULL;
        for (int i = 0; i < count && !m; i++)
            if (out[i].id == id && out[i].data[0] == p[0]) m = &out[i];
        bool codes = p[0] == 0x43 || p[0] == 0x47 || p[0] == 0x4A, info = p[0] == 0x49 && k >= 3 && (p[1] & 0x1F);
        if (m && !codes && !info) continue; /* the same reading twice: the first one counts */
        if (!m) {
            if (count >= max) continue;
            m = &out[count++];
            m->id = id;
            m->len = 0;
            m->data[m->len++] = p[0];
            if (codes) m->data[m->len++] = 0; /* how many codes follow, as on CAN */
            if (info) {
                m->data[m->len++] = p[1];
                m->data[m->len++] = 1;
            }
        }
        if (codes) {
            for (int i = 1; i + 1 < k; i += 2) {
                if (!p[i] && !p[i + 1]) continue; /* filled up with zeros */
                if (m->len + 2 > CN_ISOTP_MAX || m->data[1] == 255) break;
                m->data[m->len++] = p[i];
                m->data[m->len++] = p[i + 1];
                m->data[1]++;
            }
        } else if (info) {
            for (int i = 3; i < k && m->len < CN_ISOTP_MAX; i++)
                if (p[i] || m->len > 3) m->data[m->len++] = p[i]; /* a VIN is led by zeros to fill the first message */
        } else {
            int from = 1;
            if (p[0] == 0x49) { /* the list of what service 09 has: without the message count CAN does not send */
                m->data[m->len++] = p[1];
                from = 3;
            }
            for (int i = from; i < k && m->len < CN_ISOTP_MAX; i++) m->data[m->len++] = p[i];
        }
    }
    return count;
}

int cn_elm_parse(const char *text, int proto, const cn_addr *a, const uint8_t *req, cn_isotp_msg *out, int max, int *lines)
{
    int dummy = 0;
    if (!lines) lines = &dummy;
    *lines = 0;
    return cn_elm_is_can(proto) ? parse_can(text, cn_elm_is_29bit(proto), a, out, max, lines) : parse_old(text, req, out, max, lines);
}

/* ───────────── requests ───────────── */

static bool functional(const cn_addr *a) { return a->ext ? a->tx == 0x18DB33F1u : a->tx == 0x7DF; }

/* Sets the dongle up for one control unit. 0 = ready, else CN_ERR_*; CN_ERR_PROTO when it cannot address it. */
static int address(cn_elm *d, const cn_addr *a)
{
    char v[24];
    int rc;
#define NEED(call) \
    do { \
        rc = (call); \
        if (rc < 0) return rc; \
        if (rc == 0) return CN_ERR_PROTO; \
    } while (0)
    if (a->ext) {
        snprintf(v, sizeof(v), "%02X", (unsigned)(a->tx >> 24) & 0x1F);
        if (strcmp(d->cp, v) != 0) {
            rc = set_text(d, "ATCP", d->cp, sizeof(d->cp), v);
            if (rc < 0) return rc;
            if (rc == 0 && strcmp(v, "18") != 0) return CN_ERR_PROTO; /* 18 is what it starts with anyway */
            cn_strlcpy(d->cp, v, sizeof(d->cp));
        }
        snprintf(v, sizeof(v), "%06X", (unsigned)a->tx & 0xFFFFFF);
    } else {
        snprintf(v, sizeof(v), "%03X", (unsigned)a->tx);
    }
    if (strcmp(d->sh, v) != 0) {
        d->sh_default = false;
        NEED(set_text(d, "ATSH", d->sh, sizeof(d->sh), v));
    }
    /* which replies it lets through */
    if (a->rx)
        snprintf(v, sizeof(v), a->ext ? "%08X" : "%03X", (unsigned)a->rx);
    else
        cn_strlcpy(v, functional(a) ? "auto" : "any", sizeof(v));
    if (strcmp(d->filt, v) != 0) {
        if (a->rx) {
            char cmd[32];
            snprintf(cmd, sizeof(cmd), "ATCRA%s", v);
            NEED(set(d, cmd));
        } else if (functional(a)) {
            rc = set(d, "ATAR");
            if (rc < 0) return rc;
        } else {
            if (d->no_filter) return CN_ERR_PROTO;
            rc = set(d, a->ext ? "ATCF18DAF100" : "ATCF600");
            if (rc < 0) return rc;
            if (rc == 1) rc = set(d, a->ext ? "ATCM1FFFFF00" : "ATCM600");
            if (rc < 0) return rc;
            if (rc == 0) {
                d->no_filter = true;
                return CN_ERR_PROTO;
            }
        }
        cn_strlcpy(d->filt, v, sizeof(d->filt));
    }
    /* BMW's extra address byte */
    if (a->ea)
        snprintf(v, sizeof(v), "%02X", a->ta);
    else
        v[0] = 0;
    if (strcmp(d->cea, v) != 0) {
        if (a->ea && d->no_cea) return CN_ERR_PROTO;
        char cmd[32];
        snprintf(cmd, sizeof(cmd), "ATCEA%s", v);
        rc = set(d, cmd);
        if (rc < 0) return rc;
        if (rc == 0) d->no_cea = true;
        if (rc == 0 && a->ea) return CN_ERR_PROTO;
        cn_strlcpy(d->cea, v, sizeof(d->cea));
    }
    /* Who may send the rest of a long answer: the dongle knows by itself for the standard addresses only. */
    bool own = !a->ext && !functional(a) && (a->ea || a->tx < 0x7E0 || a->tx > 0x7E7);
    if (own && !d->no_fc) {
        char fcsh[12], fcsd[12];
        snprintf(fcsh, sizeof(fcsh), "%03X", (unsigned)a->tx);
        if (a->ea)
            snprintf(fcsd, sizeof(fcsd), "%02X300000", a->ta);
        else
            cn_strlcpy(fcsd, "300000", sizeof(fcsd));
        rc = set_text(d, "ATFCSH", d->fcsh, sizeof(d->fcsh), fcsh);
        if (rc == 1) rc = set_text(d, "ATFCSD", d->fcsd, sizeof(d->fcsd), fcsd);
        if (rc == 1) rc = set_num(d, "ATFCSM%d", &d->fcsm, 1);
        if (rc < 0) return rc;
        if (rc == 0) {
            d->no_fc = true; /* short answers still work */
            if (a->ea) return CN_ERR_PROTO;
        }
    } else if (!own && d->fcsm != 0 && !d->no_fc) {
        rc = set_num(d, "ATFCSM%d", &d->fcsm, 0);
        if (rc < 0) return rc;
        if (rc == 0) d->no_fc = true;
    }
#undef NEED
    return 0;
}

static uint32_t request_hash(const cn_addr *a, const uint8_t *req, int n)
{
    uint32_t h = cn_fnv1a(req, (size_t)n, 2166136261u);
    h = cn_fnv1a(&a->tx, sizeof(a->tx), h);
    h = cn_fnv1a(&a->ta, sizeof(a->ta), h);
    return h ? h : 1;
}

static bool only_pending(const cn_isotp_msg *m, int n, const uint8_t *req)
{
    int pending = 0;
    for (int i = 0; i < n; i++) pending += m[i].len >= 3 && m[i].data[0] == 0x7F && m[i].data[1] == req[0] && m[i].data[2] == 0x78;
    return n > 0 && pending == n;
}

/* Sends a request to an address the dongle is set up for, and reads what comes. */
static int ask(cn_elm *d, const cn_addr *a, const uint8_t *req, int req_len, cn_isotp_msg *out, int max, int timeout_ms, bool one)
{
    if (req_len < 1 || req_len > (a->ea ? 6 : 7) || (!cn_diag_sid_allowed(req[0]) && req[0] != 0x04)) return CN_ERR_DENIED;
    const bool can = cn_elm_is_can(d->proto);
    int st = timeout_ms >= 800 ? ST_LONG : timeout_ms <= 120 ? ST_SHORT : ST_USUAL;
    if (can) { /* the older buses set their own pace */
        int rc = set_num(d, "ATST%02X", &d->st, st);
        if (rc < 0) return rc;
        d->st = st;
    }
    uint32_t key = request_hash(a, req, req_len);
    int at = (int)(key % CN_ELM_KNOWN);
    for (int attempt = 0;; attempt++) {
        char cmd[24];
        int o = 0;
        for (int i = 0; i < req_len; i++) o += snprintf(cmd + o, sizeof(cmd) - (size_t)o, "%02X", req[i]);
        int expect = one && can && !d->no_count && attempt == 0 && d->known[at].key == key ? d->known[at].lines : 0;
        if (expect > 0 && expect <= 15) snprintf(cmd + o, sizeof(cmd) - (size_t)o, "%X", (unsigned)expect);
        int n = cn_elm_cmd(d, cmd, timeout_ms + (can ? 2200 : 6000));
        if (n < 0) return n;
        const char *err = cn_elm_error(d->buf);
        if (err && !strcmp(err, "?")) {
            if (!expect) return CN_ERR_PROTO;
            d->no_count = true; /* it does not know the number behind the request */
            continue;
        }
        int lines = 0;
        int got = cn_elm_parse(d->buf, d->proto, a, req, out, max, &lines);
        if (got > 0 && only_pending(out, got, req) && attempt < 3) {
            /* "I need longer": ask again and wait, without a frame count that this reply would use up */
            d->io.delay_ms(d->io.ctx, 300);
            int rc = can ? set_num(d, "ATST%02X", &d->st, ST_LONG) : 1;
            if (rc < 0) return rc;
            d->known[at].key = 0;
            continue;
        }
        if (got > 0) {
            d->requests++;
            if (expect || !can || d->no_count) { /* a first time includes the wait for more frames; the pace is what follows */
                float k = d->paced < 20 ? 1.0f / (float)++d->paced : 0.05f;
                d->ms += ((float)d->last_ms - d->ms) * k;
            }
            if (one && can && lines > 0 && lines <= 15) {
                d->known[at].key = key;
                d->known[at].lines = (uint8_t)lines;
            }
            return got;
        }
        if (expect && attempt == 0 && lines > 0) { /* the answer grew: what was learned about it no longer holds */
            d->known[at].key = 0;
            continue;
        }
        if (!err || !strcmp(err, "NO DATA")) {
            d->no_data++;
            return 0;
        }
        d->errors++;
        if (!strcmp(err, "LV RESET") || !strcmp(err, "LP ALERT")) d->started = false; /* it started over */
        if (!strcmp(err, "UNABLE TO CONNECT")) d->bus_ok = false;
        return CN_ERR_BUS;
    }
}

/* The dongle set up, the bus known, and the request one this bus can carry. 1 = go on, 0 = nobody can answer this. */
static int ready(cn_elm *d, const cn_addr *a, const uint8_t *req)
{
    int rc = cn_elm_start(d);
    if (rc) return rc == CN_ERR_BUS ? rc : CN_ERR_TIMEOUT;
    if (!d->bus_ok) {
        rc = cn_elm_find_bus(d);
        if (rc < 0) return rc;
        if (rc == 0) return CN_ERR_BUS; /* nobody on it */
    }
    if (d->sp != d->proto) {
        rc = set_num(d, "ATSP%X", &d->sp, d->proto);
        if (rc < 0) return rc;
    }
    if (!cn_elm_is_can(d->proto)) {
        /* standard readings only; service 06 has another form there that nothing here reads */
        if (!functional(a) && !(a->tx >= 0x7E0 && a->tx <= 0x7E7)) return 0;
        if (a->ext || a->ea || (req[0] != 0x01 && req[0] != 0x02 && req[0] != 0x03 && req[0] != 0x04 && req[0] != 0x07 && req[0] != 0x09)) return 0;
        rc = default_headers(d);
        return rc < 0 ? rc : 1;
    }
    return a->ext == cn_elm_is_29bit(d->proto) ? 1 : 0;
}

int cn_elm_request_multi(cn_elm *d, const cn_addr *a, const uint8_t *req, int req_len, cn_isotp_msg *out, int max, int timeout_ms)
{
    int rc = ready(d, a, req);
    if (rc <= 0) return rc;
    if (cn_elm_is_can(d->proto)) {
        rc = address(d, a);
        if (rc) return rc == CN_ERR_PROTO ? 0 : rc;
    }
    int n = ask(d, a, req, req_len, out, max, timeout_ms, false);
    if (n <= 0) return n;
    int keep = 0; /* refusals are no answer to a request to everybody */
    for (int i = 0; i < n; i++) {
        if (out[i].len < 1 || out[i].data[0] != req[0] + 0x40) continue;
        if (keep != i) memmove(&out[keep], &out[i], sizeof(out[0]));
        keep++;
    }
    return keep;
}

int cn_elm_request(cn_elm *d, const cn_addr *a0, const uint8_t *req, int req_len, uint8_t *resp, int resp_cap, int timeout_ms,
                   uint32_t *resp_id)
{
    cn_addr a = *a0;
    int rc = ready(d, &a, req);
    if (rc < 0) return rc;
    if (rc == 0) return CN_ERR_TIMEOUT;
    const bool can = cn_elm_is_can(d->proto);
    /* A standard reading wanted from one unit goes to that unit's own address: no other unit joins in, and the
     * dongle need not be set up again between standard and manufacturer readings of the engine. */
    bool moved = false;
    if (can && functional(&a) && a.rx && d->obd_phys != 2 && req[0] != 0x04) {
        if (a.ext && (a.rx & 0xFFFFFF00u) == 0x18DAF100u) {
            a.tx = 0x18DA00F1u | (a.rx & 0xFF) << 8;
            moved = true;
        } else if (!a.ext && a.rx >= 0x7E8 && a.rx <= 0x7EF) {
            a.tx = a.rx - 8;
            moved = true;
        }
    }
    cn_isotp_msg *m = malloc(sizeof(*m) * 4);
    if (!m) return CN_ERR_BUS;
    int n = 0;
    for (;;) {
        if (can) {
            rc = address(d, &a);
            if (rc) {
                free(m);
                return rc == CN_ERR_PROTO ? CN_ERR_TIMEOUT : rc;
            }
        }
        n = ask(d, &a, req, req_len, m, 4, timeout_ms, true);
        if (n == 0 && moved && d->obd_phys == 0) {
            a = *a0; /* a car that answers standard requests on the broadcast address only? */
            moved = false;
            continue;
        }
        break;
    }
    if (n > 0 && can && functional(a0) && a0->rx && d->obd_phys == 0) d->obd_phys = moved ? 1 : 2;
    rc = n < 0 ? n : CN_ERR_TIMEOUT;
    for (int i = 0; i < n; i++) {
        if (m[i].len >= 3 && m[i].data[0] == 0x7F && m[i].data[1] == req[0]) {
            rc = CN_ERR_NRC(m[i].data[2]);
            if (resp_id) *resp_id = m[i].id;
            continue;
        }
        if (m[i].len < 1 || m[i].data[0] != (uint8_t)(req[0] + 0x40)) continue;
        if (a0->rx && !can && m[i].id != a0->rx) continue;
        if (m[i].len > resp_cap) {
            rc = CN_ERR_OVERFLOW;
        } else {
            memcpy(resp, m[i].data, (size_t)m[i].len);
            if (resp_id) *resp_id = m[i].id;
            rc = m[i].len;
        }
        break;
    }
    free(m);
    return rc;
}
