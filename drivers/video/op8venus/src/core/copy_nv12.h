/* SPDX-License-Identifier: GPL-2.0-only
 *  Copy only visible NV12 bytes from
 * synchronized OUTPUT2 into the validated output MDL. The firmware can
 * place extra rows between Y and UV, even with matching horizontal strides.
 * The caller supplies disjoint buffers and has synchronized both planes. */
#pragma once
#include <stddef.h>
#include <stdint.h>

static inline void op8_copy_nv12(uint8_t *dst, uint32_t pitch,
                                 const uint8_t *src, uint32_t stride, size_t uv,
                                 uint32_t width, uint32_t height)
{
    size_t offset = (size_t)pitch * height;
    if (width == pitch && width == stride) {
        RtlCopyMemory(dst, src, offset);
        RtlCopyMemory(dst + offset, src + uv, (size_t)pitch * (height / 2));
        return;
    }
    for (uint32_t row = 0; row < height + height / 2; ++row) {
        size_t at = row < height ? (size_t)row * stride : uv + (size_t)(row-height) * stride;
        RtlCopyMemory(dst + (size_t)row * pitch, src + at, width);
    }
}
