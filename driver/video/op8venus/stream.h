/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
/* Minimal framing checks on nonempty DECODE input, without parsing slices. */
#include <stdint.h>

/* VP9 Annex B: is there a superframe index at the end? A decoder request must hold one frame. */
static inline int vp9_is_superframe(const uint8_t *f, uint32_t bytes)
{
    uint8_t m = f[bytes - 1];
    if ((m & 0xe0) != 0xc0)
        return 0;
    uint32_t k = 2 + (((m >> 3) & 3u) + 1) * ((m & 7u) + 1);
    return bytes >= k && f[bytes - k] == m;
}

/* H.264: an access unit starts with an Annex B start code and a NAL header (forbidden_zero_bit 0). */
static inline int h264_starts_with_nal(const uint8_t *f, uint32_t bytes)
{
    uint32_t z = 0;
    while (z < bytes && z < 4 && !f[z])
        ++z;
    return z >= 2 && z + 1 < bytes && f[z] == 1 && !(f[z + 1] & 0x80);
}

/* HEVC: the same with a two-byte NAL header: base layer (nuh_layer_id 0), nuh_temporal_id_plus1 not 0. */
static inline int hevc_starts_with_nal(const uint8_t *f, uint32_t bytes)
{
    uint32_t z = 0;
    while (z < bytes && z < 4 && !f[z])
        ++z;
    return z >= 2 && z + 2 < bytes && f[z] == 1 && !(f[z + 1] & 0x81) && !(f[z + 2] & 0xF8) && (f[z + 2] & 7);
}
