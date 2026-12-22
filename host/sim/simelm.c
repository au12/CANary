/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "simelm.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define OUT 16384

struct simelm {
    host_platform *h;
    simelm_cfg cfg;
    bool gone;
    char in[128];
    int in_n;
    char out[OUT];
    int out_h, out_n;
    int64_t ready_at; /* when what is in out can be read */
    bool echo, spaces, headers, caf, autorx, found;
    int proto, st, fcsm, cea;
    uint32_t sh, cf, cm;
    int cp;
    uint32_t fcsh;
    uint8_t fcsd[5];
    int fcsd_n;
    char last[128], unknown[64];
    unsigned commands;
    uint8_t sent[32];
};

static void defaults(simelm *s)
{
    s->echo = s->spaces = true;
    s->headers = false;
    s->caf = true;
    s->autorx = true;
    s->st = 0x32;
    s->fcsm = 0;
    s->cea = -1;
    s->sh = 0; /* the protocol's own */
    s->cp = 0x18;
    s->fcsd_n = 0;
}

simelm *simelm_create(host_platform *h, const simelm_cfg *cfg)
{
    simelm *s = calloc(1, sizeof(*s));
    s->h = h;
    s->cfg = *cfg;
    if (!s->cfg.id) s->cfg.id = "ELM327 v1.5";
    if (!s->cfg.think_ms) s->cfg.think_ms = 5;
    if (!s->cfg.chunk) s->cfg.chunk = 20;
    defaults(s);
    return s;
}
void simelm_free(simelm *s) { free(s); }
void simelm_unplug(simelm *s, bool gone)
{
    s->gone = gone;
    s->in_n = s->out_n = 0;
    if (gone) defaults(s), s->proto = 0, s->found = false;
}
unsigned simelm_commands(const simelm *s) { return s->commands; }
bool simelm_sent(const simelm *s, uint8_t sid) { return s->sent[sid >> 3] >> (sid & 7) & 1; }
const char *simelm_last_unknown(const simelm *s) { return s->unknown; }

static void put(simelm *s, const char *t)
{
    for (; *t && s->out_n < OUT; t++) s->out[(s->out_h + s->out_n++) % OUT] = *t;
}
static void puts_cr(simelm *s, const char *t)
{
    put(s, t);
    put(s, "\r");
}

/* The simulated car has CAN only; a car on an older bus is made from it by translating both ways. */
static int legacy_ask(simelm *s, const uint8_t *req, int n)
{
    cn_platform *pf = &s->h->pf;
    static cn_isotp_msg m[4];
    cn_platform raw = *pf;
    raw.elm = NULL;
    raw.request = NULL;
    raw.request_multi = NULL;
    if (req[0] == 0x06 || req[0] == 0x0A || req[0] == 0x22) return 0;
    cn_addr a = {.tx = 0x7DF};
    int k = req[0] == 0x04 ? 0 : cn_isotp_request_multi(&raw, &a, req, n, m, 4, 60);
    int lines = 0;
    for (int i = 0; i < k; i++) {
        const uint8_t *d = m[i].data;
        int len = m[i].len, src = m[i].id == 0x7E8 ? 0x10 : 0x18;
        char head[12], t[80];
        snprintf(head, sizeof(head), s->cfg.legacy >= CN_ELM_KWP_SLOW ? "86F1%02X" : "486B%02X", src);
        if (d[0] == 0x43 || d[0] == 0x47) { /* three codes a message, filled up with zeros, no count */
            for (int c = 0; c == 0 || c < d[1]; c += 3) {
                int o = snprintf(t, sizeof(t), "%s%02X", head, d[0]);
                for (int j = 0; j < 3; j++) {
                    int at = 2 + (c + j) * 2;
                    o += snprintf(t + o, sizeof(t) - (size_t)o, "%02X%02X", c + j < d[1] && at + 1 < len ? d[at] : 0, c + j < d[1] && at + 1 < len ? d[at + 1] : 0);
                }
                snprintf(t + o, sizeof(t) - (size_t)o, "5A");
                puts_cr(s, t);
                lines++;
            }
        } else if (d[0] == 0x49 && (d[1] & 0x1F)) { /* four bytes a message, numbered, zeros in front */
            uint8_t full[64] = {0};
            int data = len - 3, padded = (data + 3) / 4 * 4;
            if (padded > 60) return lines;
            memcpy(full + padded - data, d + 3, (size_t)data);
            for (int j = 0; j < padded / 4; j++) {
                snprintf(t, sizeof(t), "%s49%02X%02X%02X%02X%02X%02X5A", head, d[1], j + 1, full[j * 4], full[j * 4 + 1], full[j * 4 + 2], full[j * 4 + 3]);
                puts_cr(s, t);
                lines++;
            }
        } else {
            int o = snprintf(t, sizeof(t), "%s", head);
            for (int j = 0; j < len && j < 20; j++) {
                o += snprintf(t + o, sizeof(t) - (size_t)o, "%02X", d[j]);
                if (d[0] == 0x49 && j == 1) o += snprintf(t + o, sizeof(t) - (size_t)o, "01");
            }
            snprintf(t + o, sizeof(t) - (size_t)o, "5A");
            puts_cr(s, t);
            lines++;
        }
    }
    return lines;
}

static void print_frame(simelm *s, const cn_can_frame *f)
{
    char t[64];
    int o = snprintf(t, sizeof(t), f->ext ? "%08X" : "%03X", (unsigned)f->id);
    int n = 8; /* the car pads its frames */
    for (int i = 0; i < n; i++) o += snprintf(t + o, sizeof(t) - (size_t)o, s->spaces ? " %02X" : "%02X", f->data[i]);
    puts_cr(s, t);
}

static bool passes(simelm *s, const cn_can_frame *f)
{
    bool ext = s->proto == 7 || s->proto == 9;
    if (f->ext != ext) return false;
    if (s->autorx) return ext ? (f->id & 0xFFFFFF00u) == 0x18DAF100u : f->id >= 0x7E8 && f->id <= 0x7EF;
    return (f->id & s->cm) == (s->cf & s->cm);
}

static int can_ask(simelm *s, const uint8_t *req, int n, int expect)
{
    cn_platform *pf = &s->h->pf;
    cn_can_frame f, r;
    bool ext = s->proto == 7 || s->proto == 9;
    while (pf->can_recv(pf->ctx, &r, 0) == 1) {}
    memset(&f, 0, sizeof(f));
    f.ext = ext;
    f.id = ext ? ((uint32_t)s->cp << 24 | (s->sh ? s->sh : 0xDB33F1u)) : s->sh ? s->sh : 0x7DF;
    f.dlc = 8;
    int o = 0;
    if (s->cea >= 0) f.data[o++] = (uint8_t)s->cea;
    if (n > 7 - o) return -1;
    f.data[o++] = (uint8_t)n;
    memcpy(f.data + o, req, (size_t)n);
    if (pf->can_send(pf->ctx, &f) != 0) return -1;
    int lines = 0;
    int wait = s->cfg.fixed_wait_ms ? s->cfg.fixed_wait_ms : s->st * 4;
    const int lead = s->cea >= 0 ? 1 : 0;
    while (pf->can_recv(pf->ctx, &r, wait) == 1) {
        if (!passes(s, &r)) continue;
        print_frame(s, &r);
        lines++;
        if ((r.data[lead] >> 4) == 1) { /* the rest has to be asked for */
            cn_can_frame fc = {.ext = ext, .dlc = 8};
            if (s->fcsm == 1) {
                fc.id = s->fcsh;
                memcpy(fc.data, s->fcsd, (size_t)s->fcsd_n);
            } else {
                fc.id = ext ? 0x18DA00F1u | (r.id & 0xFF) << 8 : r.id - 8;
                fc.data[0] = 0x30;
            }
            pf->can_send(pf->ctx, &fc);
        }
        if (expect && lines >= expect) break;
    }
    return lines;
}

static bool answers(simelm *s, int proto)
{
    int had = s->proto, n = s->out_n;
    s->proto = proto;
    uint8_t q[2] = {0x01, 0x00};
    int k = s->cfg.legacy ? (proto == s->cfg.legacy ? legacy_ask(s, q, 2) : 0) : proto >= 6 && proto <= 7 ? can_ask(s, q, 2, 1) : 0;
    s->out_n = n; /* only listening for whether anyone is there */
    s->proto = had;
    return k > 0;
}

static void command(simelm *s)
{
    char c[128];
    int n = 0;
    for (int i = 0; i < s->in_n; i++)
        if (s->in[i] != ' ') c[n++] = (char)toupper((unsigned char)s->in[i]);
    c[n] = 0;
    if (s->echo) {
        for (int i = 0; i < s->in_n; i++) put(s, (char[]){s->in[i], 0});
        put(s, "\r");
    }
    if (!n) memcpy(c, s->last, sizeof(c));
    memcpy(s->last, c, sizeof(c));
    s->commands++;
    s->h->vt_ms += s->h->stepped ? s->cfg.think_ms : 0;
#define IS(p) (!strncmp(c, p, strlen(p)))
#define ARG(p) (c + strlen(p))
    bool ok = false;
    if (IS("ATZ") || IS("ATWS")) {
        defaults(s);
        s->proto = 0;
        s->found = false;
        if (s->h->stepped) s->h->vt_ms += 700;
        put(s, "\r");
        puts_cr(s, s->cfg.id);
    } else if (!strcmp(c, "ATD")) {
        defaults(s);
        ok = true;
    } else if (IS("ATI")) {
        puts_cr(s, s->cfg.id);
    } else if (IS("AT@1")) {
        puts_cr(s, "OBDII to RS232 Interpreter");
    } else if (IS("STI") && s->cfg.stn) {
        puts_cr(s, "STN2120 v5.6.19");
    } else if (IS("ATE")) {
        s->echo = *ARG("ATE") == '1';
        ok = true;
    } else if (IS("ATL")) {
        ok = true;
    } else if (IS("ATSP")) {
        const char *a = ARG("ATSP");
        if (*a == 'A') a++;
        s->proto = (int)strtol(a, NULL, 16);
        s->found = s->proto != 0;
        ok = true;
    } else if (IS("ATST")) {
        s->st = (int)strtol(ARG("ATST"), NULL, 16);
        ok = true;
    } else if (IS("ATSH")) {
        s->sh = (uint32_t)strtoul(ARG("ATSH"), NULL, 16);
        ok = true;
    } else if (IS("ATS") && strlen(c) == 4) {
        if (s->cfg.keep_spaces) goto unknown;
        s->spaces = c[3] == '1';
        ok = true;
    } else if (IS("ATH")) {
        s->headers = c[3] == '1';
        ok = true;
    } else if (IS("ATAT")) {
        ok = true;
    } else if (IS("ATAR")) {
        s->autorx = true;
        ok = true;
    } else if (IS("ATCAF")) {
        ok = true;
    } else if (IS("ATCP")) {
        s->cp = (int)strtol(ARG("ATCP"), NULL, 16);
        ok = true;
    } else if (IS("ATCRA")) {
        s->cf = (uint32_t)strtoul(ARG("ATCRA"), NULL, 16);
        s->cm = 0x1FFFFFFF;
        s->autorx = false;
        ok = true;
    } else if (IS("ATCF")) {
        s->cf = (uint32_t)strtoul(ARG("ATCF"), NULL, 16);
        s->autorx = false;
        ok = true;
    } else if (IS("ATCM")) {
        s->cm = (uint32_t)strtoul(ARG("ATCM"), NULL, 16);
        s->autorx = false;
        ok = true;
    } else if (IS("ATCEA")) {
        if (s->cfg.no_cea) goto unknown;
        s->cea = *ARG("ATCEA") ? (int)strtol(ARG("ATCEA"), NULL, 16) : -1;
        ok = true;
    } else if (IS("ATFC")) {
        if (s->cfg.no_fc) goto unknown;
        if (IS("ATFCSH")) {
            s->fcsh = (uint32_t)strtoul(ARG("ATFCSH"), NULL, 16);
        } else if (IS("ATFCSD")) {
            s->fcsd_n = cn_parse_hex(ARG("ATFCSD"), s->fcsd, 5);
        } else {
            if (c[6] == '1' && (!s->fcsd_n || !s->fcsh)) goto unknown;
            s->fcsm = c[6] - '0';
        }
        ok = true;
    } else if (IS("ATRV")) {
        if (s->cfg.no_volt) goto unknown;
        char t[16];
        snprintf(t, sizeof(t), "%.1fV", simcar_voltage(s->h->car));
        s->h->pf.vbat(s->h->pf.ctx); /* moves the car's clock along */
        puts_cr(s, t);
    } else if (IS("ATDPN")) {
        char t[8];
        snprintf(t, sizeof(t), "%s%X", s->found ? "A" : "", (unsigned)s->proto);
        puts_cr(s, t);
    } else if (isxdigit((unsigned char)c[0]) && !IS("AT")) {
        uint8_t req[12];
        int digits = (int)strlen(c), expect = 0;
        if (digits % 2) {
            if (s->cfg.no_count) goto unknown;
            expect = (int)strtol(c + digits - 1, NULL, 16);
            c[digits - 1] = 0;
        }
        int rn = cn_parse_hex(c, req, sizeof(req));
        if (rn < 1) goto unknown;
        s->sent[req[0] >> 3] |= (uint8_t)(1u << (req[0] & 7));
        if (!s->proto) {
            put(s, "SEARCHING...");
            int hit = 0;
            for (int p = 1; p <= 9 && !hit; p++) {
                if (s->h->stepped) s->h->vt_ms += p == 3 || p == 4 ? 2500 : 300;
                if (answers(s, p)) hit = p;
            }
            if (!hit) {
                puts_cr(s, "UNABLE TO CONNECT");
                goto prompt;
            }
            put(s, "\r");
            s->proto = hit;
            s->found = true;
        }
        int lines;
        if (s->cfg.legacy)
            lines = s->proto == s->cfg.legacy ? legacy_ask(s, req, rn) : 0;
        else if (s->proto == 8 || s->proto == 9 || s->proto < 6)
            lines = s->proto < 6 ? 0 : -1;
        else
            lines = can_ask(s, req, rn, expect);
        if (lines < 0) puts_cr(s, "CAN ERROR");
        if (lines == 0) puts_cr(s, "NO DATA");
    } else {
    unknown:
        cn_strlcpy(s->unknown, c, sizeof(s->unknown));
        puts_cr(s, "?");
    }
    if (ok) puts_cr(s, "OK");
prompt:
    put(s, "\r>");
}

static int e_write(void *ctx, const char *data, int n)
{
    simelm *s = ctx;
    if (s->gone) return -1;
    if (s->h->stepped) s->h->vt_ms += s->cfg.latency_ms / 2;
    for (int i = 0; i < n; i++) {
        if (data[i] == '\r') {
            command(s);
            s->in_n = 0;
        } else if (s->in_n < (int)sizeof(s->in) - 1) {
            s->in[s->in_n++] = data[i];
        }
    }
    s->ready_at = s->h->pf.mono_ms(s->h) + s->cfg.latency_ms / 2;
    return 0;
}

static int e_read(void *ctx, char *buf, int cap, int timeout_ms)
{
    simelm *s = ctx;
    if (s->gone) return -1;
    int64_t now = s->h->pf.mono_ms(s->h);
    if (!s->out_n || (s->ready_at > now && s->ready_at - now > timeout_ms)) {
        s->h->pf.delay_ms(s->h, timeout_ms);
        return 0;
    }
    if (s->ready_at > now) s->h->pf.delay_ms(s->h, (int)(s->ready_at - now));
    int n = 0, limit = s->cfg.chunk < cap ? s->cfg.chunk : cap;
    while (n < limit && s->out_n) {
        if (s->cfg.nuls && n + 1 < limit && n % 7 == 3) buf[n++] = 0;
        buf[n++] = s->out[s->out_h];
        s->out_h = (s->out_h + 1) % OUT;
        s->out_n--;
    }
    return n;
}

static int64_t e_mono(void *ctx) { return ((simelm *)ctx)->h->pf.mono_ms(((simelm *)ctx)->h); }
static void e_delay(void *ctx, int ms) { ((simelm *)ctx)->h->pf.delay_ms(((simelm *)ctx)->h, ms); }

cn_serial simelm_serial(simelm *s)
{
    cn_serial io = {s, e_write, e_read, e_mono, e_delay};
    return io;
}
