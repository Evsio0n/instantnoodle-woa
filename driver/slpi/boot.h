/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_slpi_boot.c). Modified 2026-12-02 to 2026-12-18; see NOTICE.md and ../adsp/LICENSE-APSL-2.0.txt. */
/* Boot, shared memory and TrustZone calls for the IN2010 sensor DSP. */
#pragma once
#include <ntddk.h>

#define SLPI_MEM        0x90600000ULL
#define SLPI_MEM_SIZE   0x01500000ULL
#define SMEM_SIZE       0x00200000u
#define SMMU_PHYS       0x15000000ULL
#define PAS_SLPI        12
#define IPCC_SLPI       4u
#define SIG_GLINK       0u
#define QHE2_EL2        0x8u      /* QHE2 +32 = CurrentEL as read by the firmware: 0x8 EL2, 0x4 EL1 (Qhe2.c) */
#define SDSP_SID        0x541u

typedef struct { UINT64 a0, a1, a2, a3; } SCM_RES;
typedef struct { PUCHAR data; ULONG size; } BLOB;

extern BLOB Mdt;
extern ULONG El2Path;
extern volatile UCHAR *Mutex;
extern ULONG Part, PartSize, Theirs;

VOID BootDsp(VOID);
ULONG ElapsedMs(VOID);
VOID Sleep(ULONG us);
BOOLEAN ReadAll(PCWSTR path, BLOB *b);
ULONG ReadReg(volatile UCHAR *base, ULONG off);
VOID WriteReg(volatile UCHAR *base, ULONG off, ULONG v);
volatile UCHAR *MapMemory(ULONGLONG phys, SIZE_T bytes);
volatile UCHAR *MapRw(ULONGLONG phys, SIZE_T bytes);

ULONG ReadSmem32(ULONG off);
USHORT ReadSmem16(ULONG off);
VOID WriteSmem32(ULONG off, ULONG v);
ULONG PartFind(USHORT a, USHORT b, ULONG *size);
ULONG ItemFind(ULONG p, ULONG size, USHORT want, ULONG *bytes);
ULONG EntryValue(ULONG at, PCSTR name);
VOID Smp2pListen(VOID);
VOID IpccSend(ULONG client, ULONG sig);

SCM_RES ScmCall(UINT32 svc, UINT32 cmd, UINT64 arginfo, UINT64 a0, UINT64 a1, UINT64 a2);
SCM_RES PasCall(ULONG cmd, UINT64 arginfo, UINT64 a0, UINT64 a1, UINT64 a2, PCSTR what);
ULONG QheCurrentEl(VOID);
VOID El2BootAddress(VOID);
BOOLEAN El2Start(VOID);
BOOLEAN RouteSdsp(VOID);

BOOLEAN AlsPrepare(VOID);
BOOLEAN AlsBoard(VOID);
VOID AttachAls(VOID);
