/* SPDX-License-Identifier: MIT */
/* Internal interfaces of the op8pdk keeper. The KMDF connector is independent. */
#pragma once
#include <ntifs.h>

/* op8pd.c — service status and buffered log. Times are in milliseconds. */
extern SIZE_T At;
extern ULONG T0, KLastFlush;
VOID SaveValue(PCWSTR n, ULONG v);
VOID LogPrint(PCSTR f, ...);
ULONG NowMs(VOID);
VOID LogFlush(VOID);

/* spmi.c — arbiter channels and shared MMIO accessors. */
#define SPMI_CHNLS  0x0c600000ULL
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

/* pdphy.c — source messages and reset indication. */
extern LONG Pd;
extern volatile BOOLEAN GotHardReset;
VOID PdStart(VOID);
VOID PdStop(VOID);
VOID VconnOff(VOID);
BOOLEAN PdSend(USHORT type, ULONG nobj, const ULONG *obj, ULONG *ms);
BOOLEAN PdReceive(USHORT *hdr, ULONG *obj, ULONG *frame);
BOOLEAN PdWait(ULONG ms, USHORT *hdr, ULONG *obj);
BOOLEAN PdVdm(ULONG svid, ULONG cmd, ULONG pos, const ULONG *extra, ULONG nextra, ULONG *reply, ULONG *nreply);
VOID LogMessage(PCSTR dir, USHORT hdr, const ULONG *obj);
VOID LogDpStatus(PCSTR what, ULONG v);

/* keeper.c — stop joins the thread before the FSA and SPMI mappings are released. */
NTSTATUS KeeperStart(VOID);
VOID KeeperStop(VOID);

/* fsa.c — SBU routing. */
ULONG FsaSet(ULONG what);
VOID FsaUnmap(VOID);

/* acpi.c — GPU0 hotplug notifications. */
NTSTATUS GpuNotify(ULONG event, ULONG cc, ULONG pin);
VOID GpuRelease(VOID);
