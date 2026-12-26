/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_sound.c). Modified 2026-12-02 to 2026-12-18; see NOTICE.md and LICENSES/APSL-2.0.txt. */
/* Shared ASM and ADM opcodes, audio DMA routing and render buffers. */
#pragma once

#include <ntddk.h>

#define APR_SVC_ASM                       7
#define APR_SVC_ADM                       8
#define ADM_CMD_DEVICE_OPEN_V5            0x00010326u
#define ADM_CMDRSP_DEVICE_OPEN_V5         0x00010329u
#define ADM_CMD_DEVICE_CLOSE_V5           0x00010327u
#define ADM_CMD_MATRIX_MAP_ROUTINGS_V5    0x00010325u
#define ASM_CMD_SHARED_MEM_MAP_REGIONS    0x00010D92u
#define ASM_CMDRSP_SHARED_MEM_MAP_REGIONS 0x00010D93u
#define ASM_CMD_SHARED_MEM_UNMAP_REGIONS  0x00010D94u
#define ASM_SESSION_CMD_RUN_V2            0x00010DAAu
#define ASM_STREAM_CMD_CLOSE              0x00010BCDu
#define STREAM_PORT                       0x0101u

extern PUCHAR Buf;
extern ULONG64 BufDsp;
extern ULONG MapHandle;
BOOLEAN RouteAudio(VOID);
BOOLEAN StreamOn(ULONG *st);
VOID StreamOff(VOID);
