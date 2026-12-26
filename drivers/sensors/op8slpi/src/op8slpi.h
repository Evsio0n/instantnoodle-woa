/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_slpi_boot.c). Modified 2026-12-02 to 2026-12-18; see
 * NOTICE.md and ../adsp/LICENSES/APSL-2.0.txt. */
/* Worker lifetime, service-key receipts and logging shared by boot and streaming. */
#pragma once
#include <ntddk.h>
#include "common/watchdog.h"

extern volatile LONG Stop;
extern ULONG Stage, Err, LogCopyEl2;
extern PDRIVER_OBJECT DrvObj;
extern PUNICODE_STRING ServiceKey;
extern OP8_WD Wd;

VOID SaveValue(PCWSTR name, ULONG v);
VOID LogPrint(PCSTR fmt, ...);
VOID LogFlush(VOID);
VOID LogSync(VOID);
VOID SetStage(ULONG s);
VOID SetFailed(ULONG e);

/* A single value identifies one driver run and one SEE client generation.
 * All receipt updates after DriverEntry run on the SLPI worker. *Utc fields are UTC FILETIME;
 * FirstAccelDspTicks is the sensor's own DSP timestamp. */
enum { SeeStarting, SeeBound, SeeAccelPublished, SeeWaiting, SeeStopped, SeeFailed };

typedef struct {
    ULONG Version, Bytes, Mode, BootStage, Error, State, Generation, LocalPort, Node, Port;
    ULONG64 RunUtc, UpdatedUtc, FirstAccelUtc, FirstAccelDspTicks, AccelPublishCount;
} OP8_SEE_RECEIPT;

C_ASSERT(sizeof(OP8_SEE_RECEIPT) == 80);

/* Request id is monotonic within RunUtc. One bounded binary value tracks a
 * submitted close through transport publication and the first accelerometer sample
 * acknowledged on the new binding (same epoch, port and endpoint). */
enum { RebindIdle, RebindRejected, RebindQueued, RebindPublished, RebindProven, RebindFailed };

typedef struct {
    ULONG Version, Bytes, Nonce, Phase, Result, FromEpoch, ToEpoch, OldLocal, NewLocal, Node, Port, Reserved;
    ULONG64 RunUtc, UpdatedUtc;
} OP8_REBIND_RECEIPT;

C_ASSERT(sizeof(OP8_REBIND_RECEIPT) == 64);

extern OP8_SEE_RECEIPT SeeReceipt;
extern OP8_REBIND_RECEIPT Rebind;
extern ULONG LastRebindRequest;
ULONG64 SeeUtc(VOID);
VOID SaveSee(VOID);
VOID SaveRebind(ULONG phase, NTSTATUS status);
