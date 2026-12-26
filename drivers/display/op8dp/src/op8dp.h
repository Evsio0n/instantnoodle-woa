/* SPDX-License-Identifier: MIT */
/*
 * op8dp.h -- op8dp.sys, the USB-C DisplayPort keeper of the OnePlus 8 (Windows ARM64).
 * USB Power Delivery on the PM8150B's PD PHY, DisplayPort mode, the side-band switch FSA4480 and the shared PHY set to
 * DP; the display is read over AUX before Windows hears of it. op8pep sets the DisplayPort clocks, the display driver
 * trains the link.
 */
#pragma once
#include <ntifs.h>
#include <ntstrsafe.h>
#include "core/dp_hw.h"

/* op8dp.c */
VOID LogPrint(PCSTR format, ...);
VOID LogFlush(VOID);
VOID SaveValue(PCWSTR name, ULONG value);
ULONG ReadValue(PCWSTR name, ULONG otherwise);
ULONG NowMs(VOID); /* ms */
extern ULONG T0;
volatile UCHAR *MapRegisters(ULONGLONG physical, SIZE_T bytes);
ULONG ReadReg(volatile UCHAR *base, ULONG offset);
VOID WriteReg(volatile UCHAR *base, ULONG offset, ULONG value);
