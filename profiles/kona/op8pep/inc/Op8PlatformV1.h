/* SPDX-License-Identifier: MIT
 *  Private contract between a
 * board resource provider and the sole PEP. Not a Qualcomm protocol. */
#pragma once
#include "Op8KonaPort.h"
typedef struct {
    INTERFACE iface;
    OP8_KONA_PORT port;
    /* Nonblocking query for a retained, externally verified wake contract.
     * The caller never determines UFS idle by sampling disk counters. */
    BOOLEAN (*readyForIdle)(PVOID,ULONG64,ULONG *);
    BOOLEAN (*armWake)(PVOID,ULONG64,BOOLEAN);
    BOOLEAN (*saveContext)(PVOID,ULONG64);
    BOOLEAN (*restoreContext)(PVOID,ULONG64);
    BOOLEAN (*setRetention)(PVOID,ULONG64,BOOLEAN);
    BOOLEAN (*routeWake)(PVOID,ULONG64,BOOLEAN);
    /* Callbacks at PASSIVE only, outside
     * port locks. Remove must synchronously drain any pending event. */
    BOOLEAN (*subscribe)(PVOID,NTSTATUS (*)(BOOLEAN,ULONG64),BOOLEAN (*)(ULONG64));
    VOID (*unsubscribe)(PVOID);
    /* Provider pins power and mapping across one read. */
    BOOLEAN (*sampleMmu1)(PVOID,ULONG64,PHYSICAL_ADDRESS,ULONG *);
} OP8_PLATFORM_V1;
BOOLEAN Op8SampleMmu1(PHYSICAL_ADDRESS,ULONG *);
static const GUID Op8PlatformV1Guid={0xbf376c77,0x224d,0x45cd,{0xb1,0xb5,0xb4,0x70,0x41,0xba,0x5c,0x77}};
enum {
    UfsDmaDrained=1u, UfsLowPower=2u, StorageResumeRoute=4u, AppsMmuPinned=8u,
    GpuDrained=16u, ScanoutReleased=32u, VideoDrained=64u, DspQuiescent=128u,
    RadioQuiescent=256u, PowerButtonArmed=512u, RscOwner=1024u, DdrOwner=2048u,
    IdleRequirements=4095u,
    /* These additional grants explicitly
     * reserve DRV2 slots 2 and 5, exclude other writers and freeze the
     * PDC trigger until setRetention. The same fence is held on resume. */
    Drv2Slot2=4096u,Drv2Slot5=8192u,PdcFenced=16384u,ActiveWritersStopped=32768u,
    RetentionRequirements=65535u,
    /* The original pin remains in force until
     * every master is fenced. The owner lends the local AP votes only
     * for the duration of the platform reservation, never for runtime F1. */
    TcuDmaFenced=1u<<16,TcuUsbIdle=1u<<17,TcuPcieIdle=1u<<18,
    TcuTranslationSaved=1u<<19,TcuNoTableWalks=1u<<20,
    TcuClockGranted=1u<<21,TcuPowerGranted=1u<<22,
    TcuGuardVersion=0x74000000u,
    TcuClockRights=TcuGuardVersion|RetentionRequirements|TcuDmaFenced|TcuUsbIdle|
        TcuPcieIdle|TcuTranslationSaved|TcuNoTableWalks|TcuClockGranted,
    TcuDomainRights=TcuClockRights|TcuPowerGranted
};
VOID Op8PlatformStart(WDFDEVICE device);
VOID Op8PlatformDrain(VOID);
VOID Op8PlatformWakeStorage(VOID);
BOOLEAN Op8PlatformDmaWake(VOID);
VOID Op8PlatformStop(VOID);
NTSTATUS Op8PlatformIdle(BOOLEAN enter, ULONG64 generation);
VOID Op8PlatformReport(ULONG *out);
