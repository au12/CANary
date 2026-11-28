/* ISO-TP reassembly against an adversarial bus: frames come from the input. */
#include "fuzz_common.h"

static fz_in g_in;
static int64_t g_ms;

static int64_t p_mono(void *c) { return g_ms; }
static void p_delay(void *c, int ms) { g_ms += ms > 0 ? ms : 1; }
static int p_send(void *c, const cn_can_frame *f)
{
    fz_check_frame(f);
    return (fz_u8(&g_in) % 16) ? 0 : -1;
}
static int p_recv(void *c, cn_can_frame *f, int timeout_ms)
{
    if (g_in.n < 10) {
        g_ms += timeout_ms > 0 ? timeout_ms : 1;
        return 0;
    }
    uint8_t sel = fz_u8(&g_in);
    static const uint32_t ids[] = {0x7E8, 0x7E9, 0x7EF, 0x7E0, 0x18DAF110, 0x18DAF100, 0x77E, 0x123};
    f->id = ids[sel % 8];
    f->ext = f->id > 0x7FF;
    f->dlc = (uint8_t)(fz_u8(&g_in) % 9);
    for (int i = 0; i < 8; i++) f->data[i] = fz_u8(&g_in);
    g_ms += sel >> 5;
    if ((sel & 0x18) == 0x18) {
        g_ms += timeout_ms;
        return 0;
    }
    return 1;
}

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n)
{
    g_in = (fz_in){d, n};
    g_ms = 1000;
    cn_platform pf = {.mono_ms = p_mono, .delay_ms = p_delay, .can_send = p_send, .can_recv = p_recv};
    uint8_t which = fz_u8(&g_in);
    uint8_t req[16];
    int rl = 1 + fz_u8(&g_in) % 12;
    for (int i = 0; i < rl; i++) req[i] = fz_u8(&g_in);
    if (which & 4) req[0] = 0x22; /* mostly allowed services, so the receive side is reached */
    cn_addr a = which & 1 ? (cn_addr){0x7DF, 0, false} : which & 2 ? (cn_addr){0x18DB33F1u, 0, true} : (cn_addr){0x7E0, 0x7E8, false};
    if (which & 8) {
        static cn_isotp_msg out[4];
        int c = cn_isotp_request_multi(&pf, &a, req, rl, out, 4, 300);
        if (c > 4) abort();
        for (int i = 0; i < c; i++)
            if (out[i].len < 0 || out[i].len > CN_ISOTP_MAX) abort();
    } else {
        uint8_t resp[CN_ISOTP_MAX + 8];
        memset(resp + CN_ISOTP_MAX, 0xA5, 8);
        uint32_t rid;
        int cap = 1 + fz_u8(&g_in) * 4;
        if (cap > CN_ISOTP_MAX) cap = CN_ISOTP_MAX;
        int r = cn_isotp_request(&pf, &a, req, rl, resp, cap, 500, &rid);
        if (r > cap) abort();
        for (int i = 0; i < 8; i++)
            if (resp[CN_ISOTP_MAX + i] != 0xA5) abort();
    }
    return 0;
}
