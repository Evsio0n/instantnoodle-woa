/* SPDX-License-Identifier: MIT
 *  SM8250.
 * Serialized by PEP_Island passive lock. Never map a hard-coded PA or
 * repurpose a retained boot vote. Failure after an uncertain write freezes
 * that resource until a cold reset. One outstanding lease per endpoint.
 */
#include "op8pep.h"
#include "Op8Fabric.h"
#include "Op8Native.h"
#include "Op8Island.h"
typedef struct {
    PDEVICE_OBJECT owner;
    ULONG64 gen;
    ULONG saved,expected;
    BOOLEAN held,changed,failed,localMmu;
} LEASE;
static LEASE state[KnCount];
static ULONG fault;
NTSTATUS Op8NativeSnapshot(PVOID,ULONG64 *,ULONG *,ULONG *);
VOID Op8NativeMasks(ULONG *held,ULONG *failed)
{
    *held=*failed=0;
    for (ULONG i=0;i<KnCount;i++) {
        if (state[i].held) *held|=1u<<i;
        if (state[i].failed) *failed|=1u<<i;
    }
}
static const ULONG expectedBase[KnCount]={0x03d9106c,0x0017d000,0x03d6a000,0x0af03000,0x01d84000};
static const ULONG minimum[KnCount]={4,4,0x5195*4,4,0x7c};
static const ULONG extra[KnCount]={0,0,KnGmuModern,KnDisplayBusPinned,
    KnStorageFrozen|KnLegacyQueue|KnBootDiskResume};
BOOLEAN Op8NativeBusy(VOID)
{
    for (ULONG i=0;i<KnCount;i++) if (state[i].held || state[i].failed) return TRUE;
    return FALSE;
}
static ULONG Rd(volatile ULONG *p) { return READ_REGISTER_ULONG(p); }
static VOID Wr(volatile ULONG *p,ULONG x) { WRITE_REGISTER_ULONG(p,x);KeMemoryBarrier(); }
static BOOLEAN Valid(const OP8_NATIVE_REQUEST *q)
{
    return q->expires>KeQueryInterruptTime() && q->demand==Op8DemandSnapshot() &&
        g_Op8PublishedDevice && g_Op8Registered && g_Op8Features.AcceptDevices;
}
static BOOLEAN WaitBits(const OP8_NATIVE_REQUEST *q,volatile ULONG *reg,ULONG mask,ULONG goal,
                        ULONG us,ULONG *last)
{
    ULONG64 end=KeQueryInterruptTime()+10ULL*us;
    for (ULONG n=0;n<=us;n++) {
        if (!Valid(q)) break;
        *last=Rd(reg);
        if (*last==MAXULONG) break;
        if ((*last&mask)==goal) return TRUE;
        if (KeQueryInterruptTime()>=end) break;
        KeStallExecutionProcessor(1);
    }
    return FALSE;
}
static NTSTATUS Domain(const OP8_NATIVE_REQUEST *q,LEASE *l,OP8_NATIVE_RESULT *o)
{
    BOOLEAN branch=q->resource==KnMmu;
    ULONG initial=o->before=Rd(q->base);
    if (!q->acquire && !l->changed && (initial&1u)!=l->saved) return STATUS_DEVICE_BUSY;
    if (initial==MAXULONG || (!branch && (initial&2u))) return STATUS_DEVICE_BUSY;
    ULONG requested=q->acquire?(ULONG)branch:l->saved;
    if (!q->acquire && (initial&1u)!=l->expected) return STATUS_DEVICE_BUSY;
    if (q->acquire) l->saved=initial&1u;
    if ((initial&1u)!=requested) {
        if (!Valid(q) || Rd(q->base)!=initial) return STATUS_RETRY;
        o->changed=1;
        Wr(q->base,(initial&~1u)|requested);
        KeStallExecutionProcessor(1);
    }
    /* A shared CX vote can be withdrawn while another master keeps CX up.
     * For a borrowed ON floor release is a no-op. Never infer global OFF. */
    ULONG mask=1,goal=requested;
    if (q->acquire) { mask|=0x80000000u;if (!branch) goal|=0x80000000u; }
    if (!branch) mask|=2;
    if (!q->acquire && o->changed && q->resource==KnMdss) mask|=0x80000000u;
    if (!WaitBits(q,q->base,mask,goal,500,&o->after)) return STATUS_IO_TIMEOUT;
    l->expected=requested;
    return STATUS_SUCCESS;
}
static NTSTATUS Gx(const OP8_NATIVE_REQUEST *q,OP8_NATIVE_RESULT *o)
{
    volatile ULONG *info=q->base+0x5192,*send=q->base+0x5194,*ack=q->base+0x5191;
    volatile ULONG *power=q->base+0x50d0;
    const ULONG response=0x80000000u;
    o->before=Rd(info);
    if (o->before&response) return STATUS_DEVICE_BUSY;
    if (!Valid(q)) return STATUS_RETRY;
    o->changed=1;
    Wr(send,q->acquire?0x40000000u:response);
    if (q->acquire) {
        ULONG raw;
        if (!WaitBits(q,info,response,response,10000,&raw)) return STATUS_IO_TIMEOUT;
        Wr(ack,response);
        if (!WaitBits(q,info,response,0,500,&raw) ||
            !WaitBits(q,power,0xc0,0,500,&o->after)) return STATUS_IO_TIMEOUT;
    } else {
        /* GMU decides when to collapse. No acknowledgement exists for CLEAR. */
        o->after=Rd(power);
        if (o->after==MAXULONG) return STATUS_DEVICE_HARDWARE_ERROR;
    }
    return STATUS_SUCCESS;
}
static NTSTATUS AutoHibernate(const OP8_NATIVE_REQUEST *q,LEASE *l,OP8_NATIVE_RESULT *o)
{
    volatile ULONG *h=q->base,*timer=h+6;
    ULONG cap=Rd(h),enabled=Rd(h+13),status=Rd(h+12);
    if (cap==MAXULONG || !(cap&0x00800000u)) return STATUS_NOT_SUPPORTED;
    if (enabled!=1 || status==MAXULONG || (status&15)!=15 || Rd(h+22) || Rd(h+30))
        return STATUS_DEVICE_BUSY;
    ULONG raw=o->before=Rd(timer);
    if (q->acquire && (raw&0x1fffu)) return STATUS_DEVICE_BUSY;
    if (raw==MAXULONG) return STATUS_DEVICE_HARDWARE_ERROR;
    ULONG setting=l->saved;
    if (q->acquire) {
        ULONG n=q->idleUs,scale=0;
        if (!n || n>102300000u) return STATUS_INVALID_PARAMETER;
        while (n>1023) { n=(n+9)/10;scale++; }
        setting=n|(scale<<10);
        l->saved=raw&0x1fffu;
    } else if ((raw&0x1fffu)!=l->expected) return STATUS_DEVICE_BUSY;
    if ((raw&0x1fffu)!=setting) {
        if (!Valid(q) || Rd(timer)!=raw || Rd(h+22) || Rd(h+30)) return STATUS_RETRY;
        o->changed=1;
        Wr(timer,(raw&~0x1fffu)|setting);
    }
    o->after=Rd(timer);
    if (o->after==MAXULONG || (o->after&0x1fffu)!=setting) return STATUS_DEVICE_HARDWARE_ERROR;
    l->expected=setting;
    return STATUS_SUCCESS;
}
/* Both lists must describe one private writable range. Use the existing
 * device mapping, never manufacture a grant from a known physical address. */
BOOLEAN Op8PrivateRange(const OP8_NATIVE_REQUEST *q,ULONG len)
{
    if (((ULONG_PTR)q->base&3u) || !len || !q->base || q->bytes<len) return FALSE;
    {
        const CM_PARTIAL_RESOURCE_DESCRIPTOR *a=&q->raw,*b=&q->translated;
        if (a->Type!=CmResourceTypeMemory || b->Type!=CmResourceTypeMemory ||
            a->ShareDisposition!=CmResourceShareDeviceExclusive ||
            b->ShareDisposition!=CmResourceShareDeviceExclusive ||
            ((a->Flags|b->Flags)&(CM_RESOURCE_MEMORY_READ_ONLY|CM_RESOURCE_MEMORY_WRITE_ONLY)) ||
            a->u.Memory.Start.QuadPart!=b->u.Memory.Start.QuadPart ||
            a->u.Memory.Length!=b->u.Memory.Length || b->u.Memory.Length<len ||
            (ULONG64)b->u.Memory.Start.QuadPart>q->physical ||
            q->physical-b->u.Memory.Start.QuadPart>b->u.Memory.Length-len) return FALSE;
        for (ULONG off=0;off<len;) {
            PUCHAR va=(PUCHAR)q->base+off;
            if (MmGetPhysicalAddress(va).QuadPart!=(LONGLONG)q->physical+off) return FALSE;
            off+=PAGE_SIZE-BYTE_OFFSET(va);
        }
        return TRUE;
    }
}
NTSTATUS Op8NativeExecute(const OP8_NATIVE_REQUEST *q,OP8_NATIVE_RESULT *o,const OP8_ISLAND_PLAN *p)
{
    ULONG r=q->resource;
    /* No direct GDSCR bypass. */
    if (r==KnMdss || (r==KnMmu && Op8MmuBound())) return STATUS_NOT_SUPPORTED;
    if (r>=KnCount || !q->generation || !q->owner || q->acquire>1 ||
        q->physical!=expectedBase[r] || !q->base || ((ULONG_PTR)q->base&3) ||
        q->bytes<minimum[r]) return STATUS_INVALID_PARAMETER;
    if (r==KnGx && q->acquire && (q->flags&KnOobFree)==0) return STATUS_DEVICE_BUSY;
    if (!Op8PrivateRange(q,minimum[r])) return STATUS_ACCESS_DENIED;
    if (!Valid(q)) return STATUS_RETRY;
    LEASE *l=&state[r];
    o->held=l->held;
    o->uncertain=fault;
    if (fault) return STATUS_DEVICE_HARDWARE_ERROR;
    ULONG required=KnExclusive|KnBusLive|KnParentPinned|extra[r];
    if (q->acquire) required|=KnCapacityReserved;
    if (!q->acquire || r==KnUfs) required|=KnDrained;
    if (!q->acquire && r==KnMdss) required|=KnScanoutStopped;
    if ((q->flags&required)!=required || !Valid(q)) return STATUS_DEVICE_NOT_READY;
    if (q->acquire && l->held) return STATUS_DEVICE_BUSY;
    if (!q->acquire && (!l->held || l->owner!=q->owner || q->generation!=l->gen))
        return STATUS_INVALID_DEVICE_STATE;
    if (r!=KnUfs) {
        BOOLEAN need=r==KnCx?!!p->value[CxDomain]:r==KnMmu?!!p->value[GpuSmmuClock]:
            r==KnMdss?!!p->value[IslandMdpDomain]:!!(p->active&2u);
        if (need!=q->acquire) return STATUS_DEVICE_BUSY;
    }
    if (r==KnCx && !q->acquire && (state[KnMmu].held || state[KnGx].held)) return STATUS_DEVICE_BUSY;
    if ((r==KnMmu || r==KnGx) && q->acquire && !state[KnCx].held) return STATUS_DEVICE_NOT_READY;
    if ((r==KnGx || r==KnMmu) && state[KnCx].gen!=q->generation) return STATUS_DEVICE_NOT_READY;
    /* A direct CX/GX grant must never
     * imply another writer on PEP0's HLOS1 word. Do not fall back to
     * the old qcsmmu loan in the middle of a native generation. */
    BOOLEAN gpu=(r==KnCx || r==KnGx),local=gpu && Op8MmuBound();
    if (gpu && (r==KnGx || !q->acquire) && state[KnCx].localMmu!=local)
        return STATUS_DEVICE_NOT_READY;
    if (r==KnGx && state[KnCx].owner!=q->owner) return STATUS_ACCESS_DENIED;
    if (r==KnGx && !local && (state[KnMmu].gen!=q->generation ||
        (q->acquire && !state[KnMmu].held))) return STATUS_DEVICE_NOT_READY;
    if (r==KnMmu && !q->acquire && state[KnGx].held) return STATUS_DEVICE_BUSY;
    if (!Op8ExitEnter()) return STATUS_DEVICE_BUSY;
    if (local && !Op8MmuGuardGpu(r==KnGx,!!q->acquire,
        r==KnCx && !q->acquire && l->changed && (l->saved&1))) {Op8ExitLeave();return STATUS_DEVICE_BUSY;}
    NTSTATUS st=r==KnGx?Gx(q,o):r==KnUfs?AutoHibernate(q,l,o):Domain(q,l,o);
    if (st==STATUS_SUCCESS && !Valid(q)) st=STATUS_RETRY;
    if (local) Op8MmuCommitGpu(r==KnGx,!!q->acquire,st==STATUS_SUCCESS,
                                            st!=STATUS_SUCCESS && o->changed);
    Op8ExitLeave();
    if (st!=STATUS_SUCCESS) {
        if (o->changed) { fault=1;l->failed=TRUE;o->uncertain=1; }
        return st;
    }
    if (q->acquire) {
        ObReferenceObject(q->owner);
        l->localMmu=local;
        l->owner=q->owner;l->gen=q->generation;l->changed=(BOOLEAN)o->changed;l->held=TRUE;
    } else {
        ObDereferenceObjectDeferDelete(l->owner);
        RtlZeroMemory(l,sizeof(*l));
    }
    o->verified=!(r==KnGx && !q->acquire);
    o->held=l->held;
    return STATUS_SUCCESS;
}
/* Do not expose direct writes outside the broker. */
