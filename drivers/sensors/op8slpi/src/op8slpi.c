/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_slpi_boot.c). Modified 2026-12-02 to 2026-12-18; see
 * NOTICE.md and ../adsp/LICENSES/APSL-2.0.txt. */
/* op8qrtr loads this non-PnP driver for Mode 6. One worker boots SLPI and serves sensors.
 * Unload stops the worker and watchdog. The DSP, mappings and votes last until reset.
 * The service key holds boot and SEE status. EL2 also gets a write-through log copy. */
#include "op8slpi.h"
#include "boot.h"
#include "common/qrtr_client.h"

#include <ntstrsafe.h>

DRIVER_INITIALIZE DriverEntry;

static HANDLE Worker;
volatile LONG Stop;
ULONG Stage, Err;
PDRIVER_OBJECT DrvObj;
PUNICODE_STRING ServiceKey;

VOID SaveValue(PCWSTR name, ULONG v)
{
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, ServiceKey->Buffer, name, REG_DWORD, &v, sizeof(v));
}

/* ---- log to C:\op8\op8slpi.log ---- */
static CHAR *Log;
static SIZE_T LogAt, LogCap = 512 * 1024;
/* The OP8H marker at base + 0x9000 holds 'OP8SLPI1', a byte count and up to 0x2ff0 log bytes. */
static volatile UCHAR *Mark;
static ULONG MarkUsed;

static VOID MarkerMap(VOID)
{
    UCHAR table[44] = {0};
    ULONG length = 0;
    UINT64 address;
    if (!NT_SUCCESS(ExGetSystemFirmwareTable('ACPI', 'H8PO', table, sizeof(table), &length)) ||
        length != sizeof(table) || table[0] != 'O' || table[1] != 'P' || table[2] != '8' || table[3] != 'H')
        return;
    RtlCopyMemory(&address, table + 36, sizeof(address));
    if (address < 0x80000000ULL || address > 0xffff0000ULL || (address & 4095))
        return;
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)address + 0x9000;
    volatile UCHAR *m = MmMapIoSpaceEx(pa, 0x3000, PAGE_READWRITE | PAGE_NOCACHE);
    if (!m)
        return;
    WRITE_REGISTER_ULONG64((volatile ULONG64 *)m, 0x3149504c5338504fULL);
    WRITE_REGISTER_ULONG64((volatile ULONG64 *)(m + 8), 0);
    Mark = m;
}

VOID LogPrint(PCSTR fmt, ...)
{
    va_list a;
    size_t left;
    if (!Log || LogAt >= LogCap - 1)
        return;
    SIZE_T from = LogAt;
    va_start(a, fmt);
    RtlStringCbVPrintfExA(Log + LogAt, LogCap - LogAt, NULL, &left, 0, fmt, a);
    va_end(a);
    LogAt = LogCap - left;
    if (Mark) {
        for (SIZE_T i = from; i < LogAt && MarkUsed < 0x3000 - 0x10; i++)
            WRITE_REGISTER_UCHAR(Mark + 0x10 + MarkUsed++, (UCHAR)Log[i]);
        WRITE_REGISTER_ULONG64((volatile ULONG64 *)(Mark + 8), MarkUsed);
        __asm__ volatile("dsb sy" ::: "memory");
    }
}

/* Preserve the EL2 log across a subsequent boot under the Qualcomm hypervisor. */
ULONG LogCopyEl2;

static VOID LogCopy(VOID)
{
    UNICODE_STRING n;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;
    if (!LogCopyEl2)
        return;
    RtlInitUnicodeString(&n, L"\\??\\C:\\op8\\op8slpi-el2.log");
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(
            &h, GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OVERWRITE_IF,
            FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_WRITE_THROUGH, NULL, 0))) {
        ZwWriteFile(h, NULL, NULL, NULL, &io, Log, (ULONG)LogAt, NULL, NULL);
        ZwClose(h);
    }
}

VOID LogFlush(VOID)
{
    UNICODE_STRING n;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;
    RtlInitUnicodeString(&n, L"\\??\\C:\\op8\\op8slpi.log");
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                                FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) {
        ZwWriteFile(h, NULL, NULL, NULL, &io, Log, (ULONG)LogAt, NULL, NULL);
        ZwClose(h);
    }
    LogCopy();
}

/* Request write-through for both files before critical SSC operations. */
VOID LogSync(VOID)
{
    UNICODE_STRING n;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;
    RtlInitUnicodeString(&n, L"\\??\\C:\\op8\\op8slpi.log");
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(
            &h, GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OVERWRITE_IF,
            FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_WRITE_THROUGH, NULL, 0))) {
        ZwWriteFile(h, NULL, NULL, NULL, &io, Log, (ULONG)LogAt, NULL, NULL);
        ZwClose(h);
    }
    LogCopy(); /* EL2 path only: C:\op8\op8slpi-el2.log (op8slpi.c) */
}

OP8_SEE_RECEIPT SeeReceipt;

static ULONG64 SeeUtc(VOID)
{
    LARGE_INTEGER utc;
    KeQuerySystemTimePrecise(&utc);
    return (ULONG64)utc.QuadPart;
}

VOID SaveSee(VOID)
{
    if (!SeeReceipt.Version)
        return;
    SeeReceipt.UpdatedUtc = SeeUtc();
    SeeReceipt.BootStage = Stage;
    SeeReceipt.Error = Err;
    if (Err)
        SeeReceipt.State = SeeFailed;
    (void)RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, ServiceKey->Buffer, L"QrtrSeeReceipt", REG_BINARY, &SeeReceipt,
                                sizeof(SeeReceipt));
}

OP8_REBIND_RECEIPT Rebind;
ULONG LastRebindRequest;

VOID SaveRebind(ULONG phase, NTSTATUS status)
{
    Rebind.Phase = phase;
    Rebind.Result = (ULONG)status;
    Rebind.UpdatedUtc = SeeUtc();
    (void)RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, ServiceKey->Buffer, L"QrtrRebindReceipt", REG_BINARY, &Rebind,
                                sizeof(Rebind));
    if (LastRebindRequest == Rebind.Nonce) {
        SaveValue(L"QrtrRebindStatus", (ULONG)status);
        SaveValue(L"QrtrRebindAck", Rebind.Nonce);
    }
}

/* Stage 21 releases op8qrtr's wait before the registry and log writes. */
VOID SetStage(ULONG s)
{
    Stage = s;
    if (s == 21 && QrToken)
        QrApi.slpi_ready(QrToken);
    SaveValue(L"Stage", s);
    SaveSee();
    LogPrint("[%6lu ms] stage %lu\n", ElapsedMs(), s);
    LogFlush();
}

VOID SetFailed(ULONG e)
{
    Err = e;
    SaveValue(L"Err", e);
    SaveSee();
    LogPrint("[%6lu ms] FAILED err %#lx\n", ElapsedMs(), e);
    LogFlush();
}

NTSYSAPI NTSTATUS NTAPI ZwWaitForSingleObject(HANDLE Handle, BOOLEAN Alertable, PLARGE_INTEGER Timeout);

static VOID WorkerThread(PVOID ctx)
{
    UNREFERENCED_PARAMETER(ctx);
    NTSTATUS status = QrConnect();
    if (!NT_SUCCESS(status)) {
        SaveValue(L"QrtrConnectStatus", (ULONG)status);
        SetFailed(0x71);
        LogFlush();
        PsTerminateSystemThread(status);
        return;
    }
    SaveValue(L"QrtrConnectStatus", 0);
    BootDsp();
    QrDisconnect();
    LogFlush();
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID Unload(PDRIVER_OBJECT d)
{
    UNREFERENCED_PARAMETER(d);
    InterlockedExchange(&Stop, 1);
    if (Worker) {
        ZwWaitForSingleObject(Worker, FALSE, NULL);
        ZwClose(Worker);
    }
    /* the SLPI, its votes and the mappings stay as they are until the next reset */
    Op8WdStop(&Wd);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    ULONG mode = 0, d0 = 0;
    RTL_QUERY_REGISTRY_TABLE q[2] = {0};
    /* the registry path DriverEntry gets is freed once it returns: the worker thread writes through a copy */
    static WCHAR keybuf[256];
    static UNICODE_STRING key;
    if (registry->Length >= sizeof(keybuf))
        return STATUS_NAME_TOO_LONG;
    RtlCopyMemory(keybuf, registry->Buffer, registry->Length);
    keybuf[registry->Length / 2] = 0;
    key.Buffer = keybuf;
    key.Length = registry->Length;
    key.MaximumLength = sizeof(keybuf);
    ServiceKey = &key;
    driver->DriverUnload = Unload;
    DrvObj = driver;
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT;
    q[0].Name = L"Mode";
    q[0].EntryContext = &mode;
    q[0].DefaultType = REG_DWORD;
    q[0].DefaultData = &d0;
    q[0].DefaultLength = sizeof(d0);
    RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, keybuf, q, NULL, NULL);
    if (mode != 6)
        return STATUS_INVALID_PARAMETER;
    Log = ExAllocatePool2(POOL_FLAG_NON_PAGED, LogCap, 'ipls');
    MarkerMap();
    SaveValue(L"Stage", 0);
    SaveValue(L"Err", 0);
    RtlZeroMemory(&SeeReceipt, sizeof(SeeReceipt));
    SeeReceipt.Version = 1;
    SeeReceipt.Bytes = sizeof(SeeReceipt);
    SeeReceipt.RunUtc = SeeUtc();
    SeeReceipt.Mode = mode;
    SaveSee();
    SaveValue(L"QrtrSeeGeneration", 0);
    LastRebindRequest = 0;
    SaveValue(L"QrtrRebindRequest", 0);
    Rebind.Version = 1;
    Rebind.Bytes = sizeof(Rebind);
    Rebind.RunUtc = SeeReceipt.RunUtc;
    SaveRebind(RebindIdle, STATUS_SUCCESS);

    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    return PsCreateSystemThread(&Worker, THREAD_ALL_ACCESS, &oa, NULL, NULL, WorkerThread, NULL);
}
