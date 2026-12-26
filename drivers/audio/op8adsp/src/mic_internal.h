/* SPDX-License-Identifier: APSL-2.0 */
/* Windows IN2010 port, derived from instantnoodle-xnu (hk_mic.c). Modified 2026-12-02 to 2026-12-24; see NOTICE.md
 * and LICENSES/APSL-2.0.txt. */
/* mic_internal.h -- constants and types of mic.c */
#pragma once

#define AFE_CMD_REMOTE_LPASS_CORE_HW_VOTE_REQUEST   0x000100F4u
#define AFE_CMD_REMOTE_LPASS_CORE_HW_DEVOTE_REQUEST 0x000100F6u
#define AFE_PARAM_ID_CODEC_DMA_CONFIG               0x000102B8u
#define MIC_PORT                                    0xB037u
#define ASM_STREAM_CMD_OPEN_READ_V3                 0x00010DB4u
#define ASM_STREAM_CMD_SET_ENCDEC_PARAM             0x00010C10u
#define ASM_PARAM_ID_ENCDEC_ENC_CFG_BLK_V2          0x00010DA3u
#define ASM_DATA_CMD_READ_V2                        0x00010DACu
#define MIC_STREAM_PORT                             0x0201u
#define READ_TOKEN                                  0x40000000u
#define MIC_PERIODS                                 8
#define MIC_PERIOD_FRAMES                           960
#define MIC_PERIOD_BYTES                            (MIC_PERIOD_FRAMES * 2)

/* ---- register blocks (mapped on first use, only after the votes and clocks) ---- */
typedef struct {
    ULONGLONG phys;
    ULONG size;
    volatile UCHAR *base;
    PCSTR name;
} MBLOCK;

/* ---- codec reset, SoundWire pins, TX clocks, master ---- */
#define SWRM_COMP_CFG              0x0004
#define SWRM_COMP_SW_RESET         0x0008
#define SWRM_COMP_STATUS           0x0014
#define SWRM_INTERRUPT_EN          0x0204
#define SWRM_INTERRUPT_CLEAR       0x0208
#define SWRM_CPU1_INTERRUPT_EN     0x0210
#define SWRM_CMD_FIFO_WR_CMD       0x0300
#define SWRM_CMD_FIFO_RD_CMD       0x0304
#define SWRM_CMD_FIFO_STATUS       0x030c
#define SWRM_CMD_FIFO_CFG          0x0314
#define SWRM_CMD_FIFO_RD_FIFO      0x0318
#define SWRM_ENUMERATOR_CFG        0x0500
#define SWRM_MCP_FRAME_CTRL_BANK0  0x101c
#define SWRM_MCP_BUS_CTRL          0x1044
#define SWRM_MCP_CFG               0x1048
#define SWRM_MCP_SLV_STATUS        0x1090
#define SWRM_INTERRUPT_STATUS_MASK 0x1fdfd
