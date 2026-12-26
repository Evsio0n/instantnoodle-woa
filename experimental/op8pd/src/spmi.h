/* SPDX-License-Identifier: MIT */
/* spmi.h -- arbiter channels and shared MMIO accessors */
#pragma once
#include "op8pd.h"

#define SPMI_CHNLS 0x0c600000ULL
extern ULONG SpmiFails;
volatile UCHAR *MapRegisters(ULONGLONG p, SIZE_T n, BOOLEAN rw);
ULONG ReadReg(volatile UCHAR *b, ULONG o);
VOID WriteReg(volatile UCHAR *b, ULONG o, ULONG v);
LONG SpmiChannel(ULONG id, BOOLEAN writable, ULONG *owner);
volatile UCHAR *MapSpmiPage(ULONGLONG pa);
VOID UnmapPages(VOID);
BOOLEAN SpmiRead(LONG ch, UCHAR reg, UCHAR *v);
UCHAR ReadPmicReg(LONG ch, UCHAR r);
BOOLEAN SpmiWriteRaw(LONG ch, UCHAR reg, UCHAR v);
