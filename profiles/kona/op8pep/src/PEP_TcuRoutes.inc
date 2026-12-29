/* SPDX-License-Identifier: MIT
 *  IN2010 nonsecure APPS SMMUv2 GR0 only.
 * The hardware owner independently saves the full translation context.
 * This checkpoint can veto a release, never substitute for that save.
 * Read no page tables, bank registers or fault addresses. Export counts
 * only. No commands or writes to the IOMMU from this module.
 */
static const ULONG appSid[]={
    0x00e0,0x04e0,                            /* storage */
    0x0000,0x1c00,0x1c01,0x1d00,0x1d01,    /* USB and both PCIe links */
    0x0540,0x0560,0x056b,0x0541,0x1800,0x1801, /* SLPI and ADSP */
    0x0820,0x2100,                           /* nonsecure scanout and video */
    0x215c,                                  /* ROTATOR */
    /* All three FastRPC contexts in
     * Op8DtStreams.h. No bank number is inferred from these SIDs. */
    0x0542,0x0543
};
C_ASSERT(RTL_NUMBER_OF(appSid)<32);
typedef struct {
    ULONG scr,id0,id1,matched;
    struct { ULONG slot,smr,s2cr; } stream[RTL_NUMBER_OF(appSid)];
} APP_ROUTES;
static struct {
    ULONG64 owner,epoch;
    /* Separate local retained checkpoints
     * from the platform's exclusive power-collapse reservation. */
    ULONG64 local,serial,wake,demand,key;
    /* The companion UFS check needs
     * GR1. The GR0 route scan above retains its original scope. */
    volatile ULONG *page;
    PHYSICAL_ADDRESS base;
    ULONG bytes,length;
    PDEVICE_OBJECT pdo;
    APP_ROUTES before;
    ULONG captures,matches,denied,changed,last,found;
} routes;
enum { RouteOk,RouteNoResource,RouteBusy,RouteUnknown,RouteConflict,
       RouteInvalid,RouteDiskMissing,RouteChanging,RouteLost,RouteQ6,RouteHost };

static ULONG Global(ULONG off)
{
    return READ_REGISTER_ULONG(routes.page+off/4);
}
static BOOLEAN GlobalQuiet(VOID)
{
    /* GSACTIVE indicates synchronization in progress. Its absence
     * alone does not prove that DMA or translations have drained. */
    ULONG s=Global(0x74);
    return !(s&1u) && Global(0x48)==0;
}
static ULONG ReadRoutes(APP_ROUTES *out)
{
    if (!routes.page || !routes.owner || routes.owner!=tcu.owner || !claimed ||
        sm.fault || !sm.started || !sm.rail || !TcuOn()) return RouteNoResource;
    if (!GlobalQuiet()) return RouteBusy;
    RtlZeroMemory(out,sizeof(*out));
    out->id0=Global(0x20);out->id1=Global(0x24);out->scr=Global(0);
    ULONG groups=out->id0&255u,banks=out->id1&255u;
    /* Keep the EL2 path separate from the
     * legacy EL1 view (87 groups, 74 banks). Do not infer permission
     * to use an EL2 mapping from the group count alone. */
    if (out->id0!=0x7c017e96u || out->id1!=0x6000005fu || !banks || groups!=150 ||
        !(out->id0&(1u<<27)) || !(out->id0&(3u<<29)) || (out->scr&9u))
        return RouteUnknown;
    for (ULONG i=0;i<groups;i++) {
        ULONG rule=Global(0x800+4*i);
        if (rule==MAXULONG) return RouteInvalid;
        if (!(rule&(1u<<31))) continue;
        ULONG mask=(rule>>16)&0x7fffu;
        for (ULONG j=0;j<RTL_NUMBER_OF(appSid);j++) {
            if ((rule^appSid[j])&~mask&0x7fffu) continue;
            if (out->matched&(1u<<j)) return RouteConflict;
            ULONG target=Global(0xc00+4*i);
            ULONG type=(target>>16)&3;
            if (Global(0x800+4*i)!=rule) return RouteChanging;
            if (target==MAXULONG || type==3 || (!type && (target&255u)>=banks) ||
                (j<2 && type!=0)) return RouteInvalid;
            out->stream[j].slot=i;
            out->stream[j].smr=rule;
            out->stream[j].s2cr=target;
            out->matched|=1u<<j;
        }
    }
    if ((out->matched&3u)!=3u) return RouteDiskMissing;
    KeMemoryBarrier();
    if (!GlobalQuiet() || out->scr!=Global(0) || !TcuOn()) return RouteChanging;
    /* Match arm_smmu_arch_write_sync:
     * complete the ID0 read before touching the TCU clock vote. */
    if (Global(0x20)!=out->id0) return RouteChanging;
    KeMemoryBarrier();
    return RouteOk;
}
#include "PEP_UfsContext.inc"
#include "PEP_Q6Routes.inc"
#include "PEP_HostRoutes.inc"
static BOOLEAN CaptureRoutes(ULONG64 epoch)
{
    APP_ROUTES second;
    Q6_ROUTE_SET q6Baseline={0};
    if (!epoch || routes.epoch) return FALSE;
    ULONG why=ReadRoutes(&routes.before);
    if (why==RouteOk) why=ReadRoutes(&second);
    if (why==RouteOk && !RtlEqualMemory(&routes.before,&second,sizeof(second))) why=RouteChanging;
    if (why==RouteOk && !QrPrepare(&second,&q6Baseline)) why=RouteQ6;
    if (why==RouteOk && HrEnabled() && (!hr.before || !HrPrepare(&second,HrClients)))
        why=RouteHost;
    if (why==RouteOk && !UfsConfirm(&second,TRUE)) why=RouteDiskMissing;
    if (why==RouteOk) {
        QrArm(&q6Baseline);
        HrArm(HrClients|HrCore|HrUpper);
    }
    routes.last=why;
    if (why!=RouteOk) {
        RtlZeroMemory(&routes.before,sizeof(routes.before));
        routes.denied++;
        return FALSE;
    }
    routes.found=routes.before.matched;
    routes.epoch=epoch;routes.captures++;
    return TRUE;
}
static VOID UnbindRoutes(VOID)
{
    HrClear();
    QrClear();
    UfsRevoke();
    if (routes.page) MmUnmapIoSpace((PVOID)routes.page,routes.length);
    routes.page=NULL;routes.owner=0;routes.pdo=NULL;
    routes.length=routes.bytes=0;routes.base.QuadPart=0;
    if (routes.epoch) {
        routes.last=RouteLost;sm.fault=TRUE;sm.reason=13;
    }
    RtlZeroMemory(&routes.before,sizeof(routes.before));
}
static BOOLEAN CompareRoutesLocked(ULONG64 epoch)
{
    APP_ROUTES now,again;
    BOOLEAN ok=routes.epoch==0;
    if (!ok && epoch==routes.epoch && !tcu.active && !tcu.epoch && !Op8FabricFrozen()) {
        ULONG why=ReadRoutes(&now);
        if (why==RouteOk) {
            why=ReadRoutes(&again);
            if (why==RouteOk && !RtlEqualMemory(&again,&now,sizeof(now))) why=RouteChanging;
        }
        if (why==RouteOk && !RtlEqualMemory(&routes.before,&now,sizeof(now))) why=RouteLost;
        if (why==RouteOk && !UfsConfirm(&again,FALSE)) why=RouteLost;
        if (why==RouteOk && !QrReturn(QrCore,&again)) why=RouteQ6;
        if (why==RouteOk && !HrCheck(HrCore,&again,TRUE)) why=RouteHost;
        if (why==RouteOk) {
            routes.epoch=0;routes.matches++;ok=TRUE;
            RtlZeroMemory(&routes.before,sizeof(routes.before));
        } else {
            routes.changed++;if (!sm.fault) sm.reason=13;sm.fault=TRUE;
        }
        routes.last=why;
    }
    return ok;
}
BOOLEAN Op8RoutesRestored(ULONG64 epoch)
{
    if (!epoch || KeGetCurrentIrql()!=PASSIVE_LEVEL) return FALSE;
    EnterSm();
    BOOLEAN ok=!routes.local && CompareRoutesLocked(epoch);
    LeaveSm();
    return ok;
}
VOID Op8RoutesReport(ULONG *out)
{
    EnterSm();
    ULONG info[]={1,routes.page!=NULL,!!routes.epoch,routes.captures,routes.matches,
                  routes.denied,routes.changed,routes.last,routes.found};
    RtlCopyMemory(out,info,sizeof(info));LeaveSm();
}
static NTSTATUS BindRoutes(PVOID ctx,PDEVICE_OBJECT pdo,ULONG64 id,
                            const CM_PARTIAL_RESOURCE_DESCRIPTOR *raw,
                            const CM_PARTIAL_RESOURCE_DESCRIPTOR *tr)
{
    if ((!g_Op8Features.TcuRetention && !g_Op8Features.ExitFence && !g_Op8Features.VoicePath) || !g_Op8Features.DmaGuard ||
        KeGetCurrentIrql()!=PASSIVE_LEVEL || !ctx || !pdo || !id ||
        !Op8IsMmuMemory(raw,GateApps) || !Op8IsMmuMemory(tr,GateApps) ||
        raw->ShareDisposition!=tr->ShareDisposition || raw->Flags!=tr->Flags ||
        (tr->Flags&CM_RESOURCE_MEMORY_PREFETCHABLE) || !GateTarget(pdo,GateApps))
        return STATUS_NOT_SUPPORTED;
    EnterSm();
    NTSTATUS st=STATUS_INVALID_DEVICE_STATE;
    if (ValidGate(ctx,GateApps,id) && !routes.owner && !routes.page && !routes.epoch &&
        !tcu.active && !tcu.entered && !MastersReservedLocked()) {
        ULONG length=(g_Op8Features.TcuRetention || g_Op8Features.ExitFence)?2*PAGE_SIZE:PAGE_SIZE;
        routes.page=MmMapIoSpaceEx(tr->u.Memory.Start,length,PAGE_READONLY|PAGE_NOCACHE);
        if (routes.page) {
            routes.owner=id;routes.base=tr->u.Memory.Start;routes.bytes=tr->u.Memory.Length;
            routes.length=length;routes.pdo=pdo;st=STATUS_SUCCESS;
        }
        else st=STATUS_INSUFFICIENT_RESOURCES;
    }
    LeaveSm();
    return st;
}
