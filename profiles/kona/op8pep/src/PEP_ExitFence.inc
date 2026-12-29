/* SPDX-License-Identifier: MIT
 *  Optional exit587 board admission.
 * Firmware relinquishing its Boot Services client does not delegate
 * control of a PDC sequencer. This mode never arms a sleep/wake TCS.
 */
#include "Op8Exit.h"
static struct {
    OP8_EXIT_RECORD saved;
    NTSTATUS status;
    volatile LONG qualified,refused,windows,late,confirmed,users;
    volatile LONG64 serial,ready,verifiedLpi;
    volatile LONG floorAttempts,floorRestored,lastFloor,wakes,recheck;
} edgeRsc;
static NTSTATUS ReadExit(WDFDEVICE d,OP8_EXIT_RECORD *r)
{
    UCHAR buffer[208]={0};
    ULONG got=0,count=0;
    OP8_ARGS it;
    NTSTATUS st=Op8AcpiEvaluate(d,'1SBE',buffer,sizeof(buffer),&got);
    if (st!=STATUS_SUCCESS) return st;
    if (got>sizeof(buffer) || Op8ArgsBegin(buffer,got,&it,&count)!=STATUS_SUCCESS || count!=1)
        return STATUS_DATA_ERROR;
    const ACPI_METHOD_ARGUMENT UNALIGNED *a=Op8ArgsNext(&it);
    if (!a || a->Type!=ACPI_METHOD_ARGUMENT_BUFFER || a->DataLength!=sizeof(*r) ||
        it.Cur!=it.End || it.End!=buffer+got) return STATUS_DATA_ERROR;
    RtlCopyMemory(r,(const VOID *)a->Data,sizeof(*r));
    if (r->signature!=EbsMagic || r->version!=EbsTag || r->bytes!=sizeof(*r) ||
        r->flags!=EbsAll || Op8ActiveWaitFlags(r->activeWait)!=r->after.wait || !r->attempt ||
        (r->lease!=0 && r->lease!=1 && r->lease!=3)) return STATUS_REVISION_MISMATCH;
    ULONG sum=r->sum;
    for (ULONG i=0;i<sizeof(*r);i++) {
        if (i>=FIELD_OFFSET(OP8_EXIT_RECORD,sum) && i<FIELD_OFFSET(OP8_EXIT_RECORD,before)) continue;
        sum+=((UCHAR *)r)[i];
    }
    if (sum) return STATUS_CRC_ERROR;
    if (!Op8ExitQuiescent(&r->before) || !Op8ExitQuiescent(&r->after) ||
        !RtlEqualMemory(&r->before,&r->after,sizeof(r->after)) ||
        r->after.pon!=1 || r->after.apps!=EbsOn || r->after.gpu!=EbsOn ||
        r->after.parents!=15) return STATUS_DEVICE_NOT_READY;
    return STATUS_SUCCESS;
}
/* Only the already assigned APSS window. Never read a command payload
 * or infer the effective DDR corner from a previous TCS descriptor. */
static BOOLEAN CaptureController(OP8_RSC *r,OP8_EXIT_STATE *s)
{
    if (!r || !r->Context || !r->Read || r->Broken) return FALSE;
    RtlZeroMemory(s,sizeof(*s));
    s->id=r->Read(r->Context,0);s->config=r->Read(r->Context,0xc);
    if (s->id!=EbsRscId || s->config!=EbsRscConfig) return FALSE;
    s->enable=r->Read(r->Context,0xd00);s->irq=r->Read(r->Context,0xd04);
    for (ULONG i=0;i<8;i++) {
        ULONG base=0xd00+0x2a0*i;
        ULONG status=r->Read(r->Context,base+0x18),ctl=r->Read(r->Context,base+0x14);
        ULONG used=r->Read(r->Context,base+0x1c),wait=r->Read(r->Context,base+0x10);
        if (status==MAXULONG || ctl==MAXULONG || used>65535 || wait>65535) return FALSE;
        if (status&1u) s->idle|=1u<<i;
        if (used) s->occupied|=1u<<i;
        if (ctl&0x01010000u) s->amc|=1u<<i;
        if (wait) s->wait|=1u<<i;
        /* Compare the whole mask, not only
         * whether some command waited on a response. */
        if (i<2 && (wait!=((edgeRsc.saved.activeWait>>(16*i))&0xffffu) ||
            (i==0 && ctl))) return FALSE;
    }
    return Op8ExitQuiescent(s);
}
static BOOLEAN StableController(OP8_RSC *r,BOOLEAN initial)
{
    OP8_EXIT_STATE first,second;
    if (!CaptureController(r,&first)) return FALSE;
    KeMemoryBarrier();
    if (!CaptureController(r,&second) || !RtlEqualMemory(&first,&second,sizeof(first))) return FALSE;
    const OP8_EXIT_STATE *base=&edgeRsc.saved.after;
    /* TCS0 is the only slot the Windows active sender changes. */
    /* Each completed transaction must
     * return both settings before another driver may take the slot. */
    UNREFERENCED_PARAMETER(initial);
    return first.enable==base->enable && first.wait==base->wait;
}
NTSTATUS Op8ExitPrepare(WDFDEVICE d,WDFCMRESLIST raw,WDFCMRESLIST translated)
{
    if (g_Op8Features.RootSets && !g_Op8Features.ExitFence) return STATUS_DEVICE_CONFIGURATION_ERROR;
    if (g_Op8Features.UfsBranch && !g_Op8Features.RootSets) return STATUS_DEVICE_CONFIGURATION_ERROR;
    if (!g_Op8Features.ExitFence) return STATUS_SUCCESS;
    if (!d || KeGetCurrentIrql()!=PASSIVE_LEVEL || !Op8MmuList(raw,translated) ||
        !g_Op8Features.RpmhVote || !g_Op8Features.FabricVotes || !g_Op8Features.SmmuVotes ||
        !g_Op8Features.RetainedLpi || !g_Op8Features.DspIdle || !g_Op8Features.SmmuBcm ||
        g_Op8Features.SleepTcs || g_Op8Features.TcuRetention || g_Op8Features.DirectAhit)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    OP8_EXIT_RECORD other;
    InterlockedExchange(&edgeRsc.qualified,0);
    NTSTATUS st=ReadExit(d,&edgeRsc.saved);
    if (st==STATUS_SUCCESS) st=ReadExit(d,&other);
    if (st==STATUS_SUCCESS && !RtlEqualMemory(&edgeRsc.saved,&other,sizeof(other))) st=STATUS_RETRY;
    if (st==STATUS_SUCCESS) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR mem=WdfCmResourceListGetDescriptor(translated,18);
        OP8_RSC r={0};
        r.Read=RpmhRead;
        r.Context=RpmhMap(mem->u.Memory.Start.QuadPart,mem->u.Memory.Length,PAGE_READONLY);
        if (!r.Context) st=STATUS_INSUFFICIENT_RESOURCES;
        else {
            if (!StableController(&r,TRUE)) st=STATUS_DEVICE_BUSY;
            MmUnmapIoSpace(r.Context,mem->u.Memory.Length);
        }
    }
    edgeRsc.status=st;
    if (st==STATUS_SUCCESS) {
        InterlockedExchange64(&edgeRsc.serial,1);
        InterlockedExchange64(&edgeRsc.ready,0);
        InterlockedExchange(&edgeRsc.qualified,1);
    }
    if (st==STATUS_SUCCESS && !Op8CheckMmuExit(d,translated)) {
        InterlockedExchange(&edgeRsc.qualified,0);
        st=STATUS_DEVICE_CONFIGURATION_ERROR;edgeRsc.status=st;
    }
    return st;
}
BOOLEAN Op8ExitLease(ULONG mask,ULONG apps,ULONG gpu,ULONG parents)
{
    if (!g_Op8Features.ExitFence) return TRUE;
    const OP8_EXIT_STATE *s=&edgeRsc.saved.after;
    return edgeRsc.qualified && mask==edgeRsc.saved.lease &&
           s->apps==apps && s->gpu==gpu && s->parents==parents;
}
BOOLEAN Op8ExitReady(VOID)
{
    if (!g_Op8Features.ExitFence) return TRUE;
    LONG64 stamp=InterlockedCompareExchange64(&edgeRsc.ready,0,0);
    return stamp && edgeRsc.qualified && !edgeRsc.users && RootStamp(stamp) &&
        (ULONG64)InterlockedCompareExchange64(&edgeRsc.verifiedLpi,0,0)==Op8LpiCheckEpoch() &&
        stamp==InterlockedCompareExchange64(&edgeRsc.serial,0,0);
}
/* Every accepted transaction invalidates any previous passive readback.
 * Acquire the same nonpaged admission counter used by EPSS and PRE. */
static BOOLEAN ExitEnterCommon(BOOLEAN railHeld)
{
    if (!g_Op8Features.ExitFence) return TRUE;
    if (!edgeRsc.qualified || !Op8LpiAcquire()) {
        InterlockedIncrement(&edgeRsc.refused);return FALSE;
    }
    InterlockedIncrement(&edgeRsc.users);
    InterlockedIncrement64(&edgeRsc.serial);
    /* Revalidate a previously valid grant once. A failed command in
     * the idle worker must not enqueue itself endlessly. */
    if (InterlockedExchange64(&edgeRsc.ready,0)) InterlockedExchange(&edgeRsc.recheck,1);
    /* Invalidate the stamp before
     * examining pending TCSs. An in-flight installer must recheck it. */
    if (!RootWriter(railHeld)) {
        InterlockedIncrement(&edgeRsc.refused);Op8ExitLeave();return FALSE;
    }
    InterlockedIncrement(&edgeRsc.windows);
    return TRUE;
}
BOOLEAN Op8ExitEnter(VOID) {return ExitEnterCommon(FALSE);}
BOOLEAN Op8ExitRailEnter(VOID) {return ExitEnterCommon(TRUE);}
VOID Op8ExitLeave(VOID)
{
    if (!g_Op8Features.ExitFence) return;
    InterlockedIncrement64(&edgeRsc.serial);
    LONG left=InterlockedDecrement(&edgeRsc.users);
    Op8LpiRelease();
    if (!left && InterlockedExchange(&edgeRsc.recheck,0) && Op8DisplayDark()) Op8QueueReconcile();
}
BOOLEAN Op8ExitSlot(ULONG irq,ULONG wait)
{
    return !g_Op8Features.ExitFence || (edgeRsc.qualified &&
        irq==edgeRsc.saved.after.enable && wait==(edgeRsc.saved.activeWait&65535u));
}
BOOLEAN Op8ExitSecondSlot(ULONG wait)
{
    return edgeRsc.qualified && wait==(edgeRsc.saved.activeWait>>16);
}
BOOLEAN Op8ExitWriter(OP8_RSC *r)
{
    if (!g_Op8Features.ExitFence) return TRUE;
    if (edgeRsc.qualified && StableController(r,FALSE)) return TRUE;
    InterlockedIncrement(&edgeRsc.late);
    return FALSE;
}
VOID Op8ExitReport(ULONG *v)
{
    OP8_EXIT_STATE *s=&edgeRsc.saved.after;
    ULONG out[]={1,g_Op8Features.ExitFence,(ULONG)edgeRsc.status,(ULONG)edgeRsc.qualified,
        edgeRsc.saved.attempt,edgeRsc.saved.lease,s->idle,s->occupied,s->amc,s->wait,
        (ULONG)edgeRsc.windows,(ULONG)edgeRsc.refused,(ULONG)edgeRsc.late,
        (ULONG)edgeRsc.confirmed,Op8ExitReady(),s->pon,
        (ULONG)edgeRsc.floorAttempts,(ULONG)edgeRsc.floorRestored,(ULONG)edgeRsc.lastFloor,
        (ULONG)edgeRsc.wakes};
    RtlCopyMemory(v,out,sizeof(out));
}

/* These callers are real lower-stack
 * D0 entries at PASSIVE, not idle guesses or deadline expirations.
 * Revoke the old token before a consumer can use the restored clocks. */
VOID Op8ExitWakeBus(VOID)
{
    if (!g_Op8Features.ExitFence || KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    InterlockedIncrement(&edgeRsc.wakes);
    InterlockedExchange64(&edgeRsc.ready,0);
    Op8LpiResumeBoundary();
    Op8RootCancel();
    Op8StorageChanged();
}
/* Called from the embedded governor only after hardware LUT readback.
 * Queue work, never take railLock or access another domain under GovLock. */
VOID Op8ExitAfterLpi(VOID)
{
    if (g_Op8Features.ExitFence && edgeRsc.qualified) {
        InterlockedExchange64(&edgeRsc.ready,0);
        Op8StorageChanged();
    }
}

/* A separate record may be absent even on
 * a valid EBS1 machine. The disk retains both clocks in that case. */
BOOLEAN Op8UfsExitRead(WDFDEVICE d,OP8_UFS_EXIT *r)
{
    UCHAR buffer[128]={0};
    ULONG got=0,count=0;
    OP8_ARGS it;
    if (!d || !r || !g_Op8Features.UfsBranch || !edgeRsc.qualified ||
        KeGetCurrentIrql()!=PASSIVE_LEVEL ||
        Op8AcpiEvaluate(d,'1CFU',buffer,sizeof(buffer),&got)!=STATUS_SUCCESS ||
        got>sizeof(buffer) || Op8ArgsBegin(buffer,got,&it,&count)!=STATUS_SUCCESS ||
        count!=1) return FALSE;
    const ACPI_METHOD_ARGUMENT UNALIGNED *a=Op8ArgsNext(&it);
    if (!a || a->Type!=ACPI_METHOD_ARGUMENT_BUFFER || a->DataLength!=sizeof(*r) ||
        it.Cur!=it.End || it.End!=buffer+got) return FALSE;
    RtlCopyMemory(r,(const VOID *)a->Data,sizeof(*r));
    if (r->signature!=UcMagic || r->version!=UcVersion || !r->attempt ||
        r->attempt!=edgeRsc.saved.attempt || r->votes!=UcVotes || r->reserved) return FALSE;
    ULONG sum=r->sum;
    for (ULONG i=0;i<FIELD_OFFSET(OP8_UFS_EXIT,sum);i++) sum+=((UCHAR *)r)[i];
    if (sum) return FALSE;
    for (ULONG i=0;i<UcWords;i++) if (!Op8UfsSame(i,r->before[i],r->after[i])) return FALSE;
    return edgeRsc.qualified && r->attempt==edgeRsc.saved.attempt;
}

/* PTB1 extends, never replaces, EBS1.
 * No loan of an XBL hold or use of a previous ExitBootServices attempt. */
/* PTB2 supersedes PTB1 with a fifth
 * read-only word for the unused PCIe1 controller. */
BOOLEAN Op8PcieExitRead(WDFDEVICE d,OP8_PCIE_EXIT *r)
{
    UCHAR buffer[128]={0};
    ULONG got=0,count=0;
    OP8_ARGS it;
    if (!d || !r || !g_Op8Features.UfsBranch || !edgeRsc.qualified ||
        KeGetCurrentIrql()!=PASSIVE_LEVEL ||
        Op8AcpiEvaluate(d,'2BTP',buffer,sizeof(buffer),&got)!=STATUS_SUCCESS ||
        got>sizeof(buffer) || Op8ArgsBegin(buffer,got,&it,&count)!=STATUS_SUCCESS ||
        count!=1) return FALSE;
    const ACPI_METHOD_ARGUMENT UNALIGNED *a=Op8ArgsNext(&it);
    if (!a || a->Type!=ACPI_METHOD_ARGUMENT_BUFFER || a->DataLength!=sizeof(*r) ||
        it.Cur!=it.End || it.End!=buffer+got) return FALSE;
    RtlCopyMemory(r,(const VOID *)a->Data,sizeof(*r));
    if (r->magic!=PcMagic || r->version!=PcVersion || !r->attempt ||
        r->attempt!=edgeRsc.saved.attempt || r->votes!=PcBoth || r->reserved) return FALSE;
    ULONG sum=r->sum;
    for (ULONG i=0;i<FIELD_OFFSET(OP8_PCIE_EXIT,sum);i++) sum+=((UCHAR *)r)[i];
    return !sum && edgeRsc.qualified && Op8PcieTransfer(r);
}

/* The TCU record is optional even on
 * exit587. Missing or inherited references are never eligible for return. */
BOOLEAN Op8TcuExitRead(WDFDEVICE d,OP8_TCU_EXIT *r)
{
    UCHAR data[160]={0};
    ULONG got=0,n=0;
    OP8_ARGS it;
    if (!d || !r || KeGetCurrentIrql()!=PASSIVE_LEVEL || !g_Op8Features.RootSets ||
        !edgeRsc.qualified || Op8AcpiEvaluate(d,'1UCT',data,sizeof(data),&got)!=STATUS_SUCCESS ||
        got>sizeof(data) || Op8ArgsBegin(data,got,&it,&n)!=STATUS_SUCCESS || n!=1)
        return FALSE;
    const ACPI_METHOD_ARGUMENT UNALIGNED *a=Op8ArgsNext(&it);
    if (!a || a->Type!=ACPI_METHOD_ARGUMENT_BUFFER || a->DataLength!=sizeof(*r) ||
        it.Cur!=it.End || it.End!=data+got) return FALSE;
    RtlCopyMemory(r,(const VOID *)a->Data,sizeof(*r));
    if (r->magic!=TcMagic || r->version!=TcVersion || r->attempt!=edgeRsc.saved.attempt ||
        !Op8TcuHandoff(r) || Op8PairBits(r->after,r->postGds)!=edgeRsc.saved.after.apps) return FALSE;
    ULONG sum=r->sum;
    for (ULONG i=0;i<FIELD_OFFSET(OP8_TCU_EXIT,sum);i++) sum+=((const UCHAR *)r)[i];
    return !sum && edgeRsc.qualified;
}
