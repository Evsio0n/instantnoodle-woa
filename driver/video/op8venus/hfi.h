/* SPDX-License-Identifier: GPL-2.0-only */
/* hfi.h -- packets to the firmware, its answers and the recorded steps */
#pragma once
#include "venus.h"

/* Venus registers used by the HFI transport and platform. */
#define CPU_CS_A2HSOFTINTCLR 0xA001C
#define CPU_IC_SOFTINT       0xA0150
#define WRAPPER_INTR_STATUS  0xB000C
#define INTR_A2HCPU          0x4u
#define INTR_A2HWD           0x8u

enum { PumpDone, PumpTimeout, PumpFatal, PumpExpired };

ULONG64 NowUs(void);
void SleepMs(LONG ms);
ULONG Since(CTX *c);

void SetProgress(CTX *c, ULONG stage, BOOLEAN flush);
ULONG StepBegin(CTX *c, ULONG id, BOOLEAN flush);
ULONG StepEnd(CTX *c, ULONG i, ULONG status, ULONG detail);
void StepSkip(CTX *c, ULONG id, ULONG detail);

ULONG ReadVenusReg(VENUS_IO *io, ULONG off);
void WriteVenusReg(VENUS_IO *io, ULONG off, ULONG value);
ULONG WaitForEvents(CTX *c, ULONG ms, ULONG flagsMask, ULONG flags2Mask);
ULONG SendPacket(CTX *c, BOOLEAN sync);
ULONG Request(CTX *c, ULONG want, ULONG ms);
BOOLEAN Stopped(CTX *c);
ULONG SetProperty(CTX *c, ULONG ptype, const uint32_t *payload, ULONG words);
void SysInit(CTX *c);
void SysProps(CTX *c);
