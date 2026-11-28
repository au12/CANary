/* Shared helpers for the libFuzzer harnesses. SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "canary/core.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Copy fuzz input into a NUL-terminated string. */
static inline char *fz_str(const uint8_t *d, size_t n)
{
    char *s = malloc(n + 1);
    memcpy(s, d, n);
    s[n] = 0;
    return s;
}

/* Consumes input front to back. */
typedef struct {
    const uint8_t *d;
    size_t n;
} fz_in;

static inline uint8_t fz_u8(fz_in *in)
{
    if (!in->n) return 0;
    in->n--;
    return *in->d++;
}
static inline uint32_t fz_u32(fz_in *in) { return fz_u8(in) | (uint32_t)fz_u8(in) << 8 | (uint32_t)fz_u8(in) << 16 | (uint32_t)fz_u8(in) << 24; }
static inline double fz_dbl(fz_in *in)
{
    uint8_t k = fz_u8(in);
    switch (k % 8) {
    case 0: return __builtin_nan("");
    case 1: return 0;
    case 2: return -1e300;
    case 3: return 1e300;
    default: return ((int32_t)fz_u32(in)) / 1000.0;
    }
}
/* Takes bytes up to a 0xFF separator (or the end) as a string. */
static inline char *fz_part(fz_in *in)
{
    size_t k = 0;
    while (k < in->n && in->d[k] != 0xFF) k++;
    char *s = fz_str(in->d, k);
    in->d += k;
    in->n -= k;
    if (in->n) {
        in->d++;
        in->n--;
    }
    return s;
}

/* The read-only promise: no frame the device sends may start a service outside the allow-list. */
static inline void fz_check_frame(const cn_can_frame *f)
{
    uint8_t pci = f->data[0] >> 4;
    uint8_t sid = 0;
    if (pci == 0) sid = f->data[1];
    else if (pci == 1) sid = f->data[2];
    else return; /* consecutive frames and flow control carry no service */
    if (!cn_diag_sid_allowed(sid)) abort();
}

/* Strict UTF-8 check (no overlongs, surrogates or code points past U+10FFFF). */
static inline bool fz_utf8_ok(const unsigned char *s, size_t n)
{
    for (size_t i = 0; i < n;) {
        unsigned char c = s[i];
        size_t len = c < 0x80 ? 1 : (c >= 0xC2 && c <= 0xDF) ? 2 : (c >= 0xE0 && c <= 0xEF) ? 3 : (c >= 0xF0 && c <= 0xF4) ? 4 : 0;
        if (!len || i + len > n) return false;
        for (size_t k = 1; k < len; k++)
            if ((s[i + k] & 0xC0) != 0x80) return false;
        if (len == 3 && ((c == 0xE0 && s[i + 1] < 0xA0) || (c == 0xED && s[i + 1] >= 0xA0))) return false;
        if (len == 4 && ((c == 0xF0 && s[i + 1] < 0x90) || (c == 0xF4 && s[i + 1] >= 0x90))) return false;
        i += len;
    }
    return true;
}
