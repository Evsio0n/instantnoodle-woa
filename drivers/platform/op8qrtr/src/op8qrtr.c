/* SPDX-License-Identifier: MIT */
/*
 * GLINK I/O and credits stay in the DSP drivers. This kernel service tracks
 * IPCRTR servers and one client binding per edge. It publishes both directories
 * and launch status in the service key.
 *
 * NativeLaunch starts a worker that waits for AppsSmmu, loads op8slpi and
 * waits for its handoff before loading op8adsp. Files noslpi and noadsp in
 * C:\op8 skip the corresponding steps. There is no ADSP readiness wait.
 */
#include <ntifs.h>
#include "common/qrtr_api.h"
#include "core/directory.h"
#include "common/qrtr_wire.h"

/* Published as REG_BINARY. Keep the layout in sync with readers of both directory values. */
typedef struct {
    struct op8_qrtr_directory dir;
    ULONG64 token;
    ULONG client, node, port, binds, delivered;
} EDGE;

static EDGE Edges[QrDomainCount];
static FAST_MUTEX Guard;
static ULONG64 Generation;
static HANDLE Key, Worker;
static KEVENT Stop, SlpiReady, Smmu;
static PVOID Notification;
static const GUID AppsSmmu = {0x36079ae4, 0x78e8, 0x452d, {0xaf, 0x50, 0x0c, 0xff, 0x78, 0xb2, 0xf1, 0xca}};
static const GUID Arrival = {0xcb3a4004, 0x46f0, 0x11d0, {0xb0, 0x8f, 0, 0x60, 0x97, 0x13, 0x05, 0x3f}};

static void Store(PCWSTR name, ULONG type, const void *data, ULONG size)
{
    UNICODE_STRING n;
    RtlInitUnicodeString(&n, name);
    ZwSetValueKey(Key, &n, 0, type, (PVOID)data, size);
}

static void StoreDword(PCWSTR name, ULONG data) { Store(name, REG_DWORD, &data, sizeof(data)); }

static void StoreUptime(PCWSTR name)
{
    ULONG64 ms = KeQueryInterruptTime() / 10000;
    Store(name, REG_QWORD, &ms, sizeof(ms));
}

/* Caller holds Guard. Fields of the returned edge are read and written under Guard. */
static EDGE *FindEdge(ULONG64 token)
{
    for (ULONG i = 0; token && i < QrDomainCount; i++)
        if (Edges[i].token == token)
            return &Edges[i];
    return NULL;
}

/* Copy under Guard, then release it before calling the registry at PASSIVE_LEVEL. */
static void Publish(enum qr_domain domain)
{
    EDGE copy;
    ExAcquireFastMutex(&Guard);
    copy = Edges[domain];
    ExReleaseFastMutex(&Guard);
    Store(domain == QrSlpi ? L"SlpiDirectory" : L"AdspDirectory", REG_BINARY, &copy, sizeof(copy));
}

/* A new attachment gets a fresh token so an old connection cannot update its replacement. */
static NTSTATUS Attach(enum qr_domain domain, ULONG64 *token)
{
    if ((unsigned)domain >= QrDomainCount || !token)
        return STATUS_INVALID_PARAMETER;
    ExAcquireFastMutex(&Guard);
    EDGE *e = &Edges[domain];
    NTSTATUS s = STATUS_DEVICE_BUSY;
    if (!e->token) {
        RtlZeroMemory(e, sizeof(*e));
        *token = e->token = ++Generation;
        s = STATUS_SUCCESS;
    }
    ExReleaseFastMutex(&Guard);
    if (NT_SUCCESS(s))
        Publish(domain);
    return s;
}

static void Detach(ULONG64 token)
{
    ExAcquireFastMutex(&Guard);
    EDGE *e = FindEdge(token);
    if (e)
        RtlZeroMemory(e, sizeof(*e));
    ExReleaseFastMutex(&Guard);
    if (e)
        Publish((enum qr_domain)(e - Edges));
}

static bool Update(ULONG64 token, bool add, uint32_t service, uint32_t instance, uint32_t node, uint32_t port)
{
    ExAcquireFastMutex(&Guard);
    EDGE *e = FindEdge(token);
    bool changed = e && op8_qrtr_server_event(&e->dir, add, service, instance, node, port);
    if (changed && e->node == node && e->port == port)
        e->client = 0;
    ExReleaseFastMutex(&Guard);
    if (changed)
        Publish((enum qr_domain)(e - Edges));
    return changed;
}

static void Forget(ULONG64 token, uint32_t node, bool all)
{
    ExAcquireFastMutex(&Guard);
    EDGE *e = FindEdge(token);
    if (e) {
        op8_qrtr_forget(&e->dir, node, all);
        if (all || e->node == node)
            e->client = 0;
    }
    ExReleaseFastMutex(&Guard);
    if (e)
        Publish((enum qr_domain)(e - Edges));
}

static bool Lookup(ULONG64 token, bool address, uint32_t a, uint32_t b, struct op8_qrtr_server *out)
{
    ExAcquireFastMutex(&Guard);
    EDGE *e = FindEdge(token);
    const struct op8_qrtr_server *row = NULL;
    if (e)
        row = address ? op8_qrtr_at(&e->dir, a, b) : op8_qrtr_find(&e->dir, a, b);
    if (row)
        *out = *row;
    ExReleaseFastMutex(&Guard);
    return row != NULL;
}

C_ASSERT(sizeof(struct qr_snapshot) == sizeof(struct op8_qrtr_directory));

static bool Snapshot(ULONG64 token, struct qr_snapshot *out)
{
    ExAcquireFastMutex(&Guard);
    EDGE *e = FindEdge(token);
    if (e)
        RtlCopyMemory(out, &e->dir, sizeof(*out));
    ExReleaseFastMutex(&Guard);
    return e != NULL;
}

/* Each edge has one binding. A change of the bound server (same node and port), a BYE from its node
   or forgetting all nodes clears it. */
static bool BindClient(ULONG64 token, uint32_t client, uint32_t node, uint32_t port)
{
    ExAcquireFastMutex(&Guard);
    EDGE *e = FindEdge(token);
    bool found = e && client && client < 0xfffe && op8_qrtr_at(&e->dir, node, port) != NULL;
    bool changed = found && (e->client != client || e->node != node || e->port != port);
    if (changed) {
        e->client = client;
        e->node = node;
        e->port = port;
        ++e->binds;
    }
    ExReleaseFastMutex(&Guard);
    if (changed)
        Publish((enum qr_domain)(e - Edges));
    return found;
}

static bool Accept(ULONG64 token, uint32_t client, uint32_t node, uint32_t port)
{
    ExAcquireFastMutex(&Guard);
    EDGE *e = FindEdge(token);
    bool ok = e && client && e->client == client && e->node == node && e->port == port;
    /* Publish the first delivery and then every 1024th delivery after it. */
    bool sample = ok && ((++e->delivered & 1023) == 1);
    ExReleaseFastMutex(&Guard);
    if (sample)
        Publish((enum qr_domain)(e - Edges));
    return ok;
}

/* GLINK passes the reassembled datagram, including QRTR alignment bytes. */
static bool Decode(ULONG64 token, const void *packet, unsigned bytes, unsigned maximum, struct hk_qrtr_wire_datagram *d)
{
    ExAcquireFastMutex(&Guard);
    bool active = FindEdge(token) != NULL;
    ExReleaseFastMutex(&Guard);
    if (!active || hk_qrtr_wire_decode(packet, bytes, maximum, d) != 0)
        return false;
    if (d->version == HK_QRTR_WIRE_VERSION_2 && d->to_node == UINT16_MAX)
        d->to_node = UINT32_MAX;
    return d->to_port == HK_QRTR_WIRE_PORT_CONTROL || d->type == HK_QRTR_WIRE_DATA || d->type == HK_QRTR_WIRE_RESUME_TX;
}

/* Only a valid SLPI token can signal the handoff. */
static void Ready(ULONG64 token)
{
    ExAcquireFastMutex(&Guard);
    if (token && Edges[QrSlpi].token == token)
        KeSetEvent(&SlpiReady, IO_NO_INCREMENT, FALSE);
    ExReleaseFastMutex(&Guard);
}

static const struct qr_api Api = {sizeof(Api), OP8_QRTR_ABI, Attach,     Detach, Update, Forget,
                                  Lookup,      Snapshot,     BindClient, Accept, Decode, Ready};

static NTSTATUS Dispatch(PDEVICE_OBJECT dev, PIRP irp)
{
    UNREFERENCED_PARAMETER(dev);
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(irp);
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    irp->IoStatus.Information = 0;
    /* There is no per-open state. Clients detach explicitly before releasing the file. */
    if (s->MajorFunction == IRP_MJ_CLOSE || s->MajorFunction == IRP_MJ_CLEANUP)
        status = STATUS_SUCCESS;
    else if (irp->RequestorMode != KernelMode)
        status = STATUS_ACCESS_DENIED;
    else if (s->MajorFunction == IRP_MJ_CREATE)
        status = STATUS_SUCCESS;
    else if (s->MajorFunction == IRP_MJ_INTERNAL_DEVICE_CONTROL &&
             s->Parameters.DeviceIoControl.IoControlCode == OP8_QRTR_QUERY &&
             s->Parameters.DeviceIoControl.OutputBufferLength == sizeof(Api) && irp->AssociatedIrp.SystemBuffer) {
        RtlCopyMemory(irp->AssociatedIrp.SystemBuffer, &Api, sizeof(Api));
        irp->IoStatus.Information = sizeof(Api);
        status = STATUS_SUCCESS;
    }
    irp->IoStatus.Status = status;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return status;
}

/* AppsSmmu notifications include interfaces already present at registration. */
static NTSTATUS Notify(PVOID info, PVOID ignored)
{
    UNREFERENCED_PARAMETER(ignored);
    PDEVICE_INTERFACE_CHANGE_NOTIFICATION n = info;
    if (RtlEqualMemory(&n->Event, &Arrival, sizeof(Arrival)))
        KeSetEvent(&Smmu, IO_NO_INCREMENT, FALSE);
    else
        KeClearEvent(&Smmu);
    return STATUS_SUCCESS;
}

static NTSTATUS WaitReady(PKEVENT event, LONG seconds)
{
    PVOID objects[] = {&Stop, event};
    LARGE_INTEGER t;
    t.QuadPart = -10000000LL * seconds;
    NTSTATUS s = KeWaitForMultipleObjects(2, objects, WaitAny, Executive, KernelMode, FALSE, &t, NULL);
    return s == STATUS_WAIT_1 ? STATUS_SUCCESS : s == STATUS_WAIT_0 ? STATUS_CANCELLED : s;
}

static NTSTATUS LoadDriver(PCWSTR path)
{
    UNICODE_STRING n;
    RtlInitUnicodeString(&n, path);
    return ZwLoadDriver(&n);
}

/* A missing file or directory means no skip request. */
static NTSTATUS ServiceIsSkipped(PCWSTR path, BOOLEAN *skip)
{
    UNICODE_STRING n;
    OBJECT_ATTRIBUTES a;
    FILE_NETWORK_OPEN_INFORMATION b;
    RtlInitUnicodeString(&n, path);
    InitializeObjectAttributes(&a, &n, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS s = ZwQueryFullAttributesFile(&a, &b);
    *skip = NT_SUCCESS(s);
    return s == STATUS_OBJECT_NAME_NOT_FOUND || s == STATUS_OBJECT_PATH_NOT_FOUND ? STATUS_SUCCESS : s;
}

/* STATUS_TIMEOUT passes NT_SUCCESS, so both waits require STATUS_SUCCESS. */
static NTSTATUS StartDsps(void)
{
    BOOLEAN noSlpi, noAdsp;
    NTSTATUS s = WaitReady(&Smmu, 90);
    if (s != STATUS_SUCCESS)
        return s;
    StoreUptime(L"SmmuReadyMs");
    s = ServiceIsSkipped(L"\\??\\C:\\op8\\noslpi", &noSlpi);
    if (!NT_SUCCESS(s))
        return s;
    s = ServiceIsSkipped(L"\\??\\C:\\op8\\noadsp", &noAdsp);
    if (!NT_SUCCESS(s))
        return s;
    if (!noSlpi) {
        StoreUptime(L"SlpiStartMs");
        s = LoadDriver(L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\op8slpi");
        StoreDword(L"SlpiLoadStatus", s);
        if (!NT_SUCCESS(s) && s != STATUS_IMAGE_ALREADY_LOADED)
            return s;
        s = WaitReady(&SlpiReady, 90);
        if (s != STATUS_SUCCESS)
            return s;
        StoreUptime(L"SlpiHandoffMs");
    }
    if (!noAdsp) {
        StoreUptime(L"AdspStartMs");
        s = LoadDriver(L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\op8adsp");
        StoreDword(L"AdspLoadStatus", s);
        if (s == STATUS_IMAGE_ALREADY_LOADED)
            s = STATUS_SUCCESS;
    }
    return s;
}

static void StartWorker(PVOID unused)
{
    UNREFERENCED_PARAMETER(unused);
    NTSTATUS s = StartDsps();
    StoreDword(L"LaunchStatus", s);
    StoreUptime(L"DispatchFinishedMs");
    PsTerminateSystemThread(s);
}

static void Unload(PDRIVER_OBJECT d)
{
    if (Notification)
        IoUnregisterPlugPlayNotificationEx(Notification);
    KeSetEvent(&Stop, IO_NO_INCREMENT, FALSE);
    if (Worker) {
        ZwWaitForSingleObject(Worker, FALSE, NULL);
        ZwClose(Worker);
    }
    IoDeleteDevice(d->DeviceObject);
    ZwClose(Key);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT d, PUNICODE_STRING path)
{
    OBJECT_ATTRIBUTES a;
    InitializeObjectAttributes(&a, path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    NTSTATUS s = ZwOpenKey(&Key, KEY_QUERY_VALUE | KEY_SET_VALUE, &a);
    if (!NT_SUCCESS(s))
        return s;
    /* Retire the previous launch times before publishing RouterStartMs, even in directory-only mode. */
    PCWSTR stamps[] = {L"SmmuReadyMs", L"SlpiStartMs", L"SlpiHandoffMs", L"AdspStartMs", L"DispatchFinishedMs"};
    for (ULONG i = 0; i < RTL_NUMBER_OF(stamps); i++) {
        UNICODE_STRING n;
        RtlInitUnicodeString(&n, stamps[i]);
        s = ZwDeleteValueKey(Key, &n);
        if (!NT_SUCCESS(s) && s != STATUS_OBJECT_NAME_NOT_FOUND) {
            DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "op8qrtr: cannot clear %wZ (%#lx)\n", &n, (ULONG)s);
            ZwClose(Key);
            return s;
        }
    }
    PDEVICE_OBJECT device = NULL;
    UNICODE_STRING name = RTL_CONSTANT_STRING(OP8_QRTR_NAME);
    s = IoCreateDevice(d, 0, &name, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &device);
    if (!NT_SUCCESS(s)) {
        ZwClose(Key);
        return s;
    }
    ExInitializeFastMutex(&Guard);
    KeInitializeEvent(&Stop, NotificationEvent, FALSE);
    KeInitializeEvent(&Smmu, NotificationEvent, FALSE);
    KeInitializeEvent(&SlpiReady, NotificationEvent, FALSE);
    d->MajorFunction[IRP_MJ_CREATE] = d->MajorFunction[IRP_MJ_CLOSE] = Dispatch;
    d->MajorFunction[IRP_MJ_CLEANUP] = d->MajorFunction[IRP_MJ_INTERNAL_DEVICE_CONTROL] = Dispatch;
    d->DriverUnload = Unload;
    device->Flags &= ~DO_DEVICE_INITIALIZING;
    Generation = KeQueryInterruptTime();
    StoreUptime(L"RouterStartMs");
    StoreDword(L"InterfaceVersion", OP8_QRTR_ABI);
    Publish(QrSlpi);
    Publish(QrAdsp);

    /* The directory also runs on its own when NativeLaunch is absent or zero. */
    UNICODE_STRING opt = RTL_CONSTANT_STRING(L"NativeLaunch");
    UCHAR storage[FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) + sizeof(ULONG)];
    ULONG bytes;
    PKEY_VALUE_PARTIAL_INFORMATION v = (PVOID)storage;
    s = ZwQueryValueKey(Key, &opt, KeyValuePartialInformation, v, sizeof(storage), &bytes);
    if (s == STATUS_OBJECT_NAME_NOT_FOUND)
        return STATUS_SUCCESS;
    if (!NT_SUCCESS(s) || v->Type != REG_DWORD || v->DataLength != 4) {
        Unload(d);
        return STATUS_INVALID_PARAMETER;
    }
    if (!*(ULONG *)v->Data)
        return STATUS_SUCCESS;
    s = IoRegisterPlugPlayNotification(EventCategoryDeviceInterfaceChange,
                                       PNPNOTIFY_DEVICE_INTERFACE_INCLUDE_EXISTING_INTERFACES, (PVOID)&AppsSmmu, d,
                                       Notify, NULL, &Notification);
    if (NT_SUCCESS(s))
        s = PsCreateSystemThread(&Worker, SYNCHRONIZE, NULL, NULL, NULL, StartWorker, NULL);
    if (!NT_SUCCESS(s))
        Unload(d);
    return s;
}
