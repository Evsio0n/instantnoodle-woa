/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
/* Linux Venus v6 buffer sizes in bytes, for progressive split-output decode. */
#include <stdint.h>

#define V6_ALIGN(x, a) ((((uint32_t)(x)) + ((uint32_t)(a) - 1u)) & ~((uint32_t)(a) - 1u))
static inline uint32_t v6_max(uint32_t a, uint32_t b) { return a > b ? a : b; }
static inline uint32_t v6_max3(uint32_t a, uint32_t b, uint32_t c) { return v6_max(v6_max(a, b), c); }
#define V6_VP9_OUTPUT_MIN_COUNT 11u                     /* output_buffer_count :1166-1168; vdec.c:1513-1516 */
#define V6_H264_OUTPUT_MIN_COUNT 18u                    /* output_buffer_count :1170-1174 */
#define V6_H265_OUTPUT_MIN_COUNT 18u                    /* the same */

uint32_t v6_vp9_scratch(uint32_t w, uint32_t h);
uint32_t v6_vp9_scratch1(uint32_t w, uint32_t h, int split, uint32_t pipes);
uint32_t v6_vp9_persist1(void);
uint32_t v6_vp9_input_linux(uint32_t w, uint32_t h);
uint32_t v6_compressed_v4l2(uint32_t w, uint32_t h);
uint32_t v6_nv12_y_stride(uint32_t w);
uint32_t v6_nv12_y_scanlines(uint32_t h);
uint32_t v6_nv12_bytes(uint32_t w, uint32_t h);
uint32_t v6_nv12_ubwc_bytes(uint32_t w, uint32_t h);
uint32_t v6_h264_scratch(uint32_t w, uint32_t h);
uint32_t v6_h264_scratch1(uint32_t w, uint32_t h, int split, uint32_t pipes);
uint32_t v6_h264_persist1(void);
uint32_t v6_h265_scratch(uint32_t w, uint32_t h);
uint32_t v6_h265_scratch1(uint32_t w, uint32_t h, int split, uint32_t pipes);
uint32_t v6_h265_persist1(void);
