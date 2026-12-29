/* SPDX-License-Identifier: MIT
 *  IN2010 VCM video-mem request.
 * Linux drivers/media/platform/qcom/venus/{core.c,pm_helpers.c}:
 * SM8250 8-bit decoder upper row, 2073600 macroblocks/s, average
 * 2403000 kB/s and peak zero. Apply one path request to the upstream
 * SF and shared downstream DDR. Do not add it twice on a shared node.
 * The Windows VCM ABI has no frame rate. Use a 60 Hz envelope for the
 * two standard UHD dimensions only, never a guessed rate from a stall.
 */
#pragma once
/* V1 retained transaction report. */
#define OP8_VCM_REPORT_WORDS 38u
#define OP8_VCM_SF_MASK 0x73u
#define OP8_VCM_UHD_BPS 2403000000ULL
static inline int Op8VcmUhd(unsigned width,unsigned height)
{
    return (width==3840 || width==4096) && height==2160;
}
