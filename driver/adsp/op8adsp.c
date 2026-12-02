/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 adaptation. Derived from instantnoodle-xnu hk_adsp.c.
 * Modified 2026-12-02 for board-bounded firmware, translated DMA and the synchronous endpoint contract.
 * See NOTICE.md and LICENSE-APSL-2.0.txt.
 */
#include <ntifs.h>
#include <ntstrsafe.h>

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

#define PAS_ADSP        1
#define HOST_ADSP       2
#define SMP2P_OURS      429
#define SMP2P_THEIRS    443
#define CRASH_ITEM      423
#define IPCC_AOP        0u
#define IPCC_LPASS      3u
#define SIG_GLINK       0u
#define SIG_SMP2P       2u

static PUNICODE_STRING ServiceKey;
static VOID Put(PCWSTR name, ULONG v)
{
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, ServiceKey->Buffer, name, REG_DWORD, &v, sizeof(v));
}

/* Only hardware status and structured kernel-debug diagnostics are emitted. */
#define Say(...) ((void)DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_TRACE_LEVEL, __VA_ARGS__))
#define LogFlush() ((void)0)
#include "audio_dma.h"
static KMUTEX EndpointLock;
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
static ULONG S32(ULONG off) { return (!(off & 3) && off <= SMEM_SIZE - 4) ? Rd(Smem, off) : ~0u; }
static USHORT S16(ULONG off) { return (USHORT)(S32(off & ~3u) >> ((off & 2) * 8)); }
static VOID SW(ULONG off, ULONG v) { if (!(off & 3) && off <= SMEM_SIZE - 4) Wr(Smem, off, v); }
static ULONG PartFind(USHORT a, USHORT b, ULONG *size)
{
    ULONG toc = SMEM_SIZE - 0x1000;
    if (S32(toc) != 0x434f5424) return 0;   /* "$TOC" */
    ULONG n = S32(toc + 8);
    for (ULONG i = 0; i < n && i < 64; i++) {
        ULONG e = toc + 32 + 48 * i, off = S32(e), sz = S32(e + 4);
        USHORT h0 = S16(e + 12), h1 = S16(e + 14);
        if ((off & 3) || sz < 64 || off > toc || sz > toc - off) continue;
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
        if (pd > sz || ph > p + freeU - e - 16 || sz > p + freeU - e - 16 - ph) break;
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
        if (canary != 0xa5a5 || pd > sz || ph > p + freeU - e - 16 || sz > p + freeU - e - 16 - ph) break;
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

/* Called after the sole hardware worker exits. These are CPU mappings, distinct
   from common buffers which the DSP may access until shutdown is confirmed. */
static VOID ReleaseMapping(volatile UCHAR **slot, SIZE_T bytes)
{
    if (*slot) { MmUnmapIoSpace((PVOID)*slot, bytes); *slot = NULL; }
}

static VOID ReleaseDeviceMemory(VOID)
{
    MBLOCK *const blocks[] = { &MTx, &MVa, &MSwr, &MLpi, &MSlew, &MRst };
    for (ULONG i = 0; i < RTL_NUMBER_OF(blocks); ++i)
        ReleaseMapping(&blocks[i]->base, blocks[i]->size);
    ReleaseMapping(&Tlmm, 0x5000);
    ReleaseMapping(&Se, 0x4000);
    ReleaseMapping(&TlmmS, PAGE_SIZE * (PIN_RESET34 + 1));
    ReleaseMapping(&TlmmN, PAGE_SIZE * (PIN_RESET35 + 1));
    ReleaseMapping(&Gcc, 0x60000);
    ReleaseMapping(&Smem, SMEM_SIZE);
    ReleaseMapping(&Mutex, 0x1000);
    ReleaseMapping(&Rsc, 0x10000);
    ReleaseMapping(&Ipcc, 0x1000);
    ReleaseMapping(&Aoss, 0x1000);
    if (Cnt) { ExFreePool(Cnt); Cnt = NULL; CntSize = 0; }
}
