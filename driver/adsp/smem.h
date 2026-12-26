/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_adsp.c). Modified 2026-12-02 to 2026-12-18; see NOTICE.md and LICENSE-APSL-2.0.txt. */
/* APSS to ADSP SMEM offsets, SMP2P state and IPCC signalling. */
#pragma once

#include <ntddk.h>

#define SMEM_SIZE       0x00200000u
#define HOST_ADSP       2
#define SMP2P_THEIRS    443
#define CRASH_ITEM      423
#define IPCC_LPASS      3u
#define SIG_SMP2P       2u

extern volatile UCHAR *Smem, *Mutex, *Ipcc;
extern ULONG Part, PartSize, Theirs;
extern BOOLEAN Agreed;
ULONG ReadSmem32(ULONG off);
USHORT ReadSmem16(ULONG off);
VOID WriteSmem32(ULONG off, ULONG v);
ULONG PartFind(USHORT a, USHORT b, ULONG *size);
VOID PartList(ULONG p, ULONG size, PCSTR what);
ULONG ItemFind(ULONG p, ULONG size, USHORT want, ULONG *bytes);
BOOLEAN ItemMake(USHORT item, ULONG bytes);
VOID IpccSend(ULONG client, ULONG sig);
ULONG EntryValue(ULONG at, PCSTR name);
VOID ShowSmp2p(ULONG at, PCSTR who);
BOOLEAN Smp2pPublish(VOID);
VOID Smp2pListen(VOID);
VOID CrashReason(VOID);
