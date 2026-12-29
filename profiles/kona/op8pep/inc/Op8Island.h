/* SPDX-License-Identifier: MIT
 *  Kernel-private ownership contract.
 * Include after op8pep.h. No user-mode function pointers or raw addresses.
 */
#pragma once
enum IslandResource {
    IslandMmcx=Op8ResourceCount, IslandMdpDomain, IslandDisplayBus, IslandDisplayPeak, IslandMdpHz,
    IslandRotHz, IslandVideoDomain, IslandVideoDdr, IslandVideoCache, IslandVideoHz,
    IslandCount
};
typedef struct {
    ULONG64 value[IslandCount]; /* local votes only, never effective shared votes */
    ULONG64 demand, perfEpoch;
    ULONG active, retention, unknown;
} OP8_ISLAND_PLAN;
typedef struct {
    ULONG version, reason, phase, lastResource;
    ULONG64 generation, submissions, committed, rolledBack, stale, failures;
    OP8_ISLAND_PLAN desired, applied;
} OP8_ISLAND_STATUS;
typedef struct {
    PVOID context;
    ULONG64 generation;
    /* Lock involved D0 clients, drain retiring fences, pin a verified
     * union budget and preserve independent firmware floors. End(FALSE)
     * retains uncertain reservations. No callback may reenter this owner. */
    BOOLEAN (*begin)(PVOID,ULONG64,const OP8_ISLAND_PLAN *,const OP8_ISLAND_PLAN *);
    BOOLEAN (*valid)(PVOID,ULONG64);
    BOOLEAN (*read)(PVOID,ULONG,ULONG64 *);
    BOOLEAN (*vote)(PVOID,ULONG,ULONG64);
    VOID (*end)(PVOID,BOOLEAN);
} OP8_ISLAND_OWNER;
NTSTATUS Op8IslandQueueCreate(WDFDEVICE device);
VOID Op8IslandInit(VOID);
VOID Op8IslandStop(VOID);
VOID Op8IslandChanged(VOID);
VOID Op8QueueReconcile(VOID);
VOID Op8StorageChanged(VOID);
ULONG64 Op8JointIdleToken(VOID);
VOID Op8IslandRun(ULONG64 demand);
VOID Op8IslandStatus(OP8_ISLAND_STATUS *out);
BOOLEAN Op8IslandBind(const OP8_ISLAND_OWNER *owner);
BOOLEAN Op8IslandUnbind(ULONG64 generation);
BOOLEAN Op8IslandResetBegin(ULONG64 generation);
BOOLEAN Op8IslandResetDone(ULONG64 generation, BOOLEAN verified);
VOID Op8IslandThermal(Op8ThermalRecord *out);
#ifdef OP8_VCM_RATE_V2
/* VCM-only soft-limit recovery. */
ULONG Op8VcmThermal(Op8ThermalRecord *out,ULONG *clearMs);
#endif
VOID Op8GccReadHeld(ULONG *result);
VOID Op8ResidencySave(WDFKEY key, const ULONG *sleep);

VOID Op8ResidencyStart(WDFDEVICE dev);
VOID Op8ResidencyStop(VOID);
BOOLEAN Op8DisplayDark(VOID);
