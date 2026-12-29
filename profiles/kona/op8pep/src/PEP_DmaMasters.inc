/* SPDX-License-Identifier: MIT
 *  All state here is protected by smLock.
 * Lower D0Exit from four board stacks is a prerequisite. A real DMA
 * and translation fence from the platform is still independently required.
 */
#include "Op8DmaBoundary.h"
static struct {
    ULONG64 serial,ticket[DmaClients],reservation,keyToken;
    PVOID parent;
    PDEVICE_OBJECT diskPdo;
    ULONG joined,awake,down,seen,report[DmaClients];
    ULONG attempts,acquired,wakes,lost,blocked,restarting;
    BOOLEAN revoked;
} dma;
static BOOLEAN DmaIdentity(PDEVICE_OBJECT pdo,ULONG role)
{
    static const PCWSTR service[]={L"storufs",L"UrsSynopsys",L"qcwlan",L"op8mdm"};
    static const PCWSTR id[]={L"ACPI\\QCOM24A5\\0",L"ACPI\\QCOM0497\\0",
        L"PCI\\VEN_17CB&DEV_1101&SUBSYS_010817CB&REV_00\\",
        L"PCI\\VEN_17CB&DEV_0306&SUBSYS_010C17CB&REV_00\\"};
    for (ULONG i=0;i<2;i++) {
        WCHAR buf[192];
        DEVPROPTYPE type;
        ULONG bytes=0;
        if (IoGetDevicePropertyData(pdo,i?&DEVPKEY_Device_InstanceId:&DEVPKEY_Device_Service,
            LOCALE_NEUTRAL,0,sizeof(buf),buf,&bytes,&type)!=STATUS_SUCCESS ||
            type!=DEVPROP_TYPE_STRING || bytes<4 || bytes>sizeof(buf) || (bytes&1) ||
            buf[bytes/2-1]) return FALSE;
        UNICODE_STRING found,want;
        RtlInitUnicodeString(&found,buf);
        RtlInitUnicodeString(&want,i?id[role]:service[role]);
        if (found.Length+sizeof(WCHAR)!=bytes) return FALSE;
        if (i && role>=DmaWifi) {
            if (found.Length<=want.Length || !RtlPrefixUnicodeString(&want,&found,TRUE)) return FALSE;
        } else if (!RtlEqualUnicodeString(&want,&found,TRUE)) return FALSE;
    }
    return TRUE;
}
static BOOLEAN MasterBound(PVOID ctx,ULONG role,ULONG64 key)
{
    return role<DmaClients && ctx && ctx==dma.parent && key &&
        (dma.joined&(1u<<role)) && dma.ticket[role]==key;
}
/* Never let a new disk instance inherit
 * the previous D3 grant, even with identical stream registers. */
static ULONG64 CurrentDmaTicket(ULONG role)
{
    if (role>=DmaClients) return 0;
    ULONG64 key=dma.ticket[role];
    return MasterBound(g_Op8PublishedDevice,role,key)?key:0;
}
static ULONG64 CurrentDiskTicket(VOID)
{
    ULONG64 key=dma.ticket[DmaDisk];
    return MasterBound(g_Op8PublishedDevice,DmaDisk,key)?key:0;
}
static BOOLEAN BusCompleted(ULONG bit);
#include "PEP_UfsBranch.inc"
#include "PEP_PcieTbu.inc"
static BOOLEAN MastersQuiet(VOID)
{
    /* A rapid wake and rearm cannot
     * resurrect a sleep request from an earlier key generation. */
    if (dma.reservation && (!dma.keyToken || Op8KeyToken()!=dma.keyToken)) return FALSE;
    /* No late host release until the
     * matching qcsmmu upper edge has captured both disk contexts. */
    if ((g_Op8Features.TcuRetention || g_Op8Features.ExitFence) &&
        (!UfsPaired() || storageCb.online || !storageCb.prepared)) return FALSE;
    return BusCompleted(DmaAll) && PcHeld() && UbRetained() && g_Op8Features.DmaGuard && dma.parent && dma.parent==g_Op8PublishedDevice &&
        dma.joined==DmaAll && dma.seen==DmaAll && dma.down==DmaAll && !dma.awake &&
        !dma.revoked && !dma.restarting && !Op8VideoPinned() && claimed && sm.started && sm.rail && !sm.fault;
}
BOOLEAN Op8DmaWindow(ULONG64 generation,BOOLEAN take)
{
    if (!generation || KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    BOOLEAN ok=FALSE;
    EnterSm();
    if (take) {
        dma.attempts++;
        ULONG64 token=Op8KeyToken();
        if (token && !routes.epoch && !dma.reservation && MastersQuiet() && TcuOn() && !tcu.active &&
            !tcu.epoch && token==Op8KeyToken()) {
            dma.keyToken=token;
            dma.reservation=generation;dma.acquired++;ok=TRUE;
        } else dma.blocked++;
    } else if (dma.reservation==generation && !routes.epoch && !tcu.active && !tcu.epoch &&
               !Op8FabricFrozen() && claimed && sm.started && TcuOn()) {
        dma.reservation=0;dma.keyToken=0;dma.revoked=FALSE;ok=TRUE;
    }
    LeaveSm();return ok;
}
BOOLEAN Op8DmaHeld(ULONG64 generation)
{
    if (!generation || KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    EnterSm();
    BOOLEAN ok=dma.reservation==generation && MastersQuiet();
    LeaveSm();return ok;
}
static NTSTATUS MasterJoin(PVOID ctx,PDEVICE_OBJECT pdo,ULONG role,ULONG64 *out)
{
    if (!out || !pdo || !ctx || role>=DmaClients || KeGetCurrentIrql()!=PASSIVE_LEVEL)
        return STATUS_INVALID_PARAMETER;
    *out=0;
    if (!g_Op8Features.DmaGuard || !DmaIdentity(pdo,role)) return STATUS_NOT_SUPPORTED;
    EnterSm();
    NTSTATUS st=STATUS_DEVICE_BUSY;
    ULONG bit=1u<<role;
    if (ctx==g_Op8PublishedDevice && (!dma.parent || dma.parent==ctx) && claimed &&
        sm.started && sm.rail && !sm.fault && !(dma.joined&bit) && !dma.reservation &&
        !tcu.epoch && !Op8FabricFrozen() && dma.serial!=MAXULONGLONG) {
        dma.parent=ctx;dma.joined|=bit;
        if (role==DmaDisk) dma.diskPdo=pdo;
        dma.down&=~bit;dma.awake&=~bit;dma.seen&=~bit;
        dma.report[role]=0;
        *out=dma.ticket[role]=++dma.serial;
        PcAttach(role,*out);
        st=STATUS_SUCCESS;
    }
    LeaveSm();return st;
}
/* A GPU or a translation unit can be
 * first to wake. Restore active ARC requests, clocks and saved state via
 * the coordinator before entering any device. Never invert its lock order.
 * The caller holds smLock on entry/return and must revalidate its ticket. */
static BOOLEAN ResumeBeforeAccessLocked(VOID)
{
    /* An unrelated master can wake ahead
     * of qcsmmu. Restore the config path before returning its D0. */
    if (!dma.reservation) {
        /* Even an unrelated fault or
         * a failed bus vote must not strand an APSS request. */
        if (tcReq.debt) Op8TcuEarlyDemand();
        if (tcu.active || tcu.epoch) return FALSE;
        if (!g_Op8Features.ExitFence) return TrafficUp(GateApps);
        if (!claimed || !sm.started || !sm.rail || sm.fault || traffic.unknown ||
            !Op8LpiAcquire()) return FALSE;
        /* A lost TCU clock must be
         * restored before GR0. A lost GDS without an independent
         * context owner cannot be treated as a retained clock edge. */
        ULONG domain=Sample(MgTcuDomain);
        BOOLEAN ok=sm.tcuFixed?TcuOn():domain!=MAXULONG && (domain&(ACTIVE|6u))==ACTIVE;
        if (!ok) {sm.fault=TRUE;sm.reason=16;}
        else ok=TcuEnsure() && TrafficUp(GateApps);
        if (ok && routes.epoch) {
            ok=routes.local && routes.epoch==routes.local && CompareRoutesLocked(routes.local);
            if (ok) routes.local=0;
        }
        Op8LpiRelease();
        return ok;
    }
    dma.revoked=TRUE;dma.wakes++;dma.restarting++;
    LeaveSm();
    BOOLEAN ok=Op8PlatformDmaWake();
    EnterSm();
    dma.restarting--;
    if (ok && !dma.reservation && !tcu.active && !tcu.epoch && claimed &&
        sm.started && sm.rail && !Op8FabricFrozen() && TcuOn()) return TRUE;
    dma.blocked++;
    return FALSE;
}
static NTSTATUS MasterEnter(PVOID ctx,ULONG role,ULONG64 key)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return STATUS_INVALID_DEVICE_STATE;
    EnterSm();
    if (!MasterBound(ctx,role,key)) {LeaveSm();return STATUS_INVALID_DEVICE_STATE;}
    Op8ExitWakeBus();
    ULONG bit=1u<<role;
    /* Revoke before waiting on the platform lock. The power-up caller
     * must not return into a miniport until the complete resume is done. */
    dma.down&=~bit;dma.report[role]=0;
    BOOLEAN wake=dma.reservation!=0;
    /* Observation alone cannot make an
     * otherwise healthy boot disk dependent on a PEP readback. */
    BOOLEAN observe=!g_Op8Features.TcuRetention && !g_Op8Features.ExitFence && !wake;
    if (!ResumeBeforeAccessLocked()) {LeaveSm();return STATUS_DEVICE_HARDWARE_ERROR;}
    NTSTATUS st=STATUS_DEVICE_HARDWARE_ERROR;
    if (MasterBound(ctx,role,key) && !dma.reservation && !tcu.active && !tcu.epoch &&
        claimed && sm.started && sm.rail && ctx==g_Op8PublishedDevice &&
        !Op8FabricFrozen() && (observe || TcuEnsure()) && TcuOn() &&
        PcMasterEnter(role,key) &&
        (role!=DmaUsb || Op8UsbBandwidth(TRUE)) &&
        (role==DmaDisk || HrCheck(bit,NULL,TRUE)) &&
        (role!=DmaDisk || (UfsAfterDriver(UcNeedDisk) && Op8StorageBandwidth(TRUE) && UbWake()))) {
        dma.awake|=bit;dma.seen|=bit;
        st=STATUS_SUCCESS;
    } else {
        dma.blocked++;
        if (observe) st=STATUS_SUCCESS;
    }
    LeaveSm();
    Op8StorageChanged();
    return st;
}
static VOID MasterLeave(PVOID ctx,ULONG role,ULONG64 key,ULONG proof)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    EnterSm();
    if (MasterBound(ctx,role,key)) {
        static const ULONG required[]={DmaRuntimeD3,DmaRuntimeD3,
            DmaRuntimeD3|DmaNoMaster|DmaNoPending,
            DmaRuntimeD3|DmaNoMaster|DmaNoPending|DmaMhiStopped|DmaNoAudioLoan};
        ULONG bit=1u<<role;
        if (role==DmaDisk) {
            if (!proof && ub.debt) {
                /* A surprise removal invalidates
                 * the sample. No additional device reads are permitted. */
                (void)UbRestore();
            }
            UbD0Exit(key,proof);
        }
        dma.down&=~bit;dma.report[role]=proof;
        if ((dma.awake&bit) && proof==required[role]) dma.down|=bit;
        else if (dma.reservation) dma.revoked=TRUE;
        PcMasterLeave(role,key,!!(dma.down&bit));
        dma.awake&=~bit;
    }
    LeaveSm();
    Op8StorageChanged();
}
/* May run on a DSP unload thread.
 * Signal the existing passive worker, with no callback under smLock. */
VOID Op8DmaRevoke(VOID)
{
    if (!g_Op8Features.DmaGuard || KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    EnterSm();
    BOOLEAN wake=dma.reservation!=0;
    if (wake) {dma.revoked=TRUE;dma.lost++;}
    LeaveSm();
    if (wake) Op8StorageChanged();
}
static VOID MasterDrop(PVOID ctx,ULONG role,ULONG64 key)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    BOOLEAN wake=FALSE;
    EnterSm();
    if (MasterBound(ctx,role,key)) {
        ULONG bit=1u<<role;
        /* Restore while both the PDO
         * and its ticket still identify the pre-D3 disk. A torn-down
         * binding must not become the owner of a low-power vote. */
        if ((dma.seen&bit) && g_Op8Features.UfsBranch && !dma.reservation &&
            !tcu.active && !tcu.epoch && !sm.fault) {
            Op8ExitWakeBus();
            BOOLEAN ok=ResumeBeforeAccessLocked();
            if (ok) ok=role==DmaDisk?Op8StorageBandwidth(TRUE):
                       role==DmaUsb?Op8UsbBandwidth(TRUE):PcRaiseBus(role);
            if (ok && role!=DmaDisk) ok=HrCheck(bit,NULL,TRUE);
            if (!ok) {sm.reason=25;sm.fault=TRUE;}
        }
        dma.down&=~bit;dma.awake&=~bit;dma.seen&=~bit;dma.joined&=~bit;
        if (role==DmaDisk) {
            UbDetach();dma.diskPdo=NULL;
        }
        if (role==DmaDisk && storageCb.pending && storageCb.diskTicket==key)
            UfsLost(UcDetached);
        if (hr.pending&bit) HrLost(HrGone);
        PcAttach(role,0);
        dma.ticket[role]=0;dma.report[role]=0;
        if (dma.reservation) {dma.revoked=TRUE;dma.lost++;wake=TRUE;}
        if (!dma.joined) dma.parent=NULL;
    }
    LeaveSm();
    Op8StorageChanged();
    if (wake) (void)Op8PlatformDmaWake();
}
/* Advisory only. A staging request is
 * never an idle grant. Existing D0 and removal edges revoke jointEpoch. */
BOOLEAN Op8DmaClientsIdle(VOID)
{
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    EnterSm();
    BOOLEAN idle=!dma.reservation && MastersQuiet();
    LeaveSm();
    return idle;
}
VOID Op8DmaReport(ULONG *out)
{
    EnterSm();
    ULONG data[16]={1,g_Op8Features.DmaGuard,dma.joined,dma.seen,dma.awake,dma.down,
        dma.reservation!=0,dma.revoked,dma.attempts,dma.acquired,dma.wakes,dma.lost,
        dma.report[0],dma.report[1],dma.report[2],dma.report[3]};
    RtlCopyMemory(out,data,sizeof(data));LeaveSm();
}
#include "PEP_AfterMmu.inc"
#include "PEP_VoicePath.inc"
NTSTATUS Op8DmaPublish(WDFDEVICE device)
{
    OP8_DMA_GATE v={0};
    v.header.Size=sizeof(v);v.header.Version=1;v.header.Context=device;
    v.header.InterfaceReference=GateReference;v.header.InterfaceDereference=GateDereference;
    v.join=MasterJoin;v.enter=MasterEnter;v.leave=MasterLeave;v.drop=MasterDrop;
    WDF_QUERY_INTERFACE_CONFIG cfg;
    WDF_QUERY_INTERFACE_CONFIG_INIT(&cfg,&v.header,&Op8DmaGateGuid,NULL);
    NTSTATUS st=WdfDeviceAddQueryInterface(device,&cfg);
    if (st==STATUS_SUCCESS && g_Op8Features.DmaGuard &&
        (g_Op8Features.TcuRetention || g_Op8Features.ExitFence))
        st=PublishAfter(device,&v.header);
    if (st==STATUS_SUCCESS && g_Op8Features.UfsBranch) {
        OP8_UFS_OBSERVER observer={0};
        observer.header=v.header;observer.header.Size=sizeof(observer);observer.bind=UbBind;
        WDF_QUERY_INTERFACE_CONFIG_INIT(&cfg,&observer.header,&Op8UfsObserverGuid,NULL);
        st=WdfDeviceAddQueryInterface(device,&cfg);
    }
    if (st==STATUS_SUCCESS && g_Op8Features.UfsBranch)
        st=PcPublish(device,&v.header);
    if (!NT_SUCCESS(st) || !g_Op8Features.VoicePath) return st;
    OP8_VOICE_PATH path={0};
    path.header=v.header;path.header.Size=sizeof(path);path.read=VoiceRouteRead;
    WDF_QUERY_INTERFACE_CONFIG_INIT(&cfg,&path.header,&Op8VoicePathGuid,NULL);
    return WdfDeviceAddQueryInterface(device,&cfg);
}

/* This only releases the active-only
 * SN11/CN0 increment. MMU0 GDS, clock and page-table routes are retained.
 * Park neither the Q6 nor storage here. Their own DMA rights are separate.
 * A full platform suspend still needs the independent platform provider. */
/* The bandwidth-only path may keep its
 * previous policy if the storage observer is unavailable. Actually
 * returning an HLOS1 request additionally needs the stopped HCI
 * observation, four successful power IRPs and the OS root grant. */
static BOOLEAN TcReturnIfReady(ULONG64 route,ULONG64 guard)
{
    if (!tcReq.canReturn || !g_Op8Features.UfsBranch || !ub.active || !ub.quiet ||
        !ub.ticket || ub.ticket!=CurrentDiskTicket() || !UbRetained() ||
        !BusCompleted(DmaAll) || !Op8LpiRootAvailable() || !Op8IpccHeld())
        return !tcReq.debt && TcuOn();
    /* Never take pc.lock on the rail path.
     * Snapshot the two real PCIe TBU halts here, along with the
     * acknowledged MMU1 clock and GDS return. Use only GCC words. */
    BOOLEAN low=sm.sleeping && sm.restoreDebt && !lateMmu.phase &&
        !(traffic.live&GraphicsBus) && sm.edgeClock!=MAXULONG &&
        !(sm.edgeClock&1u) && Op8BranchHalted(sm.edgeClock) &&
        (sm.edgeGds&(ACTIVE|7u))==1u;
    if (low) {
        KIRQL old;
        KeAcquireSpinLock(&pc.lock,&old);
        low=PcReadyLocked() && pc.serial==pc.tried && pc.mode==PcParked &&
            pc.debt==PcBoth && PcParents() &&
            Halted(READ_REGISTER_ULONG(pc.reg[PcDdr])) &&
            Halted(READ_REGISTER_ULONG(pc.reg[PcAgg]));
        KeReleaseSpinLock(&pc.lock,old);
    }
    return TcLend(route,guard,low);
}
/* The USB role-switch parent
 * owns SID zero. A cable event is neither a D3 completion nor a
 * DMA fence. Catch a pre-forward D0 racing the AMC before returning
 * the TCU request. No controller register or cross-stack query. */
static BOOLEAN UsbConfirmLow(VOID)
{
    if (!g_Op8Features.UfsBranch) return TRUE;
    const ULONG bit=1u<<DmaUsb;
    if (!(dma.joined&dma.seen&dma.down&bit) || (dma.awake&bit) ||
        dma.report[DmaUsb]!=DmaRuntimeD3 || !BusCompleted(bit)) return TRUE;
    if (!Op8UsbBandwidth(FALSE)) {
        if (Op8MmuBusBroken()) {sm.reason=24;sm.fault=TRUE;}
        return FALSE;
    }
    if (BusCompleted(bit)) return TRUE;
    traffic.raced++;
    if (!Op8UsbBandwidth(TRUE)) {sm.reason=24;sm.fault=TRUE;}
    return FALSE;
}
/* Repeat the same ticket, HCE
 * and GCC checks after a root-only wake. Clearing a temporary
 * vote does not relinquish the lower-stack D3 observation. */
static BOOLEAN DiskConfirmLow(ULONG64 stamp)
{
    const ULONG disk=1u<<DmaDisk;
    if (stamp && !dma.reservation && !sm.fault &&
        (dma.joined&dma.seen&dma.down&disk) && !(dma.awake&disk) && BusCompleted(disk)) {
        if (!UbPark(stamp)) {
            if (routes.local || !(traffic.live&AppsBus)) (void)ResumeBeforeAccessLocked();
            return FALSE;
        }
        if (!BusCompleted(disk) || stamp!=Op8UfsIdleEpoch() || !UbRetained() ||
            !Op8StorageBandwidth(FALSE) || !BusCompleted(disk) || stamp!=Op8UfsIdleEpoch() || !UbRetained()) {
            (void)Op8StorageBandwidth(TRUE);
            if (ub.debt) (void)UbRestore();
            if (Op8MmuBusBroken()) {sm.fault=TRUE;sm.reason=19;}
            return FALSE;
        }
    }
    return TRUE;
}
static BOOLEAN CanParkConfig(ULONG64 word)
{
    Op8Demand demand=Op8DescribeDemand(word);
    return (traffic.enrolled&AppsBus) && !traffic.unknown && !dma.reservation &&
        Op8TcuIdleSequence() && Op8XoCurrent() &&
        !tcu.active && !tcu.epoch && tcu.owner && tcu.owner==sm.ticket[GateApps] &&
        MpCheck(MpApps,TRUE) &&
        tcu.entered && tcu.down && !appsD0 && sm.tcuState==(0x100u|PowerDeviceD3) &&
        MastersQuiet() && !sm.awake && ReadyToRetire() && Quiet() &&
        demand.complete && !demand.clients && !Op8FabricFrozen() &&
        Op8DisplayDark() && Op8UfsIdleReady() && word==Op8DemandSnapshot() &&
        (!g_Op8Features.ExitFence || (Op8DspIdleReady() && Op8DspEdgeReady()));
}
VOID Op8MmuBusReconcile(VOID)
{
    if (!g_Op8Features.SmmuBcm || KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    EnterSm();
    MmuDelayRun();
    /* Completion can be the last input,
     * well after GateLeave and the PoFx callback both returned.
     * Only this passive worker retries. Never touch MMIO from the IRP. */
    if (MpEnabled() && claimed && sm.started && !sm.fault && !sm.sleeping &&
        !sm.restoreDebt && !sm.awake && !dma.reservation && !tcu.active && !tcu.epoch &&
        !routes.epoch && !Op8FabricFrozen() && ReadyToRetire() && Quiet() &&
        !Retire()) sm.fault=TRUE;
    if (tcReq.debt && (sm.fault || traffic.unknown || !claimed || !sm.started))
        TcAbortIdle();
    if (claimed && sm.started && !traffic.unknown && (traffic.enrolled&AppsBus)) {
        PcReconcile();
        PcLowerBus();
        if ((traffic.live&AppsBus) && !routes.epoch && !tcu.active && !dma.reservation &&
            !UsbConfirmLow()) {LeaveSm();return;}
        ULONG64 word=Op8DemandSnapshot();
        /* Keep the disk minimum until
         * both storufs and the actual lower device have returned. */
        /* Hold storage's active minima
         * through both HALT acknowledgements. F0 or a changed D3
         * epoch may preempt even before the lower device returns. */
        ULONG64 stamp=g_Op8Features.ExitFence?Op8UfsIdleEpoch():0;
        if (ub.debt && (!UbRetained() || ub.epoch!=stamp)) {
            /* A busy rail must not keep
             * scheduling this worker. The next D0 gate retries inline. */
            if (!ub.revoking) {
                ub.revoking=ub.epoch?ub.epoch:MAXULONGLONG;
                Op8ExitWakeBus();
            }
            if (!ResumeBeforeAccessLocked() || !Op8StorageBandwidth(TRUE) || !UbWake()) {
                if (Op8MmuBusBroken()) {sm.fault=TRUE;sm.reason=19;}
                LeaveSm();return;
            }
            stamp=0;
        }
        if (!DiskConfirmLow(stamp)) {LeaveSm();return;}
        if (g_Op8Features.ExitFence) {
            ULONG64 wake=Op8LpiCheckEpoch(),key=Op8KeyToken();
            BOOLEAN idle=key && (traffic.enrolled&(AppsBus|GraphicsBus))==(AppsBus|GraphicsBus) &&
                !(traffic.live&GraphicsBus) && Op8DspIdleReady() && CanParkConfig(word);
            if (routes.local && (!idle || !TcRetained(routes.local) ||
                routes.wake!=wake || routes.key!=key ||
                routes.demand!=word)) {
                if (!ResumeBeforeAccessLocked()) {LeaveSm();return;}
                /* A root-only wake leaves
                 * both radios in D3. Remove the provisional wake
                 * bandwidth before trying to retire the TCU bus again. */
                PcReconcile();
                PcLowerBus();
                if (!UsbConfirmLow() || !DiskConfirmLow(Op8UfsIdleEpoch())) {
                    LeaveSm();return;
                }
                idle=idle && CanParkConfig(word) && Op8DspIdleReady();
            }
            if (!idle) {
                if (!(traffic.live&AppsBus)) (void)ResumeBeforeAccessLocked();
            } else if (!routes.local && (traffic.live&AppsBus) && routes.serial!=MAXULONGLONG &&
                       Op8LpiAcquire()) {
                /* This snapshot is read-only, under the D3 and host
                 * gates. It can veto idle, never authorize TCU collapse. */
                /* Capture once while TCU is
                 * still locally requested. Only the APSS increment is
                 * eligible, never a global clock or GDS override. */
                ULONG64 guard=TcSequence();
                if (TcuOn() && CaptureRoutes(++routes.serial)) {
                    routes.local=routes.epoch;routes.wake=wake;routes.key=key;routes.demand=word;
                    if (!CanParkConfig(word) || !Op8DspIdleReady() || key!=Op8KeyToken() ||
                        !TcReturnIfReady(routes.local,guard) || !CanParkConfig(word) ||
                        !TrafficVote(GateApps,FALSE) || !CanParkConfig(word) ||
                        !TcRetained(routes.local) || !Op8DspIdleReady() ||
                        key!=Op8KeyToken() || wake!=Op8LpiCheckEpoch()) {
                        traffic.raced++;(void)ResumeBeforeAccessLocked();
                    }
                }
                Op8LpiRelease();
            }
        } else if (!CanParkConfig(word)) {
            (void)TrafficUp(GateApps);
        } else if ((traffic.live&AppsBus) && TrafficVote(GateApps,FALSE) && !CanParkConfig(word)) {
            traffic.raced++;(void)TrafficUp(GateApps);
        }
    }
    LeaveSm();
}

/* WaveRT/PON wake can precede a
 * master D0 entry. Finish the same retained transaction before either
 * service worker is released. The retained profile owns no platform
 * reservation, so this path cannot recurse into the transition mutex. */
BOOLEAN Op8DspRestoreAccess(VOID)
{
    if (!g_Op8Features.ExitFence) return TRUE;
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    EnterSm();
    BOOLEAN ok=FALSE;
    if (claimed && !dma.reservation && !tcu.active && !tcu.epoch && sm.started && !sm.fault) {
        if (routes.local || !TcuOn() || !(traffic.live&AppsBus)) Op8ExitWakeBus();
        ok=ResumeBeforeAccessLocked() && !routes.local && !routes.epoch && TcuOn() &&
            QrReturn(QrHost,NULL);
    }
    LeaveSm();
    return ok;
}
