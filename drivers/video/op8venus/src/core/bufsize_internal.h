/* SPDX-License-Identifier: GPL-2.0-only */
/* bufsize_internal.h -- constants and types of bufsize.c */
#pragma once

#define V6_HFI_DMA_ALIGNMENT                256u           /* v6.c:24 */
#define V6_MAX_FE_NBR_CTRL_LINE             64u            /* MAX_FE_NBR_CTRL_LCU{64,32,16}_LINE_BUFFER_SIZE :25-28 */
#define V6_MAX_SE_NBR_CTRL_LINE             (128u / 8u)    /* MAX_SE_NBR_CTRL_LCU{64,32,16}_LINE_BUFFER_SIZE :33-35 */
#define V6_MAX_TILE_COLUMNS                 32u            /* :41 */
#define V6_BIN_BUFFER_THRESHOLD             (1280u * 736u) /* :45 */
#define V6_HDR10_HIST_EXTRADATA_SIZE        4096u          /* :230 */
#define V6_NUM_MBS_4K                       ((((4096u + 15u) >> 4) * ((2304u + 15u) >> 4)))              /* :227 */
#define V6_MB_SIZE_IN_PIXEL                 (16u * 16u)                                                  /* :228 */
#define V6_VPXD_LB_FE_TOP_CTRL(w)           ((V6_ALIGN((w), 64) + 8u) * 10u * 2u)                        /* :163-164 */
#define V6_VPXD_LB_SE_TOP_CTRL(w)           ((((w) + 15u) >> 4) * V6_MAX_FE_NBR_CTRL_LINE)               /* :165-166 */
#define V6_VPXD_LB_RECON_DMA_METADATA_WR(h) V6_ALIGN((V6_ALIGN((h), 16) / (4u / 2u)) * 64u, 32)          /* :179-180 */
#define V6_VP9D_LB_FE_TOP_DATA(w)           ((V6_ALIGN(V6_ALIGN((w), 16), 64) + 8u) * 10u * 2u)          /* :183-184 */
#define V6_VP9D_LB_PE_TOP_DATA(w)           ((V6_ALIGN(V6_ALIGN((w), 16), 64) >> 6) * 176u)              /* :187-188 */
#define V6_VP9D_LB_VSP_TOP(w)               (((V6_ALIGN(V6_ALIGN((w), 16), 64) >> 6) * 64u * 8u) + 256u) /* :191-192 */
#define V6_IRIS2_VP9D_COMV_SIZE             ((((8192u + 63u) >> 6) * ((4320u + 63u) >> 6) * 8u * 8u * 2u * 8u)) /* :194-195 */
