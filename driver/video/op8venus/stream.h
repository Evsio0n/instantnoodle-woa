/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
/* 2026-12-16: what the op8vd6 driver, the simulator (test_sim.c) and the Mac reference tool
   (refhash.c) share: the IVF reader and the picture hash. The IVF file comes from disk, so every size is checked against the bytes
   that are really there. */
#include <stdint.h>

typedef struct {
    const uint8_t *data;
    uint32_t bytes, width, height, frames, largest;
} IVF;

static inline uint32_t ivf_u32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* Frame at *pos (first one at 32). Returns 1 and moves *pos, or 0 at the end / on a broken size. */
static inline int ivf_next(const IVF *s, uint32_t *pos, const uint8_t **frame, uint32_t *size)
{
    if (*pos > s->bytes || s->bytes - *pos < 12) return 0;
    uint32_t n = ivf_u32(s->data + *pos);
    if (!n || n > s->bytes - *pos - 12) return 0;
    *frame = s->data + *pos + 12;
    *size = n;
    *pos += 12 + n;
    return 1;
}

/* 0 = ok; 1 short, 2 not IVF v0, 3 not VP9, 4 size outside 128..4096 x 128..2304 (v6 VP9 minimum, 4K buffers) or odd, 5 no frames or
   trailing bytes */
static inline int ivf_open(IVF *s, const uint8_t *data, uint32_t bytes)
{
    s->data = data; s->bytes = bytes; s->frames = s->largest = 0;
    if (bytes < 44) return 1;
    if (ivf_u32(data) != 0x46494B44u || data[4] || data[5] || data[6] != 32 || data[7]) return 2;
    if (ivf_u32(data + 8) != 0x30395056u) return 3;
    s->width = data[12] | (uint32_t)data[13] << 8;
    s->height = data[14] | (uint32_t)data[15] << 8;
    if (s->width < 128 || s->width > 4096 || s->height < 128 || s->height > 2304 || ((s->width | s->height) & 1)) return 4;
    uint32_t pos = 32, size;
    const uint8_t *f;
    while (ivf_next(s, &pos, &f, &size)) { s->frames++; if (size > s->largest) s->largest = size; }
    return s->frames && pos == bytes ? 0 : 5;
}

/* Hash of the visible NV12 picture, row by row (luma rows, then interleaved chroma rows), 8 bytes at a time. Not cryptographic: it
   only has to notice any wrong byte. Each step is a bijection of h for a fixed word, so one different word always changes the result. */
#define PIC_HASH_SEED 0x6F70387664360001ull
static inline uint64_t pic_hash_row(uint64_t h, const uint8_t *row, uint32_t bytes)
{
    uint32_t i = 0;
    for (; i + 8 <= bytes; i += 8) {
        uint64_t w = (uint64_t)ivf_u32(row + i) | (uint64_t)ivf_u32(row + i + 4) << 32;
        h ^= w; h = (h << 29 | h >> 35) * 0x9E3779B97F4A7C15ull;
    }
    for (; i < bytes; ++i) { h ^= row[i]; h = (h << 29 | h >> 35) * 0x9E3779B97F4A7C15ull; }
    return h;
}

/* VP9 Annex B: is there a superframe index at the end? A decoder request must hold one frame. */
static inline int vp9_is_superframe(const uint8_t *f, uint32_t bytes)
{
    uint8_t m = f[bytes - 1];
    if ((m & 0xe0) != 0xc0) return 0;
    uint32_t k = 2 + (((m >> 3) & 3u) + 1) * ((m & 7u) + 1);
    return bytes >= k && f[bytes - k] == m;
}

/* H.264: an access unit starts with an Annex B start code and a NAL header (forbidden_zero_bit 0). */
static inline int h264_starts_with_nal(const uint8_t *f, uint32_t bytes)
{
    uint32_t z = 0;
    while (z < bytes && z < 4 && !f[z]) ++z;
    return z >= 2 && z + 1 < bytes && f[z] == 1 && !(f[z + 1] & 0x80);
}
