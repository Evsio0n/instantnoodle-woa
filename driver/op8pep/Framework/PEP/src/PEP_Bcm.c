/* 2026-12-13: The SMMU arrival path
 * queries this table after the resource contract. Advertise only on the
 * prepared private stack. No PnP class registration. No tables handed to
 * the GMU, RPMh writes or implied success for transitions. */
#include "../../../inc/op8pep.h"
#include "../../../inc/Op8Bcm.h"
typedef struct {
    INTERFACE Header;
    NTSTATUS (*Fill)(const Op8Request *,Op8Response *);
    NTSTATUS (*Count)(const char *,const char *,ULONG *);
    NTSTATUS (*Transition)(ULONG);
} OP8_BCM_INTERFACE;
C_ASSERT(sizeof(OP8_BCM_INTERFACE)==56 && FIELD_OFFSET(OP8_BCM_INTERFACE,Fill)==32);
C_ASSERT(FIELD_OFFSET(OP8_BCM_INTERFACE,Count)==40 && FIELD_OFFSET(OP8_BCM_INTERFACE,Transition)==48);
C_ASSERT(sizeof(Op8Command)==12 && sizeof(Op8Bw)==16);
C_ASSERT(sizeof(Op8Request)==32 && FIELD_OFFSET(Op8Request,bw)==24);
C_ASSERT(sizeof(Op8Response)==24 && FIELD_OFFSET(Op8Response,written)==16);
const GUID Op8BcmClass={0x99f8bbdb,0x5b65,0x444b,{0xad,0xbe,0x5b,0x87,0xef,0xed,0xd7,0x6c}};
/* 2026-12-14: SMMC discovery and retry hints
 * precede board binding. Only Fill depends on the validated board owner. */
static BOOLEAN BcmInterfaceReady(VOID)
{
    return g_Op8Registered && g_Op8Features.AcceptDevices && Op8SmmcState()==0x100000002ULL;
}
static BOOLEAN Op8BcmReady(VOID)
{
#ifdef OP8_BOARD_CMDDB
    if(!Op8BoardBcmReady())return FALSE;
#endif
    return BcmInterfaceReady();
}
static BOOLEAN CopyName(char *dest,const char *src,SIZE_T capacity)
{
    MM_COPY_ADDRESS a;
    if(!src || (ULONG_PTR)src<(ULONG_PTR)MmSystemRangeStart || (ULONG_PTR)src>MAXULONG_PTR-capacity)
        return FALSE;
    for(SIZE_T i=0;i<capacity;i++){
        SIZE_T copied=0;
        a.VirtualAddress=(PVOID)(src+i);
        if(MmCopyMemory(dest+i,a,1,MM_COPY_MEMORY_VIRTUAL,&copied)!=STATUS_SUCCESS || copied!=1)
            return FALSE;
        if(!dest[i])return TRUE;
    }
    return FALSE;
}
#ifdef OP8_DESKTOP_BCM_LINK
/* 2026-12-14: QCDX r21 2B77D0:
 * one serialized CFG Count/Fill then P007 DDR Count/Fill. Only gate
 * pre-registration publication. Never retain the caller's buffers. */
enum { BootFresh, BootTaking, BootCfg, BootWriteCfg, BootWaitDdr,
       BootDdr, BootWriteDdr, BootClosed };
static volatile LONG BootPhase;
static HANDLE BootThread;
static LONGLONG BootBirth;
static ULONG64 BootDemand,BootStamp;
#ifdef OP8_BOOT_RESERVATION
/* 2026-12-14: The CFG and DDR table
 * form one startup profile. Do not splice two different allocations. */
static Op8PowerBudget BootTerms;
static BOOLEAN BootSameTerms(const Op8PowerBudget *a,const Op8PowerBudget *b)
{
    return a->epoch==b->epoch && a->covered==b->covered && a->verified==b->verified &&
        a->limitMw==b->limitMw && a->reservedMw==b->reservedMw &&
        a->clientMw[0]==b->clientMw[0] && a->clientMw[1]==b->clientMw[1] &&
        a->clientMw[2]==b->clientMw[2] && a->stamp==b->stamp && a->expires==b->expires;
}
#endif
static BOOLEAN BcmBootSame(ULONG64 demand)
{
    if(KeGetCurrentIrql()!=PASSIVE_LEVEL || !Op8BcmPriorMmus(demand) ||
       BootDemand!=demand || Op8SmmcState()!=0x100000002ULL ||
       PsGetCurrentThreadId()!=BootThread || !BootThread || BootBirth<=0 ||
       PsGetThreadCreateTime(PsGetCurrentThread())!=BootBirth)return FALSE;
    ULONG64 now=KeQueryInterruptTime();
    return BootStamp && now>=BootStamp && now-BootStamp<=10000000ULL;
}
static VOID BcmBootCount(ULONG path,NTSTATUS status)
{
    ULONG64 demand=Op8DemandSnapshot();
    LONG old=InterlockedCompareExchange(&BootPhase,BootFresh,BootFresh);
    if(old==BootClosed || (old==BootFresh && !Op8BcmPriorMmus(demand)))return;
    if(status!=STATUS_SUCCESS || KeGetCurrentIrql()!=PASSIVE_LEVEL)goto fail;
    if(old==BootFresh && path==BcmCfg &&
       InterlockedCompareExchange(&BootPhase,BootTaking,BootFresh)==BootFresh){
        BootStamp=KeQueryInterruptTime();BootDemand=demand;
        BootThread=PsGetCurrentThreadId();BootBirth=PsGetThreadCreateTime(PsGetCurrentThread());
        if(BcmBootSame(demand) && InterlockedCompareExchange(&BootPhase,BootCfg,BootTaking)==BootTaking)return;
    }else if(old==BootWaitDdr && path==BcmDdr && BcmBootSame(demand) &&
             InterlockedCompareExchange(&BootPhase,BootDdr,BootWaitDdr)==BootWaitDdr)return;
fail:
    InterlockedExchange(&BootPhase,BootClosed);
}
static LONG BcmBootEnter(ULONG n,const Op8Response *out,ULONG64 demand)
{
    LONG from=n==2?BootCfg:BootDdr;
    LONG to=n==2?BootWriteCfg:BootWriteDdr;
    if(InterlockedCompareExchange(&BootPhase,to,from)!=from ||
       !BcmBootSame(demand) || out->written || out->bytes!=n*sizeof(Op8Command)){
        InterlockedExchange(&BootPhase,BootClosed);return BootClosed;
    }
    return to;
}
#endif
static NTSTATUS BcmCount(const char *master,const char *slave,ULONG *count)
{
    char m[sizeof(OP8_MASTER)],s[sizeof(OP8_CFG)];
    NTSTATUS st=STATUS_INVALID_DEVICE_STATE;
    ULONG path=0;
    if(KeGetCurrentIrql()>APC_LEVEL)return st;
    if(BcmInterfaceReady()){
        st=STATUS_INVALID_PARAMETER;
        if(count && (ULONG_PTR)count>=(ULONG_PTR)MmSystemRangeStart && !((ULONG_PTR)count&3u) &&
           (ULONG_PTR)count<=MAXULONG_PTR-sizeof(*count) && CopyName(m,master,sizeof(m)) && CopyName(s,slave,sizeof(s))){
            path=Op8Route(m,s);
            if(!path)st=STATUS_NOT_SUPPORTED;
            else if(!BcmInterfaceReady())st=STATUS_INVALID_DEVICE_STATE;
            else{*count=path;st=STATUS_SUCCESS;}
        }
    }
#ifdef OP8_DESKTOP_BCM_LINK
    BcmBootCount(path,st);
#endif
    Op8Log(OP8EV_BCM_COUNT,st,path,0);
    return st;
}
/* 2026-12-13: Snapshot request and response
 * descriptors. No output is touched here. Only the caller owns the staging area. */
static BOOLEAN BcmRead(VOID *dest,const VOID *src,SIZE_T n)
{
    MM_COPY_ADDRESS a;
    SIZE_T taken=0;
    if(!src || (ULONG_PTR)src<(ULONG_PTR)MmSystemRangeStart ||
       ((ULONG_PTR)src&7u) || !n || (ULONG_PTR)src>MAXULONG_PTR-n)return FALSE;
    a.VirtualAddress=(PVOID)src;
    return MmCopyMemory(dest,a,n,MM_COPY_MEMORY_VIRTUAL,&taken)==STATUS_SUCCESS && taken==n;
}
static BOOLEAN BcmOverlap(const VOID *a,SIZE_T an,const VOID *b,SIZE_T bn)
{
    return (ULONG_PTR)a<(ULONG_PTR)b+bn && (ULONG_PTR)b<(ULONG_PTR)a+an;
}
static __declspec(noinline) NTSTATUS Op8BcmPrepare(const Op8Request *in,const Op8Response *out,
                                                  Op8Command *stage,ULONG *written,ULONG *route,Op8Response *snapshot)
{
    Op8Request req;
    Op8Response res;
    Op8Bw levels[DdrLevels];
    char m[sizeof(OP8_MASTER)],s[sizeof(OP8_CFG)];
    *written=0; *route=0;
    if(KeGetCurrentIrql()>APC_LEVEL || !Op8BcmReady())return STATUS_INVALID_DEVICE_STATE;
    if(!BcmRead(&req,in,sizeof(req)) || !BcmRead(&res,out,sizeof(res)) ||
       !CopyName(m,req.master,sizeof(m)) || !CopyName(s,req.slave,sizeof(s)))return STATUS_INVALID_PARAMETER;
    ULONG path=Op8Route(m,s);
    if(!path)return STATUS_NOT_SUPPORTED;
    *route=path;
    if(req.levels!=(path==BcmCfg?2u:DdrLevels))return STATUS_INVALID_PARAMETER;
    SIZE_T nlevels=req.levels*sizeof(*levels);
    SIZE_T bytes=path*req.levels*sizeof(*stage);
    if(res.bytes<bytes)return STATUS_BUFFER_TOO_SMALL;
    if(!BcmRead(levels,req.bw,nlevels) || !res.buffer || ((ULONG_PTR)res.buffer&3u) ||
       (ULONG_PTR)res.buffer<(ULONG_PTR)MmSystemRangeStart || (ULONG_PTR)res.buffer>MAXULONG_PTR-bytes ||
       /* 2026-12-13: The count itself is
        * an output and cannot alias any input, including the name strings. */
       BcmOverlap(out,sizeof(*out),in,sizeof(*in)) ||
       BcmOverlap(out,sizeof(*out),req.bw,nlevels) ||
       BcmOverlap(out,sizeof(*out),req.master,strlen(m)+1) ||
       BcmOverlap(out,sizeof(*out),req.slave,strlen(s)+1) ||
       BcmOverlap(res.buffer,bytes,out,sizeof(*out)) || BcmOverlap(res.buffer,bytes,in,sizeof(*in)) ||
       BcmOverlap(res.buffer,bytes,req.bw,nlevels) ||
       BcmOverlap(res.buffer,bytes,req.master,strlen(m)+1) ||
       BcmOverlap(res.buffer,bytes,req.slave,strlen(s)+1))return STATUS_INVALID_PARAMETER;
    ULONG n=Op8BuildTable(path,levels,req.levels,stage,MaxCommands*sizeof(*stage));
    if(n!=path*req.levels)return STATUS_NOT_SUPPORTED;
    if(!Op8BcmReady())return STATUS_INVALID_DEVICE_STATE;
    *snapshot=res;
    *written=n;
    return STATUS_SUCCESS;
}
/* 2026-12-13: No implicit budget.
 * Re-sample both before staging output and immediately before publication. */
/* 2026-12-14: No spinning or waiting in
 * an interface callback. A lost record is explicit and never grants access. */
static volatile LONG DecisionBusy,DecisionLost;
static OP8_FILL_HISTORY History={1,sizeof(OP8_FILL_HISTORY),0,0,{{0}}};
static VOID RememberFill(const OP8_FILL_DECISION *entry)
{
    if(InterlockedCompareExchange(&DecisionBusy,1,0)!=0){
        InterlockedIncrement(&DecisionLost);
        return;
    }
    if(History.count<RTL_NUMBER_OF(History.records))History.records[History.count++]=*entry;
    else InterlockedIncrement(&DecisionLost);
    InterlockedExchange(&DecisionBusy,0);
}
BOOLEAN Op8FillHistory(OP8_FILL_HISTORY *out)
{
    if(!out || InterlockedCompareExchange(&DecisionBusy,1,0)!=0)return FALSE;
    *out=History;
    out->dropped=(ULONG)InterlockedCompareExchange(&DecisionLost,0,0);
    InterlockedExchange(&DecisionBusy,0);
    return TRUE;
}
static BOOLEAN BcmAdmission(ULONG64 *demand,OP8_FILL_DECISION *entry,BOOLEAN after,Op8SupplyLease *lease)
{
    Op8ThermalRecord thermal;
    OP8_POWER_REPORT report;
#ifdef OP8_DESKTOP_BCM_LINK
    /* 2026-12-14: QCDX needs its GMU table
     * before GPU0 registration. A changing demand aborts publication. */
    BOOLEAN early=Op8BcmPriorMmus(Op8DemandSnapshot());
    if(early)Op8InspectBcmStart(lease,&thermal,&report);
    else
#endif
    Op8InspectSupply(lease,&thermal,&report);
    ULONG flags=1u;
    if(report.version!=1 || thermal.version!=1)flags|=2u;
    if(report.registration!=0x100000002ULL || !Op8BcmReady())flags|=4u;
    if(report.demand!=thermal.demand)flags|=8u;
#ifdef OP8_DESKTOP_BCM_LINK
    if(early){
        if(!Op8BcmPriorMmus(report.demand) || report.requested!=6 || report.required!=7)flags|=32u;
    }else
#endif
    {
        if(!(report.requested&Op8Graphics))flags|=16u;
        if(!Op8DescribeDemand(report.demand).complete)flags|=32u;
    }
    ULONG t=thermal.veto|Op8ThermalVeto(&thermal.sensor,KeQueryInterruptTime());
    if(report.demand!=Op8DemandSnapshot())flags|=64u;
    if(after){
        entry->postVeto=report.veto|t;
        entry->postFlags=flags;
    }else{
        entry->demand=report.demand;
        entry->registration=report.registration;
        entry->veto=report.veto;
        entry->thermal=t;
        entry->requested=report.requested;
        entry->flags=flags;
    }
    if(report.veto || t || flags!=1u)return FALSE;
    *demand=report.demand;
    return TRUE;
}
static BOOLEAN BcmReadOutput(Op8Command *dest,const Op8Command *buffer,SIZE_T bytes)
{
    /* The validated command array requires four-byte alignment, not eight. */
    MM_COPY_ADDRESS a;
    SIZE_T copied=0;
    a.VirtualAddress=(PVOID)buffer;
    return MmCopyMemory(dest,a,bytes,MM_COPY_MEMORY_VIRTUAL,&copied)==STATUS_SUCCESS && copied==bytes;
}
static BOOLEAN BcmStillSame(const Op8Response *snapshot,const Op8Response *out)
{
    Op8Response current;
    return BcmRead(&current,out,sizeof(current)) && current.bytes==snapshot->bytes &&
           current.buffer==snapshot->buffer && current.written==snapshot->written;
}
#ifdef OP8_BCM_STOCK_FILL
/* 2026-12-14: qcpep 39fafcd6 Fill
 * 0x140045690 checks its arguments and nodes, converts the request with the
 * ICB topology and copies the commands out. It reads no PoFx, F0, supply,
 * thermal or budget state and casts no vote (project notes).
 * The table here is the validated board table (Op8BuildTable). Keep the
 * output-integrity checks; power limits belong to the paths that vote. */
static __declspec(noinline) NTSTATUS Op8PublishStock(const Op8Command *stage,ULONG n,
                                                   const Op8Response *snapshot,Op8Response *out,OP8_FILL_DECISION *decision)
{
    Op8Command prior[MaxCommands],observed[MaxCommands];
    SIZE_T bytes=n*sizeof(*stage);
    NTSTATUS status=STATUS_INVALID_DEVICE_STATE;
    decision->demand=Op8DemandSnapshot();
    decision->registration=Op8SmmcState();
    decision->flags=1u;
    if(BcmReadOutput(prior,snapshot->buffer,bytes) && BcmStillSame(snapshot,out) && Op8BcmReady()){
        RtlCopyMemory(snapshot->buffer,stage,bytes);
        KeMemoryBarrier();
        if(BcmReadOutput(observed,snapshot->buffer,bytes) && RtlEqualMemory(stage,observed,bytes) &&
           BcmStillSame(snapshot,out)){
            KeMemoryBarrier();
            out->written=n;
            status=STATUS_SUCCESS;
        }else{
            RtlCopyMemory(snapshot->buffer,prior,bytes);
            KeMemoryBarrier();
        }
    }
    decision->postFlags=status==STATUS_SUCCESS?1u:3u;
    RtlSecureZeroMemory(prior,sizeof(prior));
    RtlSecureZeroMemory(observed,sizeof(observed));
    return status;
}
#endif
/* 2026-12-14: Output reads can outlast the
 * pinned budget. Check the same deadline before copying and publishing. */
static BOOLEAN BcmBudgetLive(const Op8SupplyLease *lease,ULONG *veto)
{
#ifdef OP8_KONA_SUPPLY
    ULONG64 counter;
    ULONG64 now=KeQueryInterruptTimePrecise(&counter);
#else
    ULONG64 now=KeQueryInterruptTime();
#endif
#ifdef OP8_BOOT_RESERVATION
    if(!lease->bound.io.apply && !Op8StartupLive(lease)){*veto|=Op8OwnershipLost;return FALSE;}
#endif
    if(lease->initialized && !lease->failed && lease->token &&
       lease->start.budget.stamp<=now && now<lease->start.budget.expires)return TRUE;
    *veto|=Op8NoBudget;
    return FALSE;
}
static __declspec(noinline) NTSTATUS Op8PublishBcm(const Op8Command *stage,ULONG n,
                                                 const Op8Response *snapshot,Op8Response *out,OP8_FILL_DECISION *decision)
{
    Op8Command prior[MaxCommands],observed[MaxCommands];
    ULONG64 before,after;
    NTSTATUS status=STATUS_NOT_SUPPORTED;
    SIZE_T bytes=n*sizeof(*stage);
    /* 2026-12-14: Keep the same exclusive
     * lifetime and validated budget through publication and restoration. */
    if((n!=2 && n!=MaxCommands) || bytes>snapshot->bytes)return status;
#ifdef OP8_BCM_STOCK_FILL
    return Op8PublishStock(stage,n,snapshot,out,decision);
#endif
#ifdef OP8_DESKTOP_BCM_LINK
    ULONG64 initial=Op8DemandSnapshot();
    BOOLEAN early=Op8BcmPriorMmus(initial);
    LONG phase=early?BcmBootEnter(n,snapshot,initial):BootFresh;
    if(phase==BootClosed){
        decision->flags=0x80;decision->demand=initial;decision->registration=Op8SmmcState();
        return STATUS_INVALID_DEVICE_STATE;
    }
#endif
    Op8SupplyLease lease={0};
#ifdef OP8_BOOT_RESERVATION
    if(early)Op8BeginStartup(&lease);else
#endif
    Op8BeginSupply(&lease);
    if(!BcmAdmission(&before,decision,FALSE,&lease)
#ifdef OP8_DESKTOP_BCM_LINK
       || before!=initial
#endif
       ){
#ifdef OP8_DESKTOP_BCM_LINK
        if(early)InterlockedExchange(&BootPhase,BootClosed);
#endif
#ifdef OP8_BOOT_RESERVATION
        if(early)Op8EndStartup(&lease);else
#endif
        Op8CloseSupply(&lease);
        return status;
    }
#ifdef OP8_BOOT_RESERVATION
    if(early && phase==BootWriteCfg)BootTerms=lease.start.budget;
    if(early && phase==BootWriteDdr && !BootSameTerms(&BootTerms,&lease.start.budget)){
        decision->veto|=Op8GenerationMoved;
        InterlockedExchange(&BootPhase,BootClosed);
        Op8EndStartup(&lease);
        return STATUS_INVALID_DEVICE_STATE;
    }
#endif
    if(BcmReadOutput(prior,snapshot->buffer,bytes) && BcmStillSame(snapshot,out) &&
       Op8BcmReady() && before==Op8DemandSnapshot() && BcmBudgetLive(&lease,&decision->veto)){
        RtlCopyMemory(snapshot->buffer,stage,bytes);
        KeMemoryBarrier();
        if(BcmReadOutput(observed,snapshot->buffer,bytes) && RtlEqualMemory(stage,observed,bytes) &&
           BcmStillSame(snapshot,out) && BcmAdmission(&after,decision,TRUE,&lease) && before==after &&
           /* 2026-12-14: A supplier may
            * return after the first inspection. Recheck both descriptor
            * and contents before publishing the count. */
           BcmStillSame(snapshot,out) && BcmReadOutput(observed,snapshot->buffer,bytes) &&
           RtlEqualMemory(stage,observed,bytes) && Op8BcmReady() && after==Op8DemandSnapshot() &&
           BcmBudgetLive(&lease,&decision->postVeto)
#ifdef OP8_DESKTOP_BCM_LINK
           && (!early || (BcmBootSame(after) &&
               InterlockedCompareExchange(&BootPhase,n==2?BootWaitDdr:BootClosed,phase)==phase))
#endif
           ){
            KeMemoryBarrier();
            out->written=n;
            status=STATUS_SUCCESS;
        }else{
            RtlCopyMemory(snapshot->buffer,prior,bytes);
            KeMemoryBarrier();
        }
    }
#ifdef OP8_DESKTOP_BCM_LINK
    if(early && status!=STATUS_SUCCESS)InterlockedExchange(&BootPhase,BootClosed);
#endif
#ifdef OP8_BOOT_RESERVATION
    if(early)Op8EndStartup(&lease);else
#endif
    Op8CloseSupply(&lease);
    RtlSecureZeroMemory(prior,sizeof(prior));
    RtlSecureZeroMemory(observed,sizeof(observed));
    return status;
}
static NTSTATUS BcmFill(const Op8Request *in,Op8Response *out)
{
    Op8Command stage[MaxCommands];
    Op8Response snapshot;
    ULONG n=0,path=0;
    if(KeGetCurrentIrql()>APC_LEVEL)return STATUS_INVALID_DEVICE_STATE;
    OP8_FILL_DECISION decision={0};
    decision.tick=KeQueryInterruptTime();
    NTSTATUS st=Op8BcmPrepare(in,out,stage,&n,&path,&snapshot);
    ULONG hash=0;
    if(NT_SUCCESS(st)){
        hash=2166136261u;
        for(SIZE_T i=0;i<n*sizeof(*stage);++i)
            hash=(hash^((const UCHAR *)stage)[i])*16777619u;
        /* 2026-12-13: Building a proposed
         * descriptor is not permission to let the GMU consume it. */
        /* 2026-12-13: A kernel caller must keep
         * its output stable and resident through this call. Copy to the
         * captured destination only. Publish the count last. */
        st=Op8PublishBcm(stage,n,&snapshot,out,&decision);
    }
#ifdef OP8_DESKTOP_BCM_LINK
    if(!NT_SUCCESS(st) && Op8BcmPriorMmus(Op8DemandSnapshot()))
        InterlockedExchange(&BootPhase,BootClosed);
#endif
    decision.path=path;decision.count=n;decision.hash=hash;decision.status=(ULONG)st;
    RememberFill(&decision);
    Op8Log(OP8EV_BCM_FILL,st,((ULONG64)path<<32)|n,hash);
    return st;
}
/* 2026-12-13: The IN2010 daily v1
 * callback at +48 acknowledges a retry hint. The SMMU caller performs its
 * own operations and checks the results. Its timeout path can omit the
 * trailing 0, so this callback must never acquire a power vote or a lock
 * to be released on the second call. No dependency on the Fill policy. */
static NTSTATUS BcmTransition(ULONG enable)
{
    NTSTATUS st;
    if(enable>1u)
        st=STATUS_INVALID_PARAMETER;
    else if(!BcmInterfaceReady())
        st=STATUS_INVALID_DEVICE_STATE;
    else
        st=STATUS_SUCCESS;
    Op8Log(OP8EV_BCM_TRANSITION,st,enable,Op8SmmcState());
    return st;
}
static EVT_WDF_DEVICE_PROCESS_QUERY_INTERFACE_REQUEST BcmQuery;
static NTSTATUS BcmQuery(WDFDEVICE device,LPGUID type,PINTERFACE out,PVOID data)
{
    UNREFERENCED_PARAMETER(data);
    if(!device || !type || !out)return STATUS_INVALID_PARAMETER;
    NTSTATUS st=STATUS_REVISION_MISMATCH;
    if(RtlEqualMemory(type,&Op8BcmClass,sizeof(GUID)) && out->Size==sizeof(OP8_BCM_INTERFACE) && out->Version==1)
        st=Op8PepContext(device)->Prepared && BcmInterfaceReady()?STATUS_SUCCESS:STATUS_INVALID_DEVICE_STATE;
    Op8Log(OP8EV_BCM_QUERY,st,((ULONG64)out->Size<<32)|out->Version,Op8SmmcState());
    return st;
}
NTSTATUS Op8AddBcmInterface(WDFDEVICE device)
{
    OP8_BCM_INTERFACE table={0};
    WDF_QUERY_INTERFACE_CONFIG config;
    table.Header.Size=sizeof(table);
    table.Header.Version=1;
    table.Header.InterfaceReference=WdfDeviceInterfaceReferenceNoOp;
    table.Header.InterfaceDereference=WdfDeviceInterfaceDereferenceNoOp;
    table.Count=BcmCount;
    table.Fill=BcmFill;
    table.Transition=BcmTransition;
    WDF_QUERY_INTERFACE_CONFIG_INIT(&config,&table.Header,&Op8BcmClass,BcmQuery);
    return WdfDeviceAddQueryInterface(device,&config);
}
