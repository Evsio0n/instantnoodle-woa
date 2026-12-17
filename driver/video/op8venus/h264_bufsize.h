/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
/* 2026-12-16: host-side buffer sizes for the IRIS2 (HFI 6xx) H.264 decoder, from Linux 7.3.1
   drivers/media/platform/qcom/venus/hfi_plat_bufs_v6.c (line numbers there). Same use as vp9_bufsize.h. Every function here
   was compared with that file itself on the host. Progressive only: op8venus refuses interlaced streams. */
#include "vp9_bufsize.h"

#define V6_H264_OUTPUT_MIN_COUNT 18u                    /* output_buffer_count :1170-1174 */

static inline uint32_t v6_h264_scratch(uint32_t w, uint32_t h)                          /* h264d_scratch_size :287-297, :268-285 */
{
    uint32_t product = V6_ALIGN(w, 16) * V6_ALIGN(h, 16);
    uint32_t yuv = (v6_max(product, V6_BIN_BUFFER_THRESHOLD) * 3u) >> 1;
    return V6_ALIGN(yuv, V6_HFI_DMA_ALIGNMENT) + V6_ALIGN(yuv * 3u, V6_HFI_DMA_ALIGNMENT);      /* HDR ratio 1, RES ratio 3 :83-84 */
}

static inline uint32_t v6_h264_comv(uint32_t w, uint32_t h, uint32_t count)             /* hfi_iris2_h264d_comv_size :467-492 */
{
    uint32_t mw = (w + 15u) >> 4, half = (((h + 15u) >> 4) + 1u) >> 1;
    uint32_t zero = V6_ALIGN(V6_ALIGN(V6_ALIGN(mw << 2, 16) * half, 64) << 1, 512);
    uint32_t col = V6_ALIGN(V6_ALIGN(V6_ALIGN(mw << 7, 16) * half, 64) << 1, 512);
    return (col + zero + 256u * 2u) * count + 512u;                                     /* SIZE_H264D_BUFTAB_T 256 :48 */
}

static inline uint32_t v6_h264_non_comv(uint32_t w, uint32_t h, uint32_t pipes)         /* hfi_iris2_h264d_non_comv_size :515-544 */
{
    uint32_t a = V6_HFI_DMA_ALIGNMENT, mw = (w + 15u) >> 4, mh = (h + 15u) >> 4;
    uint32_t cmds = ((V6_ALIGN(h, 32) + 15u) >> 4) * 12u;
    if (cmds > 1800u) cmds = 1800u;                                                     /* H264D_MAX_SLICE :46 */
    uint32_t vpp = cmds * 512u;                                                         /* :502-513 */
    if (vpp > 1u << 20) vpp = 1u << 20;
    uint32_t size = V6_ALIGN(cmds * 128u, a) + V6_ALIGN(vpp, a) +                       /* :494-500 */
                    V6_ALIGN(32u * 2048u, a) +                                          /* NUM_HW_PIC_BUF * SIZE_H264D_HW_PIC_T */
                    V6_ALIGN(640u * V6_ALIGN(w, 16) * 3u, a) +                          /* LB_FE_TOP_DATA :55 */
                    V6_ALIGN(64u * mw, a) + V6_ALIGN(64u * mh, a) * pipes +             /* LB_FE_TOP_CTRL, LB_FE_LEFT_CTRL */
                    V6_ALIGN(16u * mw, a) + V6_ALIGN(16u * mh, a) * pipes +             /* LB_SE_TOP_CTRL, LB_SE_LEFT_CTRL */
                    V6_ALIGN(64u * 2u * 3u * mw, a) + V6_ALIGN(mw << 7, a) +            /* LB_PE_TOP_DATA, LB_VSP_TOP */
                    V6_ALIGN(V6_ALIGN(h, 16) * 32u, a) * 2u +                           /* LB_RECON_DMA_METADATA_WR */
                    V6_ALIGN(((w + 63u) >> 6) * ((h + 63u) >> 6) * 128u, a);            /* QP */
    return V6_ALIGN(size, a);
}

static inline uint32_t v6_h264_scratch1(uint32_t w, uint32_t h, int split, uint32_t pipes)      /* h264d_scratch1_size :633-645 */
{
    return v6_h264_comv(w, h, 32u) + v6_h264_non_comv(w, h, pipes) + (split ? v6_size_vpss_lb(w, h, pipes) : 0u);     /* VB2_MAX_FRAME 32 */
}

static inline uint32_t v6_h264_persist1(void) { return V6_ALIGN(512u * (256u + 32u) + 32u * 4096u, V6_HFI_DMA_ALIGNMENT); }   /* :1015-1019 */
