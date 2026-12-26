/* SPDX-License-Identifier: MIT */
/* Acpi_DeviceData.h -- PEP0.STND and the 12 GPU0 component methods (Acpi_DeviceData.c, Acpi_GpuStates.c) */
#pragma once
#include "op8pep.h"
#include "Acpi_Object.h"

#define OP8_MAX_STND 64
typedef struct _OP8_STND_DEVICE {
    ULONG Method;     /* name of the method that was evaluated */
    ULONG Components; /* number of COMPONENT packages */
    WCHAR Path[48];   /* "\_SB.GPU0" */
} OP8_STND_DEVICE;

typedef struct _OP8_STND {
    ULONG Listed;    /* entries STND returned */
    ULONG Evaluated; /* methods that returned something */
    ULONG Devices;
    OP8_STND_DEVICE Device[OP8_MAX_STND];
} OP8_STND;

extern OP8_STND g_Op8Stnd;
NTSTATUS Op8ReadStnd(_In_ WDFDEVICE Device);

/* Bit n = the definition of GPU0 component n is the expected one; bit 31 = the STND list itself is not. */
#define OP8_GPU_SCHEMA_VALID 0xfffu
extern volatile LONG g_Op8GpuSchema;

#define OP8_PSTATE_NONE     4095u /* "no state", the value qcpep uses */
#define OP8_GPU_PSTATE_SETS 8
typedef struct _OP8_GPU_PSTATE_SET {
    USHORT States;  /* number of PSTATE entries, numbered 0..States-1 */
    USHORT Init;    /* INIT_PSTATE or OP8_PSTATE_NONE */
    USHORT Prepare; /* PREPARE_PSTATE if it needs no ACPI action, else OP8_PSTATE_NONE */
    USHORT Reserved;
} OP8_GPU_PSTATE_SET;

typedef struct _OP8_GPU_PSTATE {
    ULONG Sets;
    OP8_GPU_PSTATE_SET Set[OP8_GPU_PSTATE_SETS];
} OP8_GPU_PSTATE;

extern OP8_GPU_PSTATE g_Op8GpuPstate[12];
extern volatile LONG g_Op8GpuPstateReady; /* 1 once all 12 components were recorded */
ULONG GpuIndex(ULONG method);
BOOLEAN GpuDefinition(ULONG index, OP8_ARGS top);
BOOLEAN GpuPstateRecord(ULONG index, OP8_ARGS top, OP8_GPU_PSTATE *out);
