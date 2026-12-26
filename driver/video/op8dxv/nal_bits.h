/* SPDX-License-Identifier: MIT */
#pragma once
/* Writes one Annex B NAL bit by bit, with the emulation prevention bytes (H.264 7.4.1, the same in HEVC). */
#include <stdint.h>
#include <string.h>

typedef struct {
    uint8_t *p;
    uint32_t cap, at, bits, acc, zeros, full;
} H264_BITS;

static inline void h264_byte(H264_BITS *b, uint8_t v)
{
    if (b->zeros >= 2 && v <= 3) {
        if (b->at < b->cap)
            b->p[b->at++] = 3;
        else
            b->full = 1;
        b->zeros = 0;
    } /* emulation prevention, 7.4.1 */
    if (b->at < b->cap)
        b->p[b->at++] = v;
    else
        b->full = 1;
    b->zeros = v ? 0 : b->zeros + 1;
}

static inline void h264_u(H264_BITS *b, uint32_t n, uint32_t v)
{
    while (n--) {
        b->acc = b->acc << 1 | (v >> n & 1);
        if (++b->bits == 8) {
            h264_byte(b, (uint8_t)b->acc);
            b->bits = b->acc = 0;
        }
    }
}

static inline void h264_ue(H264_BITS *b, uint32_t v)
{
    uint32_t n = 0;
    for (++v; v >> (n + 1); ++n) {
    }
    h264_u(b, n, 0);
    h264_u(b, n + 1, v);
}

static inline void h264_se(H264_BITS *b, int32_t v) { h264_ue(b, v > 0 ? 2u * (uint32_t)v - 1 : 2u * (uint32_t)-v); }

static inline uint32_t h264_start(H264_BITS *b, uint8_t *p, uint32_t cap, uint8_t header)
{
    static const uint8_t code[4] = {0, 0, 0, 1};
    memset(b, 0, sizeof(*b));
    b->p = p;
    b->cap = cap;
    if (cap < 5) {
        b->full = 1;
        return 0;
    }
    memcpy(p, code, 4);
    p[4] = header;
    b->at = 5;
    return 1;
}

static inline uint32_t h264_end(H264_BITS *b) /* rbsp_trailing_bits; bytes written, 0 = did not fit */
{
    h264_u(b, 1, 1);
    while (b->bits)
        h264_u(b, 1, 0);
    return b->full ? 0 : b->at;
}
