/* SPDX-License-Identifier: MIT */
/*
 * Two private services of qcpep that qcdx r21 uses.
 *
 * ACD (adaptive clock distribution, protects the GPU against voltage droop): qcdx opens \Device\QCOM_PEPDriver,
 * queries an interface and calls it with 1 at start and 0 at teardown. op8pep passes that on to the always-on
 * processor (AOP) as "{class: gpu, res: acd, val: 1}" through the QMP mailbox. The mailbox protocol follows Linux
 * msm_qmp.c, polled. Its addresses come from PEP0.INTR.
 *
 * LTVR (low temperature voltage restriction): an IOCTL asks whether the restriction is active, and a callback object
 * announces changes. No driver provides that state yet, so the IOCTL fails and nothing is announced; qcdx accepts
 * that.
 */
#include <ntddk.h>
#include <wdf.h>
#include <acpiioct.h>
#include "Op8QcdxPrivate.h"

#define QCDX_TAG 'xQ8O'

static const GUID Op8AcdGuid = { 0xff4f9890, 0x6da8, 0x4beb, { 0xa5, 0x15, 0xfc, 0xa7, 0x45, 0x28, 0x6f, 0x3d } };

typedef NTSTATUS (*OP8_ENABLE_GFX_ACD)(UCHAR Enable);
typedef struct {
    INTERFACE Header;
    OP8_ENABLE_GFX_ACD EnableGfxAcd;
} OP8_ACD_INTERFACE;

C_ASSERT(sizeof(OP8_ACD_INTERFACE) == 40 && FIELD_OFFSET(OP8_ACD_INTERFACE, EnableGfxAcd) == 32);

typedef struct {
    ULONG Type; /* 1 */
    UCHAR Restricted;
    UCHAR Reserved[3];
} OP8_LTVR_RECORD;

C_ASSERT(sizeof(OP8_LTVR_RECORD) == 8);

/* msm_qmp.c struct mbox_desc, byte offsets. */
enum {
    D_MAGIC = 0x00,
    D_VERSION = 0x04,
    U_LINK = 0x0C,
    U_LINK_ACK = 0x10,
    U_CH = 0x14,
    U_CH_ACK = 0x18,
    U_SIZE = 0x1C,
    U_OFF = 0x20,
    M_LINK = 0x24,
    M_LINK_ACK = 0x28,
    M_CH = 0x2C,
    M_CH_ACK = 0x30,
    M_SIZE = 0x34,
    M_OFF = 0x38,
    D_END = 0x40
};
#define QMP_MAGIC   0x4d41494cu /* "MAIL" */
#define QMP_UP      0x0000FFFFu
#define QMP_DOWN    0xFFFF0000u
#define QMP_OPEN_MS 5000 /* msm_qmp QMP_TOUT_MS */
#define QMP_TX_MS   1000 /* msm_qmp QMP_TX_TOUT_MS */
#define QMP_BELL    1u

enum { QmpClosed, QmpNegotiating, QmpLinked, QmpConnecting, QmpConnected, QmpFailed };

static struct {
    FAST_MUTEX lock;
    volatile LONG ready;
    PUCHAR msg;
    PULONG bell;
    ULONG msgSize;
    ULONG state;
    ULONG txOff, txSize, rxOff, rxSize;
    PCALLBACK_OBJECT ltvr;
    OP8_LTVR_SOURCE source;
    OP8_ACD_INTERFACE acd;
    OP8_QCDX_STATUS st;
} g;

static ULONG ReadMsgRam(ULONG off)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(g.msg + off));
}

static VOID WriteMsgRam(ULONG off, ULONG v)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(g.msg + off), v);
}

static VOID RingBell(VOID)
{
    KeMemoryBarrier();
    WRITE_REGISTER_ULONG((volatile ULONG *)g.bell, QMP_BELL);
}

static VOID SleepOneMs(VOID)
{
    LARGE_INTEGER t;
    t.QuadPart = -10000;
    KeDelayExecutionThread(KernelMode, FALSE, &t);
}

static VOID SnapshotState(VOID)
{
    g.st.qmpState = g.state;
    if (!g.msg)
        return;
    g.st.ucoreLink = ReadMsgRam(U_LINK);
    g.st.ucoreCh = ReadMsgRam(U_CH);
    g.st.ucoreChAck = ReadMsgRam(U_CH_ACK);
    g.st.mcoreLink = ReadMsgRam(M_LINK);
    g.st.mcoreLinkAck = ReadMsgRam(M_LINK_ACK);
    g.st.mcoreCh = ReadMsgRam(M_CH);
    g.st.mcoreChAck = ReadMsgRam(M_CH_ACK);
    g.st.txOffset = g.txOff;
    g.st.txSize = g.txSize;
}

static VOID SaveStatus(VOID)
{
    WDFKEY key;
    OP8_QCDX_STATUS copy;
    DECLARE_CONST_UNICODE_STRING(name, L"Status_Qcdx");
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    ExAcquireFastMutex(&g.lock);
    copy = g.st;
    ExReleaseFastMutex(&g.lock);
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    (void)WdfRegistryAssignValue(key, &name, REG_BINARY, sizeof(copy), &copy);
    WdfRegistryClose(key);
}

static BOOLEAN BoxOk(ULONG off, ULONG size)
{
    return size >= 8 && !(off & 3) && !(size & 3) && off >= D_END && off < g.msgSize && size <= g.msgSize - off;
}

/* Remote channel acks and inbound messages (msm_qmp CHANNEL_CONNECTED).
 * Nothing in op8pep consumes AOP messages; drop them so AOP is not blocked. */
static BOOLEAN ServiceRemote(VOID)
{
    ULONG uch = ReadMsgRam(U_CH);
    if (uch != ReadMsgRam(U_CH_ACK)) {
        WriteMsgRam(U_CH_ACK, uch);
        RingBell();
    }
    if (uch != QMP_UP)
        return FALSE;
    if (g.rxSize && ReadMsgRam(g.rxOff)) {
        WriteMsgRam(g.rxOff, 0);
        g.st.rxDropped++;
        RingBell();
    }
    return TRUE;
}

static NTSTATUS QmpOpen(VOID)
{
    if (ReadMsgRam(D_MAGIC) != QMP_MAGIC || ReadMsgRam(D_VERSION) != 1)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    g.txOff = ReadMsgRam(M_OFF);
    g.txSize = ReadMsgRam(M_SIZE);
    g.rxOff = ReadMsgRam(U_OFF);
    g.rxSize = ReadMsgRam(U_SIZE);
    if (!BoxOk(g.txOff, g.txSize))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    if (!BoxOk(g.rxOff, g.rxSize))
        g.rxSize = 0;

    /* Already open this boot (UEFI): adopt without renegotiating, once the
     * previous owner's message has been taken. */
    if (ReadMsgRam(M_LINK) == QMP_UP && ReadMsgRam(M_LINK_ACK) == QMP_UP && ReadMsgRam(M_CH) == QMP_UP &&
        ReadMsgRam(M_CH_ACK) == QMP_UP && ReadMsgRam(U_CH) == QMP_UP && ReadMsgRam(U_CH_ACK) == QMP_UP) {
        for (ULONG i = 0; i < QMP_TX_MS && ReadMsgRam(g.txOff); i++)
            SleepOneMs();
        if (ReadMsgRam(g.txOff))
            return STATUS_DEVICE_BUSY;
        g.state = QmpConnected;
        g.st.flags |= Op8QcdxAdopted;
        return STATUS_SUCCESS;
    }

    /* msm_qmp LINK_DISCONNECTED: ack the remote link, publish ours. */
    WriteMsgRam(U_LINK_ACK, ReadMsgRam(U_LINK));
    WriteMsgRam(M_LINK, QMP_UP);
    WriteMsgRam(M_LINK_ACK, QMP_DOWN);
    WriteMsgRam(M_CH, QMP_DOWN);
    WriteMsgRam(M_CH_ACK, QMP_DOWN);
    WriteMsgRam(M_SIZE, g.txSize);
    WriteMsgRam(M_OFF, g.txOff);
    g.state = QmpNegotiating;
    RingBell();
    ULONG i;
    for (i = 0; i < QMP_OPEN_MS; i++) {
        if (ReadMsgRam(M_LINK_ACK) == QMP_UP && ReadMsgRam(M_LINK) == QMP_UP)
            break;
        SleepOneMs();
    }
    if (i == QMP_OPEN_MS)
        return STATUS_IO_TIMEOUT;
    g.state = QmpLinked;

    /* qmp_startup: open our channel, ack the remote channel. */
    WriteMsgRam(M_CH, QMP_UP);
    g.state = QmpConnecting;
    RingBell();
    for (i = 0; i < QMP_OPEN_MS; i++) {
        ULONG uch = ReadMsgRam(U_CH);
        if (uch != ReadMsgRam(U_CH_ACK)) {
            WriteMsgRam(U_CH_ACK, uch);
            RingBell();
        }
        if (ReadMsgRam(M_CH_ACK) == QMP_UP && ReadMsgRam(M_CH) == QMP_UP && uch == QMP_UP &&
            ReadMsgRam(U_CH_ACK) == QMP_UP)
            break;
        SleepOneMs();
    }
    if (i == QMP_OPEN_MS)
        return STATUS_IO_TIMEOUT;
    g.state = QmpConnected;
    g.st.flags |= Op8QcdxNegotiated;
    return STATUS_SUCCESS;
}

static NTSTATUS QmpSend(const char *text)
{
    ULONG words[16] = { 0 };
    SIZE_T len = strlen(text) + 1;
    ULONG size = (ULONG)((len + 3) & ~(SIZE_T)3);
    ULONG i;
    if (size > sizeof(words) || size + 4 > g.txSize)
        return STATUS_INVALID_BUFFER_SIZE;
    RtlCopyMemory(words, text, len);
    for (i = 0; i < QMP_TX_MS && ReadMsgRam(g.txOff); i++) {
        if (!ServiceRemote())
            return STATUS_CONNECTION_DISCONNECTED;
        SleepOneMs();
    }
    if (ReadMsgRam(g.txOff))
        return STATUS_DEVICE_BUSY;
    /* Message RAM takes 32-bit accesses only. Data first, then length. */
    for (i = 0; i < size / 4; i++)
        WriteMsgRam(g.txOff + 4 + 4 * i, words[i]);
    WriteMsgRam(g.txOff, size);
    (void)ReadMsgRam(g.txOff);
    RingBell();
    for (i = 0; i < QMP_TX_MS; i++) {
        if (!ServiceRemote()) {
            WriteMsgRam(g.txOff, 0);
            return STATUS_CONNECTION_DISCONNECTED;
        }
        if (!ReadMsgRam(g.txOff))
            return STATUS_SUCCESS;
        SleepOneMs();
    }
    WriteMsgRam(g.txOff, 0); /* msm_qmp qmp_notify_timeout */
    return STATUS_IO_TIMEOUT;
}

static NTSTATUS Op8EnableGfxAcd(UCHAR enable)
{
    static const char on[] = "{class: gpu, res: acd, val: 1}";
    static const char off[] = "{class: gpu, res: acd, val: 0}";
    NTSTATUS st;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (enable > 1)
        return STATUS_INVALID_PARAMETER;
    if (!InterlockedCompareExchange(&g.ready, 0, 0))
        return STATUS_DEVICE_NOT_READY;
    ExAcquireFastMutex(&g.lock);
    g.st.acdCalls++;
    g.st.acdLast = enable;
    if (!g.msg) {
        st = STATUS_DEVICE_NOT_READY;
    } else if (g.state == QmpFailed) {
        st = STATUS_DEVICE_NOT_CONNECTED;
    } else {
        st = STATUS_SUCCESS;
        if (g.state != QmpConnected) {
            st = QmpOpen();
            g.st.qmpOpen = st;
            if (!NT_SUCCESS(st)) {
                g.state = QmpFailed;
                g.st.flags |= Op8QcdxQmpFailed;
            }
        }
        if (NT_SUCCESS(st))
            st = QmpSend(enable ? on : off);
        if (st == STATUS_CONNECTION_DISCONNECTED)
            g.state = QmpLinked;
    }
    g.st.acdStatus = st;
    SnapshotState();
    ExReleaseFastMutex(&g.lock);
    SaveStatus();
    return st;
}

/* PEP0.INTR returns {2, n1, n2, n3} and then n1 + n2 + n3 entries of four integers. The message RAM is the second n2
 * entry, the doorbell the first n3 entry. */
static NTSTATUS ReadIntr(WDFDEVICE device, ULONG *msgPhys, ULONG *msgSize, ULONG *bell)
{
    ACPI_EVAL_INPUT_BUFFER in = { 0 };
    WDF_MEMORY_DESCRIPTOR inDesc, outDesc;
    ULONG_PTR bytes = 0;
    ULONG v[64];
    NTSTATUS st;
    const ULONG cap = 1024;
    PVOID mem = ExAllocatePool2(POOL_FLAG_NON_PAGED, cap, QCDX_TAG);
    ACPI_EVAL_OUTPUT_BUFFER *out = mem;
    if (!mem)
        return STATUS_INSUFFICIENT_RESOURCES;
    in.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE;
    in.MethodNameAsUlong = (ULONG)'RTNI';
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inDesc, &in, sizeof(in));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&outDesc, mem, cap);
    st = WdfIoTargetSendIoctlSynchronously(WdfDeviceGetIoTarget(device), NULL, IOCTL_ACPI_EVAL_METHOD, &inDesc,
                                           &outDesc, NULL, &bytes);
    if (NT_SUCCESS(st)) {
        st = STATUS_DEVICE_CONFIGURATION_ERROR;
        if (bytes >= FIELD_OFFSET(ACPI_EVAL_OUTPUT_BUFFER, Argument) && bytes <= cap &&
            out->Signature == ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE && out->Count >= 4 && out->Count <= RTL_NUMBER_OF(v)) {
            PUCHAR end = (PUCHAR)out + bytes;
            PACPI_METHOD_ARGUMENT a = out->Argument;
            ULONG i;
            g.st.intrCount = out->Count;
            for (i = 0; i < out->Count; i++) {
                if ((PUCHAR)a + FIELD_OFFSET(ACPI_METHOD_ARGUMENT, Data) > end ||
                    a->Type != ACPI_METHOD_ARGUMENT_INTEGER || a->DataLength < sizeof(ULONG) ||
                    (PUCHAR)a->Data + a->DataLength > end)
                    break;
                v[i] = a->Argument;
                a = ACPI_METHOD_NEXT_ARGUMENT(a);
            }
            if (i == out->Count && v[0] == 2 && v[3] == 1 && v[2] == 3 && v[1] <= 8 &&
                out->Count == 4 * (v[1] + v[2] + v[3] + 1)) {
                ULONG m = 4 * (v[1] + 2), b = 4 * (v[1] + v[2] + 1);
                *msgPhys = v[m];
                *msgSize = v[m + 1];
                *bell = v[b];
                if (*msgPhys && !(*msgPhys & 0xFFF) && *msgSize >= 0x400 && *bell && !(*bell & 3))
                    st = STATUS_SUCCESS;
            }
        }
    }
    ExFreePoolWithTag(mem, QCDX_TAG);
    return st;
}

static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL LtvrIoctl;

static VOID LtvrIoctl(WDFQUEUE q, WDFREQUEST r, size_t outLen, size_t inLen, ULONG code)
{
    ULONG *in = NULL;
    OP8_LTVR_RECORD *out = NULL;
    size_t got = 0;
    ULONG_PTR info = 0;
    NTSTATUS st;
    OP8_LTVR_SOURCE src;
    UCHAR restricted = 0;
    UNREFERENCED_PARAMETER(q);
    UNREFERENCED_PARAMETER(outLen);
    UNREFERENCED_PARAMETER(inLen);
    if (code != OP8_QCDX_IOCTL_LTVR) {
        WdfRequestComplete(r, STATUS_INVALID_DEVICE_REQUEST);
        return;
    }
    st = WdfRequestRetrieveInputBuffer(r, 2 * sizeof(ULONG), (PVOID *)&in, &got);
    if (!NT_SUCCESS(st)) {
        st = STATUS_BUFFER_TOO_SMALL;
    } else if (in[0] != 1) {
        st = STATUS_INVALID_PARAMETER;
    } else if (in[1] == 1) {
        InterlockedIncrement((volatile LONG *)&g.st.ltvrQueries);
        src = (OP8_LTVR_SOURCE)InterlockedCompareExchangePointer((PVOID volatile *)&g.source, NULL, NULL);
        st = WdfRequestRetrieveOutputBuffer(r, sizeof(*out), (PVOID *)&out, &got);
        if (NT_SUCCESS(st)) {
            if (!src || !src(&restricted)) {
                st = STATUS_DEVICE_NOT_READY;
            } else {
                RtlZeroMemory(out, sizeof(*out));
                out->Type = 1;
                out->Restricted = restricted;
                info = sizeof(*out);
            }
        }
    } else if (in[1] == 2) {
        st = Op8QcdxLtvrChanged();
    } else {
        st = STATUS_INVALID_PARAMETER;
    }
    if (!NT_SUCCESS(st))
        InterlockedIncrement((volatile LONG *)&g.st.ltvrRejected);
    g.st.ltvrLast = st;
    WdfRequestCompleteWithInformation(r, st, info);
    SaveStatus();
}

NTSTATUS Op8QcdxNameDevice(PWDFDEVICE_INIT Init)
{
    DECLARE_CONST_UNICODE_STRING(name, L"\\Device\\QCOM_PEPDriver");
    NTSTATUS st = WdfDeviceInitAssignName(Init, &name);
    if (NT_SUCCESS(st))
        g.st.flags |= Op8QcdxNamed;
    return st;
}

NTSTATUS Op8QcdxAdd(WDFDEVICE device)
{
    ULONG msgPhys = 0, msgSize = 0, bell = 0;
    NTSTATUS st;
    ExInitializeFastMutex(&g.lock);
    g.st.version = 1;
    g.st.acdLast = 0xFF;
    g.state = QmpClosed;

    /* LTVR: IOCTL queue and callback object. Not power managed: a PEP
     * request must not wait for the PEP's own D0. */
    {
        WDF_IO_QUEUE_CONFIG qc;
        WDFQUEUE queue;
        WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchParallel);
        qc.EvtIoDeviceControl = LtvrIoctl;
        qc.PowerManaged = WdfFalse;
        if (NT_SUCCESS(WdfIoQueueCreate(device, &qc, WDF_NO_OBJECT_ATTRIBUTES, &queue)))
            g.st.flags |= Op8QcdxQueue;
    }
    {
        OBJECT_ATTRIBUTES oa;
        DECLARE_CONST_UNICODE_STRING(cb, L"\\Callback\\PEPLTVRGFXRestrictionCB");
        InitializeObjectAttributes(&oa, (PUNICODE_STRING)&cb, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
        if (NT_SUCCESS(ExCreateCallback(&g.ltvr, &oa, TRUE, FALSE)))
            g.st.flags |= Op8QcdxLtvrObject;
    }

    /* ACD: publish only when the AOP mailbox is really there. */
    st = ReadIntr(device, &msgPhys, &msgSize, &bell);
    g.st.intr = st;
    if (NT_SUCCESS(st)) {
        PHYSICAL_ADDRESS p;
        g.st.flags |= Op8QcdxIntrOk;
        g.st.msgramPhys = msgPhys;
        g.st.msgramSize = msgSize;
        g.st.doorbellPhys = bell;
        g.msgSize = msgSize > PAGE_SIZE ? PAGE_SIZE : msgSize;
        p.QuadPart = msgPhys;
        g.msg = MmMapIoSpaceEx(p, g.msgSize, PAGE_READWRITE | PAGE_NOCACHE);
        p.QuadPart = bell;
        g.bell = MmMapIoSpaceEx(p, sizeof(ULONG), PAGE_READWRITE | PAGE_NOCACHE);
        if (g.msg && g.bell) {
            g.st.flags |= Op8QcdxMapped;
            g.st.magic = ReadMsgRam(D_MAGIC);
            g.st.qmpVersion = ReadMsgRam(D_VERSION);
            if (g.st.magic == QMP_MAGIC && g.st.qmpVersion == 1)
                g.st.flags |= Op8QcdxMagicOk;
            SnapshotState();
        } else {
            st = STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    if (NT_SUCCESS(st) && (g.st.flags & Op8QcdxMagicOk)) {
        WDF_QUERY_INTERFACE_CONFIG qi;
        RtlZeroMemory(&g.acd, sizeof(g.acd));
        g.acd.Header.Size = sizeof(g.acd);
        g.acd.Header.Version = 1;
        g.acd.Header.InterfaceReference = WdfDeviceInterfaceReferenceNoOp;
        g.acd.Header.InterfaceDereference = WdfDeviceInterfaceDereferenceNoOp;
        g.acd.EnableGfxAcd = Op8EnableGfxAcd;
        WDF_QUERY_INTERFACE_CONFIG_INIT(&qi, (PINTERFACE)&g.acd, &Op8AcdGuid, NULL);
        st = WdfDeviceAddQueryInterface(device, &qi);
        if (NT_SUCCESS(st)) {
            g.st.flags |= Op8QcdxAcdIface;
            InterlockedExchange(&g.ready, 1);
        }
    } else if (NT_SUCCESS(st)) {
        st = STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    if (!NT_SUCCESS(st)) {
        if (g.msg) {
            MmUnmapIoSpace(g.msg, g.msgSize);
            g.msg = NULL;
        }
        if (g.bell) {
            MmUnmapIoSpace(g.bell, sizeof(ULONG));
            g.bell = NULL;
        }
    }
    SaveStatus();
    return st;
}

VOID Op8QcdxCleanup(VOID)
{
    InterlockedExchange(&g.ready, 0);
    if (!(g.st.version))
        return;
    ExAcquireFastMutex(&g.lock);
    if (g.msg) {
        MmUnmapIoSpace(g.msg, g.msgSize);
        g.msg = NULL;
    }
    if (g.bell) {
        MmUnmapIoSpace(g.bell, sizeof(ULONG));
        g.bell = NULL;
    }
    g.state = QmpClosed;
    ExReleaseFastMutex(&g.lock);
    if (g.ltvr) {
        ObDereferenceObject(g.ltvr);
        g.ltvr = NULL;
    }
}

NTSTATUS Op8QcdxLtvrChanged(VOID)
{
    OP8_LTVR_SOURCE src = (OP8_LTVR_SOURCE)InterlockedCompareExchangePointer((PVOID volatile *)&g.source, NULL, NULL);
    OP8_LTVR_RECORD rec = { 0 };
    if (!g.ltvr || !src || !src(&rec.Restricted))
        return STATUS_DEVICE_NOT_READY;
    rec.Type = 1;
    ExNotifyCallback(g.ltvr, &rec, NULL);
    InterlockedIncrement((volatile LONG *)&g.st.ltvrNotifies);
    return STATUS_SUCCESS;
}
