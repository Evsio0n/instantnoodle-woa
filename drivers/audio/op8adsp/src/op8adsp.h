/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_adsp.c). Modified 2026-12-02 to 2026-12-18; see NOTICE.md
 * and LICENSES/APSL-2.0.txt. */
/* Worker lifetime, service-key status, logs and board access helpers. */
#pragma once

#include <ntddk.h>

#define ADSP_MEM_SIZE 0x02500000ULL
#define SMMU_PHYS     0x15000000ULL

extern PUNICODE_STRING ServiceKey;
extern volatile LONG Stop;
extern ULONG Mode, Stage, Err, LogCopyEl2;
extern ULONG64 T0;
VOID SaveValue(PCWSTR name, ULONG v);
VOID LogPrint(PCSTR fmt, ...);
VOID LogFlush(VOID);
VOID LogSync(VOID);
VOID SetStage(ULONG s);
VOID SetFailed(ULONG e);
ULONG ElapsedMs(VOID);
VOID Sleep(ULONG us);

ULONG ReadReg(volatile UCHAR *base, ULONG off);
VOID WriteReg(volatile UCHAR *base, ULONG off, ULONG v);
volatile UCHAR *MapRegisters(ULONGLONG phys, SIZE_T bytes);

typedef struct {
    PUCHAR data;
    ULONG size;
} BLOB;

BOOLEAN ReadAll(PCWSTR path, BLOB *b);
