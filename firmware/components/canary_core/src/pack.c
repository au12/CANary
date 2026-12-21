/* Packed drive uploads.
 *
 * A drive's recording is mostly lines of "<time ms> <reading> <value>". Written as is, deflate gets
 * about 3x out of it: the absolute times defeat it. Packing writes each data line's time as the step
 * from the data line before, which takes the ratio to about 6x, then deflates the result in blocks and
 * writes each block as a gzip member (concatenated members are one gzip stream). Every other line,
 * and the rest of each data line, is copied unchanged, so unpacking gives back the same bytes;
 * Glovebox checks them against the recording's size and CRC-32 before it keeps the drive.
 *
 * The compressor is sdefl (MIT or public domain, vendored in third_party/). Its state and buffers take
 * about 700 kB, which comes from PSRAM on the WiCAN Pro; where the memory is not there, packing fails
 * and the drive is sent as it is. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "canary/core.h"

#define SDEFL_BLK_MAX (64 * 1024)
#define SDEFL_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "third_party/sdefl.h"
#pragma GCC diagnostic pop

#define MEMBER_BYTES (128 * 1024) /* text deflated as one gzip member */
#define DATA_LINE_MAX 96          /* a data line is "time reading value": short */
#define PACK_LEVEL 5

typedef struct {
    FILE *out;
    struct sdefl *s;
    uint8_t *text, *zbuf;
    int ntext;
    int64_t prev_t;
    char line[DATA_LINE_MAX + 1];
    int nline;
    bool in_data, at_start, ok;
    uint32_t crc;
    long size;
    void (*tick)(void *);
    void *ctx;
} packer;

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void flush_member(packer *k)
{
    if (!k->ok || k->ntext == 0) return;
    static const uint8_t head[10] = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 0xff};
    int n = sdeflate(k->s, k->zbuf, k->text, k->ntext, PACK_LEVEL);
    uint8_t tail[8];
    put_le32(tail, cn_crc32(0, k->text, (size_t)k->ntext));
    put_le32(tail + 4, (uint32_t)k->ntext);
    if (n <= 0 || fwrite(head, 1, sizeof(head), k->out) != sizeof(head) || fwrite(k->zbuf, 1, (size_t)n, k->out) != (size_t)n ||
        fwrite(tail, 1, sizeof(tail), k->out) != sizeof(tail))
        k->ok = false;
    k->ntext = 0;
    if (k->tick) k->tick(k->ctx);
}

static void emit(packer *k, const char *p, int n)
{
    while (n > 0 && k->ok) {
        int room = MEMBER_BYTES - k->ntext, take = n < room ? n : room;
        memcpy(k->text + k->ntext, p, (size_t)take);
        k->ntext += take;
        p += take;
        n -= take;
        if (k->ntext == MEMBER_BYTES) flush_member(k);
    }
}

/* A whole data line, without its newline: its time becomes the step from the data line before. */
static void data_line(packer *k)
{
    k->line[k->nline] = 0;
    char *sp = strchr(k->line, ' ');
    if (!sp || sp - k->line > 18 || !strchr(sp + 1, ' ') || strchr(strchr(sp + 1, ' ') + 1, ' ')) {
        k->ok = false; /* not "time reading value": not a line this format knows how to pack */
        return;
    }
    int64_t t = 0;
    for (const char *c = k->line; c < sp; c++) {
        if (*c < '0' || *c > '9') {
            k->ok = false;
            return;
        }
        t = t * 10 + (*c - '0');
    }
    char step[24];
    int n = snprintf(step, sizeof(step), "%lld", (long long)(t - k->prev_t));
    k->prev_t = t;
    emit(k, step, n);
    emit(k, sp, (int)strlen(sp));
}

static void feed(packer *k, const uint8_t *p, size_t n)
{
    k->crc = cn_crc32(k->crc, p, n);
    k->size += (long)n;
    size_t run = 0; /* bytes of a copied line not emitted yet */
    for (size_t i = 0; i < n && k->ok; i++) {
        char c = (char)p[i];
        if (k->at_start) {
            k->at_start = false;
            k->in_data = c >= '0' && c <= '9';
            k->nline = 0;
        }
        if (k->in_data) {
            if (c == '\n') {
                data_line(k);
                emit(k, "\n", 1);
                k->at_start = true;
            } else if (k->nline >= DATA_LINE_MAX) {
                k->ok = false;
            } else {
                k->line[k->nline++] = c;
            }
        } else {
            run++;
            if (c == '\n') {
                emit(k, (const char *)p + i + 1 - run, (int)run);
                run = 0;
                k->at_start = true;
            }
        }
    }
    if (run && k->ok) emit(k, (const char *)p + n - run, (int)run);
}

bool cn_pack_recording(const char *src, const char *dst, uint32_t *raw_crc, long *raw_size, void (*tick)(void *), void *ctx)
{
    FILE *in = fopen(src, "rb");
    if (!in) return false;
    char *tmp = malloc(strlen(dst) + 5);
    if (!tmp) {
        fclose(in);
        return false;
    }
    sprintf(tmp, "%s.tmp", dst);
    packer k;
    memset(&k, 0, sizeof(k));
    k.ok = true;
    k.at_start = true;
    k.tick = tick;
    k.ctx = ctx;
    k.s = calloc(1, sizeof(*k.s)); /* sdefl counts into its tables from the first block on: they start at zero */
    k.text = malloc(MEMBER_BYTES);
    k.zbuf = malloc((size_t)sdefl_bound(MEMBER_BYTES));
    uint8_t *buf = malloc(4096);
    k.out = k.s && k.text && k.zbuf && buf ? fopen(tmp, "wb") : NULL;
    if (!k.out) k.ok = false;
    while (k.ok) {
        size_t n = fread(buf, 1, 4096, in);
        if (n == 0) break;
        feed(&k, buf, n);
    }
    if (k.ok && k.in_data && !k.at_start) data_line(&k); /* a last line cut short has no newline: neither does its copy */
    flush_member(&k);
    if (ferror(in)) k.ok = false;
    fclose(in);
    if (k.out && fclose(k.out) != 0) k.ok = false;
    if (k.ok) remove(dst); /* FAT's rename does not replace */
    if (k.ok && rename(tmp, dst) != 0) k.ok = false;
    if (!k.ok) remove(tmp);
    free(tmp);
    free(buf);
    free(k.zbuf);
    free(k.text);
    free(k.s);
    if (k.ok) {
        if (raw_crc) *raw_crc = k.crc;
        if (raw_size) *raw_size = k.size;
    }
    return k.ok;
}
