/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
/* Host types and hooks for the HFI and session modules. test_sim.c supplies
   virtual time, register access, cache range checks and request callbacks. */
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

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
typedef void *PMDL;
typedef uintptr_t ULONG_PTR;
typedef size_t SIZE_T;

typedef union {
    struct {
        uint32_t LowPart;
        int32_t HighPart;
    } u;

    LONGLONG QuadPart;
} LARGE_INTEGER;

typedef struct {
    USHORT Size, Version;
    PVOID Context;
    void (*InterfaceReference)(PVOID);
    void (*InterfaceDereference)(PVOID);
} INTERFACE;

#define TRUE                    1
#define FALSE                   0
#define KernelMode              0
#define STATUS_SUCCESS          ((NTSTATUS)0)
#define STATUS_UNSUCCESSFUL     ((NTSTATUS)0xC0000001u)
#define STATUS_DATA_ERROR       ((NTSTATUS)0xC000003Eu)
#define STATUS_NO_DATA_DETECTED ((NTSTATUS)0x80000022u)
#define C_ASSERT(e)             _Static_assert(e, #e)
#define RtlZeroMemory(d, n)     memset((void *)(d), 0, (n))
#define RtlCopyMemory(d, s, n)  memcpy((d), (s), (n))

ULONG64 KeQueryInterruptTimePrecise(ULONG64 *qpc);
NTSTATUS KeDelayExecutionThread(int mode, BOOLEAN alertable, LARGE_INTEGER *delay);
ULONG READ_REGISTER_ULONG(volatile ULONG *reg);
void WRITE_REGISTER_ULONG(volatile ULONG *reg, ULONG value);
