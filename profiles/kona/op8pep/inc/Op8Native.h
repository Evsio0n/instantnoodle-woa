/* SPDX-License-Identifier: MIT
 *
 * Synchronous, kernel-only. The client pins its translated mappings and
 * excludes runtime PM, firmware writers and IRQ consumers through return.
 * No register pointer survives the call. One generation per hardware ownership epoch.
 */
#pragma once

enum { KnCx, KnMmu, KnGx, KnMdss, KnUfs, KnCount };
enum {
    KnExclusive=1, KnBusLive=2, KnParentPinned=4, KnDrained=8,
    KnGmuModern=16, KnOobFree=32, KnDisplayBusPinned=64,
    KnStorageFrozen=128, KnLegacyQueue=256, KnBootDiskResume=512, KnCapacityReserved=1024, KnScanoutStopped=2048
};
typedef struct {
    ULONG size, resource, flags, acquire;
    ULONG64 generation, demand, expires;
    PDEVICE_OBJECT owner;
    CM_PARTIAL_RESOURCE_DESCRIPTOR raw,translated;
    volatile ULONG *base;
    ULONG physical,bytes;
    ULONG idleUs;
} OP8_NATIVE_REQUEST;
typedef struct {
    ULONG before,after,changed,verified,held,uncertain;
} OP8_NATIVE_RESULT;
typedef struct {
    INTERFACE header;
    NTSTATUS (*snapshot)(PVOID,ULONG64 *,ULONG *,ULONG *);
    NTSTATUS (*apply)(PVOID,const OP8_NATIVE_REQUEST *,OP8_NATIVE_RESULT *);
} OP8_NATIVE_INTERFACE;
static const GUID Op8NativeGuid={0x88b291ed,0x0e01,0x4b56,{0xa4,0xcf,0x39,0x58,0x91,0xe7,0x2a,0x11}};

NTSTATUS Op8NativeApply(PVOID,const OP8_NATIVE_REQUEST *,OP8_NATIVE_RESULT *);

BOOLEAN Op8NativeBusy(VOID);
