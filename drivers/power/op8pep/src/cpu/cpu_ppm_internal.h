/* SPDX-License-Identifier: MIT */
/* cpu_ppm_internal.h -- constants and types of cpu_ppm.c */
#pragma once

#define CPU_DOMAINS 3
#define CPU_ROWS    32

enum { CpuOff = 0, CpuObserve = 1 };

enum { CpuDevNone, CpuDevPrepared, CpuDevRegistered, CpuDevGone };

typedef struct {
    ULONG Index;
    volatile LONG State;
    POHANDLE KernelHandle;
    volatile LONG Started;
} OP8_CPU_DEV;
