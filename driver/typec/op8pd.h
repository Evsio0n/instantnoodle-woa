/* SPDX-License-Identifier: MIT */
/* Internal interfaces of the op8pdk keeper. The KMDF connector is independent. */
#pragma once
#include <ntifs.h>

/* op8pd.c — service status and buffered log. Times are in milliseconds. */
extern SIZE_T At;
extern ULONG T0, KLastFlush;
VOID Put(PCWSTR n, ULONG v);
VOID Say(PCSTR f, ...);
ULONG Now(VOID);
VOID KFlush(VOID);

/* spmi.c — arbiter channels and shared MMIO accessors. */
#define SPMI_CHNLS  0x0c600000ULL
extern ULONG SpmiFails;
volatile UCHAR *Map(ULONGLONG p, SIZE_T n, BOOLEAN rw);
ULONG Rd(volatile UCHAR *b, ULONG o);
VOID Wr(volatile UCHAR *b, ULONG o, ULONG v);
LONG SpmiChannel(ULONG id, BOOLEAN writable, ULONG *owner);
volatile UCHAR *Page(ULONGLONG pa);
VOID UnmapPages(VOID);
BOOLEAN SpmiRead(LONG ch, UCHAR reg, UCHAR *v);
UCHAR R8(LONG ch, UCHAR r);
BOOLEAN SpmiWriteRaw(LONG ch, UCHAR reg, UCHAR v);

/* pdphy.c — source messages and reset indication. */
extern LONG Pd;
extern volatile BOOLEAN GotHardReset;
VOID PdOn(VOID);
VOID PdOff(VOID);
VOID VconnOff(VOID);
BOOLEAN PdSend(USHORT type, ULONG nobj, const ULONG *obj, ULONG *ms);
BOOLEAN PdRecv(USHORT *hdr, ULONG *obj, ULONG *frame);
BOOLEAN WaitMsg(ULONG ms, USHORT *hdr, ULONG *obj);
BOOLEAN Vdm(ULONG svid, ULONG cmd, ULONG pos, const ULONG *extra, ULONG nextra, ULONG *reply, ULONG *nreply);
VOID SayMsg(PCSTR dir, USHORT hdr, const ULONG *obj);
VOID SayDpStatus(PCSTR what, ULONG v);

/* keeper.c — stop joins the thread before the FSA and SPMI mappings are released. */
NTSTATUS KeeperStart(VOID);
VOID KeeperStop(VOID);

/* fsa.c — SBU routing. */
ULONG FsaSet(ULONG what);
VOID FsaUnmap(VOID);

/* acpi.c — GPU0 hotplug notifications. */
NTSTATUS GpuNotify(ULONG event, ULONG cc, ULONG pin);
VOID GpuRelease(VOID);
