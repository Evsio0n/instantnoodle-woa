/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_adsp.c, hk_sound.c). Modified 2026-12-02 to 2026-12-18; see NOTICE.md and LICENSE-APSL-2.0.txt. */
/* AFE clock and port commands shared by playback and capture. */
#pragma once

#include <ntddk.h>

#define APR_SVC_AFE                       4
#define AFE_PORT_CMD_DEVICE_START         0x000100E5u
#define AFE_PORT_CMD_DEVICE_STOP          0x000100E6u
#define AFE_MODULE_AUDIO_DEV_INTERFACE    0x0001020Cu
#define AFE_MODULE_CLOCK_SET              0x0001028Fu
#define AFE_PARAM_ID_CLOCK_SET            0x00010290u
#define PORT_TERT_MI2S_RX                 0x1004u

extern BOOLEAN PortOn;
BOOLEAN AfeServiceParam(ULONG module, ULONG param, const VOID *data, USHORT size, ULONG *status);
BOOLEAN AfePortParam(USHORT port, ULONG module, ULONG param, const VOID *data, USHORT size, ULONG *status);
ULONG AfeOn(ULONG *dspStatus);
VOID AfeOff(VOID);
