/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_slpi_boot.c). Modified 2026-12-02 to 2026-12-18; see NOTICE.md and ../adsp/LICENSE-APSL-2.0.txt. */
/* Cold boot only. Read C:\op8\slpi\slpi.mdt and slpi.bNN, vote on DRV2 TCS 2,
 * load PAS image 12 and wait for SMP2P READY before starting the sensor service.
 * No AOP load_state message or IPCC receive enable. Poll the pending signals.
 * TrustZone authenticates on both paths. At EL1 QHEE handles the release. */
#include "op8slpi.h"
#include "boot.h"

#include <ntstrsafe.h>

#define AOSS_PHYS  0x0c300000ULL
#define SMEM_PHYS  0x80900000ULL
#define CMDDB_PHYS 0x80860000ULL
#define CMDDB_SIZE 0x00020000u
#define RSC_PHYS   0x18220000ULL
#define IPCC_PHYS  0x00408000ULL
#define MUTEX_PHYS 0x01f43000ULL
#define SIG_SMP2P  2u

static volatile UCHAR *Aoss, *Ipcc, *Rsc;
volatile UCHAR *Mutex;
ULONG El2Path;
static ULONG64 T0;

ULONG ReadReg(volatile UCHAR *base, ULONG off) { return READ_REGISTER_ULONG((volatile ULONG *)(base + off)); }

volatile UCHAR *MapMemory(ULONGLONG phys, SIZE_T bytes)
{
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)phys;
    return (volatile UCHAR *)MmMapIoSpaceEx(pa, bytes, PAGE_READONLY | PAGE_NOCACHE);
}

VOID WriteReg(volatile UCHAR *base, ULONG off, ULONG v)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(base + off), v);
    KeMemoryBarrier();
}

volatile UCHAR *MapRw(ULONGLONG phys, SIZE_T bytes)
{
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)phys;
    return (volatile UCHAR *)MmMapIoSpaceEx(pa, bytes, PAGE_READWRITE | PAGE_NOCACHE);
}

ULONG ElapsedMs(VOID) { return (ULONG)((KeQueryInterruptTime() - T0) / 10000); }

VOID Sleep(ULONG us)
{
    LARGE_INTEGER t;
    t.QuadPart = -(LONGLONG)us * 10;
    KeDelayExecutionThread(KernelMode, FALSE, &t);
}

VOID IpccSend(ULONG client, ULONG sig) { WriteReg(Ipcc, 0x0c, client << 16 | sig); }

/* Does [phys, phys+bytes) overlap memory Windows manages? */
static BOOLEAN InRam(ULONGLONG phys, ULONGLONG bytes)
{
    PPHYSICAL_MEMORY_RANGE r = MmGetPhysicalMemoryRanges();
    BOOLEAN hit = FALSE;
    if (!r)
        return TRUE; /* unknown: treat as RAM, touch nothing */
    for (ULONG i = 0; r[i].BaseAddress.QuadPart || r[i].NumberOfBytes.QuadPart; i++) {
        ULONGLONG b = (ULONGLONG)r[i].BaseAddress.QuadPart, n = (ULONGLONG)r[i].NumberOfBytes.QuadPart;
        if (b < phys + bytes && phys < b + n)
            hit = TRUE;
    }
    ExFreePool(r);
    return hit;
}

/* ---- SMEM (qcom/smem.c layout, version 12) ---- */
static volatile UCHAR *Smem;

ULONG ReadSmem32(ULONG off) { return ReadReg(Smem, off); }

USHORT ReadSmem16(ULONG off) { return (USHORT)(ReadReg(Smem, off & ~3u) >> ((off & 2) * 8)); }

VOID WriteSmem32(ULONG off, ULONG v) { WriteReg(Smem, off, v); }

ULONG PartFind(USHORT a, USHORT b, ULONG *size)
{
    ULONG toc = SMEM_SIZE - 0x1000;
    if (ReadSmem32(toc) != 0x434f5424)
        return 0; /* "$TOC" */
    ULONG n = ReadSmem32(toc + 8);
    for (ULONG i = 0; i < n && i < 64; i++) {
        ULONG e = toc + 32 + 48 * i, off = ReadSmem32(e), sz = ReadSmem32(e + 4);
        USHORT h0 = ReadSmem16(e + 12), h1 = ReadSmem16(e + 14);
        if ((h0 == a && h1 == b) || (h0 == b && h1 == a)) {
            *size = sz;
            return off;
        }
    }
    return 0;
}

static VOID PartList(ULONG p, ULONG size, PCSTR what)
{
    ULONG freeU = ReadSmem32(p + 12), freeC = ReadSmem32(p + 16);
    LogPrint("partition %s at %#lx: magic %08lx hosts %u/%u size %#lx free_uncached %#lx free_cached %#lx\n", what, p,
             ReadSmem32(p), ReadSmem16(p + 4), ReadSmem16(p + 6), ReadSmem32(p + 8), freeU, freeC);
    if (ReadSmem32(p) != 0x54525024 || freeU > size)
        return; /* "$PRT" */
    for (ULONG e = p + 32, k = 0; e + 16 <= p + freeU && k < 200; k++) {
        USHORT canary = ReadSmem16(e), item = ReadSmem16(e + 2);
        ULONG sz = ReadSmem32(e + 4);
        USHORT pd = ReadSmem16(e + 8), ph = ReadSmem16(e + 10);
        if (canary != 0xa5a5) {
            LogPrint("  uncached entry at %#lx: bad canary %04x\n", e, canary);
            break;
        }
        LogPrint("  item %4u: %#7lx bytes at %#lx\n", item, sz - pd, e + 16 + ph);
        e += 16 + ph + sz;
    }
    ULONG cached =
        0; /* cached entries grow down from the end: each takes a 64-byte header (cacheline) plus its data below it */
    for (ULONG e = p + size - 64; e > p + freeC && cached < 200; cached++) {
        USHORT canary = ReadSmem16(e), item = ReadSmem16(e + 2);
        ULONG sz = ReadSmem32(e + 4);
        if (canary != 0xa5a5) {
            LogPrint("  cached entry at %#lx: bad canary %04x\n", e, canary);
            break;
        }
        LogPrint("  cached item %4u: %#lx bytes\n", item, sz);
        if (sz + 64 > e - p)
            break;
        e -= sz + 64;
    }
}

ULONG ItemFind(ULONG p, ULONG size, USHORT want, ULONG *bytes)
{
    ULONG freeU = ReadSmem32(p + 12);
    if (ReadSmem32(p) != 0x54525024 || freeU > size)
        return 0;
    for (ULONG e = p + 32, k = 0; e + 16 <= p + freeU && k < 400; k++) {
        USHORT canary = ReadSmem16(e), item = ReadSmem16(e + 2);
        ULONG sz = ReadSmem32(e + 4);
        USHORT pd = ReadSmem16(e + 8), ph = ReadSmem16(e + 10);
        if (canary != 0xa5a5)
            break;
        if (item == want) {
            *bytes = sz - pd;
            return e + 16 + ph;
        }
        e += 16 + ph + sz;
    }
    return 0;
}

static VOID ShowSmp2p(ULONG at, PCSTR who)
{
    LogPrint("  SMP2P %s at %#lx: magic %08lx version %#lx local/remote %u/%u total/valid %u/%u flags %#lx\n", who, at,
             ReadSmem32(at), ReadSmem32(at + 4), ReadSmem16(at + 8), ReadSmem16(at + 10), ReadSmem16(at + 12),
             ReadSmem16(at + 14), ReadSmem32(at + 16));
    for (ULONG i = 0; i < ReadSmem16(at + 14) && i < 16; i++) {
        CHAR name[17] = {0};
        for (ULONG c = 0; c < 16; c++)
            name[c] = (CHAR)(ReadReg(Smem, (at + 20 + 20 * i + c) & ~3u) >> (((at + 20 + 20 * i + c) & 3) * 8));
        LogPrint("    %-16s = %#lx\n", name, ReadSmem32(at + 36 + 20 * i));
    }
}

/* ---- cmd-db ---- */
static ULONG ArcLv[16]; /* the level table of the last CmdDbAddr(levels) lookup */

static ULONG CmdDbAddr(volatile UCHAR *db, PCSTR name, ULONG *levels)
{
    UCHAR h[144];
    for (ULONG i = 0; i < 144; i += 4)
        *(ULONG *)(h + i) = ReadReg(db, i);
    if (h[4] != 0xdb || h[5] != 0x30 || h[6] != 3 || h[7] != 12)
        return 0;
    for (ULONG s = 0; s < 8; s++) {
        UCHAR *sh = h + 8 + s * 16;
        ULONG id = sh[0] | sh[1] << 8, ho = sh[2] | sh[3] << 8, d = sh[4] | sh[5] << 8, n = sh[6] | sh[7] << 8;
        if (!id)
            continue;
        for (ULONG i = 0; i < n && i < 512; i++) {
            ULONG e = 144 + ho + i * 24;
            CHAR nm[9] = {0};
            ULONG w0 = ReadReg(db, e), w1 = ReadReg(db, e + 4);
            RtlCopyMemory(nm, &w0, 4);
            RtlCopyMemory(nm + 4, &w1, 4);
            ULONG k = 0;
            while (name[k] && nm[k] == name[k])
                k++;
            if (name[k] || nm[k])
                continue;
            ULONG addr = ReadReg(db, e + 16), lo = ReadReg(db, e + 20);
            ULONG len = lo & 0xffff, off = lo >> 16;
            *levels = 0;
            for (ULONG j = 0; j < len / 2 && j < 16; j++) {
                ULONG at = 144 + d + off + j * 2, v = ReadReg(db, at & ~3u) >> ((at & 2) * 8) & 0xffff;
                LogPrint("    %s level %lu = %lu\n", name, j, v);
                ArcLv[j] = v;
                if (v)
                    *levels = j + 1;
            }
            return addr;
        }
    }
    return 0;
}

/* ---- SCM (op8pil's calling sequence, qcom_scm-smc.c) ---- */
static __declspec(noinline) SCM_RES ScmRaw(UINT64 x0, UINT64 x1, UINT64 x2, UINT64 x3, UINT64 x4, UINT64 *x6io)
{
    register UINT64 r0 __asm__("x0") = x0;
    register UINT64 r1 __asm__("x1") = x1;
    register UINT64 r2 __asm__("x2") = x2;
    register UINT64 r3 __asm__("x3") = x3;
    register UINT64 r4 __asm__("x4") = x4;
    register UINT64 r5 __asm__("x5") = 0;
    register UINT64 r6 __asm__("x6") = *x6io;
    register UINT64 r7 __asm__("x7") = 0;
    __asm__ volatile("smc #0"
                     : "+r"(r0), "+r"(r1), "+r"(r2), "+r"(r3), "+r"(r4), "+r"(r5), "+r"(r6), "+r"(r7)
                     :
                     : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    *x6io = r6;
    SCM_RES r = {r0, r1, r2, r3};
    return r;
}

SCM_RES ScmCall(UINT32 svc, UINT32 cmd, UINT64 arginfo, UINT64 a0, UINT64 a1, UINT64 a2)
{
    const UINT64 fn = 0x42000000ULL | ((UINT64)(svc & 0xff) << 8) | (cmd & 0xff);
    SCM_RES r;
    for (ULONG busy = 0;; ++busy) {
        UINT64 id = fn, x6 = 0;
        for (ULONG spins = 0;; ++spins) {
            r = ScmRaw(id, arginfo, a0, a1, a2, &x6);
            if (r.a0 != 1 || spins > 100000)
                break; /* QCOM_SCM_INTERRUPTED: resume with x0 = 1 and TZ's x6 */
            id = 1;
        }
        if ((INT64)r.a0 != -12 || busy >= 20)
            break; /* QCOM_SCM_V2_EBUSY */
        LARGE_INTEGER delay;
        delay.QuadPart = -30 * 10000LL;
        KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }
    return r;
}

SCM_RES PasCall(ULONG cmd, UINT64 arginfo, UINT64 a0, UINT64 a1, UINT64 a2, PCSTR what)
{
    LogPrint("[%6lu ms] PAS %s: calling\n", ElapsedMs(), what);
    SCM_RES r = ScmCall(2, cmd, arginfo, a0, a1, a2);
    LogPrint("[%6lu ms] PAS %s: x0 %#llx x1 %#llx\n", ElapsedMs(), what, r.a0, r.a1);
    return r;
}

/* ---- firmware ---- */
BOOLEAN ReadAll(PCWSTR path, BLOB *b)
{
    UNICODE_STRING n;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;
    FILE_STANDARD_INFORMATION fi;
    b->data = NULL;
    b->size = 0;
    RtlInitUnicodeString(&n, path);
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                                 FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0)))
        return FALSE;
    if (NT_SUCCESS(ZwQueryInformationFile(h, &io, &fi, sizeof(fi), FileStandardInformation)) &&
        fi.EndOfFile.QuadPart > 0 && fi.EndOfFile.QuadPart <= (LONGLONG)SLPI_MEM_SIZE &&
        (b->data = ExAllocatePool2(POOL_FLAG_PAGED, (SIZE_T)fi.EndOfFile.QuadPart, 'ipls')) != NULL) {
        b->size = (ULONG)fi.EndOfFile.QuadPart;
        if (!NT_SUCCESS(ZwReadFile(h, NULL, NULL, NULL, &io, b->data, b->size, NULL, NULL)) ||
            io.Information != b->size) {
            ExFreePool(b->data);
            b->data = NULL;
            b->size = 0;
        }
    }
    ZwClose(h);
    return b->data != NULL;
}

#define MAXSEG 48
BLOB Mdt;
static BLOB Seg[MAXSEG];

static struct {
    ULONG at, file, mem;
    LONG blob;
} Load[MAXSEG];

static ULONG Loads;

static BOOLEAN Firmware(VOID)
{
    ULONG lowest = ~0u, highest = 0, base = (ULONG)SLPI_MEM, hashes = 0, count;
    if (!ReadAll(L"\\??\\C:\\op8\\slpi\\slpi.mdt", &Mdt)) {
        LogPrint("slpi.mdt not readable\n");
        return FALSE;
    }
    if (Mdt.size < 52) {
        LogPrint("slpi.mdt: short ELF32 header (%lu bytes)\n", Mdt.size);
        return FALSE;
    }
    const UCHAR *h = Mdt.data;
    count = (ULONG)(h[44] | h[45] << 8);
    if (h[0] != 0x7f || h[1] != 'E' || h[2] != 'L' || h[3] != 'F' || h[4] != 1 || count < 3 || count > MAXSEG ||
        52 + 32 * count > Mdt.size || Mdt.size > PAGE_SIZE * 4) {
        LogPrint("slpi.mdt: not an ELF32 header (%lu segments)\n", count);
        return FALSE;
    }
    for (ULONG i = 0; i < count; i++) {
        const ULONG *ph = (const ULONG *)(h + 52 + 32 * i); /* type offset vaddr paddr filesz memsz flags align */
        BOOLEAN hash = (ph[6] >> 24 & 7) == 2;
        if (ph[0] == 1 && !hash && ph[5] && (ph[6] >> 27 & 1) && ph[3] < lowest)
            lowest = ph[3];
    }
    if (lowest != ~0u) {
        LogPrint("relocatable, linked at %#lx, placed at %#llx\n", lowest, SLPI_MEM);
        base = lowest;
        lowest = ~0u;
    }
    for (ULONG i = 0; i < count; i++) {
        const ULONG *ph = (const ULONG *)(h + 52 + 32 * i);
        BOOLEAN hash = (ph[6] >> 24 & 7) == 2;
        if (hash)
            hashes = ph[4];
        if (ph[0] != 1 || hash || !ph[5])
            continue;
        if (ph[3] < base || ph[4] > ph[5] || (ULONGLONG)ph[3] + ph[5] > (ULONGLONG)base + SLPI_MEM_SIZE) {
            LogPrint("segment %lu (%#lx + %#lx) outside the region\n", i, ph[3], ph[5]);
            return FALSE;
        }
        Load[Loads].at = ph[3] - base;
        Load[Loads].file = ph[4];
        Load[Loads].mem = ph[5];
        Load[Loads].blob = -1;
        if (ph[4]) {
            WCHAR path[64];
            RtlStringCbPrintfW(path, sizeof(path), L"\\??\\C:\\op8\\slpi\\slpi.b%02lu", i);
            if (!ReadAll(path, &Seg[i]) || Seg[i].size != ph[4]) {
                LogPrint("slpi.b%02lu: missing or %lu bytes, the header says %lu\n", i, Seg[i].size, ph[4]);
                return FALSE;
            }
            Load[Loads].blob = (LONG)i;
        }
        if (ph[3] < lowest)
            lowest = ph[3];
        if (ph[3] + ph[5] > highest)
            highest = ph[3] + ph[5];
        Loads++;
    }
    ULONG size = ((highest + 0xfff) & ~0xfffu) - base;
    LogPrint("image: %lu segments to load, header %lu bytes (%lu of hashes), spans %#lx of %#llx\n", Loads, Mdt.size,
             hashes, size, SLPI_MEM_SIZE);
    if (!Loads || lowest != base || 52 + 32 * count + hashes != Mdt.size || size != SLPI_MEM_SIZE) {
        LogPrint("not what TrustZone takes\n");
        return FALSE;
    }
    return TRUE;
}

static VOID FirmwareFree(VOID)
{
    if (Mdt.data)
        ExFreePool(Mdt.data);
    for (ULONG i = 0; i < MAXSEG; i++)
        if (Seg[i].data)
            ExFreePool(Seg[i].data);
    RtlZeroMemory(&Mdt, sizeof(Mdt));
    RtlZeroMemory(Seg, sizeof(Seg));
}

/* ---- RPMh: one AMC request on DRV2 TCS 2 ---- */
#define TCS_FREE 2u

static BOOLEAN RpmhVote(const ULONG *addr, const ULONG *val, ULONG n)
{
    const ULONG b = 0xd00 + 0x2a0 * TCS_FREE, mask = (1u << n) - 1;
    if (ReadReg(Rsc, b + 0x18) != 1 || ReadReg(Rsc, b + 0x1c) != 0 || (ReadReg(Rsc, 0xd00) >> TCS_FREE & 1)) {
        LogPrint("tcs %lu not idle (status %#lx enable %#lx irq_en %#lx)\n", TCS_FREE, ReadReg(Rsc, b + 0x18),
                 ReadReg(Rsc, b + 0x1c), ReadReg(Rsc, 0xd00));
        return FALSE;
    }
    for (ULONG i = 0; i < n; i++) {
        WriteReg(Rsc, b + 0x30 + 20 * i, 8 | 1u << 8 | 1u << 16); /* length 8, response required, write */
        WriteReg(Rsc, b + 0x34 + 20 * i, addr[i]);
        WriteReg(Rsc, b + 0x38 + 20 * i, val[i]);
    }
    WriteReg(Rsc, b + 0x10, mask);
    WriteReg(Rsc, b + 0x1c, mask);
    ULONG c = ReadReg(Rsc, b + 0x14);
    c &= ~(1u << 24);
    WriteReg(Rsc, b + 0x14, c);
    c &= ~(1u << 16);
    WriteReg(Rsc, b + 0x14, c);
    WriteReg(Rsc, b + 0x14, 1u << 16);
    WriteReg(Rsc, b + 0x14, 1u << 16 | 1u << 24);
    BOOLEAN done = FALSE;
    for (ULONG t = 0; t < 2000 && !done; t++) {
        done = TRUE;
        for (ULONG i = 0; i < n; i++)
            done &= (ReadReg(Rsc, b + 0x3c + 20 * i) >> 16 & 1) != 0;
        if (!done)
            KeStallExecutionProcessor(50);
    }
    for (ULONG i = 0; i < n; i++)
        LogPrint("  vote %05lx = %lu: cmd status %#lx\n", addr[i], val[i], ReadReg(Rsc, b + 0x3c + 20 * i));
    LogPrint("  tcs status %#lx, irq status %#lx\n", ReadReg(Rsc, b + 0x18), ReadReg(Rsc, 0xd04));
    if (ReadReg(Rsc, 0xd04) >> TCS_FREE & 1)
        WriteReg(Rsc, 0xd08, 1u << TCS_FREE);
    if (done) {
        WriteReg(Rsc, b + 0x1c, 0);
        c = ReadReg(Rsc, b + 0x14) & ~(1u << 24);
        WriteReg(Rsc, b + 0x14, c);
        c &= ~(1u << 16);
        WriteReg(Rsc, b + 0x14, c);
    }
    return done;
}

/* Vote for the last nonzero CX/MX level at or below 256. Require at least 128. */
static BOOLEAN HoldCxMx(VOID)
{
    PVOID dbm = (PVOID)MapMemory(CMDDB_PHYS, CMDDB_SIZE);
    ULONG lv = 0, a[2] = {0}, v[2] = {0};
    if (!dbm)
        return FALSE;
    static const PCSTR nm[2] = {"cx.lvl", "mx.lvl"};
    for (ULONG k = 0; k < 2; k++) {
        RtlZeroMemory(ArcLv, sizeof(ArcLv));
        a[k] = CmdDbAddr((volatile UCHAR *)dbm, nm[k], &lv);
        for (ULONG j = 0; j < lv && j < 16; j++)
            if (ArcLv[j] && ArcLv[j] <= 256)
                v[k] = j;
        LogPrint("  %s at %#lx: index %lu (level %lu) of %lu\n", nm[k], a[k], v[k], ArcLv[v[k]], lv);
        if (!a[k] || !v[k] || ArcLv[v[k]] < 128) {
            MmUnmapIoSpace(dbm, CMDDB_SIZE);
            return FALSE;
        }
    }
    MmUnmapIoSpace(dbm, CMDDB_SIZE);
    LogPrint("[%6lu ms] RPMh: holding cx %lu mx %lu on TCS %lu\n", ElapsedMs(), v[0], v[1], TCS_FREE);
    return RpmhVote(a, v, 2);
}

/* ---- SMEM allocation (TCSR mutex 3, uncached heap of the APSS<->SLPI partition) ---- */
ULONG Part, PartSize;

static BOOLEAN ItemMake(USHORT item, ULONG bytes)
{
    const ULONG isz = (bytes + 7) & ~7u, need = 16 + isz;
    ULONG owner = ~0u;
    BOOLEAN made = FALSE;
    for (ULONG until = ElapsedMs() + 1000; ElapsedMs() < until;) {
        WriteReg(Mutex, 0, 1);
        if ((owner = ReadReg(Mutex, 0)) == 1)
            break;
        Sleep(500);
    }
    if (owner != 1) {
        LogPrint("smem lock held by %lu\n", owner);
        return FALSE;
    }
    ULONG freeU = ReadSmem32(Part + 12), freeC = ReadSmem32(Part + 16), at = 32;
    while (at < freeU) {
        if (ReadSmem16(Part + at) != 0xa5a5 || ReadSmem16(Part + at + 2) == item)
            break;
        at += 16 + ReadSmem16(Part + at + 10) + ReadSmem32(Part + at + 4);
    }
    if (at == freeU && at + need <= freeC) {
        WriteSmem32(Part + at, 0xa5a5 | (ULONG)item << 16);
        WriteSmem32(Part + at + 4, isz);
        WriteSmem32(Part + at + 8, isz - bytes);
        WriteSmem32(Part + at + 12, 0);
        __asm__ volatile("dsb sy" ::: "memory");
        WriteSmem32(Part + 12, at + need);
        made = TRUE;
    } else
        LogPrint("smem: entries end at +%#lx, mark +%#lx, cached +%#lx\n", at, freeU, freeC);
    __asm__ volatile("dsb sy" ::: "memory");
    WriteReg(Mutex, 0, 0);
    return made;
}

/* ---- SMP2P ---- */
static ULONG Ours;
ULONG Theirs;
static BOOLEAN Agreed, AckFeature, Acked;

ULONG EntryValue(ULONG at, PCSTR name)
{
    for (ULONG i = 0; i < ReadSmem16(at + 14) && i < 16; i++) {
        ULONG e = at + 20 + 20 * i, k = 0;
        for (; k < 16 && name[k]; k++)
            if ((CHAR)(ReadSmem32((e + k) & ~3u) >> (((e + k) & 3) * 8)) != name[k])
                break;
        if (k < 16 && !name[k] && !(CHAR)(ReadSmem32((e + k) & ~3u) >> (((e + k) & 3) * 8)))
            return ReadSmem32(e + 16);
    }
    return ~0u;
}

static BOOLEAN Smp2pPublish(VOID)
{
    ULONG b = 0;
    if (ItemFind(Part, PartSize, 430, &b) || !ItemMake(430, 340))
        return FALSE;
    if (!(Ours = ItemFind(Part, PartSize, 430, &b)) || b < 340)
        return FALSE;
    for (ULONG o = 0; o < 340; o += 4)
        WriteSmem32(Ours + o, 0);
    WriteSmem32(Ours, 0x504d5324);
    WriteSmem32(Ours + 8, 0 | 3u << 16);
    WriteSmem32(Ours + 20, 'tsam');
    WriteSmem32(Ours + 24, 'k-re');
    WriteSmem32(Ours + 28, 'enre');
    WriteSmem32(Ours + 32, 'l'); /* "master-kernel" */
    WriteSmem32(Ours + 12, 16 | 1u << 16);
    WriteSmem32(Ours + 4, 1u << 8);
    __asm__ volatile("dsb sy" ::: "memory");
    WriteSmem32(Ours + 4, 1u << 8 | 1);
    __asm__ volatile("dsb sy" ::: "memory");
    LogPrint("our SMP2P item 430 at %#lx: master-kernel = %#lx\n", Ours, EntryValue(Ours, "master-kernel"));
    return EntryValue(Ours, "master-kernel") == 0;
}

VOID Smp2pListen(VOID)
{
    ULONG b = 0;
    if (!Theirs && (Theirs = ItemFind(Part, PartSize, 481, &b)) != 0)
        LogPrint("[%6lu ms] SLPI's SMP2P item 481 appeared\n", ElapsedMs());
    if (!Theirs || ReadSmem32(Theirs) != 0x504d5324)
        return;
    ULONG tv = ReadSmem32(Theirs + 4), ov = ReadSmem32(Ours + 4);
    if (!Agreed) {
        if ((tv & 0xff) != (ov & 0xff))
            return;
        ULONG f = (ov >> 8) & (tv >> 8);
        if (f != ov >> 8)
            WriteSmem32(Ours + 4, f << 8 | (ov & 0xff));
        AckFeature = (f & 1) != 0;
        Agreed = TRUE;
        LogPrint("[%6lu ms] SMP2P agreed: version %lu features %#lx\n", ElapsedMs(), ov & 0xff, f);
    }
    if (AckFeature && ((ReadSmem32(Theirs + 16) & 1) != 0) != Acked) {
        Acked = !Acked;
        WriteSmem32(Ours + 16, (ReadSmem32(Ours + 16) & ~2u) | (Acked ? 2u : 0));
        __asm__ volatile("dsb sy" ::: "memory");
        IpccSend(IPCC_SLPI, SIG_SMP2P);
        LogPrint("[%6lu ms] SLPI restart flag %#lx answered\n", ElapsedMs(), ReadSmem32(Theirs + 16));
    }
}

static ULONG Doorbells[4];

static VOID IpccPoll(VOID)
{
    for (ULONG i = 0; i < 8; i++) {
        ULONG who = ReadReg(Ipcc, 0x10);
        if (who == 0xffffffff)
            return;
        WriteReg(Ipcc, 0x1c, who);
        if (who >> 16 == IPCC_SLPI && (who & 0xffff) < 4)
            Doorbells[who & 0xffff]++;
        else
            LogPrint("[%6lu ms] ipcc: signal %#lx cleared\n", ElapsedMs(), who);
    }
}

static ULONG64 PasMetaPa;
static PVOID PasMeta;

/* Compare stream routes and context banks 62/63 across PAS authentication. */
static ULONG SnapSmr[128], SnapS2cr[128], SnapCb[4];
static volatile UCHAR *SmmuG;

static VOID SmmuSnap(BOOLEAN compare, PCSTR when)
{
    if (!SmmuG && !(SmmuG = MapRw(SMMU_PHYS, 0x100000)))
        return;
    ULONG groups = ReadReg(SmmuG, 0x20) & 0xff, diffs = 0;
    if (groups > 128)
        groups = 128;
    for (ULONG i = 0; i < groups; i++) {
        ULONG smr = ReadReg(SmmuG, 0x800 + 4 * i), s2 = ReadReg(SmmuG, 0xc00 + 4 * i);
        if (compare && (smr != SnapSmr[i] || s2 != SnapS2cr[i]) && diffs++ < 24)
            LogPrint("  smmu %s: slot %lu smr %#lx -> %#lx s2cr %#lx -> %#lx\n", when, i, SnapSmr[i], smr, SnapS2cr[i],
                     s2);
        if (!compare) {
            SnapSmr[i] = smr;
            SnapS2cr[i] = s2;
            if ((smr >> 31) && ((smr & 0x7fff) == 0x1c00 || ((smr & 0x7fff) >= 0x540 && (smr & 0x7fff) < 0x560)))
                LogPrint("  smmu %s: slot %lu smr %#lx s2cr %#lx\n", when, i, smr, s2);
        }
    }
    ULONG cb[4] = {ReadReg(SmmuG, 0x80000 + 0x1000 * 62), ReadReg(SmmuG, 0x1000 + 4 * 62),
                   ReadReg(SmmuG, 0x80000 + 0x1000 * 63), ReadReg(SmmuG, 0x1000 + 4 * 63)};
    if (compare) {
        for (ULONG k = 0; k < 4; k++)
            if (cb[k] != SnapCb[k]) {
                diffs++;
                LogPrint("  smmu %s: bank reg %lu %#lx -> %#lx\n", when, k, SnapCb[k], cb[k]);
            }
        if (diffs || when[0] != 'w')
            LogPrint("[%6lu ms] smmu %s: %lu differences; sCR0 %#lx sGFSR %#lx\n", ElapsedMs(), when, diffs,
                     ReadReg(SmmuG, 0), ReadReg(SmmuG, 0x48));
    } else {
        RtlCopyMemory(SnapCb, cb, sizeof(cb));
        LogPrint("[%6lu ms] smmu %s: %lu groups; bank62 sctlr %#lx cbar %#lx bank63 sctlr %#lx cbar %#lx sCR0 %#lx\n",
                 ElapsedMs(), when, groups, cb[0], cb[1], cb[2], cb[3], ReadReg(SmmuG, 0));
    }
}

VOID BootDsp(VOID)
{
    ULONG b = 0;
    T0 = KeQueryInterruptTime();
    LogPrint("op8slpi boot\n");
    ULONG QheEl = QheCurrentEl();
    El2Path = QheEl == QHE2_EL2;
    SaveValue(L"QheCurrentEl", QheEl);
    SaveValue(L"El2Path", El2Path);
    LogCopyEl2 = El2Path;
    /* AOSS mapping is still a boot prerequisite even with no mailbox traffic. */
    Aoss = MapRw(AOSS_PHYS, 0x1000);
    Ipcc = MapRw(IPCC_PHYS, 0x1000);
    Rsc = MapRw(RSC_PHYS, 0x10000);
    Mutex = MapRw(MUTEX_PHYS, 0x1000);
    Smem = MapRw(SMEM_PHYS, SMEM_SIZE);
    if (!Aoss || !Ipcc || !Rsc || !Mutex || !Smem || InRam(SLPI_MEM, SLPI_MEM_SIZE) || InRam(SMEM_PHYS, SMEM_SIZE)) {
        SetFailed(1);
        return;
    }
    Part = PartFind(0, 3, &PartSize);
    if (Part != 0x17f000 || PartSize != 0x30000 || ReadSmem32(Part + 12) != 32 || ItemFind(Part, PartSize, 481, &b)) {
        LogPrint("preflight: partition %#lx size %#lx free_uncached %#lx: not the empty cold one\n", Part, PartSize,
                 Part ? ReadSmem32(Part + 12) : 0);
        SetFailed(2);
        return;
    }
    if (!Firmware()) {
        SetFailed(10);
        return;
    }
    if (El2Path)
        El2BootAddress();
    if (!AlsPrepare()) {
        SetFailed(0x50);
        return;
    }
    SetStage(10);

    static const ULONG va[2] = {0x30030, 0x30040}, vv[2] = {6, 4}; /* lcx.lvl, lmx.lvl: highest levels (384) */
    PVOID dbm = (PVOID)MapMemory(CMDDB_PHYS, CMDDB_SIZE);
    ULONG lv = 0;
    if (!dbm) {
        SetFailed(11);
        return;
    }
    ULONG la = CmdDbAddr((volatile UCHAR *)dbm, "lcx.lvl", &lv), ma;
    ULONG ll = lv;
    ma = CmdDbAddr((volatile UCHAR *)dbm, "lmx.lvl", &lv);
    MmUnmapIoSpace(dbm, CMDDB_SIZE);
    if (la != va[0] || ma != va[1] || ll != 7 || lv != 5) {
        LogPrint("cmd-db differs from the survey\n");
        SetFailed(11);
        return;
    }
    LogPrint("[%6lu ms] RPMh: voting lcx %lu lmx %lu on TCS %lu\n", ElapsedMs(), vv[0], vv[1], TCS_FREE);
    if (!RpmhVote(va, vv, 2)) {
        SetFailed(11);
        return;
    }
    if (!HoldCxMx()) {
        SetFailed(11);
        return;
    }
    SetStage(11);

    LogPrint("[%6lu ms] votes held, no AOP message\n", ElapsedMs());
    ULONG votesAt = ElapsedMs();

    PHYSICAL_ADDRESS lo = {0}, hi, bd = {0};
    hi.QuadPart = 0xffffffffLL;
    PasMeta = MmAllocateContiguousMemorySpecifyCache(Mdt.size, lo, hi, bd, MmNonCached);
    if (!PasMeta) {
        SetFailed(13);
        return;
    }
    RtlCopyMemory(PasMeta, Mdt.data, Mdt.size);
    __asm__ volatile("dsb sy" ::: "memory");
    PasMetaPa = (ULONG64)MmGetPhysicalAddress(PasMeta).QuadPart;
    SCM_RES r = PasCall(1, 0x82, PAS_SLPI, PasMetaPa, 0, "init_image");
    if (r.a0 || r.a1) {
        SetFailed(13);
        return;
    }
    SetStage(13);
    r = PasCall(2, 3, PAS_SLPI, SLPI_MEM, SLPI_MEM_SIZE, "mem_setup");
    if (r.a0 || r.a1) {
        SetFailed(14);
        return;
    }
    SetStage(14);

    PHYSICAL_ADDRESS rp;
    rp.QuadPart = (LONGLONG)SLPI_MEM;
    PUCHAR dst = MmMapIoSpaceEx(rp, (SIZE_T)SLPI_MEM_SIZE, PAGE_READWRITE | PAGE_WRITECOMBINE);
    if (!dst) {
        SetFailed(15);
        return;
    }
    ULONG wrong = 0, written = 0;
    for (ULONG s = 0; s < Loads; s++) {
        PUCHAR to = dst + Load[s].at;
        if (Load[s].blob >= 0)
            RtlCopyMemory(to, Seg[Load[s].blob].data, Load[s].file);
        RtlZeroMemory(to + Load[s].file, Load[s].mem - Load[s].file);
        written += Load[s].file;
    }
    __asm__ volatile("dsb sy" ::: "memory");
    for (ULONG s = 0; s < Loads; s++)
        if (Load[s].blob >= 0 &&
            RtlCompareMemory(dst + Load[s].at, Seg[Load[s].blob].data, Load[s].file) != Load[s].file)
            wrong++;
    MmUnmapIoSpace(dst, (SIZE_T)SLPI_MEM_SIZE);
    LogPrint("copied %lu bytes in %lu segments, %lu segments read back wrong\n", written, Loads, wrong);
    FirmwareFree();
    if (wrong) {
        SetFailed(15);
        return;
    }
    SetStage(15);

    if (!Smp2pPublish()) {
        SetFailed(16);
        return;
    }
    IpccSend(IPCC_SLPI, SIG_SMP2P);
    SetStage(16);

    /* At least 100 ms between the votes and authentication. */
    if (!AlsBoard()) {
        SetFailed(0x51);
        return;
    }
    while (ElapsedMs() < votesAt + 100)
        Sleep(5000);
    LogPrint("[%6lu ms] auth %lu ms after the votes\n", ElapsedMs(), ElapsedMs() - votesAt);

    SmmuSnap(FALSE, "before auth");
    r = PasCall(5, 1, PAS_SLPI, 0, 0, "auth_and_reset");
    SmmuSnap(TRUE, "after auth");
    for (ULONG until = ElapsedMs() + 2000, k = 0; ElapsedMs() < until;
         k++) { /* sample the stream table for up to 2 s */
        SmmuSnap(TRUE, "watch");
        if (k > 40)
            break;
        Sleep(50000);
    }
    if (r.a0 || r.a1) {
        SetFailed(18);
        return;
    }
    SetStage(18);
    /* EL2 clock or security setup errors issue PAS shutdown and stop here. */
    if (El2Path && !El2Start())
        return;

    ULONG state = ~0u, last = ~0u, beat = ElapsedMs();
    volatile UCHAR *smmu = MapMemory(SMMU_PHYS, 0x1000);
    ULONG gsize = 0, gpart = PartFind(0xfffe, 0xfffe, &gsize);
    for (ULONG until = ElapsedMs() + 10000; ElapsedMs() < until && !Stop;) { /* 10 s */
        if (ElapsedMs() >= beat) { /* heartbeat: how far the SLPI got and whether its accesses fault in the apps SMMU */
            ULONG b424 = 0, a424 = gpart ? ItemFind(gpart, gsize, 424, &b424) : 0;
            LogPrint("[%6lu ms] beat: 481 %#lx state %#lx ipcc %#lx sGFSR %#lx syn %#lx/%#lx/%#lx 424 %s\n",
                     ElapsedMs(), Theirs, Theirs ? EntryValue(Theirs, "slave-kernel") : 0, ReadReg(Ipcc, 0x10),
                     smmu ? ReadReg(smmu, 0x48) : 0, smmu ? ReadReg(smmu, 0x50) : 0, smmu ? ReadReg(smmu, 0x54) : 0,
                     smmu ? ReadReg(smmu, 0x58) : 0, a424 ? "PRESENT" : "-");
            if (a424 && b424) {
                CHAR txt[81] = {0};
                for (ULONG i = 0; i < 80 && i < b424; i++)
                    txt[i] = (CHAR)(ReadSmem32((a424 + i) & ~3u) >> (((a424 + i) & 3) * 8));
                LogPrint("  SLPI crash reason: \"%s\"\n", txt);
            }
            beat = ElapsedMs() + 100;
        }
        IpccPoll();
        Smp2pListen();
        if (Theirs) {
            state = EntryValue(Theirs, "slave-kernel");
            if (state != last) {
                LogPrint("[%6lu ms] slave-kernel = %#lx\n", ElapsedMs(), state);
                last = state;
            }
            if (state != ~0u && (state & 1)) {
                SetFailed(0x19);
                break;
            }
            if (Agreed && state != ~0u && (state & 2)) {
                SetStage(19);
                break;
            }
        }
        Sleep(200);
    }
    if (Stage != 19 && !Err)
        SetFailed(0x18);
    LogPrint("doorbells from SLPI: glink %lu smp2p %lu; their item %#lx\n", Doorbells[SIG_GLINK], Doorbells[SIG_SMP2P],
             Theirs);
    if (Theirs)
        ShowSmp2p(Theirs, "SLPI's (481)");
    PartList(Part, PartSize, "APSS<->SLPI after");
    SaveValue(L"SlpiState", state);
    LogFlush();
    if (Stage == 19)
        AttachAls();
}
