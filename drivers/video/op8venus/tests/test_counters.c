/* SPDX-License-Identifier: GPL-2.0-only */
/* actual decoder completion counts. */
#include <assert.h>
#include "common/venus_ioctl.h"
#include "core/counters.h"

int main(void)
{
    OP8_VENUS_COUNTERS c = {0};
    for (int i=0; i<3; ++i) {
        uint32_t codec = (uint32_t[]){OP8V_CODEC_VP9, OP8V_CODEC_H264, OP8V_CODEC_HEVC}[i];
        for (int k=0; k<4; ++k) Op8Picture(&c, codec, 3, (enum Op8PictureResult)k);
    }
    assert(c.VP9 == 1 && c.HEVC == 1 && c.H264 == 1 && c.Frames == 3);
    assert(c.Missing == 3 && c.Bad == 3 && c.Failed == 3 && c.ElapsedUs == 36 && c.LastUs == 3);
    c.Frames = UINT32_MAX;
    Op8Picture(&c, OP8V_CODEC_VP9, 200, Op8Good);
    assert(c.Frames == 4294967296ull && c.ElapsedUs == 236 && c.LastUs == 200);
}
