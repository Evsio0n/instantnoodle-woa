/* SPDX-License-Identifier: MIT */
/*
 * Which clock controller registers the demand would need, and whether PEP0's resources include them. Diagnostic only:
 * no register is read or written here.
 *
 * The normal firmware gives PEP0 ten interrupts and no memory ("IRQ only"). A firmware that also assigns the seven
 * registers is recognised as "assigned". Any other list is a conflict.
 */
#include "op8pep.h"
#include "Op8Fabric.h"
#include "Op8Island.h"
#include "Op8PlatformV1.h"

static EX_RUNDOWN_REF gccReaders;
static volatile LONG readersReady;
enum { GccFirstWord = 0x0017d000 };
static LONG ReadLong(volatile LONG *x)
{
    return InterlockedCompareExchange(x, 0, 0);
}

/* 0 = not looked at, 1 = assigned, -1 = not assigned or revoked. */
static volatile LONG gccAssigned;
enum { GccPreparing = 2 };
static const ULONG gccMmuWords[2] = { 0x0017d02c, 0x0017d03c };

/* GCC and GPUCC registers behind the GPU SMMU's bus clocks; the last one is the GPU CX power domain. */
static const ULONG gccFabricWords[8] = { 0x171004,  0x17100c,  0x171018,  0x171154,
                                         0x3d91078, 0x3d9109c, 0x3d91098, 0x3d9106c };

static volatile LONG gccInfo[10];

static void GccDescribe(WDFCMRESLIST list, unsigned offset)
{
    if (!list)
        return;
    ULONG n = WdfCmResourceListGetCount(list);
    InterlockedExchange(gccInfo + offset, (LONG)n);
    if (n > 256)
        return;
    for (ULONG i = 0; i < n; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(list, i);
        if (!d || d->Type != CmResourceTypeMemory)
            continue;
        if (i != 10)
            continue;
        InterlockedExchange(gccInfo + offset + 1, (LONG)(i + 1));
        InterlockedExchange(gccInfo + offset + 2, d->Flags);
        InterlockedExchange(gccInfo + offset + 3, d->ShareDisposition);
        InterlockedExchange(gccInfo + offset + 4, (d->u.Memory.Start.QuadPart == GccFirstWord ? 1 : 0) |
                                                      (d->u.Memory.Length == sizeof(ULONG) ? 2 : 0));
    }
}

static void GccAssignedReport(ULONG *out)
{
    out[0] = 1;
    out[1] = (ULONG)ReadLong(&gccAssigned);
    if (out[1] == GccPreparing) {
        for (unsigned i = 1; i < 12; i++)
            out[i] = 0;
        return;
    }
    for (unsigned i = 0; i < 10; i++)
        out[2 + i] = (ULONG)ReadLong(&gccInfo[i]);
    if (out[1] != (ULONG)ReadLong(&gccAssigned))
        out[1] = 0;
}

/* Index of the first register in a list that has exactly the expected entries, else -1. */
static int GccCheckList(WDFCMRESLIST list)
{
    if (!list)
        return -1;
    ULONG n = WdfCmResourceListGetCount(list);
    if (!n || n > 256)
        return -1;
    if (n != 17)
        return -1;
    int found = -1;
    for (ULONG i = 0; i < n; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(list, i);
        if (!d)
            return -1;
        if (i >= 15) {
            if (d->Type != CmResourceTypeMemory || d->Flags != CM_RESOURCE_MEMORY_READ_ONLY ||
                d->ShareDisposition != CmResourceShareDeviceExclusive || d->u.Memory.Length != sizeof(ULONG) ||
                d->u.Memory.Start.QuadPart != gccMmuWords[i - 15])
                return -1;
            continue;
        }
        if (i >= 11) {
            if (d->Type != CmResourceTypeMemory || d->Flags != CM_RESOURCE_MEMORY_READ_ONLY ||
                d->ShareDisposition != CmResourceShareDeviceExclusive || d->u.Memory.Length != sizeof(ULONG) ||
                d->u.Memory.Start.QuadPart != gccFabricWords[i - 11])
                return -1;
            continue;
        }
        if (d->Type == CmResourceTypeInterrupt)
            continue;
        if (d->Type != CmResourceTypeMemory || found >= 0 || d->u.Memory.Start.QuadPart != GccFirstWord ||
            d->u.Memory.Length != sizeof(ULONG) || d->Flags != CM_RESOURCE_MEMORY_READ_ONLY ||
            d->ShareDisposition != CmResourceShareDeviceExclusive)
            return -1;
        if (i != 10)
            return -1;
        found = (int)i;
    }
    return found;
}

static struct {
    ULONG count;
    PHYSICAL_ADDRESS word[7];
} gccGrant;

/* Keeps the translated addresses, because the list belongs to the framework. */
static int GccCaptureWords(WDFCMRESLIST tr, int first)
{
    ULONG allowed[] = { GccFirstWord,      gccFabricWords[0], gccFabricWords[1], gccFabricWords[2],
                        gccFabricWords[3], gccMmuWords[0],    gccMmuWords[1] };
    ULONG count = (ULONG)(sizeof(allowed) / sizeof(allowed[0]));
    if (first < 0 || !tr || (ULONG)first + count > WdfCmResourceListGetCount(tr))
        return 0;
    for (ULONG j = 0; j < count; j++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR r = WdfCmResourceListGetDescriptor(tr, (ULONG)first + j);
        if (!r || r->Type != CmResourceTypeMemory || r->Flags != CM_RESOURCE_MEMORY_READ_ONLY ||
            r->ShareDisposition != CmResourceShareDeviceExclusive || r->u.Memory.Length != sizeof(ULONG) ||
            r->u.Memory.Start.QuadPart != allowed[j])
            return 0;
        gccGrant.word[j].QuadPart = r->u.Memory.Start.QuadPart;
    }
    gccGrant.count = count;
    return 1;
}

/* Only the first call counts; a second one revokes the assignment. */
static void GccPrepareAssigned(WDFCMRESLIST raw, WDFCMRESLIST translated)
{
    if (InterlockedCompareExchange(&gccAssigned, GccPreparing, 0) != 0) {
        InterlockedExchange(&gccAssigned, -1);
        return;
    }
    int i = -1;
    if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
        GccDescribe(raw, 0);
        GccDescribe(translated, 5);
    }
    if (KeGetCurrentIrql() == PASSIVE_LEVEL && raw && translated &&
        WdfCmResourceListGetCount(raw) == WdfCmResourceListGetCount(translated)) {
        i = GccCheckList(raw);
        if (i != GccCheckList(translated))
            i = -1;

        /* PEP0's interrupts in board order. Only the raw list has these numbers. */
        static const ULONG irq[] = { 538, 540, 539, 541, 37, 161, 421, 64, 65, 613 };
        for (unsigned j = 0; i >= 0 && j < 10; j++) {
            PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(raw, j);
            if (!d || d->Type != CmResourceTypeInterrupt || d->u.Interrupt.Vector != irq[j])
                i = -1;
        }
    }
    if (i >= 0 && !GccCaptureWords(translated, i))
        i = -1;
    (void)InterlockedCompareExchange(&gccAssigned, i >= 0 ? 1 : -1, GccPreparing);
}

enum { GccLayoutNone, GccLayoutIrqOnly, GccLayoutAssigned, GccLayoutConflict, GccLayoutClosed, GccLayoutLeased };
static volatile LONG gccLayout, gccWriter, gccSeq, gccRecord[11];

static int GccIrqsMatch(WDFCMRESLIST list, int raw)
{
    static const ULONG irq[] = { 538, 540, 539, 541, 37, 161, 421, 64, 65, 613 };
    if (!list || WdfCmResourceListGetCount(list) != 10)
        return 0;
    for (ULONG i = 0; i < 10; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR x = WdfCmResourceListGetDescriptor(list, i);
        if (!x || x->Type != CmResourceTypeInterrupt || (raw && x->u.Interrupt.Vector != irq[i]))
            return 0;
    }
    return 1;
}

VOID Op8GccPrepare(WDFCMRESLIST raw, WDFCMRESLIST tr)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    if (ReadLong(&readersReady)) return;
    ExInitializeRundownProtection(&gccReaders);
    InterlockedExchange(&readersReady,1);
    if (g_Op8Features.SmmuVotes && Op8MmuGrant(raw,tr)) {
        InterlockedExchange(&gccLayout,GccLayoutLeased);
        return;
    }
    GccPrepareAssigned(raw, tr);
    LONG layout = ReadLong(&gccAssigned) == 1                   ? GccLayoutAssigned
                  : GccIrqsMatch(raw, 1) && GccIrqsMatch(tr, 0) ? GccLayoutIrqOnly
                                                                : GccLayoutConflict;
    if (InterlockedCompareExchange(&gccLayout, layout, GccLayoutNone) != GccLayoutNone)
        InterlockedExchange(&gccLayout, GccLayoutClosed);
}

VOID Op8GccStop(VOID)
{
    if (InterlockedExchange(&readersReady,0)) ExWaitForRundownProtectionRelease(&gccReaders);
    InterlockedExchange(&gccLayout, GccLayoutClosed);
    InterlockedExchange(&gccAssigned, -1);
}

/* Returns 0 when the layout changed while it was working. */
static int GccResolve(ULONG64 queued, const OP8_POWER_REPORT *report, LONG layout, ULONG *out)
{
    Op8Plan plan = { 0 };
    ULONG required = 0, assigned = 0;
    ULONG veto = report->veto;
    if (!queued || queued != report->demand || queued != Op8DemandSnapshot() || !Op8ResolveDemand(queued, &plan))
        veto |= Op8DemandMoved;
    else {
        const ULONG ids[] = { GpuSmmuClock, GpuCfgAhb, GfxMemnoc, GpuSnocDvm, DdrAxi, MmuTcu, GpuSmmuDomain };
        for (unsigned i = 0; i < 7; i++)
            if (plan.refs[ids[i]])
                required |= 1u << i;
    }
    if (layout == GccLayoutAssigned && ReadLong(&gccAssigned) == 1 && gccGrant.count == 7)
        assigned = 127;
    if (layout==GccLayoutLeased && Op8MmuBound()) assigned=127;
    if (required & ~assigned)
        veto |= Op8NoBackend;
    if (layout == GccLayoutConflict)
        veto |= Op8StateFault;
    if (ReadLong(&gccLayout) != layout)
        return 0;
    if (Op8DemandSnapshot() != queued)
        veto |= Op8DemandMoved;
    const ULONG data[] = { 1,
                           (ULONG)(queued >> 32),
                           required,
                           assigned,
                           required & ~assigned,
                           veto,
                           plan.refs[GpuSmmuClock],
                           plan.refs[GpuSmmuDomain],
                           plan.refs[MmuTcu],
                           plan.refs[CxDomain],
                           plan.refs[GmuClock] };
    RtlCopyMemory(out, data, sizeof(data));
    return 1;
}

VOID Op8GccNow(const OP8_POWER_REPORT *report, ULONG *out)
{
    RtlZeroMemory(out, 12 * sizeof(*out));
    LONG layout = ReadLong(&gccLayout);
    if (!report || report->version != 1 || layout == GccLayoutNone || layout == GccLayoutClosed)
        return;
    if (GccResolve(report->demand, report, layout, out)) {
        out[11] = (ULONG)layout;
        if (ReadLong(&gccLayout) != layout || report->demand != Op8DemandSnapshot())
            RtlZeroMemory(out, 12 * sizeof(*out));
    }
}

/* Stores the result for the job that was queued with this demand. */
VOID Op8GccRun(ULONG64 queued, const OP8_POWER_REPORT *report)
{
    if (!report || report->version != 1 || KeGetCurrentIrql() != PASSIVE_LEVEL ||
        InterlockedCompareExchange(&gccWriter, 1, 0))
        return;
    LONG layout = ReadLong(&gccLayout);
    if (layout == GccLayoutClosed || layout == GccLayoutNone)
        goto done;
    ULONG data[11];
    if (!GccResolve(queued, report, layout, data))
        goto done;
    LONG seq = ReadLong(&gccSeq);
    InterlockedExchange(&gccSeq, seq | 1);
    for (unsigned i = 0; i < 11; i++)
        InterlockedExchange(gccRecord + i, (LONG)data[i]);
    InterlockedExchange(&gccSeq, (LONG)((ULONG)seq + 2u));
done:
    InterlockedExchange(&gccWriter, 0);
}

VOID Op8GccStatus(ULONG *out)
{
    RtlZeroMemory(out, 24 * sizeof(*out));
    LONG layout = ReadLong(&gccLayout), seq = ReadLong(&gccSeq);
    if (!layout || (seq & 1))
        return;
    out[0] = 1;
    out[1] = (ULONG)layout;
    if (layout == GccLayoutClosed)
        return;
    ULONG info[12];
    GccAssignedReport(info);
    for (unsigned i = 0; i < 10; i++)
        out[2 + i] = info[i + 2];
    for (unsigned i = 0; i < 11; i++)
        out[12 + i] = (ULONG)ReadLong(gccRecord + i);
    out[23] = (ULONG)seq / 2;
    if (ReadLong(&gccSeq) != seq || ReadLong(&gccLayout) != layout || (layout == GccLayoutAssigned && info[1] != 1))
        RtlZeroMemory(out, 24 * sizeof(*out));
}

/* Read the granted GCC MMU1 vote only.
 * Words: version, layout, valid mask, then 7 slots. Slots 1..6 stay unavailable. */
VOID Op8GccReadHeld(ULONG *out)
{
    RtlZeroMemory(out,10*sizeof(ULONG));
    out[0]=1;out[1]=(ULONG)ReadLong(&gccLayout);
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL || out[1]!=GccLayoutAssigned ||
        ReadLong(&readersReady)!=1 || !ExAcquireRundownProtection(&gccReaders)) return;
    if (ReadLong(&gccAssigned)==1 && gccGrant.count==7 &&
        gccGrant.word[0].QuadPart==GccFirstWord) {
        ULONG v=0;
        if (Op8SampleMmu1(gccGrant.word[0],&v) && v!=MAXULONG) {
            out[3]=v&0xf0000001u;out[2]=1;
        }
    }
    ExReleaseRundownProtection(&gccReaders);
}
