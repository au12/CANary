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
 * and the drive is sent as it is.
 *
 * Packing is resumable: a long drive is about five billion instructions, minutes on the device, so it
 * is done a slice at a time (cn_pack_step), and the drive being recorded is packed as it grows. A
 * recording is only ever appended to and members are cut at fixed sizes, so the packed bytes are the
 * same however the work was sliced: whoever holds the first part of a packed drive can go on from there,
 * also after a restart that made the packing start over. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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
#define PACK_READ 16384 /* a card reads a 16 kB run several times faster than 4 kB ones */

struct cn_packer {
    char *src, *dst;
    FILE *out;
    struct sdefl *s;
    uint8_t *text, *zbuf, *buf;
    int ntext;
    int64_t prev_t;
    char line[DATA_LINE_MAX + 1];
    int nline;
    bool in_data, at_start, ok;
    uint32_t crc, zcrc;
    long size, zsize; /* bytes of the recording taken so far, bytes packed so far */
    long zsynced;     /* packed bytes that are in the file for another reader */
};

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void put_out(cn_packer *k, const void *p, size_t n)
{
    if (!k->ok) return;
    if (fwrite(p, 1, n, k->out) != n) {
        k->ok = false;
        return;
    }
    k->zcrc = cn_crc32(k->zcrc, p, n);
    k->zsize += (long)n;
}

static void flush_member(cn_packer *k)
{
    if (!k->ok || k->ntext == 0) return;
    static const uint8_t head[10] = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 0xff};
    int n = sdeflate(k->s, k->zbuf, k->text, k->ntext, PACK_LEVEL);
    if (n <= 0) {
        k->ok = false;
        return;
    }
    uint8_t tail[8];
    put_le32(tail, cn_crc32(0, k->text, (size_t)k->ntext));
    put_le32(tail + 4, (uint32_t)k->ntext);
    put_out(k, head, sizeof(head));
    put_out(k, k->zbuf, (size_t)n);
    put_out(k, tail, sizeof(tail));
    k->ntext = 0;
}

static void emit(cn_packer *k, const char *p, int n)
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
static void data_line(cn_packer *k)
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

static void feed(cn_packer *k, const uint8_t *p, size_t n)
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

cn_packer *cn_pack_open(const char *src, const char *dst)
{
    cn_packer *k = calloc(1, sizeof(*k));
    if (!k) return NULL;
    k->ok = true;
    k->at_start = true;
    k->src = strdup(src);
    k->dst = strdup(dst);
    k->s = calloc(1, sizeof(*k->s)); /* sdefl counts into its tables from the first block on: they start at zero */
    k->text = malloc(MEMBER_BYTES);
    k->zbuf = malloc((size_t)sdefl_bound(MEMBER_BYTES));
    k->buf = malloc(PACK_READ);
    k->out = k->src && k->dst && k->s && k->text && k->zbuf && k->buf ? fopen(dst, "wb") : NULL;
    if (!k->out) {
        cn_pack_close(k, true);
        return NULL;
    }
    return k;
}

int cn_pack_step(cn_packer *k, long max_bytes)
{
    if (!k || !k->ok) return -1;
    /* opened afresh every time: on FAT an open file does not see what another handle appended to it */
    FILE *in = fopen(k->src, "rb");
    if (!in) {
        k->ok = false;
        return -1;
    }
    long before = k->zsize, took = 0;
    if (fseek(in, k->size, SEEK_SET) != 0) k->ok = false;
    while (k->ok && took < max_bytes) {
        size_t want = max_bytes - took < PACK_READ ? (size_t)(max_bytes - took) : PACK_READ;
        size_t n = fread(k->buf, 1, want, in);
        if (n == 0) break;
        feed(k, k->buf, n);
        took += (long)n;
    }
    if (ferror(in)) k->ok = false;
    fclose(in);
    if (k->ok && k->zsize != before) { /* a reader gets whole members, and they survive a power cut */
        if (fflush(k->out) != 0) k->ok = false;
        else fsync(fileno(k->out));
        if (k->ok) k->zsynced = k->zsize;
    }
    return k->ok ? (int)took : -1;
}

bool cn_pack_finish(cn_packer *k, uint32_t *raw_crc, long *raw_size, uint32_t *z_crc, long *z_size)
{
    if (!k) return false;
    if (k->ok && k->in_data && !k->at_start) data_line(k); /* a last line cut short has no newline: neither does its copy */
    flush_member(k);
    bool ok = k->ok;
    if (ok && fflush(k->out) != 0) ok = false;
    if (ok) fsync(fileno(k->out));
    if (ok) {
        if (raw_crc) *raw_crc = k->crc;
        if (raw_size) *raw_size = k->size;
        if (z_crc) *z_crc = k->zcrc;
        if (z_size) *z_size = k->zsize;
    }
    cn_pack_close(k, !ok);
    return ok;
}

long cn_pack_taken(const cn_packer *k) { return k ? k->size : 0; }
long cn_pack_made(const cn_packer *k) { return k ? k->zsynced : 0; }

void cn_pack_close(cn_packer *k, bool discard)
{
    if (!k) return;
    if (k->out) fclose(k->out);
    if (discard && k->dst) remove(k->dst);
    free(k->src);
    free(k->dst);
    free(k->buf);
    free(k->zbuf);
    free(k->text);
    free(k->s);
    free(k);
}

bool cn_pack_recording(const char *src, const char *dst, uint32_t *raw_crc, long *raw_size, void (*tick)(void *), void *ctx)
{
    cn_packer *k = cn_pack_open(src, dst);
    int n = -1;
    while (k && (n = cn_pack_step(k, MEMBER_BYTES)) > 0)
        if (tick) tick(ctx);
    if (n != 0) {
        cn_pack_close(k, true);
        return false;
    }
    return cn_pack_finish(k, raw_crc, raw_size, NULL, NULL);
}
