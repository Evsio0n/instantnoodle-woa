/* SPDX-License-Identifier: MIT */
/* The part of ntddk.h that volbus.c needs, on a simulated arbiter (test_volbus.c). */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef uint8_t UCHAR, BOOLEAN;
typedef uint16_t USHORT;
typedef uint32_t ULONG;
typedef int32_t LONG, NTSTATUS;
typedef uint64_t ULONGLONG;
typedef int64_t LONGLONG;
typedef size_t SIZE_T;
typedef void VOID, *PVOID;

typedef union {
    LONGLONG QuadPart;
} PHYSICAL_ADDRESS;

typedef struct {
    int held;
} FAST_MUTEX;

#define TRUE                              1
#define FALSE                             0
#define PAGE_READWRITE                    4u
#define PAGE_NOCACHE                      0x200u
#define STATUS_SUCCESS                    0
#define STATUS_NOT_FOUND                  ((NTSTATUS)0xc0000225)
#define STATUS_DEVICE_CONFIGURATION_ERROR ((NTSTATUS)0xc0000182)
PVOID MmMapIoSpaceEx(PHYSICAL_ADDRESS a, SIZE_T n, ULONG f);
VOID MmUnmapIoSpace(PVOID p, SIZE_T n);
ULONG READ_REGISTER_ULONG(volatile ULONG *r);
VOID WRITE_REGISTER_ULONG(volatile ULONG *r, ULONG v);
VOID KeStallExecutionProcessor(ULONG us);
VOID ExAcquireFastMutex(FAST_MUTEX *m);
VOID ExReleaseFastMutex(FAST_MUTEX *m);
