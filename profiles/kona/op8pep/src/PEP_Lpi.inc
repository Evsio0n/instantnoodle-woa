/* SPDX-License-Identifier: MIT
 *  Retained LPI only. Windows supplies
 * _LPI and owns the actual idle instruction. No PSCI, PDC or power
 * writes here. PRE_EXECUTE and COMPLETE use nonpaged atomics only.
 * Do not enable this route alongside direct TCS programming.
 */
#include "Op8Fabric.h"
#include "Op8Island.h"
#include "cpu/wake_timer.h"
/* Allow for the measured wake-up delay.
 * In addition to the original admission atomics, the last processor
 * programs two deadlines while all retained clients are fenced. */
static struct {
    volatile LONG advertised,readers,rootHeld,available,profiles[8],enabledProfiles[8];
    volatile LONG veto,busy,accepted,completed,unmatched,invalid,holdMask;
    volatile LONG64 after,word;
    volatile LONG64 checkEpoch,wakeEdge;
    volatile LONG interrupted,late;
} lp;
#define LP_LOCKED (-1)
#define LP_MAX_STATES 8u
#define LP_CPUS 255u
static BOOLEAN LpiSelected(VOID)
{
    return g_Op8Features.RetainedLpi && g_Op8Features.EmbeddedGovernor &&
        g_Op8Features.UfsPoFx && g_Op8Features.WakeGuard && g_Op8Features.DmaGuard &&
        !g_Op8Features.TcuRetention && !g_Op8Features.DirectAhit && !g_Op8Features.SleepTcs;
}
/* No direct TCS or PDC programming
 * from the CPU path. Only a verified OS root with full coverage can
 * use the separately staged APSS image. */
BOOLEAN Op8LpiRootAvailable(VOID)
{
    ULONG64 word=(ULONG64)InterlockedCompareExchange64(&lp.word,0,0);
    return LpiSelected() && lp.advertised && lp.available==LP_CPUS &&
        (word>>16)!=0 && !lp.rootHeld;
}
BOOLEAN Op8LpiAcquire(VOID)
{
    LONG old=InterlockedCompareExchange(&lp.readers,0,0);
    for (;;) {
        if (old<0 || old==MAXLONG) return FALSE;
        LONG prev=InterlockedCompareExchange(&lp.readers,old+1,old);
        if (prev==old) return TRUE;
        old=prev;
    }
}
VOID Op8LpiRelease(VOID) {InterlockedDecrement(&lp.readers);}
ULONG64 Op8LpiWakes(VOID) {return (ULONG64)InterlockedCompareExchange64(&lp.after,0,0);}
/* An independent return to an active
 * system may precede COMPLETE or replace it on a cancelled attempt.
 * Separate recovery from successful OS completion. A negative root
 * holds only its outstanding notification, never the EPSS writers.
 * No timeout can grant access to a possibly sleeping register page. */
ULONG64 Op8LpiCheckEpoch(VOID)
{
    return (ULONG64)InterlockedCompareExchange64(&lp.checkEpoch,0,0);
}
VOID Op8LpiResumeBoundary(VOID)
{
    /* Device/IRQ wake can precede
     * COMPLETE. This helper performs no MMIO above DISPATCH_LEVEL. */
    Op8TcuEarlyDemand();
    if (!lp.advertised) return;
    InterlockedIncrement64(&lp.wakeEdge);
    LONG root=InterlockedCompareExchange(&lp.rootHeld,0,0);
    if (root<=0 || InterlockedCompareExchange(&lp.rootHeld,-root,root)!=root) return;
    InterlockedExchange(&lp.holdMask,0);
    InterlockedIncrement(&lp.interrupted);
    InterlockedIncrement64(&lp.checkEpoch);
    InterlockedExchange(&lp.readers,0);
    Op8RootReturn(FALSE);
}
static VOID LpiForget(ULONG cpu)
{
    if (cpu>=8) return;
    InterlockedAnd(&lp.available,~(1L<<cpu));
    InterlockedExchange(&lp.profiles[cpu],0);
    InterlockedExchange(&lp.enabledProfiles[cpu],0);
    InterlockedExchange64(&lp.word,0);
}
static BOOLEAN LpiProcessor(OP8_CPU_DEV *cpu,PPEP_PPM_LPI_PROCESSOR_STATES p)
{
    if (!cpu || cpu->Index>=8 || cpu->State!=CpuDevRegistered) return FALSE;
    ULONG index=cpu->Index;
    LpiForget(index);
    if (!p->Count || p->Count>4) return FALSE;
    static const ULONG ids[]={0xffffffffu,2u,0x40000003u,0x40000004u};
    ULONG seen=0,enabled=0;
    for (ULONG i=0;i<p->Count;i++) {
        const PEP_PPM_LPI_REGISTER *reg=&p->LpiStates[i].EntryMethod;
        if (reg->AddressSpaceID!=0x7f || reg->BitWidth!=32 || reg->BitOffset ||
            reg->AccessSize!=3 || reg->Address.HighPart!=0) return FALSE;
        ULONG j=0;
        while (j<RTL_NUMBER_OF(ids) && ids[j]!=reg->Address.LowPart) j++;
        if (j==RTL_NUMBER_OF(ids) || (seen&(1u<<j))) return FALSE;
        seen|=1u<<j;
        if (p->LpiStates[i].Flags.Enabled) enabled|=1u<<i;
    }
    if (!(seen&1) || (g_Op8Features.RootSets && !enabled)) return FALSE;
    InterlockedExchange(&lp.enabledProfiles[index],(LONG)enabled);
    InterlockedExchange(&lp.profiles[index],(LONG)p->Count);
    InterlockedOr(&lp.available,1L<<index);
    return TRUE;
}
static ULONG LpiCpuIndex(PEPHANDLE target)
{
    for (ULONG i=0;i<8;i++) {
        OP8_CPU_DEV *c=&g_CpuDev[i];
        if (c->State==CpuDevRegistered &&
            (target==(PEPHANDLE)c || target==(PEPHANDLE)c->KernelHandle)) return i;
    }
    return 8;
}
/* Resolve coverage without retaining pointers to notification-owned
 * arrays. The platform state can depend on the cluster as a whole.
 * No fixed state numbers; firmware may omit disabled entries. */
static BOOLEAN LpiCoordinated(PPEP_PPM_LPI_COORDINATED_STATES p)
{
    InterlockedExchange64(&lp.word,0);
    if (lp.available!=LP_CPUS || !p->Count || p->Count>LP_MAX_STATES) return FALSE;
    ULONG direct[LP_MAX_STATES]={0},edges[LP_MAX_STATES]={0};
    ULONG root=0,known=0,enabled=0;
    for (ULONG i=0;i<p->Count;i++) if (p->LpiStates[i].Flags.Enabled) enabled|=1u<<i;
    for (ULONG i=0;i<p->Count;i++) {
        const PEP_PPM_COORDINATED_LPI_STATE *s=&p->LpiStates[i];
        if (!s->IntegerEntryMethod || !s->DependencyCount || s->DependencyCount>8 ||
            !s->Dependencies) return FALSE;
        ULONG64 id=s->EntryMethod.AsInteger;
        ULONG kind=id==0x20?1:id==0x40?2:id==OP8_LPI_ENTRY_LLCC?4:0;
        if (!kind || (kind&known)) return FALSE;
        known|=kind;
        if (kind==4) {
            if (!s->Flags.Enabled || s->MinResidency!=9500 || s->WakeupLatency!=6000)
                return FALSE;
            root=1u<<i;
        }
        for (ULONG j=0;j<s->DependencyCount;j++) {
            const PEP_PPM_LPI_COORDINATED_DEPENDENCY *dep=&s->Dependencies[j];
            if (dep->OptionCount>LP_MAX_STATES || (dep->OptionCount && !dep->Options))
                return FALSE;
            ULONG count=p->Count,choices=0,usable=enabled;
            if (dep->TargetProcessor) {
                ULONG cpu=LpiCpuIndex(dep->TargetProcessor);
                if (cpu>=8 || (direct[i]&(1u<<cpu))) return FALSE;
                count=(ULONG)InterlockedCompareExchange(&lp.profiles[cpu],0,0);
                if (!count) return FALSE;
                usable=(ULONG)InterlockedCompareExchange(&lp.enabledProfiles[cpu],0,0);
                direct[i]|=1u<<cpu;
            }
            for (ULONG k=0;k<dep->OptionCount;k++) {
                ULONG which=dep->Options[k];
                if (which>=count || (choices&(1u<<which))) return FALSE;
                choices|=1u<<which;
            }
            /* Disabled cluster choices
             * must never supply missing CPU coverage to the root. */
            if (g_Op8Features.RootSets && s->Flags.Enabled && !(choices&usable)) return FALSE;
            if (!dep->TargetProcessor) {
                if (choices&(1u<<i)) return FALSE;
                edges[i]|=g_Op8Features.RootSets?(choices&usable):choices;
            }
        }
    }
    if (!root) return FALSE;
    ULONG resolved=0;
    for (ULONG step=0;step<p->Count;step++) {
        for (ULONG i=0;i<p->Count;i++) {
            if (edges[i]&~resolved) continue;
            for (ULONG j=0;j<p->Count;j++) if (edges[i]&(1u<<j)) direct[i]|=direct[j];
            resolved|=1u<<i;
        }
    }
    if (resolved!=((1u<<p->Count)-1)) return FALSE;
    for (ULONG i=0;i<p->Count;i++) if ((root&(1u<<i)) && direct[i]!=LP_CPUS) return FALSE;
    if (lp.available!=LP_CPUS) return FALSE;
    InterlockedExchange64(&lp.word,((LONG64)root<<16)|((LONG64)enabled<<8)|p->Count);
    if (g_Op8Features.RootSets) Op8StorageChanged();
    return TRUE;
}
static BOOLEAN LpiMask(ULONG count,const ULONG *ids,ULONG *mask)
{
    *mask=0;
    if (count>LP_MAX_STATES || (count && !ids)) return FALSE;
    for (ULONG i=0;i<count;i++) {
        ULONG bit=ids[i];
        if (bit>=LP_MAX_STATES || (*mask&(1u<<bit))) return FALSE;
        *mask|=1u<<bit;
    }
    return TRUE;
}
static NTSTATUS LpiPre(PPEP_PPM_LPI_PRE_EXECUTE p)
{
    ULONG mask;
    if (!LpiMask(p->CoordinatedStateCount,p->CoordinatedStates,&mask)) return STATUS_INVALID_PARAMETER;
    if (!mask) return STATUS_SUCCESS;
    ULONG64 config=(ULONG64)InterlockedCompareExchange64(&lp.word,0,0);
    if (!config || (mask&~((config>>8)&255))) return STATUS_NOT_SUPPORTED;
    ULONG root=(ULONG)(config>>16);
    if (!(mask&root)) return STATUS_SUCCESS;
    LONG64 edge=InterlockedCompareExchange64(&lp.wakeEdge,0,0);
    if (InterlockedCompareExchange(&lp.readers,LP_LOCKED,0)!=0) {
        InterlockedIncrement(&lp.busy);return STATUS_DEVICE_BUSY;
    }
    ULONG64 token=Op8JointIdleToken(),wake=Op8KeyToken();
    if (lp.rootHeld || !token || !wake || !Op8TcuIdleSequence() || lp.available!=LP_CPUS || !Op8EmbeddedLpiReady(token) ||
        Op8VideoPinned() || Op8GraphicsPinned() || Op8FabricFrozen() ||
        config!=(ULONG64)InterlockedCompareExchange64(&lp.word,0,0) ||
        token!=Op8JointIdleToken() || wake!=Op8KeyToken()) {
        InterlockedExchange(&lp.readers,0);
        return STATUS_DEVICE_BUSY;
    }
    /* a cancelled previous PRE may leave
     * the comparator on loan. LP_LOCKED excludes another PRE. */
    Op8WakeAbort();
    if (!Op8WakePrepare()) {
        InterlockedExchange(&lp.readers,0);
        return STATUS_DEVICE_BUSY;
    }
    InterlockedExchange(&lp.holdMask,(LONG)mask);
    InterlockedExchange(&lp.rootHeld,(LONG)root);
    /* The final check also includes
     * pre-mapped nonpaged SMEM counters from the two remote workers.
     * A changed producer revokes this admission before entering idle. */
    if (edge!=InterlockedCompareExchange64(&lp.wakeEdge,0,0) ||
        !Op8DspEdgeReady() || !Op8TcuIdleSequence() || token!=Op8JointIdleToken() || wake!=Op8KeyToken() ||
        (LONG)root!=InterlockedCompareExchange(&lp.rootHeld,0,0) ||
        edge!=InterlockedCompareExchange64(&lp.wakeEdge,0,0)) {
        /* No accepted PRE means Windows owes no completion. A racing
         * boundary already owns the reader unlock when the sign changed. */
        Op8WakeAbort();
        LONG prev=InterlockedCompareExchange(&lp.rootHeld,0,(LONG)root);
        if (prev==(LONG)root) {
            InterlockedExchange(&lp.holdMask,0);
            InterlockedExchange(&lp.readers,0);
        } else if (prev==-(LONG)root) {
            InterlockedCompareExchange(&lp.rootHeld,0,prev);
        }
        return STATUS_DEVICE_BUSY;
    }
    InterlockedIncrement(&lp.accepted);
    return STATUS_SUCCESS;
}
static BOOLEAN LpiComplete(PPEP_PPM_LPI_COMPLETE p)
{
    ULONG mask;
    if (!LpiMask(p->CoordinatedStateCount,p->CoordinatedStates,&mask)) return FALSE;
    LONG root=InterlockedCompareExchange(&lp.rootHeld,0,0);
    if (!root || !(mask&(ULONG)(root<0?-root:root))) return TRUE;
    Op8WakeComplete();
    if (root<0 || InterlockedCompareExchange(&lp.rootHeld,0,root)!=root) {
        LONG pending=root<0?root:-root;
        if (InterlockedCompareExchange(&lp.rootHeld,0,pending)!=pending) return FALSE;
        InterlockedIncrement(&lp.late);
        return TRUE;
    }
    if ((ULONG)InterlockedExchange(&lp.holdMask,0)!=mask) InterlockedIncrement(&lp.unmatched);
    InterlockedIncrement64(&lp.checkEpoch);
    InterlockedIncrement64(&lp.after);
    InterlockedIncrement(&lp.completed);
    InterlockedExchange(&lp.readers,0);
    Op8RootReturn(TRUE);
    return TRUE;
}
static BOOLEAN LpiNotify(OP8_CPU_DEV *c,ULONG notification,PVOID data)
{
    if (!data) return FALSE;
    if (notification==PEP_NOTIFY_PPM_LPI_COORDINATED_STATES)
        (void)Op8LpiNotify(notification,data);
    if (!LpiSelected()) {
        if (!g_Op8Features.SleepTcs && !g_Op8Features.TcuRetention && !g_Op8Features.RootSets &&
            !g_Op8Features.ExitFence && notification!=PEP_NOTIFY_PPM_LPI_COORDINATED_STATES)
            return Op8LpiNotify(notification,data);
        return FALSE;
    }
    if (notification==PEP_NOTIFY_PPM_LPI_SUPPORTED) {
        ((PPEP_PPM_LPI_SUPPORTED)data)->OverrideLpiStates=FALSE;
        InterlockedExchange(&lp.advertised,1);
        return TRUE;
    }
    if (!lp.advertised) return FALSE;
    if (notification==PEP_NOTIFY_PPM_LPI_PRE_EXECUTE) {
        NTSTATUS st=LpiPre(data);
        if (st!=STATUS_SUCCESS) InterlockedIncrement(&lp.veto);
        ((PPEP_PPM_LPI_PRE_EXECUTE)data)->Status=st;
        return TRUE;
    }
    if (notification==PEP_NOTIFY_PPM_LPI_COMPLETE) return LpiComplete(data);
    if (!Op8LpiAcquire()) return FALSE;
    BOOLEAN ok=notification==PEP_NOTIFY_PPM_LPI_PROCESSOR_STATES ?
        LpiProcessor(c,data) : notification==PEP_NOTIFY_PPM_LPI_COORDINATED_STATES && LpiCoordinated(data);
    if (!ok) InterlockedIncrement(&lp.invalid);
    Op8LpiRelease();
    return ok;
}
VOID Op8LpiReport(ULONG *out)
{
    ULONG64 config=(ULONG64)InterlockedCompareExchange64(&lp.word,0,0);
    ULONG outv[]={1,LpiSelected(),(ULONG)lp.advertised,(ULONG)lp.available,(ULONG)config,
        (ULONG)lp.invalid,(ULONG)lp.veto,(ULONG)lp.busy,(ULONG)lp.accepted,(ULONG)lp.completed,
        (ULONG)lp.unmatched,(ULONG)lp.rootHeld,(ULONG)lp.readers,
        (ULONG)lp.interrupted,(ULONG)lp.late};
    RtlCopyMemory(out,outv,sizeof(outv));
}
