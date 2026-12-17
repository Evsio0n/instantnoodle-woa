/* SPDX-License-Identifier: MIT */
/*
 * Bandwidth commands for the GPU management unit (GMU).
 *
 * While qcdx starts the GPU it asks the PEP how many RPMh commands a path needs (Count) and to build them (Fill), and
 * puts the result into the message it sends to the GMU. The commands only exist for the two paths in Op8Bcm.h and only
 * for this board's bandwidth levels; everything else is refused. Transition is a hint from qcsmmu and is acknowledged
 * without doing anything. op8pep itself sends no bandwidth vote.
 *
 * The caller passes plain pointers, so every input is copied with MmCopyMemory and checked first.
 */
#include "op8pep.h"
#include "Op8Bcm.h"

typedef struct {
    INTERFACE Header;
    NTSTATUS (*Fill)(const Op8Request *, Op8Response *);
    NTSTATUS (*Count)(const char *, const char *, ULONG *);
    NTSTATUS (*Transition)(ULONG);
} OP8_BCM_INTERFACE;

C_ASSERT(sizeof(OP8_BCM_INTERFACE) == 56 && FIELD_OFFSET(OP8_BCM_INTERFACE, Fill) == 32);
C_ASSERT(FIELD_OFFSET(OP8_BCM_INTERFACE, Count) == 40 && FIELD_OFFSET(OP8_BCM_INTERFACE, Transition) == 48);
C_ASSERT(sizeof(Op8Command) == 12 && sizeof(Op8Bw) == 16);
C_ASSERT(sizeof(Op8Request) == 32 && FIELD_OFFSET(Op8Request, bw) == 24);
C_ASSERT(sizeof(Op8Response) == 24 && FIELD_OFFSET(Op8Response, written) == 16);

const GUID Op8BcmClass = { 0x99f8bbdb, 0x5b65, 0x444b, { 0xad, 0xbe, 0x5b, 0x87, 0xef, 0xed, 0xd7, 0x6c } };

/* PoFx registration done and qcsmmu's resource description accepted. */
static BOOLEAN BcmInterfaceReady(VOID)
{
    return g_Op8Registered && g_Op8Features.AcceptDevices && Op8SmmcState() == OP8_SMMC_ACCEPTED;
}

/* Copies a string byte by byte, because its length is unknown. */
static BOOLEAN CopyName(char *dest, const char *src, SIZE_T capacity)
{
    MM_COPY_ADDRESS a;
    if (!src || (ULONG_PTR)src < (ULONG_PTR)MmSystemRangeStart || (ULONG_PTR)src > MAXULONG_PTR - capacity)
        return FALSE;
    for (SIZE_T i = 0; i < capacity; i++) {
        SIZE_T copied = 0;
        a.VirtualAddress = (PVOID)(src + i);
        if (MmCopyMemory(dest + i, a, 1, MM_COPY_MEMORY_VIRTUAL, &copied) != STATUS_SUCCESS || copied != 1)
            return FALSE;
        if (!dest[i])
            return TRUE;
    }
    return FALSE;
}

static NTSTATUS BcmCount(const char *master, const char *slave, ULONG *count)
{
    char m[sizeof(OP8_MASTER)], s[sizeof(OP8_CFG)];
    NTSTATUS st = STATUS_INVALID_DEVICE_STATE;
    ULONG path = 0;
    if (KeGetCurrentIrql() > APC_LEVEL)
        return st;
    if (BcmInterfaceReady()) {
        st = STATUS_INVALID_PARAMETER;
        if (count && (ULONG_PTR)count >= (ULONG_PTR)MmSystemRangeStart && !((ULONG_PTR)count & 3u) &&
            (ULONG_PTR)count <= MAXULONG_PTR - sizeof(*count) && CopyName(m, master, sizeof(m)) &&
            CopyName(s, slave, sizeof(s))) {
            path = Op8Route(m, s);
            if (!path)
                st = STATUS_NOT_SUPPORTED;
            else if (!BcmInterfaceReady())
                st = STATUS_INVALID_DEVICE_STATE;
            else {
                *count = path;
                st = STATUS_SUCCESS;
            }
        }
    }
    Op8Log(OP8EV_BCM_COUNT, st, path, 0);
    return st;
}

static BOOLEAN BcmRead(VOID *dest, const VOID *src, SIZE_T n)
{
    MM_COPY_ADDRESS a;
    SIZE_T taken = 0;
    if (!src || (ULONG_PTR)src < (ULONG_PTR)MmSystemRangeStart || ((ULONG_PTR)src & 7u) || !n ||
        (ULONG_PTR)src > MAXULONG_PTR - n)
        return FALSE;
    a.VirtualAddress = (PVOID)src;
    return MmCopyMemory(dest, a, n, MM_COPY_MEMORY_VIRTUAL, &taken) == STATUS_SUCCESS && taken == n;
}

static BOOLEAN BcmOverlap(const VOID *a, SIZE_T an, const VOID *b, SIZE_T bn)
{
    return (ULONG_PTR)a < (ULONG_PTR)b + bn && (ULONG_PTR)b < (ULONG_PTR)a + an;
}

/* Checks the request and builds the commands in the caller's staging buffer. The output is only read here. It must
 * not overlap any input. */
static __declspec(noinline) NTSTATUS BcmPrepare(const Op8Request *in, const Op8Response *out, Op8Command *stage,
                                                ULONG *written, ULONG *route, Op8Response *snapshot)
{
    Op8Request req;
    Op8Response res;
    Op8Bw levels[DdrLevels];
    char m[sizeof(OP8_MASTER)], s[sizeof(OP8_CFG)];
    *written = 0;
    *route = 0;
    if (KeGetCurrentIrql() > APC_LEVEL || !BcmInterfaceReady())
        return STATUS_INVALID_DEVICE_STATE;
    if (!BcmRead(&req, in, sizeof(req)) || !BcmRead(&res, out, sizeof(res)) || !CopyName(m, req.master, sizeof(m)) ||
        !CopyName(s, req.slave, sizeof(s)))
        return STATUS_INVALID_PARAMETER;
    ULONG path = Op8Route(m, s);
    if (!path)
        return STATUS_NOT_SUPPORTED;
    *route = path;
    if (req.levels != (path == BcmCfg ? 2u : DdrLevels))
        return STATUS_INVALID_PARAMETER;
    SIZE_T nlevels = req.levels * sizeof(*levels);
    SIZE_T bytes = path * req.levels * sizeof(*stage);
    if (res.bytes < bytes)
        return STATUS_BUFFER_TOO_SMALL;
    if (!BcmRead(levels, req.bw, nlevels) || !res.buffer || ((ULONG_PTR)res.buffer & 3u) ||
        (ULONG_PTR)res.buffer < (ULONG_PTR)MmSystemRangeStart || (ULONG_PTR)res.buffer > MAXULONG_PTR - bytes ||

        BcmOverlap(out, sizeof(*out), in, sizeof(*in)) || BcmOverlap(out, sizeof(*out), req.bw, nlevels) ||
        BcmOverlap(out, sizeof(*out), req.master, strlen(m) + 1) ||
        BcmOverlap(out, sizeof(*out), req.slave, strlen(s) + 1) || BcmOverlap(res.buffer, bytes, out, sizeof(*out)) ||
        BcmOverlap(res.buffer, bytes, in, sizeof(*in)) || BcmOverlap(res.buffer, bytes, req.bw, nlevels) ||
        BcmOverlap(res.buffer, bytes, req.master, strlen(m) + 1) ||
        BcmOverlap(res.buffer, bytes, req.slave, strlen(s) + 1))
        return STATUS_INVALID_PARAMETER;
    ULONG n = Op8BuildTable(path, levels, req.levels, stage, MaxCommands * sizeof(*stage));
    if (n != path * req.levels)
        return STATUS_NOT_SUPPORTED;
    if (!BcmInterfaceReady())
        return STATUS_INVALID_DEVICE_STATE;
    *snapshot = res;
    *written = n;
    return STATUS_SUCCESS;
}

/* Record of the first calls (Status_BcmDecisionV1). Never waits: a record that cannot be stored is counted as lost. */
static volatile LONG DecisionBusy, DecisionLost;
static OP8_FILL_HISTORY History = { 1, sizeof(OP8_FILL_HISTORY), 0, 0, { { 0 } } };
static VOID RememberFill(const OP8_FILL_DECISION *entry)
{
    if (InterlockedCompareExchange(&DecisionBusy, 1, 0) != 0) {
        InterlockedIncrement(&DecisionLost);
        return;
    }
    if (History.count < RTL_NUMBER_OF(History.records))
        History.records[History.count++] = *entry;
    else
        InterlockedIncrement(&DecisionLost);
    InterlockedExchange(&DecisionBusy, 0);
}

BOOLEAN Op8FillHistory(OP8_FILL_HISTORY *out)
{
    if (!out || InterlockedCompareExchange(&DecisionBusy, 1, 0) != 0)
        return FALSE;
    *out = History;
    out->dropped = (ULONG)InterlockedCompareExchange(&DecisionLost, 0, 0);
    InterlockedExchange(&DecisionBusy, 0);
    return TRUE;
}

static BOOLEAN BcmReadOutput(Op8Command *dest, const Op8Command *buffer, SIZE_T bytes)
{
    /* The validated command array requires four-byte alignment, not eight. */
    MM_COPY_ADDRESS a;
    SIZE_T copied = 0;
    a.VirtualAddress = (PVOID)buffer;
    return MmCopyMemory(dest, a, bytes, MM_COPY_MEMORY_VIRTUAL, &copied) == STATUS_SUCCESS && copied == bytes;
}

static BOOLEAN BcmStillSame(const Op8Response *snapshot, const Op8Response *out)
{
    Op8Response current;
    return BcmRead(&current, out, sizeof(current)) && current.bytes == snapshot->bytes &&
           current.buffer == snapshot->buffer && current.written == snapshot->written;
}

/* Copies the commands out, reads them back and writes the count last. When the request changed during the copy, the
 * old contents of the command buffer are restored. */
static __declspec(noinline) NTSTATUS BcmPublish(const Op8Command *stage, ULONG n, const Op8Response *snapshot,
                                                Op8Response *out, OP8_FILL_DECISION *decision)
{
    Op8Command prior[MaxCommands], observed[MaxCommands];
    SIZE_T bytes = n * sizeof(*stage);
    NTSTATUS status = STATUS_INVALID_DEVICE_STATE;
    decision->demand = Op8DemandSnapshot();
    decision->registration = Op8SmmcState();
    decision->flags = 1u;
    if (BcmReadOutput(prior, snapshot->buffer, bytes) && BcmStillSame(snapshot, out) && BcmInterfaceReady()) {
        RtlCopyMemory(snapshot->buffer, stage, bytes);
        KeMemoryBarrier();
        if (BcmReadOutput(observed, snapshot->buffer, bytes) && RtlEqualMemory(stage, observed, bytes) &&
            BcmStillSame(snapshot, out)) {
            KeMemoryBarrier();
            out->written = n;
            status = STATUS_SUCCESS;
        } else {
            RtlCopyMemory(snapshot->buffer, prior, bytes);
            KeMemoryBarrier();
        }
    }
    decision->postFlags = status == STATUS_SUCCESS ? 1u : 3u;
    RtlSecureZeroMemory(prior, sizeof(prior));
    RtlSecureZeroMemory(observed, sizeof(observed));
    return status;
}

static NTSTATUS BcmFill(const Op8Request *in, Op8Response *out)
{
    Op8Command stage[MaxCommands];
    Op8Response snapshot;
    ULONG n = 0, path = 0;
    if (KeGetCurrentIrql() > APC_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    OP8_FILL_DECISION decision = { 0 };
    decision.tick = KeQueryInterruptTime();
    NTSTATUS st = BcmPrepare(in, out, stage, &n, &path, &snapshot);
    ULONG hash = 0;
    if (NT_SUCCESS(st)) {
        hash = 2166136261u;
        for (SIZE_T i = 0; i < n * sizeof(*stage); ++i)
            hash = (hash ^ ((const UCHAR *)stage)[i]) * 16777619u;

        if ((n != 2 && n != MaxCommands) || n * sizeof(*stage) > snapshot.bytes)
            st = STATUS_NOT_SUPPORTED;
        else
            st = BcmPublish(stage, n, &snapshot, out, &decision);
    }
    decision.path = path;
    decision.count = n;
    decision.hash = hash;
    decision.status = (ULONG)st;
    RememberFill(&decision);
    Op8Log(OP8EV_BCM_FILL, st, ((ULONG64)path << 32) | n, hash);
    return st;
}

/* qcsmmu may never send the matching "0" after a timeout, so nothing may be taken here that the second call would
 * release. */
static NTSTATUS BcmTransition(ULONG enable)
{
    NTSTATUS st;
    if (enable > 1u)
        st = STATUS_INVALID_PARAMETER;
    else if (!BcmInterfaceReady())
        st = STATUS_INVALID_DEVICE_STATE;
    else
        st = STATUS_SUCCESS;
    Op8Log(OP8EV_BCM_TRANSITION, st, enable, Op8SmmcState());
    return st;
}

static EVT_WDF_DEVICE_PROCESS_QUERY_INTERFACE_REQUEST BcmQuery;

static NTSTATUS BcmQuery(WDFDEVICE device, LPGUID type, PINTERFACE out, PVOID data)
{
    UNREFERENCED_PARAMETER(data);
    if (!device || !type || !out)
        return STATUS_INVALID_PARAMETER;
    NTSTATUS st = STATUS_REVISION_MISMATCH;
    if (RtlEqualMemory(type, &Op8BcmClass, sizeof(GUID)) && out->Size == sizeof(OP8_BCM_INTERFACE) && out->Version == 1)
        st = Op8PepContext(device)->Prepared && BcmInterfaceReady() ? STATUS_SUCCESS : STATUS_INVALID_DEVICE_STATE;
    Op8Log(OP8EV_BCM_QUERY, st, ((ULONG64)out->Size << 32) | out->Version, Op8SmmcState());
    return st;
}

NTSTATUS Op8AddBcmInterface(WDFDEVICE device)
{
    OP8_BCM_INTERFACE table = { 0 };
    WDF_QUERY_INTERFACE_CONFIG config;
    table.Header.Size = sizeof(table);
    table.Header.Version = 1;
    table.Header.InterfaceReference = WdfDeviceInterfaceReferenceNoOp;
    table.Header.InterfaceDereference = WdfDeviceInterfaceDereferenceNoOp;
    table.Count = BcmCount;
    table.Fill = BcmFill;
    table.Transition = BcmTransition;
    WDF_QUERY_INTERFACE_CONFIG_INIT(&config, &table.Header, &Op8BcmClass, BcmQuery);
    return WdfDeviceAddQueryInterface(device, &config);
}
