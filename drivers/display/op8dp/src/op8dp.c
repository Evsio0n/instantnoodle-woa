/* SPDX-License-Identifier: MIT */
/* op8dp.c -- driver entry, registry, log. Service values: Tell 1 = the display driver hears of the display (0: the
   display is only read); written by the driver: Err, DpActive, Hpd, Aux (dp_hw.h dp_aux_result), Lanes, Rate,
   EdidGood, Width, Height. */
#include "op8dp.h"
#include "keeper.h"

ULONG T0;
static UNICODE_STRING Key;
static CHAR Log[16384];
static SIZE_T At;
static BOOLEAN Fresh = TRUE;

ULONG NowMs(VOID) { return (ULONG)(KeQueryInterruptTime() / 10000); }

VOID SaveValue(PCWSTR name, ULONG value)
{
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, Key.Buffer, name, REG_DWORD, &value, sizeof(value));
}

ULONG ReadValue(PCWSTR name, ULONG otherwise)
{
    ULONG value = otherwise, none = otherwise;
    RTL_QUERY_REGISTRY_TABLE q[2];
    RtlZeroMemory(q, sizeof(q));
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    q[0].Name = (PWSTR)name;
    q[0].EntryContext = &value;
    q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD;
    q[0].DefaultData = &none;
    q[0].DefaultLength = sizeof(none);
    RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, Key.Buffer, q, NULL, NULL);
    return value;
}

VOID LogPrint(PCSTR format, ...)
{
    va_list a;
    size_t left = sizeof(Log) - At;
    va_start(a, format);
    RtlStringCbVPrintfExA(Log + At, sizeof(Log) - At, NULL, &left, 0, format, a);
    va_end(a);
    At = sizeof(Log) - left;
}

VOID LogFlush(VOID)
{
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;
    if (!At)
        return;
    RtlInitUnicodeString(&name, L"\\??\\C:\\op8\\op8dp.log");
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                                FILE_SHARE_READ, Fresh ? FILE_OVERWRITE_IF : FILE_OPEN_IF,
                                FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_WRITE_THROUGH, NULL,
                                0))) {
        ZwWriteFile(h, NULL, NULL, NULL, &io, Log, (ULONG)At, NULL, NULL);
        ZwClose(h);
        Fresh = FALSE;
    }
    At = 0;
}

volatile UCHAR *MapRegisters(ULONGLONG physical, SIZE_T bytes)
{
    PHYSICAL_ADDRESS a;
    a.QuadPart = (LONGLONG)physical;
    return MmMapIoSpaceEx(a, bytes, PAGE_READWRITE | PAGE_NOCACHE);
}

ULONG ReadReg(volatile UCHAR *base, ULONG offset) { return READ_REGISTER_ULONG((volatile ULONG *)(base + offset)); }

VOID WriteReg(volatile UCHAR *base, ULONG offset, ULONG value)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(base + offset), value);
    __asm__ volatile("dsb sy" ::: "memory");
}

static VOID Unload(PDRIVER_OBJECT driver)
{
    UNREFERENCED_PARAMETER(driver);
    KeeperStop();
    ExFreePoolWithTag(Key.Buffer, 'pd8o');
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
    NTSTATUS s;
    Key.Buffer = ExAllocatePool2(POOL_FLAG_NON_PAGED, path->Length + sizeof(WCHAR), 'pd8o');
    if (!Key.Buffer)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlCopyMemory(Key.Buffer, path->Buffer, path->Length);
    Key.Length = path->Length;
    Key.MaximumLength = path->Length + sizeof(WCHAR);
    T0 = NowMs();
    s = KeeperStart();
    if (!NT_SUCCESS(s)) {
        SaveValue(L"Err", (ULONG)s);
        LogFlush();
        ExFreePoolWithTag(Key.Buffer, 'pd8o');
        return s;
    }
    driver->DriverUnload = Unload;
    return STATUS_SUCCESS;
}
