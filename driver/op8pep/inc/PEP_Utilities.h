/* SPDX-License-Identifier: MIT */
/* PEP_Utilities.h -- in-memory event log, saved as Status_Log */
#pragma once
#include "op8pep.h"

#define OP8LOG_ENTRIES 256
typedef struct _OP8LOG_ENTRY {
    ULONG64 Time; /* KeQueryInterruptTime */
    ULONG Code;   /* OP8EV_* */
    ULONG Status;
    ULONG64 A, B;
} OP8LOG_ENTRY;

typedef struct _OP8LOG {
    volatile LONG Next;
    OP8LOG_ENTRY Entry[OP8LOG_ENTRIES];
} OP8LOG;

extern OP8LOG g_Op8Log;
VOID Op8Log(ULONG Code, NTSTATUS Status, ULONG64 A, ULONG64 B);

/* Event numbers are stored in saved logs: append only. */
enum {
    OP8EV_DRIVER_ENTRY = 1,
    OP8EV_DEVICE_ADD,
    OP8EV_PEPH,       /* PEP0.PEPH was evaluated; A = bytes */
    OP8EV_PREPARE_HW, /* A = resource count at entry; A = 1 at exit */
    OP8EV_STND,       /* A = methods listed, B = devices found */
    OP8EV_STND_METHOD,
    OP8EV_STND_DEVICE,
    OP8EV_REGISTER,
    OP8EV_KERNEL_INFO, /* A = mask of callbacks PoFx did not fill in */
    OP8EV_DPM_PREPARE,
    OP8EV_DPM_REGISTER,
    OP8EV_DPM_OTHER,
    OP8EV_FEATURE, /* A = OwnDevices, B = EvaluateStnd */
    OP8EV_STATUS_SAVED,
    OP8EV_WD,             /* A = WdSkip reason (0 = joined), B = WDT_EN or the op8wd owner */
    OP8EV_GATE,           /* Status = evaluation of OP8A, A = its value, B = OwnDevices | 0x100 when OP8A is absent */
    OP8EV_DPM_ABANDON,    /* A = device index */
    OP8EV_DPM_UNREGISTER, /* A = device index */
    OP8EV_DPM_PERF_REGISTER, /* A = index << 32 | component, B = flags << 32 | set count */
    OP8EV_DPM_POWER_CONTROL, /* A = index << 32 | GUID Data1, B = in size << 32 | out size; Status = the answer */
    OP8EV_DPM_CRASHDUMP,     /* A = device index */
    OP8EV_SMMU_PROBE,        /* A = MMU0 links << 32 | MMU1 links */
    OP8EV_INTERFACE_WATCH,
    OP8EV_INTERFACE_ARRIVAL,
    OP8EV_INTERFACE_REMOVAL,
    OP8EV_INTERFACE_LIST,
    OP8EV_SMMC_PUBLISH,
    OP8EV_SMMC_QUERY,
    OP8EV_SMMC_REGISTER,
    OP8EV_PEP_ORDER, /* A = all links << 32 | active links, B = Op8FirstLinkState */
    OP8EV_OPEN_SEEN,
    OP8EV_SMMC_SEEN,
    OP8EV_BCM_SEEN,
    OP8EV_BCM_QUERY,
    OP8EV_BCM_COUNT,
    OP8EV_BCM_FILL,
    OP8EV_BCM_TRANSITION,
    OP8EV_PRIVATE_LINK,
    OP8EV_BCM_PUBLISH,
    OP8EV_EXT_SOURCE,  /* A = index << 56 | clock << 48 | corner << 32 | Hz,
                          B = 2D << 48 | N << 32 | M << 16 | divider << 8 | source; Status = the answer.
                          Bad buffer: A = index << 56 | 0xFFFF << 32, B = in size << 32 | out size */
    OP8EV_GMU_PREPARE, /* Status = record state, A = CBCR before << 32 | after, B = RCG CFG before << 32 | after */
    OP8EV_CPU_PPM,     /* Status = evaluation of OPPM, A = its value << 32 | table check, B = mode */
    OP8EV_ROT_PREPARE, /* Status = record state, A = rotator RCG CFG before << 32 | after, B = SF AXI CBCR likewise */
    OP8EV_RPMH         /* Status = record state, A = RSC check << 32 | vote result, B = corner sent */
};
