/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_slpi_boot.c). Modified 2026-12-02 to 2026-12-15; see NOTICE.md and ../adsp/LICENSE-APSL-2.0.txt. */
/* op8slpi.sys -- OnePlus 8 (IN2010) sensor DSP (SLPI) on Windows, stage 0: a read-only survey.

   A legacy (non-PnP) kernel driver started over SSH (sc start op8slpi). Before anything boots the SLPI from Windows,
   look at everything that sequence would share with the running system (the XNU branch's hk_slpi_boot.c sequence):
     - the SLPI load region 0x90600000 + 0x1500000 (pil_slpi_region) must not be Windows RAM;
     - AOP's QMP mailbox (AOSS MSGRAM 0x0c300000): is the APSS link already open (qcpep), is our box empty;
     - SMEM 0x80900000 (+0x200000): partition APSS<->SLPI (hosts 0/3), its items (430/481 SMP2P, 478..480 GLINK),
       global items 130 (OEM board words) and 424 (crash reason); TCSR mutex 3 (0x01f43000) owner;
     - cmd-db 0x80860000: the lcx.lvl / lmx.lvl / xo.lvl RPMh addresses;
     - the APSS RSC DRV2 (0x18220000): which TCS qcpep uses (control/status/enable, the commands' addresses);
     - IPCC (0x00408000): the pending signal.
   Nothing is written. The report goes to C:\op8\op8slpi.log, a few values also to the service key (REG_DWORD):
     Stage, Err, SlpiInRam (1 = the load region overlaps Windows RAM), QmpOpen, QmpBoxBytes, SlpiPartition,
     SlpiRan (481 present), LcxAddr, LmxAddr, XoAddr.
   DriverEntry returns success and the driver stays loaded until sc stop.
   12-11 (iteration 38, EL2 only): when the ACPI table QHE2 says our firmware owns EL2 (no Qualcomm
   hypervisor), the start modes do the hypervisor's post-authentication SLPI start themselves after TrustZone's
   auth_and_reset returned 0 (el2.inc El2Start, iter34 S1-S27 with TZ restore_sec_cfg), with the APSS watchdog shared
   with op8adsp (../common/op8wd.h) and the firmware's SMMU routes only checked (../common/op8route.h; route.inc
   RouteSdsp). On that path the log is also copied, written through, to C:\op8\op8slpi-el2.log (LogCopy), which the
   next EL1 boot does not overwrite. At EL1 nothing changes. */
#include <ntddk.h>
#include <ntstrsafe.h>
#include "../common/op8route.h"   /* iteration 38: Op8RouteEl2Verify (el2.inc El2SlpiRoutes, route.inc RouteSdspEl2), EL2 only */
#include "../common/op8wd.h"      /* iteration 38: Op8WdStart / Op8WdStop (el2.inc WdStart, boot.inc Unload), EL2 only */
#ifdef OP8_QRTR_EDGE
#include "../qrtr/client.h"
#endif

#define SLPI_MEM        0x90600000ULL
#define SLPI_MEM_SIZE   0x01500000ULL
#define AOSS_PHYS       0x0c300000ULL
#define SMEM_PHYS       0x80900000ULL
#define SMEM_SIZE       0x00200000u
#define CMDDB_PHYS      0x80860000ULL
#define CMDDB_SIZE      0x00020000u
#define RSC_PHYS        0x18220000ULL
#define IPCC_PHYS       0x00408000ULL
#define MUTEX_PHYS      0x01f43000ULL
#define SMMU_PHYS       0x15000000ULL

static PUNICODE_STRING ServiceKey;
static VOID Put(PCWSTR name, ULONG v)
{
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, ServiceKey->Buffer, name, REG_DWORD, &v, sizeof(v));
}

/* ---- log to C:\op8\op8slpi.log ---- */
static CHAR *Log; static SIZE_T LogAt, LogCap = 512 * 1024;
/* The same text also goes to the UEFI marker (ACPI 'OP8H' +36) +0x9000: 'OP8SLPI1', byte count, text from +0x10,
   0x3000 bytes in all. That RAM survives the 900E reset and the capture saves it as STK_OP8SLPI.txt. */
static volatile UCHAR *Mark; static ULONG MarkUsed;
static VOID MarkerMap(VOID)
{
    UCHAR table[44] = {0}; ULONG length = 0; UINT64 address;
    if (!NT_SUCCESS(ExGetSystemFirmwareTable('ACPI', 'H8PO', table, sizeof(table), &length)) || length != sizeof(table) ||
        table[0] != 'O' || table[1] != 'P' || table[2] != '8' || table[3] != 'H') return;
    RtlCopyMemory(&address, table + 36, sizeof(address));
    if (address < 0x80000000ULL || address > 0xffff0000ULL || (address & 4095)) return;
    PHYSICAL_ADDRESS pa; pa.QuadPart = (LONGLONG)address + 0x9000;
    volatile UCHAR *m = MmMapIoSpaceEx(pa, 0x3000, PAGE_READWRITE | PAGE_NOCACHE);
    if (!m) return;
    WRITE_REGISTER_ULONG64((volatile ULONG64 *)m, 0x3149504c5338504fULL);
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
        for (SIZE_T i = from; i < LogAt && MarkUsed < 0x3000 - 0x10; i++) WRITE_REGISTER_UCHAR(Mark + 0x10 + MarkUsed++, (UCHAR)Log[i]);
        WRITE_REGISTER_ULONG64((volatile ULONG64 *)(Mark + 8), MarkUsed);
        __asm__ volatile("dsb sy" ::: "memory");
    }
}
/* iteration 38 (EL2 path only, as op8adsp's iteration-36 LogCopy): the same text also in C:\op8\op8slpi-el2.log,
   written through. After an EL2 run the phone goes back to the daily (EL1) system, whose op8qrtr starts op8slpi again
   and overwrites C:\op8\op8slpi.log; the EL2 run's log stays in the copy. LogCopyEl2 is set by boot.inc Boot from
   the QHE2 table (el2.inc QheCurrentEl); at EL1 it stays 0 and LogCopy does nothing. */
static ULONG LogCopyEl2;
static VOID LogCopy(VOID)
{
    UNICODE_STRING n; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h;
    if (!LogCopyEl2) return;
    RtlInitUnicodeString(&n, L"\\??\\C:\\op8\\op8slpi-el2.log");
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
    RtlInitUnicodeString(&n, L"\\??\\C:\\op8\\op8slpi.log");
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                                FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) {
        ZwWriteFile(h, NULL, NULL, NULL, &io, Log, (ULONG)LogAt, NULL, NULL);
        ZwClose(h);
    }
    LogCopy();   /* iteration 38: EL2 path only */
}

static ULONG Rd(volatile UCHAR *base, ULONG off) { return READ_REGISTER_ULONG((volatile ULONG *)(base + off)); }
static volatile UCHAR *Map(ULONGLONG phys, SIZE_T bytes)
{
    PHYSICAL_ADDRESS pa; pa.QuadPart = (LONGLONG)phys;
    return (volatile UCHAR *)MmMapIoSpaceEx(pa, bytes, PAGE_READONLY | PAGE_NOCACHE);
}

/* Does [phys, phys+bytes) overlap memory Windows manages? */
static BOOLEAN InRam(ULONGLONG phys, ULONGLONG bytes, BOOLEAN show)
{
    PPHYSICAL_MEMORY_RANGE r = MmGetPhysicalMemoryRanges();
    BOOLEAN hit = FALSE;
    if (!r) return TRUE;   /* unknown: treat as RAM, touch nothing */
    for (ULONG i = 0; r[i].BaseAddress.QuadPart || r[i].NumberOfBytes.QuadPart; i++) {
        ULONGLONG b = (ULONGLONG)r[i].BaseAddress.QuadPart, n = (ULONGLONG)r[i].NumberOfBytes.QuadPart;
        if (show) Say("  ram %2lu: %010llx..%010llx\n", i, b, b + n);
        if (b < phys + bytes && phys < b + n) hit = TRUE;
    }
    ExFreePool(r);
    return hit;
}

/* ---- SMEM (qcom/smem.c layout, version 12) ---- */
static volatile UCHAR *Smem;
static ULONG S32(ULONG off) { return Rd(Smem, off); }
static USHORT S16(ULONG off) { return (USHORT)(Rd(Smem, off & ~3u) >> ((off & 2) * 8)); }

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
    if (S32(p) != 0x54525024 || freeU > size) return;   /* "$PRT" */
    for (ULONG e = p + 32, k = 0; e + 16 <= p + freeU && k < 200; k++) {
        USHORT canary = S16(e), item = S16(e + 2);
        ULONG sz = S32(e + 4); USHORT pd = S16(e + 8), ph = S16(e + 10);
        if (canary != 0xa5a5) { Say("  uncached entry at %#lx: bad canary %04x\n", e, canary); break; }
        Say("  item %4u: %#7lx bytes at %#lx\n", item, sz - pd, e + 16 + ph);
        e += 16 + ph + sz;
    }
    ULONG cached = 0;   /* cached entries grow down from the end: header every 64 bytes (cacheline), data below it */
    for (ULONG e = p + size - 64; e > p + freeC && cached < 200; cached++) {
        USHORT canary = S16(e), item = S16(e + 2); ULONG sz = S32(e + 4);
        if (canary != 0xa5a5) { Say("  cached entry at %#lx: bad canary %04x\n", e, canary); break; }
        Say("  cached item %4u: %#lx bytes\n", item, sz);
        if (sz + 64 > e - p) break;
        e -= sz + 64;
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
static ULONG ArcLv[16];   /* the level table of the last CmdDbAddr(levels) lookup */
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
                    Say("    %s level %lu = %lu\n", name, j, v);
                    ArcLv[j] = v;
                    if (v) *levels = j + 1;
                }
            }
            return addr;
        }
    }
    return 0;
}

static VOID Survey(VOID)
{
    ULONG stage = 0, err = 0;
    Say("op8slpi survey\n");

    /* 1. Windows RAM vs the regions this would touch */
    BOOLEAN slpiRam = InRam(SLPI_MEM, SLPI_MEM_SIZE, TRUE);
    BOOLEAN smemRam = InRam(SMEM_PHYS, SMEM_SIZE, FALSE), dbRam = InRam(CMDDB_PHYS, CMDDB_SIZE, FALSE);
    Say("SLPI region %llx+%llx in Windows RAM: %u; SMEM: %u; cmd-db: %u\n", SLPI_MEM, SLPI_MEM_SIZE, slpiRam, smemRam, dbRam);
    Put(L"SlpiInRam", slpiRam);
    stage = 1;

    /* 2. AOP QMP mailbox */
    volatile UCHAR *aoss = Map(AOSS_PHYS, 0x1000);
    if (aoss) {
        static const PCSTR nm[] = { "magic", "version", "features", "their_link", "their_link_ack", "their_ch",
            "their_ch_ack", "their_box_size", "their_box", "our_link", "our_link_ack", "our_ch", "our_ch_ack",
            "our_box_size", "our_box" };
        for (ULONG i = 0; i < 15; i++) Say("qmp %-15s %08lx\n", nm[i], Rd(aoss, 4 * i));
        ULONG box = Rd(aoss, 0x38), open = Rd(aoss, 0x24) == 0xffff && Rd(aoss, 0x28) == 0xffff &&
                                           Rd(aoss, 0x2c) == 0xffff && Rd(aoss, 0x14) == 0xffff;
        Put(L"QmpOpen", open);
        if (box >= 0x3c && box < 0x1000) {
            ULONG n = Rd(aoss, box);
            Put(L"QmpBoxBytes", n);
            Say("qmp our box at %#lx holds %lu bytes:", box, n);
            for (ULONG i = 0; i < 16; i++) Say(" %08lx", Rd(aoss, box + 4 + 4 * i));
            Say("\n");
        }
        MmUnmapIoSpace((PVOID)aoss, 0x1000);
    } else err = 2;
    stage = 2;

    /* 3. SMEM */
    if (!smemRam && (Smem = Map(SMEM_PHYS, SMEM_SIZE)) != NULL) {
        ULONG size = 0, p = PartFind(0, 3, &size), gsize = 0, g = PartFind(0xfffe, 0xfffe, &gsize);
        Put(L"SlpiPartition", p);
        if (p) {
            PartList(p, size, "APSS<->SLPI");
            ULONG b = 0, at;
            if ((at = ItemFind(p, size, 430, &b)) != 0) ShowSmp2p(at, "ours (430)"); else Say("  item 430 (our SMP2P) absent\n");
            if ((at = ItemFind(p, size, 481, &b)) != 0) ShowSmp2p(at, "SLPI's (481)"); else Say("  item 481 (SLPI SMP2P) absent\n");
            Put(L"SlpiRan", ItemFind(p, size, 481, &b) != 0);
        }
        if (g) {
            ULONG b = 0, at;
            Say("global partition at %#lx size %#lx\n", g, gsize);
            if ((at = ItemFind(g, gsize, 130, &b)) != 0) {
                Say("  item 130: %#lx bytes at %#lx; first words:", b, at);
                for (ULONG i = 0; i < 24; i++) Say(" %08lx", S32(at + 4 * i));
                Say("\n");
            } else Say("  item 130 absent\n");
            if ((at = ItemFind(g, gsize, 424, &b)) != 0) {
                CHAR t[81] = {0};
                for (ULONG i = 0; i < 80 && i < b; i++) t[i] = (CHAR)(Rd(Smem, (at + i) & ~3u) >> (((at + i) & 3) * 8));
                Say("  item 424 (%lu bytes): \"%s\"\n", b, t);
            } else Say("  item 424 absent\n");
        } else Say("no global partition found\n");
        MmUnmapIoSpace((PVOID)Smem, SMEM_SIZE);
    } else { Say("SMEM not mapped\n"); err = err ? err : 3; }
    stage = 3;

    volatile UCHAR *mx = Map(MUTEX_PHYS, 0x1000);
    if (mx) { Say("TCSR mutex 3 owner %#lx\n", Rd(mx, 0)); MmUnmapIoSpace((PVOID)mx, 0x1000); }

    /* 4. cmd-db */
    volatile UCHAR *db = dbRam ? NULL : Map(CMDDB_PHYS, CMDDB_SIZE);
    if (db) {
        ULONG lv = 0, a;
        a = CmdDbAddr(db, "lcx.lvl", &lv); Put(L"LcxAddr", a); Say("cmd-db lcx.lvl %#lx (%lu levels)\n", a, lv);
        a = CmdDbAddr(db, "lmx.lvl", &lv); Put(L"LmxAddr", a); Say("cmd-db lmx.lvl %#lx (%lu levels)\n", a, lv);
        a = CmdDbAddr(db, "xo.lvl", NULL); Put(L"XoAddr", a); Say("cmd-db xo.lvl %#lx\n", a);
        MmUnmapIoSpace((PVOID)db, CMDDB_SIZE);
    }
    stage = 4;

    /* 5. RSC DRV2 */
    volatile UCHAR *rsc = Map(RSC_PHYS, 0x10000);
    if (rsc) {
        ULONG cfg = Rd(rsc, 0xc);
        Say("rsc drv2: id/ver %08lx solver %08lx prnt_chld %08lx; tcs irq enable %08lx status %08lx\n",
            Rd(rsc, 0), Rd(rsc, 4), cfg, Rd(rsc, 0xd00), Rd(rsc, 0xd04));
        ULONG ntcs = cfg >> 12 & 0x3f;   /* DRV_NUM_TCS for drv 2 (6 bits per DRV) */
        Say("rsc drv2: %lu TCS, %lu commands each\n", ntcs, cfg >> 27 & 0x1f);
        for (ULONG t = 0; t < ntcs && t < 12; t++) {
            ULONG b = 0xd00 + 0x2a0 * t;
            if (b + 0x2a0 > 0x10000) break;
            ULONG en = Rd(rsc, b + 0x1c);
            Say("  tcs %2lu: wait %08lx control %08lx status %08lx enable %04lx:", t, Rd(rsc, b + 0x10), Rd(rsc, b + 0x14),
                Rd(rsc, b + 0x18), en);
            for (ULONG c = 0; c < 16; c++) {
                ULONG ca = Rd(rsc, b + 0x34 + 20 * c), cd = Rd(rsc, b + 0x38 + 20 * c);
                if (ca || (en >> c & 1)) Say(" [%lu %05lx=%lx%s]", c, ca, cd, (en >> c & 1) ? "" : " off");
            }
            Say("\n");
        }
        MmUnmapIoSpace((PVOID)rsc, 0x10000);
    }
    stage = 5;

    /* 6. IPCC */
    volatile UCHAR *ip = Map(IPCC_PHYS, 0x1000);
    if (ip) {
        Say("ipcc: 0x00 %08lx 0x04 %08lx 0x08 %08lx recv_id %08lx\n", Rd(ip, 0), Rd(ip, 4), Rd(ip, 8), Rd(ip, 0x10));
        MmUnmapIoSpace((PVOID)ip, 0x1000);
    }
    stage = 6;

    Put(L"SurveyStage", stage); Put(L"SurveyErr", err);
}

#include "boot.inc"
#include "route.inc"
#include "glink.inc"
#include "als.inc"
