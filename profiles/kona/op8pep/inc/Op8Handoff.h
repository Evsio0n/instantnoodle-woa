/* SPDX-License-Identifier: MIT
 *  Private, passive-level only.
 * Owner must release its internal locks before register/remove. No recursive
 * PEP calls. A successful open keeps all resources pinned until close.
 */
#pragma once
#include "Op8NativeClient.h"
enum { HoDisplay,HoMmu1,HoStorage,HoCount };
typedef struct {
    INTERFACE life;
    PDEVICE_OBJECT pdo;
    ULONG role;
    ULONG64 generation;
    NTSTATUS (*open)(PVOID,ULONG64,ULONG,OP8_NATIVE_REQUEST *);
    VOID (*close)(PVOID,NTSTATUS,const OP8_NATIVE_BATCH *);
} OP8_OWNER_PORT;
typedef struct {
    OP8_NATIVE_REQUEST host,pcs;
    ULONG protections;
} OP8_STORAGE_WINDOW;
enum {
    HoHibern8Confirmed=1, HoIoSuspended=2, HoNoDumpOrPaging=4,
    HoIceRetained=8, HoMmuRetained=16, HoRefClockPinned=32,
    HoCalibrationRetained=64, HoResumeResident=128, HoUicIdle=256,
    HoRequired=511,
    /* Optional, separately authorized only after
     * Hibern8. Context retention and resume-before-DMA remain mandatory. */
    HoTcuClockWindow=512,HoTcuGdsWindow=1024
};
typedef struct {
    INTERFACE header;
    NTSTATUS (*join)(PVOID,const OP8_OWNER_PORT *);
    NTSTATUS (*leave)(PVOID,ULONG,PDEVICE_OBJECT,ULONG64);
    NTSTATUS (*storage)(PVOID,PDEVICE_OBJECT,ULONG64,const OP8_STORAGE_WINDOW *,BOOLEAN);
    NTSTATUS (*reconcile)(PVOID,ULONG,ULONG);
} OP8_HANDOFF;
static const GUID Op8HandoffGuid={0x531530ac,0x10c5,0x4b4d,{0xa3,0xe8,0x22,0x55,0x4d,0x27,0x2b,0x13}};
NTSTATUS Op8HandoffPublish(WDFDEVICE);
BOOLEAN Op8HandoffActive(VOID);
BOOLEAN Op8HandoffClaimed(VOID);
VOID Op8HandoffRun(VOID);
VOID Op8HandoffStop(VOID);
BOOLEAN Op8PrivateRange(const OP8_NATIVE_REQUEST *,ULONG);
NTSTATUS Op8PhySwitch(const OP8_STORAGE_WINDOW *,BOOLEAN);
BOOLEAN Op8PhyBusy(VOID);
BOOLEAN Op8PhyAsleep(VOID);
BOOLEAN Op8IdleStorageHeld(ULONG64);
BOOLEAN Op8StorageTcuWindow(ULONG64 platformEpoch,ULONG kind);
BOOLEAN Op8IdleHold(ULONG64 generation,BOOLEAN take);
NTSTATUS Op8NativeSnapshot(PVOID,ULONG64 *,ULONG *,ULONG *);
