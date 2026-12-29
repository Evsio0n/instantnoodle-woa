/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
/* Venus counters. The device lock
 * serializes writers. Keep all values aligned and live until PCW closes.
 * A successful picture is a decode output, independent of presentation. */
#include <stdint.h>
typedef struct {
    volatile uint64_t Frames, Requests, InputBytes, ElapsedUs, Bad, Missing, Failed;
    volatile uint64_t Sessions, Active, Width, Height, VP9, H264, HEVC, LastUs;
} OP8_VENUS_COUNTERS;
enum Op8PictureResult { Op8Good, Op8Damaged, Op8Missing, Op8Failed };
static inline void Op8Picture(OP8_VENUS_COUNTERS *c, uint32_t codec, uint64_t us, enum Op8PictureResult result)
{
    c->LastUs = us;
    c->ElapsedUs += us;
    switch (result) {
    case Op8Good:
        if (codec == OP8V_CODEC_VP9) ++c->VP9;
        else if (codec == OP8V_CODEC_H264) ++c->H264;
        else if (codec == OP8V_CODEC_HEVC) ++c->HEVC;
        ++c->Frames;
        break;
    case Op8Damaged: ++c->Bad; break;
    case Op8Missing: ++c->Missing; break;
    case Op8Failed: ++c->Failed; break;
    }
}
