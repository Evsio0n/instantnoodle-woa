/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_adsp.c). Modified 2026-12-02 to 2026-12-24; see NOTICE.md
 * and LICENSE-APSL-2.0.txt. */
/*
 * Legacy IN2010 audio service. Only Mode 3 starts the worker. It attaches
 * to op8qrtr before booting the DSP and detaches when Boot returns.
 * Status goes to the service key, C:\op8\op8adsp.log and the OP8H marker.
 * Unload stops the worker but does not reset the DSP or release its votes.
 */
#include "op8adsp.h"
#include "adsp.h"
#include "sat.h"
#include "qrtr/windows.h"
#include "../qrtr/client.h"
#include <ntstrsafe.h>

DRIVER_INITIALIZE DriverEntry;

static HANDLE Worker;
volatile LONG Stop;
ULONG Stage, Err, Mode;

#define MARK_OFF  0xc000u
#define MARK_SIZE 0x3000u

PUNICODE_STRING ServiceKey;

VOID SaveValue(PCWSTR name, ULONG v)
{
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, ServiceKey->Buffer, name, REG_DWORD, &v, sizeof(v));
}

/* ---- log: C:\op8\op8adsp.log and the UEFI marker +0xC000 ---- */
static CHAR *Log;
static SIZE_T LogAt, LogCap = 512 * 1024;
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
    pa.QuadPart = (LONGLONG)address + MARK_OFF;
    volatile UCHAR *m = MmMapIoSpaceEx(pa, MARK_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (!m)
        return;
    /* only take the area when it is empty or ours (nobody else is known to use +0xC000..+0xF000) */
    ULONG64 head = READ_REGISTER_ULONG64((volatile ULONG64 *)m);
    if (head != 0 && head != 0x315053444138504fULL) {
        MmUnmapIoSpace((PVOID)m, MARK_SIZE);
        return;
    }
    WRITE_REGISTER_ULONG64((volatile ULONG64 *)m, 0x315053444138504fULL); /* 'OP8ADSP1' */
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
        for (SIZE_T i = from; i < LogAt && MarkUsed < MARK_SIZE - 0x10; i++)
            WRITE_REGISTER_UCHAR(Mark + 0x10 + MarkUsed++, (UCHAR)Log[i]);
        WRITE_REGISTER_ULONG64((volatile ULONG64 *)(Mark + 8), MarkUsed);
        __asm__ volatile("dsb sy" ::: "memory");
    }
}

/* Keep the EL2 log across a subsequent EL1 boot. */
ULONG LogCopyEl2;

static VOID LogCopy(VOID)
{
    UNICODE_STRING n;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;
    if (!LogCopyEl2)
        return;
    RtlInitUnicodeString(&n, L"\\??\\C:\\op8\\op8adsp-el2.log");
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
    RtlInitUnicodeString(&n, L"\\??\\C:\\op8\\op8adsp.log");
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                                FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) {
        ZwWriteFile(h, NULL, NULL, NULL, &io, Log, (ULONG)LogAt, NULL, NULL);
        ZwClose(h);
    }
    LogCopy();
}

VOID LogSync(VOID)
{
    /* Request write-through before touching LPASS in case a bus access hangs. */
    UNICODE_STRING n;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;
    RtlInitUnicodeString(&n, L"\\??\\C:\\op8\\op8adsp.log");
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(
            &h, GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OVERWRITE_IF,
            FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_WRITE_THROUGH, NULL, 0))) {
        ZwWriteFile(h, NULL, NULL, NULL, &io, Log, (ULONG)LogAt, NULL, NULL);
        ZwClose(h);
    }
    LogCopy();
}

VOID SetStage(ULONG s)
{
    Stage = s;
    SaveValue(L"Stage", s);
    LogPrint("[%6lu ms] stage %lu\n", ElapsedMs(), s);
    LogFlush();
}

VOID SetFailed(ULONG e)
{
    Err = e;
    SaveValue(L"Err", e);
    LogPrint("[%6lu ms] FAILED err %#lx\n", ElapsedMs(), e);
    LogFlush();
}

ULONG ReadReg(volatile UCHAR *base, ULONG off) { return READ_REGISTER_ULONG((volatile ULONG *)(base + off)); }

VOID WriteReg(volatile UCHAR *base, ULONG off, ULONG v)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(base + off), v);
    KeMemoryBarrier();
}

volatile UCHAR *MapRegisters(ULONGLONG phys, SIZE_T bytes)
{
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)phys;
    return (volatile UCHAR *)MmMapIoSpaceEx(pa, bytes, PAGE_READWRITE | PAGE_NOCACHE);
}

ULONG64 T0;

ULONG ElapsedMs(VOID) { return (ULONG)((KeQueryInterruptTime() - T0) / 10000); }

VOID Sleep(ULONG us)
{
    LARGE_INTEGER t;
    t.QuadPart = -(LONGLONG)us * 10;
    KeDelayExecutionThread(KernelMode, FALSE, &t);
}

BOOLEAN ReadAll(PCWSTR path, BLOB *b)
{
    UNICODE_STRING n;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;
    FILE_STANDARD_INFORMATION fi;
    b->data = NULL;
    b->size = 0;
    RtlInitUnicodeString(&n, path);
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                                 FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0)))
        return FALSE;
    if (NT_SUCCESS(ZwQueryInformationFile(h, &io, &fi, sizeof(fi), FileStandardInformation)) &&
        fi.EndOfFile.QuadPart > 0 && fi.EndOfFile.QuadPart <= (LONGLONG)ADSP_MEM_SIZE &&
        (b->data = ExAllocatePool2(POOL_FLAG_PAGED, (SIZE_T)fi.EndOfFile.QuadPart, 'psda')) != NULL) {
        b->size = (ULONG)fi.EndOfFile.QuadPart;
        if (!NT_SUCCESS(ZwReadFile(h, NULL, NULL, NULL, &io, b->data, b->size, NULL, NULL)) ||
            io.Information != b->size) {
            ExFreePool(b->data);
            b->data = NULL;
            b->size = 0;
        }
    }
    ZwClose(h);
    return b->data != NULL;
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
    SatDetach();
    QrEnd();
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
    /* Only the driver that armed the watchdog disables it. */
    Op8WdStop(&Wd);
    /* the ADSP, its votes and the mappings stay as they are until the next reset */
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    ULONG mode = 0, d0 = 0;
    RTL_QUERY_REGISTRY_TABLE q[2] = {0};
    static WCHAR keybuf[256];
    static UNICODE_STRING key; /* the path is freed once DriverEntry returns */
    if (registry->Length >= sizeof(keybuf))
        return STATUS_NAME_TOO_LONG;
    RtlCopyMemory(keybuf, registry->Buffer, registry->Length);
    keybuf[registry->Length / 2] = 0;
    key.Buffer = keybuf;
    key.Length = registry->Length;
    key.MaximumLength = sizeof(keybuf);
    ServiceKey = &key;
    DrvObj = driver;
    driver->DriverUnload = Unload;
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT;
    q[0].Name = L"Mode";
    q[0].EntryContext = &mode;
    q[0].DefaultType = REG_DWORD;
    q[0].DefaultData = &d0;
    q[0].DefaultLength = sizeof(d0);
    RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, keybuf, q, NULL, NULL);
    Log = ExAllocatePool2(POOL_FLAG_NON_PAGED, LogCap, 'psda');
    MarkerMap();
    SaveValue(L"Stage", 0);
    SaveValue(L"Err", 0);
    /* Disabled service configuration. Leave the driver loaded without a worker. */
    if (mode != 3) {
        LogPrint("op8adsp: Mode %lu does nothing (3 enables audio)\n", mode);
        LogFlush();
        return STATUS_SUCCESS;
    }
    Mode = mode;
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    return PsCreateSystemThread(&Worker, THREAD_ALL_ACCESS, &oa, NULL, NULL, WorkerThread, NULL);
}
