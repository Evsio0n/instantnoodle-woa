/* SPDX-License-Identifier: MIT */
#pragma once
/* The internal output advertises NV12
 * overlay scaling, even though that path can scan out green. Keep
 * decode, shader sampling, render targets, other formats and RGB MPO. */
static inline unsigned op8_overlay_flags(unsigned format, unsigned flags)
{
    return format == 103u ? flags & ~0x8000u : flags;
}
static inline int op8_overlay_color(unsigned source, unsigned format, int supported)
{
    return source == 0 && format == 103u ? 0 : supported;
}
