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
#include "dp_hw.h"

/* op8dp.c */
VOID Say(PCSTR format, ...);
VOID LogOut(VOID);
VOID Put(PCWSTR name, ULONG value);
ULONG Get(PCWSTR name, ULONG otherwise);
ULONG Now(VOID);                                         /* ms */
extern ULONG T0;
volatile UCHAR *Map(ULONGLONG physical, SIZE_T bytes);
ULONG Rd(volatile UCHAR *base, ULONG offset);
VOID Wr(volatile UCHAR *base, ULONG offset, ULONG value);

/* pmic.c: the power chips over the SPMI arbiter. About 1 in 200 transfers is lost or answers with a wrong value, so a
   read counts only when the next one says the same, and a lost write is written again. */
LONG SpmiChannel(ULONG peripheral, BOOLEAN writable);
BOOLEAN SpmiRead(LONG channel, UCHAR reg, UCHAR *value);
BOOLEAN SpmiReadOnce(LONG channel, UCHAR reg, UCHAR *value);
BOOLEAN SpmiWrite(LONG channel, UCHAR reg, UCHAR value);
VOID SpmiUnmap(VOID);
volatile UCHAR *SpmiWritePage(LONG channel);

/* pd.c: Power Delivery messages, the phone as source and data host */
BOOLEAN PdFind(VOID);
VOID PdOn(VOID);
VOID PdOff(VOID);
BOOLEAN PdSend(USHORT type, ULONG count, const ULONG *objects);
BOOLEAN PdReceive(USHORT *header, ULONG objects[7]);
BOOLEAN PdWait(ULONG ms, USHORT *header, ULONG objects[7]);
BOOLEAN PdVdm(ULONG svid, ULONG command, ULONG position, const ULONG *extra, ULONG reply[7], ULONG *count);
BOOLEAN PdWasReset(VOID);

/* fsa.c: 0 the plug's side-band pins to USB, 1 to AUX (CC1), 2 to AUX (CC2); 0 = done */
ULONG FsaSet(ULONG what);
VOID FsaUnmap(VOID);

/* keeper.c */
NTSTATUS KeeperStart(VOID);
VOID KeeperStop(VOID);
VOID GuardPanel(VOID);   /* the phone's panel: its tear check words put back when they were changed */
VOID MatchOutput(VOID);  /* the external picture: the pixel block as the display driver meant it */
