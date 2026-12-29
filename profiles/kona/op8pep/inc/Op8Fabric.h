/* SPDX-License-Identifier: MIT
 *  Board votes only, no S2CR/SMR writes.
 */
#pragma once
enum { RailSmmu, RailGpu, RailVideo, RailDisplay, RailAdsp, RailSlpi, RailUsers };
#define FABRIC_WORDS 36u
#define SMMU_WORDS 32u
BOOLEAN Op8FabricVote(ULONG user,ULONG cx,ULONG mx,ULONG mmcx);
VOID Op8FabricReport(ULONG *out);
NTSTATUS Op8FabricRetention(ULONG64 generation,BOOLEAN enter);
BOOLEAN Op8FabricFrozen(VOID);
VOID Op8FabricSleepReport(ULONG *out);
VOID Op8MmuInit(VOID);
NTSTATUS Op8DmaPublish(WDFDEVICE);
BOOLEAN Op8DmaWindow(ULONG64,BOOLEAN);
BOOLEAN Op8DmaHeld(ULONG64);
VOID Op8DmaReport(ULONG *);
VOID Op8KeyStart(WDFDEVICE);
VOID Op8KeyStop(VOID);
ULONG64 Op8KeyToken(VOID);
VOID Op8KeyReport(ULONG *);
BOOLEAN Op8LpiAcquire(VOID);
NTSTATUS Op8ExitPrepare(WDFDEVICE,WDFCMRESLIST,WDFCMRESLIST);
BOOLEAN Op8ExitReady(VOID);
BOOLEAN Op8WakeSlotsReady(ULONG idle,ULONG enabled);
BOOLEAN Op8LpiRootAvailable(VOID);
VOID Op8RootReturn(BOOLEAN);
VOID Op8RootCancel(VOID);
VOID Op8RootReport(ULONG *);
BOOLEAN Op8ExitRefresh(VOID);
BOOLEAN Op8ResumeFabric(VOID);
VOID Op8WakeSetReport(ULONG *);
BOOLEAN Op8RestoreTcuFloor(VOID);
VOID Op8ExitWakeBus(VOID);
VOID Op8ExitAfterLpi(VOID);
BOOLEAN Op8CheckMmuExit(WDFDEVICE,WDFCMRESLIST);
BOOLEAN Op8ExitLease(ULONG,ULONG,ULONG,ULONG);
BOOLEAN Op8ExitEnter(VOID);
VOID Op8ExitLeave(VOID);
VOID Op8ExitReport(ULONG *);
VOID Op8LpiRelease(VOID);
ULONG64 Op8LpiWakes(VOID);
ULONG64 Op8LpiCheckEpoch(VOID);
VOID Op8LpiResumeBoundary(VOID);
BOOLEAN Op8EmbeddedLpiReady(ULONG64);
VOID Op8EmbeddedRetry(ULONG *);
VOID Op8LpiReport(ULONG *);
BOOLEAN Op8DmaClientsIdle(VOID);
VOID Op8DmaRevoke(VOID);
VOID Op8DspParkReport(ULONG *);
BOOLEAN Op8DspBrokerReady(VOID);
BOOLEAN Op8DspIdleStarted(VOID);
BOOLEAN Op8DspIdleReady(VOID);
BOOLEAN Op8DspEdgeReady(VOID);
VOID Op8DspEdgeReport(ULONG *);
VOID Op8Q6IntervalReport(ULONG *);
VOID Op8Q6ArcReport(ULONG *);
VOID Op8ArcFloorReport(ULONG *);
ULONG64 Op8TcuArcToken(VOID);
VOID Op8Q6RouteReport(ULONG *);
BOOLEAN Op8Q6ReleaseReady(VOID);
BOOLEAN Op8DspRestoreAccess(VOID);
VOID Op8DspIdlePower(BOOLEAN);
VOID Op8DspIdleRun(VOID);
VOID Op8DspIdleEvent(ULONG tag);
VOID Op8DspIdleReport(ULONG *);
BOOLEAN Op8MmuGrant(WDFCMRESLIST raw,WDFCMRESLIST tr);
BOOLEAN Op8MmuList(WDFCMRESLIST raw,WDFCMRESLIST tr);
BOOLEAN Op8RscAssigned(WDFCMRESLIST raw,WDFCMRESLIST tr);
VOID Op8MmuStart(VOID);
VOID Op8MmuStop(VOID);
BOOLEAN Op8MmuPower(ULONG device,DEVICE_POWER_STATE d,BOOLEAN complete,BOOLEAN system);
VOID Op8MmuDemand(VOID);
VOID Op8MmuReport(ULONG *out);
BOOLEAN Op8MmuBound(VOID);
BOOLEAN Op8MmuVideoPin(BOOLEAN);
BOOLEAN Op8VideoPinned(VOID);
BOOLEAN Op8MmuVideoReady(VOID);
#ifdef OP8_VCM_RATE_V2
BOOLEAN Op8VcmHold(BOOLEAN);
#if defined(OP8_VCM_BW) && OP8_VCM_BW == 2
/* Only the existing active VCM session may call this. */
BOOLEAN Op8VcmBandwidth(BOOLEAN take);
#endif
BOOLEAN Op8VcmAlive(VOID);
#endif
VOID Op8VideoInit(VOID);
VOID Op8VideoStart(WDFDEVICE);
VOID Op8VideoStop(VOID);
VOID Op8VideoReport(ULONG *);
#ifdef OP8_VCM_RATE_V2
#define OP8_VIDEO_PLAN_WORDS (4+256*20)
VOID Op8VideoPlanCopy(ULONG *out);
#endif
/* Component slots follow GPU0 PMCL. */
enum { TrafficPanel=0,TrafficRot=3,TrafficVed=4,TrafficPil=12,TrafficMmu1=13,TrafficSlots=14 };
BOOLEAN Op8MediaBandwidth(ULONG,ULONG64,ULONG64);
VOID Op8MediaReport(ULONG *);
VOID Op8ScanReport(ULONG *);
#ifdef OP8_VCM_BW
#include "Op8VcmTraffic.h"
VOID Op8VcmBusReport(ULONG *);
#if OP8_VCM_BW == 2
VOID Op8VcmAckReport(ULONG *);
#endif
#endif

NTSTATUS Op8EmbeddedStart(PUNICODE_STRING);
VOID Op8EmbeddedPause(BOOLEAN);
BOOLEAN Op8EmbeddedRetention(BOOLEAN);
VOID Op8EmbeddedStop(VOID);
VOID Op8EmbeddedStatus(ULONG *);
VOID Op8EmbeddedJoint(ULONG *);
BOOLEAN Op8EmbeddedRunning(VOID);
NTSTATUS Op8GmuVotePublish(WDFDEVICE);
VOID Op8GpuPolicyStart(WDFDEVICE);
VOID Op8GpuPolicySave(WDFKEY);
VOID Op8GpuPolicyD0(BOOLEAN active);
VOID Op8GpuThermalEdge(LONG hottest,BOOLEAN valid,BOOLEAN direct);
VOID Op8GpuPolicyStop(WDFDEVICE);
BOOLEAN Op8NativeDcvs(VOID);
BOOLEAN Op8CooperativeHfi(VOID);
BOOLEAN Op8MmuPrepared(VOID);
BOOLEAN Op8FabricGpuReady(VOID);
BOOLEAN Op8FabricMediaReady(VOID);
VOID Op8GmuPolicyInit(VOID);
VOID Op8GmuPower(ULONG bit,BOOLEAN on);
#define GMU_PEP_D0 8u
VOID Op8BcmInvalidate(VOID);
BOOLEAN Op8BcmDynamicPublished(VOID);
BOOLEAN Op8NativeBcmReady(VOID);
BOOLEAN Op8MmuReady(VOID);
BOOLEAN Op8MmuRetained(VOID);
BOOLEAN Op8MdssQuiet(VOID);
BOOLEAN Op8GmuQuiet(VOID);
BOOLEAN Op8SleepCanEnter(ULONG64 demand);
BOOLEAN Op8MmuPinGmu(BOOLEAN take);
BOOLEAN Op8MmuGmuPinned(VOID);
BOOLEAN Op8GraphicsPinned(VOID);
VOID Op8TcuReport(ULONG *out);
BOOLEAN Op8TcuBusActivate(VOID);
BOOLEAN Op8TcuBusHeld(VOID);
BOOLEAN Op8StorageBandwidth(BOOLEAN on);
BOOLEAN Op8UsbBandwidth(BOOLEAN on);
VOID Op8IoBusReport(ULONG *);
VOID Op8MmuEdgeReport(ULONG *);
VOID Op8HostRouteReport(ULONG *);
VOID Op8BusReturnReport(ULONG *);
BOOLEAN Op8MmuEdgesDone(VOID);
VOID Op8StorageBusReport(ULONG *);
VOID Op8TcuBusReport(ULONG *out);
BOOLEAN Op8TcuBusPark(VOID);
BOOLEAN Op8MmuBusUsable(ULONG role);
BOOLEAN Op8MmuBusBroken(VOID);
VOID Op8MmuBusReconcile(VOID);
VOID Op8MmuBusReport(ULONG *out);
VOID Op8MmuBusStatus(ULONG *out);
VOID Op8Mmu1GateReport(ULONG *out);
VOID Op8Mmu1SyncReport(ULONG *out);
VOID Op8TcuIdleReport(ULONG *out);
BOOLEAN Op8RoutesRestored(ULONG64);
VOID Op8RoutesReport(ULONG *);
VOID Op8StorageCtxReport(ULONG *);
NTSTATUS Op8TcuPrepare(ULONG64,ULONG64,ULONG);
BOOLEAN Op8TcuConfirm(ULONG64,ULONG64);
BOOLEAN Op8TcuResume(ULONG64);
BOOLEAN Op8MmuGuardGpu(BOOLEAN gx,BOOLEAN on,BOOLEAN collapse);
VOID Op8MmuCommitGpu(BOOLEAN gx,BOOLEAN on,BOOLEAN success,BOOLEAN uncertain);
NTSTATUS Op8MmuGatePublish(WDFDEVICE);

/* Dedicated PCIe0/2 translation clocks. */
#include "Op8Exit.h"
BOOLEAN Op8PcieExitRead(WDFDEVICE,OP8_PCIE_EXIT *);
VOID Op8PcieTbuStart(WDFDEVICE,WDFCMRESLIST,WDFCMRESLIST);
VOID Op8PcieTbuReport(ULONG *);
VOID Op8BusEdgeReport(ULONG *);

/* Bit 0 WLAN, bit 1 SDX55. */
BOOLEAN Op8RadioBandwidth(ULONG);
ULONG Op8RadioEffective(ULONG);
VOID Op8RadioBusReport(ULONG *);

/* Passive interrupt owner and
 * nonblocking retained-idle handoff. No mapped pointer leaves IPW0. */
NTSTATUS Op8IpccAdd(PWDFDEVICE_INIT);
BOOLEAN Op8IpccOnline(VOID);
ULONG64 Op8IpccSnapshot(VOID);
BOOLEAN Op8IpccSeal(ULONG64);
BOOLEAN Op8IpccHeld(VOID);
VOID Op8IpccUnseal(VOID);
VOID Op8IpccReport(ULONG *);

/* TCU and MMU1 share the ARC XO client. */
BOOLEAN Op8TcuExitRead(WDFDEVICE,OP8_TCU_EXIT *);
BOOLEAN Op8XoCurrent(VOID);
VOID Op8XoReport(ULONG *);
VOID Op8TcuRequestReport(ULONG *);
VOID Op8MmuLateReport(ULONG *);

/* The early path invalidates a loan,
 * never grants permission to use an MMU context. */
VOID Op8TcuEarlyDemand(VOID);
BOOLEAN Op8TcuIdleSequence(VOID);
