/* SPDX-License-Identifier: GPL-2.0-only */
/* Host buffer requirements for IRIS2. The calculations use 32-bit arithmetic
   as in Linux 7.3.1 drivers/media/platform/qcom/venus/hfi_plat_bufs_v6.c
   and helpers.c. See platform_get_bufreq (helpers.c:619-665), bufreq_dec
   (hfi_plat_bufs_v6.c:1182-1257) and output_buffer_count (:1157-1180). */
#include "bufsize.h"

#define V6_HFI_DMA_ALIGNMENT 256u                       /* v6.c:24 */
#define V6_MAX_FE_NBR_CTRL_LINE 64u                     /* MAX_FE_NBR_CTRL_LCU{64,32,16}_LINE_BUFFER_SIZE :25-28 */
#define V6_MAX_SE_NBR_CTRL_LINE (128u / 8u)             /* MAX_SE_NBR_CTRL_LCU{64,32,16}_LINE_BUFFER_SIZE :33-35 */
#define V6_MAX_TILE_COLUMNS 32u                         /* :41 */
#define V6_BIN_BUFFER_THRESHOLD (1280u * 736u)          /* :45 */
#define V6_HDR10_HIST_EXTRADATA_SIZE 4096u              /* :230 */
#define V6_NUM_MBS_4K ((((4096u + 15u) >> 4) * ((2304u + 15u) >> 4)))   /* :227 */
#define V6_MB_SIZE_IN_PIXEL (16u * 16u)                 /* :228 */

static inline uint32_t v6_vpxd_lb_fe_left_ctrl(uint32_t w, uint32_t h)        /* :152-161 */
{
    (void)w;
    return v6_max3(((h + 15u) >> 4) * V6_MAX_FE_NBR_CTRL_LINE, ((h + 31u) >> 5) * V6_MAX_FE_NBR_CTRL_LINE,
                   ((h + 63u) >> 6) * V6_MAX_FE_NBR_CTRL_LINE);
}
static inline uint32_t v6_vpxd_lb_se_left_ctrl(uint32_t w, uint32_t h)        /* :168-177 */
{
    (void)w;
    return v6_max3(((h + 15u) >> 4) * V6_MAX_SE_NBR_CTRL_LINE, ((h + 31u) >> 5) * V6_MAX_SE_NBR_CTRL_LINE,
                   ((h + 63u) >> 6) * V6_MAX_SE_NBR_CTRL_LINE);
}
#define V6_VPXD_LB_FE_TOP_CTRL(w) ((V6_ALIGN((w), 64) + 8u) * 10u * 2u)                     /* :163-164 */
#define V6_VPXD_LB_SE_TOP_CTRL(w) ((((w) + 15u) >> 4) * V6_MAX_FE_NBR_CTRL_LINE)            /* :165-166 */
#define V6_VPXD_LB_RECON_DMA_METADATA_WR(h) V6_ALIGN((V6_ALIGN((h), 16) / (4u / 2u)) * 64u, 32)   /* :179-180 */
#define V6_VP9D_LB_FE_TOP_DATA(w) ((V6_ALIGN(V6_ALIGN((w), 16), 64) + 8u) * 10u * 2u)       /* :183-184 */
#define V6_VP9D_LB_PE_TOP_DATA(w) ((V6_ALIGN(V6_ALIGN((w), 16), 64) >> 6) * 176u)           /* :187-188 */
#define V6_VP9D_LB_VSP_TOP(w) (((V6_ALIGN(V6_ALIGN((w), 16), 64) >> 6) * 64u * 8u) + 256u)  /* :191-192 */
#define V6_IRIS2_VP9D_COMV_SIZE ((((8192u + 63u) >> 6) * ((4320u + 63u) >> 6) * 8u * 8u * 2u * 8u))   /* :194-195 */

static inline uint32_t v6_size_vpss_lb(uint32_t w, uint32_t h, uint32_t pipes)  /* :232-266 (4tap/div2 terms 0) */
{
    (void)pipes;
    uint32_t luma = V6_ALIGN(w, 32) / 32u * 256u;
    luma = V6_ALIGN(luma, V6_HFI_DMA_ALIGNMENT) + (V6_MAX_TILE_COLUMNS - 1u) * 256u;
    luma = v6_max(luma, 32u * V6_ALIGN(h, 16));
    uint32_t chroma = luma;
    uint32_t llb_y = V6_ALIGN((V6_ALIGN(h, 16) / 2u) * 64u, 32), llb_uv = llb_y;
    return luma + chroma + llb_uv + llb_y;
}

/* HFI_BUFFER_INTERNAL_SCRATCH (0x6 on v6): vpxd_scratch_size, :329-354 (progressive) */
uint32_t v6_vp9_scratch(uint32_t w, uint32_t h)
{
    uint32_t yuv = V6_ALIGN(w, 16) * V6_ALIGN(h, 16) * 3u / 2u;
    uint32_t b1 = v6_max(yuv, (V6_BIN_BUFFER_THRESHOLD * 3u) >> 1);
    b1 *= 2u * 1u / 2u;                                  /* CONCURENCY_LVL * HDR_NUM / HDR_DEN, :197-199 */
    uint32_t b2 = v6_max(yuv, (V6_BIN_BUFFER_THRESHOLD * 3u) >> 1);
    b2 *= 2u * 3u / 2u;                                  /* CONCURENCY_LVL * RES_NUM / RES_DEN, :200-201 */
    return V6_ALIGN(b1 + b2, V6_HFI_DMA_ALIGNMENT);
}

/* HFI_BUFFER_INTERNAL_SCRATCH_1 (0x7): vp9d_scratch1_size, :691-720; split = opb is OUTPUT2 (helpers.c:645-646) */
uint32_t v6_vp9_scratch1(uint32_t w, uint32_t h, int split, uint32_t pipes)
{
    uint32_t a = V6_HFI_DMA_ALIGNMENT;
    uint32_t size = V6_ALIGN(v6_vpxd_lb_fe_left_ctrl(w, h), a) * pipes +
                    V6_ALIGN(v6_vpxd_lb_se_left_ctrl(w, h), a) * pipes +
                    V6_ALIGN(V6_VP9D_LB_VSP_TOP(w), a) +
                    V6_ALIGN(V6_VPXD_LB_FE_TOP_CTRL(w), a) +
                    2u * V6_ALIGN(V6_VPXD_LB_RECON_DMA_METADATA_WR(h), a) +
                    V6_ALIGN(V6_VPXD_LB_SE_TOP_CTRL(w), a) +
                    V6_ALIGN(V6_VP9D_LB_PE_TOP_DATA(w), a) +
                    V6_ALIGN(V6_VP9D_LB_FE_TOP_DATA(w), a);
    return size + (split ? v6_size_vpss_lb(w, h, pipes) : 0u) + V6_HDR10_HIST_EXTRADATA_SIZE;
}

/* HFI_BUFFER_INTERNAL_PERSIST_1 (0x5): vp9d_persist1_size, :1033-1043 */
uint32_t v6_vp9_persist1(void)
{
    uint32_t a = V6_HFI_DMA_ALIGNMENT;
    return V6_ALIGN((32u + 4u) * 3840u, a) +             /* VP9_NUM_PROBABILITY_TABLE_BUF * VP9_PROB_TABLE_SIZE */
           V6_ALIGN(V6_IRIS2_VP9D_COMV_SIZE, a) +
           V6_ALIGN(34u, a) +                            /* MAX_SUPERFRAME_HEADER_LEN :211 */
           V6_ALIGN(3u * 128u, a) +                      /* VP9_UDC_HEADER_BUF_SIZE :210 */
           V6_ALIGN(32u * V6_ALIGN(32u * 4u * 4u, 32), a);   /* VP9_NUM_FRAME_INFO_BUF * CCE_TILE_OFFSET_SIZE */
}

/* HFI_BUFFER_INPUT: calculate_dec_input_frame_size, :1117-1154 (VP9: 4K MBs, div 1, x1.25) */
uint32_t v6_vp9_input_linux(uint32_t w, uint32_t h)
{
    uint32_t mbs = (V6_ALIGN(h, 16) * V6_ALIGN(w, 16)) / 256u;
    uint32_t base = V6_NUM_MBS_4K, div = 1u;
    if (mbs > V6_NUM_MBS_4K) { div = 4u; base = mbs; }   /* max_mbs_per_frame in Linux; unused below 4K */
    uint32_t fs = base * V6_MB_SIZE_IN_PIXEL * 3u / 2u / div;
    fs += fs >> 2;
    return V6_ALIGN(fs, 4096);
}
/* What a V4L2 client gets by default for a compressed buffer: venus_helper_get_framesz, helpers.c:1107-1112 */
uint32_t v6_compressed_v4l2(uint32_t w, uint32_t h)
{
    uint32_t sz = V6_ALIGN(h, 32) * V6_ALIGN(w, 32) * 3u / 2u / 2u;
    if (w < 1280u || h < 720u) sz *= 8u;
    return V6_ALIGN(sz, 4096);
}

/* Raw frame sizes: get_framesize_raw_nv12 / _nv12_ubwc, helpers.c:944-987 */
uint32_t v6_nv12_y_stride(uint32_t w) { return V6_ALIGN(w, 128); }
uint32_t v6_nv12_y_scanlines(uint32_t h) { return V6_ALIGN(h, 32); }
static inline uint32_t v6_nv12_uv_scanlines(uint32_t h) { return V6_ALIGN((h + 1u) >> 1, 16); }
uint32_t v6_nv12_bytes(uint32_t w, uint32_t h)
{
    return V6_ALIGN(v6_nv12_y_stride(w) * v6_nv12_y_scanlines(h) + V6_ALIGN(w, 128) * v6_nv12_uv_scanlines(h), 4096);
}
uint32_t v6_nv12_ubwc_bytes(uint32_t w, uint32_t h)
{
    uint32_t y_meta = V6_ALIGN(V6_ALIGN((w + 31u) / 32u, 64) * V6_ALIGN((h + 7u) / 8u, 16), 4096);
    uint32_t y_stride = V6_ALIGN(w, 128);
    uint32_t y_plane = V6_ALIGN(y_stride * V6_ALIGN(h, 32), 4096);
    uint32_t uv_meta = V6_ALIGN(V6_ALIGN((w / 2u + 15u) / 16u, 64) * V6_ALIGN((h / 2u + 7u) / 8u, 16), 4096);
    uint32_t uv_plane = V6_ALIGN(V6_ALIGN(w, 128) * V6_ALIGN(h / 2u, 32), 4096);
    return V6_ALIGN(y_meta + y_plane + uv_meta + uv_plane + v6_max(16384u, y_stride * 48u), 4096);
}

/* H.264 */
uint32_t v6_h264_scratch(uint32_t w, uint32_t h)                          /* h264d_scratch_size :287-297, :268-285 */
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

uint32_t v6_h264_scratch1(uint32_t w, uint32_t h, int split, uint32_t pipes)      /* h264d_scratch1_size :633-645 */
{
    return v6_h264_comv(w, h, 32u) + v6_h264_non_comv(w, h, pipes) + (split ? v6_size_vpss_lb(w, h, pipes) : 0u);     /* VB2_MAX_FRAME 32 */
}

uint32_t v6_h264_persist1(void) { return V6_ALIGN(512u * (256u + 32u) + 32u * 4096u, V6_HFI_DMA_ALIGNMENT); }   /* :1015-1019 */

/* HEVC */
uint32_t v6_h265_scratch(uint32_t w, uint32_t h)                          /* h265d_scratch_size, size_h265d_hw_bin_buffer */
{
    uint32_t product = V6_ALIGN(w, 16) * V6_ALIGN(h, 16);
    uint32_t yuv = (v6_max(product, V6_BIN_BUFFER_THRESHOLD) * 3u) >> 1;
    return 2u * V6_ALIGN(yuv * 2u, V6_HFI_DMA_ALIGNMENT);                               /* HDR ratio 2, RES ratio 2 */
}

static inline uint32_t v6_h265_comv(uint32_t w, uint32_t h, uint32_t count)             /* hfi_iris2_h265d_comv_size */
{
    return V6_ALIGN((((w + 15u) >> 4) * ((h + 15u) >> 4)) << 8, 512) * count + 512u;
}

static inline uint32_t v6_h265_non_comv(uint32_t w, uint32_t h, uint32_t pipes)         /* hfi_iris2_h265d_non_comv_size */
{
    uint32_t a = V6_HFI_DMA_ALIGNMENT, mw = (w + 15u) >> 4, lw = V6_ALIGN(w, 64) / 16u, lh = V6_ALIGN(h, 64) / 16u;
    uint32_t cmds = lw * lh * 32u;                                                      /* NUM_HW_PIC_BUF 32 */
    if (cmds > 3601u) cmds = 3601u;                                                     /* H265D_MAX_SLICE + 1 */
    uint32_t vpp = V6_ALIGN(2u * V6_ALIGN(cmds, 4) * 256u, a);                          /* size_h265d_vpp_cmd_buf */
    if (vpp > 1u << 20) vpp = 1u << 20;                                                 /* VPP_CMD_MAX_SIZE */
    uint32_t size = V6_ALIGN(2u * cmds * 64u, a) + vpp +                                /* size_h265d_bse_cmd_buf */
                    V6_ALIGN(32u * 20u * 22u * 4u, a) +
                    V6_ALIGN(2u * 2u * lw * lh, a) +
                    V6_ALIGN(32u * 2048u, a) +                                          /* NUM_HW_PIC_BUF * SIZE_H265D_HW_PIC_T */
                    V6_ALIGN(640u * (V6_ALIGN(w, 64) + 8u) * 2u, a) +                   /* LB_FE_TOP_DATA */
                    V6_ALIGN(64u * lw, a) + V6_ALIGN(64u * lh, a) * pipes +             /* LB_FE_TOP_CTRL, LB_FE_LEFT_CTRL */
                    V6_ALIGN((h + 63u) / 8u * 16u, a) * pipes +                         /* LB_SE_LEFT_CTRL: the largest of its three */
                    V6_ALIGN(128u * mw, a) + V6_ALIGN(64u * 2u * 3u * mw, a) +          /* LB_SE_TOP_CTRL, LB_PE_TOP_DATA */
                    V6_ALIGN(((w + 63u) >> 6) * 128u, a) +                              /* LB_VSP_TOP */
                    V6_ALIGN(((h + 63u) >> 6) * 128u, a) * pipes +                      /* LB_VSP_LEFT */
                    V6_ALIGN(V6_ALIGN(h, 16) * 32u, a) * 4u +                           /* LB_RECON_DMA_METADATA_WR */
                    V6_ALIGN(((w + 63u) >> 6) * ((h + 63u) >> 6) * 128u, a);            /* QP */
    return V6_ALIGN(size, a);
}

uint32_t v6_h265_scratch1(uint32_t w, uint32_t h, int split, uint32_t pipes)      /* h265d_scratch1_size */
{
    return v6_h265_comv(w, h, 32u) + v6_h265_non_comv(w, h, pipes) + (split ? v6_size_vpss_lb(w, h, pipes) : 0u) + V6_HDR10_HIST_EXTRADATA_SIZE;     /* VB2_MAX_FRAME 32 */
}

uint32_t v6_h265_persist1(void)                                           /* h265d_persist1_size: slice lists, tile table, SEI data */
{
    return V6_ALIGN(1024u * 100u + (128u * 32u + 1u) * 4u + 32u * 4096u, V6_HFI_DMA_ALIGNMENT);
}
