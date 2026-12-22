/* The driver for OBD dongles, and the dongle test, against a dongle that says anything at any time: what a clone
 * answers comes from the input, a piece per read. Every write must stay inside the read-only list. */
#include "fuzz_common.h"

#include <stdio.h>

#include "cJSON.h"

static fz_in g_in;
static int64_t g_ms;
static int g_writes;

static int64_t p_mono(void *c) { return g_ms; }
static void p_delay(void *c, int ms) { g_ms += ms > 0 ? ms : 1; }

/* A command: AT…, or hexadecimal starting with a service that only reads (after a control unit's address byte the
 * driver may put in front on its own). */
static int p_write(void *c, const char *s, int n)
{
    if (n <= 0 || n > 64) abort();
    g_writes++;
    if (n > 1 && s[0] != 'A' && s[0] != ' ' && s[0] != '\r' && s[0] != 'S' && s[0] != 'V') {
        static const char *const reads[] = {"01", "02", "03", "06", "07", "09", "0A", "19", "22"};
        bool ok = false;
        for (size_t i = 0; i < sizeof(reads) / sizeof(*reads); i++) ok |= !strncmp(s, reads[i], 2);
        if (!ok) {
            fprintf(stderr, "sent: %.*s\n", n, s);
            abort();
        }
    }
    return (fz_u8(&g_in) % 64) ? 0 : -1;
}

static int p_read(void *c, char *buf, int cap, int timeout_ms)
{
    if (cap <= 0) abort();
    uint8_t k = g_in.n ? fz_u8(&g_in) : 0;
    if (!g_in.n || k % 16 == 1) {
        g_ms += timeout_ms > 0 ? timeout_ms : 1;
        return k == 0x81 ? -1 : 0;
    }
    g_ms += k >> 5;
    static const char *const often[] = {"OK\r\r>", "ELM327 v1.5\r\r>", "?\r\r>", "NO DATA\r\r>", "7E8 06 41 00 BE 3F A8 13 \r\r>", "7E8 10 14 49 02 01 57 42 41 \r7E8 21 34 42 33 43 35 30 47 \r7E8 22 47 31 32 33 34 35 36 \r\r>",
                                        "SEARCHING...\r", "UNABLE TO CONNECT\r\r>", "12.4V\r\r>", "7E804410C1AF8\r\r>", "48 6B 10 41 0C 1A F8 C9 \r\r>", "BUFFER FULL\r\r>", "A6\r\r>", "STOPPED\r\r>"};
    if (k % 4 == 0) {
        const char *s = often[fz_u8(&g_in) % (sizeof(often) / sizeof(*often))];
        int n = (int)strlen(s);
        if (n > cap) n = cap;
        memcpy(buf, s, (size_t)n);
        return n;
    }
    int n = 1 + k % 24;
    if (n > cap) n = cap;
    for (int i = 0; i < n; i++) buf[i] = (char)fz_u8(&g_in);
    return n;
}

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n)
{
    g_in = (fz_in){d, n};
    g_ms = 1000;
    g_writes = 0;
    cn_serial io = {NULL, p_write, p_read, p_mono, p_delay};
    uint8_t which = fz_u8(&g_in);
    if (which & 1) {
        cn_dongle_test *t = cn_dongle_test_new(&io, "{\"kind\":\"ble\"}", "fuzz", which & 2);
        if (!t) abort();
        int steps = 0;
        while (cn_dongle_test_step(t))
            if (++steps > 5000) abort();
        char doing[96];
        int pc = 0;
        cn_dongle_test_status(t, doing, sizeof(doing), &pc);
        if (pc < 0 || pc > 100) abort();
        char *r = cn_dongle_test_report(t);
        cJSON *o = r ? cJSON_Parse(r) : NULL;
        if (!o) abort();
        cJSON_Delete(o);
        free(r);
        cn_dongle_test_free(t);
        return 0;
    }
    static cn_elm e;
    memset(&e, 0, sizeof(e));
    cn_elm_init(&e, &io);
    cn_elm_connected(&e);
    if (which & 2) cn_elm_find_bus(&e);
    for (int k = 0; k < 6; k++) {
        uint8_t req[8] = {0x22, fz_u8(&g_in), fz_u8(&g_in)};
        uint8_t w = fz_u8(&g_in);
        int rl = 3;
        if (w & 1) { req[0] = 0x01; rl = 1 + (w >> 5) % 6 + 1; }
        cn_addr a = w & 2 ? (cn_addr){0x7DF, 0, false} : w & 4 ? (cn_addr){0x18DA10F1u, 0x18DAF110u, true} : w & 8 ? (cn_addr){0x6F1, 0x612, false, true, 0x12} : (cn_addr){0x7E0, 0x7E8, false};
        if (w & 16) {
            static cn_isotp_msg out[4];
            int c = cn_elm_request_multi(&e, &a, req, rl, out, 4, 300);
            if (c > 4) abort();
            for (int i = 0; i < c; i++)
                if (out[i].len < 0 || out[i].len > CN_ISOTP_MAX) abort();
        } else {
            static uint8_t resp[CN_ISOTP_MAX + 8];
            memset(resp, 0xA5, sizeof(resp));
            uint32_t rid = 0;
            int cap = 1 + fz_u8(&g_in) * 4;
            if (cap > CN_ISOTP_MAX) cap = CN_ISOTP_MAX;
            int r = cn_elm_request(&e, &a, req, rl, resp, cap, 500, &rid);
            if (r > cap) abort();
            for (int i = cap; i < CN_ISOTP_MAX + 8; i++)
                if (resp[i] != 0xA5) abort();
        }
        cn_elm_voltage(&e, 0);
    }
    return 0;
}
