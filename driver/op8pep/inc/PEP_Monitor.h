/* SPDX-License-Identifier: MIT */
/* PEP_Monitor.h -- thread that saves the status and watches device interfaces */
#pragma once
#include "op8pep.h"

#define OP8_SMMU_MAX       48
#define OP8_SMMU_NOT_TRIED 0x7FFFFFFF
typedef struct _OP8_SMMU_PROBE {
    ULONG Ms;           /* KeQueryInterruptTime / 10000 */
    LONG ListStatus[2]; /* IoGetDeviceInterfaces for MMU0, MMU1 (enabled interfaces only) */
    ULONG Links[2];     /* symbolic links returned */
    LONG OpenStatus[2]; /* always OP8_SMMU_NOT_TRIED: the links are listed, not opened */
} OP8_SMMU_PROBE;

typedef struct _OP8_SMMU_PROBES {
    volatile LONG Count;
    OP8_SMMU_PROBE Probe[OP8_SMMU_MAX];
    WCHAR Link[2][96]; /* first symbolic link seen per SMMU */
} OP8_SMMU_PROBES;

extern OP8_SMMU_PROBES g_Op8Smmu;
VOID Op8ProbeSmmu(VOID);
KSTART_ROUTINE Op8MonitorThread;
