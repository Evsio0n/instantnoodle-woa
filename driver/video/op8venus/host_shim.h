/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
/* Just enough of the NT kernel surface for the shared (HFI + session) part of op8vd4.c to compile on the Mac when
   test_sim.c builds it with -DVD4_HOST. Registers, time and registry writes are provided by test_sim.c (a mock
   Venus firmware on virtual time). Nothing here is used by the real driver build. */
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

typedef uint32_t ULONG;
typedef uint64_t ULONG64;
typedef int32_t LONG;
typedef int64_t LONGLONG;
typedef uint16_t USHORT;
typedef uint8_t UCHAR;
typedef UCHAR *PUCHAR;
typedef uint8_t BOOLEAN;
typedef int32_t NTSTATUS;
typedef void VOID;
typedef void *PVOID;
typedef void *HANDLE;
typedef void *PMDL;
typedef uintptr_t ULONG_PTR;
typedef size_t SIZE_T;
typedef const wchar_t *PCWSTR;
typedef union { struct { uint32_t LowPart; int32_t HighPart; } u; LONGLONG QuadPart; } LARGE_INTEGER;
typedef struct {
    USHORT Size, Version;
    PVOID Context;
    void (*InterfaceReference)(PVOID);
    void (*InterfaceDereference)(PVOID);
} INTERFACE;

#define TRUE 1
#define FALSE 0
#define NTAPI
#define KernelMode 0
#define NT_SUCCESS(s) (((NTSTATUS)(s)) >= 0)
#define STATUS_SUCCESS ((NTSTATUS)0)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BBu)
#define STATUS_UNSUCCESSFUL ((NTSTATUS)0xC0000001u)
#define STATUS_DATA_ERROR ((NTSTATUS)0xC000003Eu)
#define STATUS_NO_DATA_DETECTED ((NTSTATUS)0x80000022u)
#define STATUS_INSUFFICIENT_RESOURCES ((NTSTATUS)0xC000009Au)
#define REG_BINARY 3
#define REG_DWORD 4
#define REG_QWORD 11
#define POOL_FLAG_NON_PAGED 0x40
#define C_ASSERT(e) _Static_assert(e, #e)
#define RtlZeroMemory(d, n) memset((void *)(d), 0, (n))
#define RtlFillMemory(d, n, v) memset((void *)(d), (v), (n))
#define RtlCopyMemory(d, s, n) memcpy((d), (s), (n))
#define ExAllocatePool2(flags, n, tag) calloc(1, (n))
#define ExFreePool(p) free(p)

ULONG64 KeQueryInterruptTimePrecise(ULONG64 *qpc);
NTSTATUS KeDelayExecutionThread(int mode, BOOLEAN alertable, LARGE_INTEGER *delay);
NTSTATUS ZwFlushKey(HANDLE key);
NTSTATUS WriteValue(PCWSTR name, ULONG type, const VOID *data, ULONG bytes);
ULONG READ_REGISTER_ULONG(volatile ULONG *reg);
void WRITE_REGISTER_ULONG(volatile ULONG *reg, ULONG value);
