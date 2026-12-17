/* SPDX-License-Identifier: MIT */
#pragma once
/* The few fields of the VP9 uncompressed header (specification 6.2) that the layer needs. The data comes from web video, so every bit is checked
   against the length first. Profile 0 only (8-bit 4:2:0). */
#include <stdint.h>
typedef struct { uint32_t Key, Show, ShowExisting, Refresh, Width, Height; } VP9_HEAD;     /* Width/Height 0 = the size of the reference picture */
typedef struct { const uint8_t *p; uint32_t bits, at, bad; } VP9_BITS;
static inline uint32_t vp9_bits(VP9_BITS *b, uint32_t n)
{
    uint32_t v = 0;
    if (n > b->bits - b->at) { b->bad = 1; return 0; }
    for (; n; --n, ++b->at) v = v << 1 | (b->p[b->at >> 3] >> (7 - (b->at & 7)) & 1u);
    return v;
}
/* 1 = ok */
static inline int vp9_head(const uint8_t *p, uint32_t bytes, VP9_HEAD *h)
{
    VP9_BITS b = { p, bytes > 64 ? 512 : bytes * 8, 0, 0 };
    uint32_t inter, error, intra = 0;
    h->Key = h->Show = h->ShowExisting = h->Refresh = h->Width = h->Height = 0;
    if (vp9_bits(&b, 2) != 2 || vp9_bits(&b, 2) != 0) return 0;             /* frame marker, profile 0 */
    if (vp9_bits(&b, 1)) { vp9_bits(&b, 3); h->ShowExisting = h->Show = 1; return !b.bad; }
    inter = vp9_bits(&b, 1); h->Show = vp9_bits(&b, 1); error = vp9_bits(&b, 1);
    if (!inter) {
        h->Key = 1; h->Refresh = 0xFF;
        if (vp9_bits(&b, 24) != 0x498342) return 0;
        if (vp9_bits(&b, 3) == 7) return 0;                                  /* sRGB is 4:4:4, not profile 0 */
        vp9_bits(&b, 1);
    } else {
        if (!h->Show) intra = vp9_bits(&b, 1);
        if (!error) vp9_bits(&b, 2);
        if (intra && vp9_bits(&b, 24) != 0x498342) return 0;
        h->Refresh = vp9_bits(&b, 8);
        if (!intra) return !b.bad;
    }
    h->Width = vp9_bits(&b, 16) + 1; h->Height = vp9_bits(&b, 16) + 1;
    return !b.bad;
}
/* the slot a hidden frame can be shown from; 0xFFFFFFFF if it keeps none */
static inline uint32_t vp9_slot(const VP9_HEAD *h)
{
    uint32_t i;
    for (i = 0; i < 8; ++i) if (h->Refresh >> i & 1) return i;
    return 0xFFFFFFFFu;
}
