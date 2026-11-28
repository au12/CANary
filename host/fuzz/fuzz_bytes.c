/* Byte decoders: OBD and UDS trouble codes, bit fields, hex. */
#include "fuzz_common.h"

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n)
{
    fz_in in = {d, n};
    uint8_t mode = fz_u8(&in);
    cn_dtc out[16];
    int c = mode & 1 ? cn_dtc_parse_obd(in.d, (int)in.n, (uint8_t)(1 + mode % 3), 0x7E8, out, 16)
                     : cn_dtc_parse_uds(in.d, (int)in.n, 0x7E8, (uint8_t)(mode >> 1), out, 16);
    if (c > 16) abort();
    for (int i = 0; i < c && i < 16; i++)
        if (!memchr(out[i].code, 0, sizeof(out[i].code))) abort();
    int bit = (int16_t)fz_u32(&in), nbits = (int8_t)fz_u8(&in);
    double v;
    (void)cn_extract_bits(in.d, (int)in.n, bit, nbits, fz_u8(&in) & 1, fz_u8(&in) & 1, &v);
    char *s = fz_str(in.d, in.n);
    uint8_t hex[64];
    if (cn_parse_hex(s, hex, sizeof(hex)) > 64) abort();
    bool ok;
    (void)cn_parse_u32(s, 16, &ok);
    (void)cn_parse_u32(s, 10, &ok);
    free(s);
    return 0;
}
