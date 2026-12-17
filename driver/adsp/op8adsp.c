/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_adsp.c). Modified 2026-12-02 to 2026-12-11; see NOTICE.md and LICENSE-APSL-2.0.txt. */
/* op8adsp.sys -- OnePlus 8 (IN2010) audio DSP (ADSP / LPASS Q6) on Windows.

   A legacy (non-PnP) kernel driver started over SSH (sc start op8adsp), built from op8slpi's proven pieces:
     Mode 1: start the ADSP once and wait for READY (SMP2P "slave-kernel" bit 1), then watch it for a minute.
     Mode 2: Mode 1, then GLINK on the "lpass" edge: open the "apr_audio_svc" channel and do the first APR exchange
             (AVCS_CMD_ADSP_EVENT_GET_STATE until the ADSP says ready, then AVCS_CMD_GET_FWK_VERSION).
   Sequence (Linux qcom_q6v5_pas + OnePlus kona DT): firmware C:\op8\adsp\adsp.mdt + bNN (OnePlus' own image,
   relocatable, 0x2500000) -> RPMh LCX/LMX max on DRV2 TCS 2 (op8slpi's AMC path) -> PAS 1 init_image (mdt) ->
   mem_setup(0x91B00000, 0x2500000) -> copy -> our SMP2P item 429 (master-kernel) -> auth_and_reset -> ADSP's item 443
   READY. No AOP "load_state" message (it crashed Windows for the SLPI; LoadState stays 0 by default). IPCC client 3
   (LPASS), signal 0 GLINK, 2 SMP2P; receive interrupts stay off, everything is polled from SMEM.
   Logs: C:\op8\op8adsp.log and the UEFI marker (ACPI 'OP8H' +36) +0xC000 'OP8ADSP1' (0x3000 bytes, survives 900E).
   Registry (REG_DWORD, service key): Stage, Err, AdspInRam, AdspState, AprState, AprResponses, FwkMajor, FwkMinor,
   FwkServices.
   12-11 (iteration 35): when the ACPI table QHE2 says our firmware owns EL2 (no Qualcomm hypervisor),
   the driver itself does the hypervisor's post-authentication ADSP start after a successful auth_and_reset
   (adsp.inc El2Start); values QheCurrentEl, El2Path and El2* (adsp.inc header).
   At EL1 the sequence is unchanged.
   12-11 (iteration 36, EL2 only): that start now arms the APSS watchdog first and keeps it petted from a thread for at
   most 12 minutes (adsp.inc WdStart / WdLoop, beat log C:\op8\op8adsp-wd.log), and is not done without the firmware's
   SMMU entry for the ADSP's stream 0x1800. At EL1 the watchdog is never touched. On the EL2 path the log is also kept
   in C:\op8\op8adsp-el2.log (LogCopy), which the next EL1 boot does not overwrite.
   12-11 (iteration 37, EL2 only; plan "SMMU routes, one owner per layer"): the audio DMA stream 0x1801
   is routed by the firmware (Mu Op8Pkg Op8El2Dxe StreamRoutes.c, generated from the phone's device tree); at EL2
   stream.inc RouteAudio only checks that route with the shared read-only helper ../common/op8route.h and writes no
   SMMU register (new REG_DWORD AudioRouteWhy, 0 = route present). A ring start that fails now flushes the log
   (ring.inc). At EL1 RouteAudio is unchanged.
   12-11 (iteration 38, EL2 only): the APSS watchdog code is shared with op8slpi (../common/op8wd.h, adsp.inc WdStart);
   when op8slpi released the SLPI first and armed it, op8adsp joins it (pets it, leaves it on). Nothing else changes. */
#include <ntddk.h>
#include <ntstrsafe.h>
#include "../common/op8route.h"   /* iteration 37: Op8RouteEl2Verify (stream.inc RouteAudioEl2), EL2 only */
#include "../common/op8wd.h"      /* iteration 38: Op8WdStart / Op8WdStop (adsp.inc WdStart, Unload), EL2 only */
#ifdef OP8_QRTR_EDGE
#include "../qrtr/client.h"
#endif

#define ADSP_MEM        0x91B00000ULL
#define ADSP_MEM_SIZE   0x02500000ULL
#define AOSS_PHYS       0x0c300000ULL
#define SMEM_PHYS       0x80900000ULL
#define SMEM_SIZE       0x00200000u
#define CMDDB_PHYS      0x80860000ULL
#define CMDDB_SIZE      0x00020000u
#define RSC_PHYS        0x18220000ULL
#define IPCC_PHYS       0x00408000ULL
#define MUTEX_PHYS      0x01f43000ULL
#define SMMU_PHYS       0x15000000ULL

#define PAS_ADSP        1
#define HOST_ADSP       2
#define SMP2P_OURS      429
#define SMP2P_THEIRS    443
#define CRASH_ITEM      423
#define IPCC_AOP        0u
#define IPCC_LPASS      3u
#define SIG_GLINK       0u
#define SIG_SMP2P       2u
#define MARK_OFF        0xc000u
#define MARK_SIZE       0x3000u

static PUNICODE_STRING ServiceKey;
static VOID Put(PCWSTR name, ULONG v)
{
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, ServiceKey->Buffer, name, REG_DWORD, &v, sizeof(v));
}

/* ---- log: C:\op8\op8adsp.log and the UEFI marker +0xC000 ---- */
static CHAR *Log; static SIZE_T LogAt, LogCap = 512 * 1024;
static volatile UCHAR *Mark; static ULONG MarkUsed;
static VOID MarkerMap(VOID)
{
    UCHAR table[44] = {0}; ULONG length = 0; UINT64 address;
    if (!NT_SUCCESS(ExGetSystemFirmwareTable('ACPI', 'H8PO', table, sizeof(table), &length)) || length != sizeof(table) ||
        table[0] != 'O' || table[1] != 'P' || table[2] != '8' || table[3] != 'H') return;
    RtlCopyMemory(&address, table + 36, sizeof(address));
    if (address < 0x80000000ULL || address > 0xffff0000ULL || (address & 4095)) return;
    PHYSICAL_ADDRESS pa; pa.QuadPart = (LONGLONG)address + MARK_OFF;
    volatile UCHAR *m = MmMapIoSpaceEx(pa, MARK_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (!m) return;
    /* only take the area when it is empty or ours (nobody else is known to use +0xC000..+0xF000) */
    ULONG64 head = READ_REGISTER_ULONG64((volatile ULONG64 *)m);
    if (head != 0 && head != 0x315053444138504fULL) { MmUnmapIoSpace((PVOID)m, MARK_SIZE); return; }
    WRITE_REGISTER_ULONG64((volatile ULONG64 *)m, 0x315053444138504fULL);   /* 'OP8ADSP1' */
    WRITE_REGISTER_ULONG64((volatile ULONG64 *)(m + 8), 0);
    Mark = m;
}
static VOID Say(PCSTR fmt, ...)
{
    va_list a; size_t left;
    if (!Log || LogAt >= LogCap - 1) return;
    SIZE_T from = LogAt;
    va_start(a, fmt);
    RtlStringCbVPrintfExA(Log + LogAt, LogCap - LogAt, NULL, &left, 0, fmt, a);
    va_end(a);
    LogAt = LogCap - left;
    if (Mark) {
        for (SIZE_T i = from; i < LogAt && MarkUsed < MARK_SIZE - 0x10; i++) WRITE_REGISTER_UCHAR(Mark + 0x10 + MarkUsed++, (UCHAR)Log[i]);
        WRITE_REGISTER_ULONG64((volatile ULONG64 *)(Mark + 8), MarkUsed);
        __asm__ volatile("dsb sy" ::: "memory");
    }
}
/* iteration 36 (12-11), EL2 path only: every flush of the log also goes, written through, to C:\op8\op8adsp-el2.log,
   which the EL1 path never writes. After an EL2 run ends in a watchdog bite or a hang, the next (daily, EL1) boot
   starts op8adsp again and overwrites C:\op8\op8adsp.log; the EL2 run's log stays in the copy. LogCopyEl2 is set by
   adsp.inc Boot() from El2Path, so at EL1 nothing here runs. */
static ULONG LogCopyEl2;
static VOID LogCopy(VOID)
{
    UNICODE_STRING n; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h;
    if (!LogCopyEl2) return;
    RtlInitUnicodeString(&n, L"\\??\\C:\\op8\\op8adsp-el2.log");
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                                FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_WRITE_THROUGH, NULL, 0))) {
        ZwWriteFile(h, NULL, NULL, NULL, &io, Log, (ULONG)LogAt, NULL, NULL);
        ZwClose(h);
    }
}
static VOID LogFlush(VOID)
{
    UNICODE_STRING n; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h;
    RtlInitUnicodeString(&n, L"\\??\\C:\\op8\\op8adsp.log");
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                                FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) {
        ZwWriteFile(h, NULL, NULL, NULL, &io, Log, (ULONG)LogAt, NULL, NULL);
        ZwClose(h);
    }
    LogCopy();
}

static ULONG Rd(volatile UCHAR *base, ULONG off) { return READ_REGISTER_ULONG((volatile ULONG *)(base + off)); }
static VOID Wr(volatile UCHAR *base, ULONG off, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(base + off), v); KeMemoryBarrier(); }
static volatile UCHAR *Map(ULONGLONG phys, SIZE_T bytes)
{
    PHYSICAL_ADDRESS pa; pa.QuadPart = (LONGLONG)phys;
    return (volatile UCHAR *)MmMapIoSpaceEx(pa, bytes, PAGE_READONLY | PAGE_NOCACHE);
}
static volatile UCHAR *MapRw(ULONGLONG phys, SIZE_T bytes)
{
    PHYSICAL_ADDRESS pa; pa.QuadPart = (LONGLONG)phys;
    return (volatile UCHAR *)MmMapIoSpaceEx(pa, bytes, PAGE_READWRITE | PAGE_NOCACHE);
}
static BOOLEAN InRam(ULONGLONG phys, ULONGLONG bytes)
{
    PPHYSICAL_MEMORY_RANGE r = MmGetPhysicalMemoryRanges();
    BOOLEAN hit = FALSE;
    if (!r) return TRUE;
    for (ULONG i = 0; r[i].BaseAddress.QuadPart || r[i].NumberOfBytes.QuadPart; i++) {
        ULONGLONG b = (ULONGLONG)r[i].BaseAddress.QuadPart, n = (ULONGLONG)r[i].NumberOfBytes.QuadPart;
        if (b < phys + bytes && phys < b + n) hit = TRUE;
    }
    ExFreePool(r);
    return hit;
}

static ULONG64 T0;
static ULONG Ms(VOID) { return (ULONG)((KeQueryInterruptTime() - T0) / 10000); }
static VOID Sleep(ULONG us) { LARGE_INTEGER t; t.QuadPart = -(LONGLONG)us * 10; KeDelayExecutionThread(KernelMode, FALSE, &t); }

/* ---- SMEM (qcom/smem.c layout, version 12) ---- */
static volatile UCHAR *Smem;
static ULONG S32(ULONG off) { return Rd(Smem, off); }
static USHORT S16(ULONG off) { return (USHORT)(Rd(Smem, off & ~3u) >> ((off & 2) * 8)); }
static VOID SW(ULONG off, ULONG v) { Wr(Smem, off, v); }
static ULONG PartFind(USHORT a, USHORT b, ULONG *size)
{
    ULONG toc = SMEM_SIZE - 0x1000;
    if (S32(toc) != 0x434f5424) return 0;   /* "$TOC" */
    ULONG n = S32(toc + 8);
    for (ULONG i = 0; i < n && i < 64; i++) {
        ULONG e = toc + 32 + 48 * i, off = S32(e), sz = S32(e + 4);
        USHORT h0 = S16(e + 12), h1 = S16(e + 14);
        if ((h0 == a && h1 == b) || (h0 == b && h1 == a)) { *size = sz; return off; }
    }
    return 0;
}
static VOID PartList(ULONG p, ULONG size, PCSTR what)
{
    ULONG freeU = S32(p + 12), freeC = S32(p + 16);
    Say("partition %s at %#lx: magic %08lx hosts %u/%u size %#lx free_uncached %#lx free_cached %#lx\n", what, p, S32(p),
        S16(p + 4), S16(p + 6), S32(p + 8), freeU, freeC);
    if (S32(p) != 0x54525024 || freeU > size) return;
    for (ULONG e = p + 32, k = 0; e + 16 <= p + freeU && k < 200; k++) {
        USHORT canary = S16(e), item = S16(e + 2);
        ULONG sz = S32(e + 4); USHORT pd = S16(e + 8), ph = S16(e + 10);
        if (canary != 0xa5a5) { Say("  uncached entry at %#lx: bad canary %04x\n", e, canary); break; }
        Say("  item %4u: %#7lx bytes at %#lx\n", item, sz - pd, e + 16 + ph);
        e += 16 + ph + sz;
    }
}
static ULONG ItemFind(ULONG p, ULONG size, USHORT want, ULONG *bytes)
{
    ULONG freeU = S32(p + 12);
    if (S32(p) != 0x54525024 || freeU > size) return 0;
    for (ULONG e = p + 32, k = 0; e + 16 <= p + freeU && k < 400; k++) {
        USHORT canary = S16(e), item = S16(e + 2);
        ULONG sz = S32(e + 4); USHORT pd = S16(e + 8), ph = S16(e + 10);
        if (canary != 0xa5a5) break;
        if (item == want) { *bytes = sz - pd; return e + 16 + ph; }
        e += 16 + ph + sz;
    }
    return 0;
}
static VOID ShowSmp2p(ULONG at, PCSTR who)
{
    Say("  SMP2P %s at %#lx: magic %08lx version %#lx local/remote %u/%u total/valid %u/%u flags %#lx\n", who, at,
        S32(at), S32(at + 4), S16(at + 8), S16(at + 10), S16(at + 12), S16(at + 14), S32(at + 16));
    for (ULONG i = 0; i < S16(at + 14) && i < 16; i++) {
        CHAR name[17] = {0};
        for (ULONG c = 0; c < 16; c++) name[c] = (CHAR)(Rd(Smem, (at + 20 + 20 * i + c) & ~3u) >> (((at + 20 + 20 * i + c) & 3) * 8));
        Say("    %-16s = %#lx\n", name, S32(at + 36 + 20 * i));
    }
}

/* ---- cmd-db ---- */
static ULONG ArcLv[16];
static ULONG CmdDbAddr(volatile UCHAR *db, PCSTR name, ULONG *levels)
{
    UCHAR h[144];
    for (ULONG i = 0; i < 144; i += 4) *(ULONG *)(h + i) = Rd(db, i);
    if (h[4] != 0xdb || h[5] != 0x30 || h[6] != 3 || h[7] != 12) return 0;
    for (ULONG s = 0; s < 8; s++) {
        UCHAR *sh = h + 8 + s * 16;
        ULONG id = sh[0] | sh[1] << 8, ho = sh[2] | sh[3] << 8, d = sh[4] | sh[5] << 8, n = sh[6] | sh[7] << 8;
        if (!id) continue;
        for (ULONG i = 0; i < n && i < 512; i++) {
            ULONG e = 144 + ho + i * 24; CHAR nm[9] = {0}; ULONG w0 = Rd(db, e), w1 = Rd(db, e + 4);
            RtlCopyMemory(nm, &w0, 4); RtlCopyMemory(nm + 4, &w1, 4);
            ULONG k = 0; while (name[k] && nm[k] == name[k]) k++;
            if (name[k] || nm[k]) continue;
            ULONG addr = Rd(db, e + 16), lo = Rd(db, e + 20);
            ULONG len = lo & 0xffff, off = lo >> 16;
            if (levels) {
                *levels = 0;
                for (ULONG j = 0; j < len / 2 && j < 16; j++) {
                    ULONG at = 144 + d + off + j * 2, v = Rd(db, at & ~3u) >> ((at & 2) * 8) & 0xffff;
                    ArcLv[j] = v;
                    if (v) *levels = j + 1;
                }
            }
            return addr;
        }
    }
    return 0;
}

#include "adsp.inc"
#include "amp.inc"
#include "aprlink.inc"
#include "stream.inc"
#include "guard.inc"
#include "ring.inc"
#include "mic.inc"
