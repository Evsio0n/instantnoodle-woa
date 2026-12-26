/* SPDX-License-Identifier: MIT */
/* PEP_CpuPpm_internal.h -- constants and types of PEP_CpuPpm.c */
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
