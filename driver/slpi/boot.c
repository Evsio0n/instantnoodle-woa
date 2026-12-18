/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_slpi_boot.c). Modified 2026-12-02 to 2026-12-18; see NOTICE.md and ../adsp/LICENSE-APSL-2.0.txt. */
/* Cold boot only. Read C:\op8\slpi\slpi.mdt and slpi.bNN, vote on DRV2 TCS 2,
 * load PAS image 12 and wait for SMP2P READY before starting the sensor service.
 * No AOP load_state message or IPCC receive enable. Poll the pending signals.
 * TrustZone authenticates on both paths. At EL1 QHEE handles the release. */
#include "op8slpi.h"
#include "boot.h"

#include <ntstrsafe.h>

#define AOSS_PHYS       0x0c300000ULL
#define SMEM_PHYS       0x80900000ULL
#define CMDDB_PHYS      0x80860000ULL
#define CMDDB_SIZE      0x00020000u
#define RSC_PHYS        0x18220000ULL
#define IPCC_PHYS       0x00408000ULL
#define MUTEX_PHYS      0x01f43000ULL
#define SIG_SMP2P       2u

static volatile UCHAR *Aoss, *Ipcc, *Rsc;
volatile UCHAR *Mutex;
ULONG El2Path;
static ULONG64 T0;

ULONG Rd(volatile UCHAR *base, ULONG off) { return READ_REGISTER_ULONG((volatile ULONG *)(base + off)); }
volatile UCHAR *Map(ULONGLONG phys, SIZE_T bytes)
{
    PHYSICAL_ADDRESS pa; pa.QuadPart = (LONGLONG)phys;
    return (volatile UCHAR *)MmMapIoSpaceEx(pa, bytes, PAGE_READONLY | PAGE_NOCACHE);
}

VOID Wr(volatile UCHAR *base, ULONG off, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(base + off), v); KeMemoryBarrier(); }
volatile UCHAR *MapRw(ULONGLONG phys, SIZE_T bytes)
{
    PHYSICAL_ADDRESS pa; pa.QuadPart = (LONGLONG)phys;
    return (volatile UCHAR *)MmMapIoSpaceEx(pa, bytes, PAGE_READWRITE | PAGE_NOCACHE);
}
ULONG Ms(VOID) { return (ULONG)((KeQueryInterruptTime() - T0) / 10000); }

VOID Sleep(ULONG us) { LARGE_INTEGER t; t.QuadPart = -(LONGLONG)us * 10; KeDelayExecutionThread(KernelMode, FALSE, &t); }
VOID IpccSend(ULONG client, ULONG sig) { Wr(Ipcc, 0x0c, client << 16 | sig); }

/* Does [phys, phys+bytes) overlap memory Windows manages? */
static BOOLEAN InRam(ULONGLONG phys, ULONGLONG bytes)
{
    PPHYSICAL_MEMORY_RANGE r = MmGetPhysicalMemoryRanges();
    BOOLEAN hit = FALSE;
    if (!r) return TRUE;   /* unknown: treat as RAM, touch nothing */
    for (ULONG i = 0; r[i].BaseAddress.QuadPart || r[i].NumberOfBytes.QuadPart; i++) {
        ULONGLONG b = (ULONGLONG)r[i].BaseAddress.QuadPart, n = (ULONGLONG)r[i].NumberOfBytes.QuadPart;
        if (b < phys + bytes && phys < b + n) hit = TRUE;
    }
    ExFreePool(r);
    return hit;
}

/* ---- SMEM (qcom/smem.c layout, version 12) ---- */
static volatile UCHAR *Smem;
ULONG S32(ULONG off) { return Rd(Smem, off); }
USHORT S16(ULONG off) { return (USHORT)(Rd(Smem, off & ~3u) >> ((off & 2) * 8)); }
VOID SW(ULONG off, ULONG v) { Wr(Smem, off, v); }

ULONG PartFind(USHORT a, USHORT b, ULONG *size)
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
    ULONG cached = 0;   /* cached entries grow down from the end: each takes a 64-byte header (cacheline) plus its data below it */
    for (ULONG e = p + size - 64; e > p + freeC && cached < 200; cached++) {
        USHORT canary = S16(e), item = S16(e + 2); ULONG sz = S32(e + 4);
        if (canary != 0xa5a5) { Say("  cached entry at %#lx: bad canary %04x\n", e, canary); break; }
        Say("  cached item %4u: %#lx bytes\n", item, sz);
        if (sz + 64 > e - p) break;
        e -= sz + 64;
    }
}
ULONG ItemFind(ULONG p, ULONG size, USHORT want, ULONG *bytes)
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
            *levels = 0;
            for (ULONG j = 0; j < len / 2 && j < 16; j++) {
                ULONG at = 144 + d + off + j * 2, v = Rd(db, at & ~3u) >> ((at & 2) * 8) & 0xffff;
                Say("    %s level %lu = %lu\n", name, j, v);
                ArcLv[j] = v;
                if (v) *levels = j + 1;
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
            if (r.a0 != 1 || spins > 100000) break;   /* QCOM_SCM_INTERRUPTED: resume with x0 = 1 and TZ's x6 */
            id = 1;
        }
        if ((INT64)r.a0 != -12 || busy >= 20) break;   /* QCOM_SCM_V2_EBUSY */
        LARGE_INTEGER delay; delay.QuadPart = -30 * 10000LL;
        KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }
    return r;
}
SCM_RES Pas(ULONG cmd, UINT64 arginfo, UINT64 a0, UINT64 a1, UINT64 a2, PCSTR what)
{
    Say("[%6lu ms] PAS %s: calling\n", Ms(), what);
    SCM_RES r = ScmCall(2, cmd, arginfo, a0, a1, a2);
    Say("[%6lu ms] PAS %s: x0 %#llx x1 %#llx\n", Ms(), what, r.a0, r.a1);
    return r;
}

/* ---- firmware ---- */
BOOLEAN ReadAll(PCWSTR path, BLOB *b)
{
    UNICODE_STRING n; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; FILE_STANDARD_INFORMATION fi;
    b->data = NULL; b->size = 0;
    RtlInitUnicodeString(&n, path);
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                                 FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) return FALSE;
    if (NT_SUCCESS(ZwQueryInformationFile(h, &io, &fi, sizeof(fi), FileStandardInformation)) &&
        fi.EndOfFile.QuadPart > 0 && fi.EndOfFile.QuadPart <= (LONGLONG)SLPI_MEM_SIZE &&
        (b->data = ExAllocatePool2(POOL_FLAG_PAGED, (SIZE_T)fi.EndOfFile.QuadPart, 'ipls')) != NULL) {
        b->size = (ULONG)fi.EndOfFile.QuadPart;
        if (!NT_SUCCESS(ZwReadFile(h, NULL, NULL, NULL, &io, b->data, b->size, NULL, NULL)) || io.Information != b->size) {
            ExFreePool(b->data); b->data = NULL; b->size = 0;
        }
    }
    ZwClose(h);
    return b->data != NULL;
}

#define MAXSEG 48
BLOB Mdt;
static BLOB Seg[MAXSEG];
static struct { ULONG at, file, mem; LONG blob; } Load[MAXSEG];
static ULONG Loads;

static BOOLEAN Firmware(VOID)
{
    ULONG lowest = ~0u, highest = 0, base = (ULONG)SLPI_MEM, hashes = 0, count;
    if (!ReadAll(L"\\??\\C:\\op8\\slpi\\slpi.mdt", &Mdt)) { Say("slpi.mdt not readable\n"); return FALSE; }
    if (Mdt.size < 52) { Say("slpi.mdt: short ELF32 header (%lu bytes)\n", Mdt.size); return FALSE; }
    const UCHAR *h = Mdt.data;
    count = (ULONG)(h[44] | h[45] << 8);
    if (h[0] != 0x7f || h[1] != 'E' || h[2] != 'L' || h[3] != 'F' || h[4] != 1 || count < 3 || count > MAXSEG ||
        52 + 32 * count > Mdt.size || Mdt.size > PAGE_SIZE * 4) { Say("slpi.mdt: not an ELF32 header (%lu segments)\n", count); return FALSE; }
    for (ULONG i = 0; i < count; i++) {
        const ULONG *ph = (const ULONG *)(h + 52 + 32 * i);   /* type offset vaddr paddr filesz memsz flags align */
        BOOLEAN hash = (ph[6] >> 24 & 7) == 2;
        if (ph[0] == 1 && !hash && ph[5] && (ph[6] >> 27 & 1) && ph[3] < lowest) lowest = ph[3];
    }
    if (lowest != ~0u) { Say("relocatable, linked at %#lx, placed at %#llx\n", lowest, SLPI_MEM); base = lowest; lowest = ~0u; }
    for (ULONG i = 0; i < count; i++) {
        const ULONG *ph = (const ULONG *)(h + 52 + 32 * i);
        BOOLEAN hash = (ph[6] >> 24 & 7) == 2;
        if (hash) hashes = ph[4];
        if (ph[0] != 1 || hash || !ph[5]) continue;
        if (ph[3] < base || ph[4] > ph[5] || (ULONGLONG)ph[3] + ph[5] > (ULONGLONG)base + SLPI_MEM_SIZE) {
            Say("segment %lu (%#lx + %#lx) outside the region\n", i, ph[3], ph[5]); return FALSE;
        }
        Load[Loads].at = ph[3] - base; Load[Loads].file = ph[4]; Load[Loads].mem = ph[5]; Load[Loads].blob = -1;
        if (ph[4]) {
            WCHAR path[64];
            RtlStringCbPrintfW(path, sizeof(path), L"\\??\\C:\\op8\\slpi\\slpi.b%02lu", i);
            if (!ReadAll(path, &Seg[i]) || Seg[i].size != ph[4]) {
                Say("slpi.b%02lu: missing or %lu bytes, the header says %lu\n", i, Seg[i].size, ph[4]); return FALSE;
            }
            Load[Loads].blob = (LONG)i;
        }
        if (ph[3] < lowest) lowest = ph[3];
        if (ph[3] + ph[5] > highest) highest = ph[3] + ph[5];
        Loads++;
    }
    ULONG size = ((highest + 0xfff) & ~0xfffu) - base;
    Say("image: %lu segments to load, header %lu bytes (%lu of hashes), spans %#lx of %#llx\n", Loads, Mdt.size, hashes, size,
        SLPI_MEM_SIZE);
    if (!Loads || lowest != base || 52 + 32 * count + hashes != Mdt.size || size != SLPI_MEM_SIZE) {
        Say("not what TrustZone takes\n"); return FALSE;
    }
    return TRUE;
}
static VOID FirmwareFree(VOID)
{
    if (Mdt.data) ExFreePool(Mdt.data);
    for (ULONG i = 0; i < MAXSEG; i++) if (Seg[i].data) ExFreePool(Seg[i].data);
    RtlZeroMemory(&Mdt, sizeof(Mdt)); RtlZeroMemory(Seg, sizeof(Seg));
}

/* ---- RPMh: one AMC request on DRV2 TCS 2 ---- */
#define TCS_FREE        2u
static BOOLEAN RpmhVote(const ULONG *addr, const ULONG *val, ULONG n)
{
    const ULONG b = 0xd00 + 0x2a0 * TCS_FREE, mask = (1u << n) - 1;
    if (Rd(Rsc, b + 0x18) != 1 || Rd(Rsc, b + 0x1c) != 0 || (Rd(Rsc, 0xd00) >> TCS_FREE & 1)) {
        Say("tcs %lu not idle (status %#lx enable %#lx irq_en %#lx)\n", TCS_FREE, Rd(Rsc, b + 0x18), Rd(Rsc, b + 0x1c), Rd(Rsc, 0xd00));
        return FALSE;
    }
    for (ULONG i = 0; i < n; i++) {
        Wr(Rsc, b + 0x30 + 20 * i, 8 | 1u << 8 | 1u << 16);   /* length 8, response required, write */
        Wr(Rsc, b + 0x34 + 20 * i, addr[i]);
        Wr(Rsc, b + 0x38 + 20 * i, val[i]);
    }
    Wr(Rsc, b + 0x10, mask);
    Wr(Rsc, b + 0x1c, mask);
    ULONG c = Rd(Rsc, b + 0x14);
    c &= ~(1u << 24); Wr(Rsc, b + 0x14, c);
    c &= ~(1u << 16); Wr(Rsc, b + 0x14, c);
    Wr(Rsc, b + 0x14, 1u << 16);
    Wr(Rsc, b + 0x14, 1u << 16 | 1u << 24);
    BOOLEAN done = FALSE;
    for (ULONG t = 0; t < 2000 && !done; t++) {
        done = TRUE;
        for (ULONG i = 0; i < n; i++) done &= (Rd(Rsc, b + 0x3c + 20 * i) >> 16 & 1) != 0;
        if (!done) KeStallExecutionProcessor(50);
    }
    for (ULONG i = 0; i < n; i++)
        Say("  vote %05lx = %lu: cmd status %#lx\n", addr[i], val[i], Rd(Rsc, b + 0x3c + 20 * i));
    Say("  tcs status %#lx, irq status %#lx\n", Rd(Rsc, b + 0x18), Rd(Rsc, 0xd04));
    if (Rd(Rsc, 0xd04) >> TCS_FREE & 1) Wr(Rsc, 0xd08, 1u << TCS_FREE);
    if (done) {
        Wr(Rsc, b + 0x1c, 0);
        c = Rd(Rsc, b + 0x14) & ~(1u << 24); Wr(Rsc, b + 0x14, c);
        c &= ~(1u << 16); Wr(Rsc, b + 0x14, c);
    }
    return done;
}

/* Vote for the last nonzero CX/MX level at or below 256. Require at least 128. */
static BOOLEAN HoldCxMx(VOID)
{
    PVOID dbm = (PVOID)Map(CMDDB_PHYS, CMDDB_SIZE); ULONG lv = 0, a[2] = {0}, v[2] = {0};
    if (!dbm) return FALSE;
    static const PCSTR nm[2] = { "cx.lvl", "mx.lvl" };
    for (ULONG k = 0; k < 2; k++) {
        RtlZeroMemory(ArcLv, sizeof(ArcLv));
        a[k] = CmdDbAddr((volatile UCHAR *)dbm, nm[k], &lv);
        for (ULONG j = 0; j < lv && j < 16; j++) if (ArcLv[j] && ArcLv[j] <= 256) v[k] = j;
        Say("  %s at %#lx: index %lu (level %lu) of %lu\n", nm[k], a[k], v[k], ArcLv[v[k]], lv);
        if (!a[k] || !v[k] || ArcLv[v[k]] < 128) { MmUnmapIoSpace(dbm, CMDDB_SIZE); return FALSE; }
    }
    MmUnmapIoSpace(dbm, CMDDB_SIZE);
    Say("[%6lu ms] RPMh: holding cx %lu mx %lu on TCS %lu\n", Ms(), v[0], v[1], TCS_FREE);
    return RpmhVote(a, v, 2);
}

/* ---- SMEM allocation (TCSR mutex 3, uncached heap of the APSS<->SLPI partition) ---- */
ULONG Part, PartSize;
static BOOLEAN ItemMake(USHORT item, ULONG bytes)
{
    const ULONG isz = (bytes + 7) & ~7u, need = 16 + isz;
    ULONG owner = ~0u; BOOLEAN made = FALSE;
    for (ULONG until = Ms() + 1000; Ms() < until;) { Wr(Mutex, 0, 1); if ((owner = Rd(Mutex, 0)) == 1) break; Sleep(500); }
    if (owner != 1) { Say("smem lock held by %lu\n", owner); return FALSE; }
    ULONG freeU = S32(Part + 12), freeC = S32(Part + 16), at = 32;
    while (at < freeU) {
        if (S16(Part + at) != 0xa5a5 || S16(Part + at + 2) == item) break;
        at += 16 + S16(Part + at + 10) + S32(Part + at + 4);
    }
    if (at == freeU && at + need <= freeC) {
        SW(Part + at, 0xa5a5 | (ULONG)item << 16); SW(Part + at + 4, isz); SW(Part + at + 8, isz - bytes); SW(Part + at + 12, 0);
        __asm__ volatile("dsb sy" ::: "memory");
        SW(Part + 12, at + need);
        made = TRUE;
    } else Say("smem: entries end at +%#lx, mark +%#lx, cached +%#lx\n", at, freeU, freeC);
    __asm__ volatile("dsb sy" ::: "memory");
    Wr(Mutex, 0, 0);
    return made;
}

/* ---- SMP2P ---- */
static ULONG Ours;
ULONG Theirs;
static BOOLEAN Agreed, AckFeature, Acked;
ULONG EntryValue(ULONG at, PCSTR name)
{
    for (ULONG i = 0; i < S16(at + 14) && i < 16; i++) {
        ULONG e = at + 20 + 20 * i, k = 0;
        for (; k < 16 && name[k]; k++) if ((CHAR)(S32((e + k) & ~3u) >> (((e + k) & 3) * 8)) != name[k]) break;
        if (k < 16 && !name[k] && !(CHAR)(S32((e + k) & ~3u) >> (((e + k) & 3) * 8))) return S32(e + 16);
    }
    return ~0u;
}
static BOOLEAN Smp2pPublish(VOID)
{
    ULONG b = 0;
    if (ItemFind(Part, PartSize, 430, &b) || !ItemMake(430, 340)) return FALSE;
    if (!(Ours = ItemFind(Part, PartSize, 430, &b)) || b < 340) return FALSE;
    for (ULONG o = 0; o < 340; o += 4) SW(Ours + o, 0);
    SW(Ours, 0x504d5324);
    SW(Ours + 8, 0 | 3u << 16);
    SW(Ours + 20, 'tsam'); SW(Ours + 24, 'k-re'); SW(Ours + 28, 'enre'); SW(Ours + 32, 'l');   /* "master-kernel" */
    SW(Ours + 12, 16 | 1u << 16);
    SW(Ours + 4, 1u << 8);
    __asm__ volatile("dsb sy" ::: "memory");
    SW(Ours + 4, 1u << 8 | 1);
    __asm__ volatile("dsb sy" ::: "memory");
    Say("our SMP2P item 430 at %#lx: master-kernel = %#lx\n", Ours, EntryValue(Ours, "master-kernel"));
    return EntryValue(Ours, "master-kernel") == 0;
}
VOID Smp2pListen(VOID)
{
    ULONG b = 0;
    if (!Theirs && (Theirs = ItemFind(Part, PartSize, 481, &b)) != 0) Say("[%6lu ms] SLPI's SMP2P item 481 appeared\n", Ms());
    if (!Theirs || S32(Theirs) != 0x504d5324) return;
    ULONG tv = S32(Theirs + 4), ov = S32(Ours + 4);
    if (!Agreed) {
        if ((tv & 0xff) != (ov & 0xff)) return;
        ULONG f = (ov >> 8) & (tv >> 8);
        if (f != ov >> 8) SW(Ours + 4, f << 8 | (ov & 0xff));
        AckFeature = (f & 1) != 0; Agreed = TRUE;
        Say("[%6lu ms] SMP2P agreed: version %lu features %#lx\n", Ms(), ov & 0xff, f);
    }
    if (AckFeature && ((S32(Theirs + 16) & 1) != 0) != Acked) {
        Acked = !Acked;
        SW(Ours + 16, (S32(Ours + 16) & ~2u) | (Acked ? 2u : 0));
        __asm__ volatile("dsb sy" ::: "memory");
        IpccSend(IPCC_SLPI, SIG_SMP2P);
        Say("[%6lu ms] SLPI restart flag %#lx answered\n", Ms(), S32(Theirs + 16));
    }
}
static ULONG Doorbells[4];
static VOID IpccPoll(VOID)
{
    for (ULONG i = 0; i < 8; i++) {
        ULONG who = Rd(Ipcc, 0x10);
        if (who == 0xffffffff) return;
        Wr(Ipcc, 0x1c, who);
        if (who >> 16 == IPCC_SLPI && (who & 0xffff) < 4) Doorbells[who & 0xffff]++;
        else Say("[%6lu ms] ipcc: signal %#lx cleared\n", Ms(), who);
    }
}

static ULONG64 PasMetaPa; static PVOID PasMeta;

/* Compare stream routes and context banks 62/63 across PAS authentication. */
static ULONG SnapSmr[128], SnapS2cr[128], SnapCb[4];
static volatile UCHAR *SmmuG;
static VOID SmmuSnap(BOOLEAN compare, PCSTR when)
{
    if (!SmmuG && !(SmmuG = MapRw(SMMU_PHYS, 0x100000))) return;
    ULONG groups = Rd(SmmuG, 0x20) & 0xff, diffs = 0;
    if (groups > 128) groups = 128;
    for (ULONG i = 0; i < groups; i++) {
        ULONG smr = Rd(SmmuG, 0x800 + 4 * i), s2 = Rd(SmmuG, 0xc00 + 4 * i);
        if (compare && (smr != SnapSmr[i] || s2 != SnapS2cr[i]) && diffs++ < 24)
            Say("  smmu %s: slot %lu smr %#lx -> %#lx s2cr %#lx -> %#lx\n", when, i, SnapSmr[i], smr, SnapS2cr[i], s2);
        if (!compare) {
            SnapSmr[i] = smr; SnapS2cr[i] = s2;
            if ((smr >> 31) && ((smr & 0x7fff) == 0x1c00 || ((smr & 0x7fff) >= 0x540 && (smr & 0x7fff) < 0x560)))
                Say("  smmu %s: slot %lu smr %#lx s2cr %#lx\n", when, i, smr, s2);
        }
    }
    ULONG cb[4] = { Rd(SmmuG, 0x80000 + 0x1000 * 62), Rd(SmmuG, 0x1000 + 4 * 62), Rd(SmmuG, 0x80000 + 0x1000 * 63), Rd(SmmuG, 0x1000 + 4 * 63) };
    if (compare) {
        for (ULONG k = 0; k < 4; k++) if (cb[k] != SnapCb[k]) { diffs++; Say("  smmu %s: bank reg %lu %#lx -> %#lx\n", when, k, SnapCb[k], cb[k]); }
        if (diffs || when[0] != 'w') Say("[%6lu ms] smmu %s: %lu differences; sCR0 %#lx sGFSR %#lx\n", Ms(), when, diffs, Rd(SmmuG, 0), Rd(SmmuG, 0x48));
    } else {
        RtlCopyMemory(SnapCb, cb, sizeof(cb));
        Say("[%6lu ms] smmu %s: %lu groups; bank62 sctlr %#lx cbar %#lx bank63 sctlr %#lx cbar %#lx sCR0 %#lx\n", Ms(), when,
            groups, cb[0], cb[1], cb[2], cb[3], Rd(SmmuG, 0));
    }
}

VOID Boot(VOID)
{
    ULONG b = 0;
    T0 = KeQueryInterruptTime();
    Say("op8slpi boot\n");
    ULONG QheEl = QheCurrentEl(); El2Path = QheEl == QHE2_EL2;
    Put(L"QheCurrentEl", QheEl); Put(L"El2Path", El2Path);
    LogCopyEl2 = El2Path;
    /* AOSS mapping is still a boot prerequisite even with no mailbox traffic. */
    Aoss = MapRw(AOSS_PHYS, 0x1000); Ipcc = MapRw(IPCC_PHYS, 0x1000); Rsc = MapRw(RSC_PHYS, 0x10000);
    Mutex = MapRw(MUTEX_PHYS, 0x1000); Smem = MapRw(SMEM_PHYS, SMEM_SIZE);
    if (!Aoss || !Ipcc || !Rsc || !Mutex || !Smem || InRam(SLPI_MEM, SLPI_MEM_SIZE) || InRam(SMEM_PHYS, SMEM_SIZE)) {
        Fail(1); return;
    }
    Part = PartFind(0, 3, &PartSize);
    if (Part != 0x17f000 || PartSize != 0x30000 || S32(Part + 12) != 32 || ItemFind(Part, PartSize, 481, &b)) {
        Say("preflight: partition %#lx size %#lx free_uncached %#lx: not the empty cold one\n", Part, PartSize, Part ? S32(Part + 12) : 0);
        Fail(2); return;
    }
    if (!Firmware()) { Fail(10); return; }
    if (El2Path) El2BootAddress();
    if (!AlsPrepare()) { Fail(0x50); return; }
    StageIs(10);

    static const ULONG va[2] = { 0x30030, 0x30040 }, vv[2] = { 6, 4 };   /* lcx.lvl, lmx.lvl: highest levels (384) */
    PVOID dbm = (PVOID)Map(CMDDB_PHYS, CMDDB_SIZE); ULONG lv = 0;
    if (!dbm) { Fail(11); return; }
    ULONG la = CmdDbAddr((volatile UCHAR *)dbm, "lcx.lvl", &lv), ma;
    ULONG ll = lv; ma = CmdDbAddr((volatile UCHAR *)dbm, "lmx.lvl", &lv);
    MmUnmapIoSpace(dbm, CMDDB_SIZE);
    if (la != va[0] || ma != va[1] || ll != 7 || lv != 5) { Say("cmd-db differs from the survey\n"); Fail(11); return; }
    Say("[%6lu ms] RPMh: voting lcx %lu lmx %lu on TCS %lu\n", Ms(), vv[0], vv[1], TCS_FREE);
    if (!RpmhVote(va, vv, 2)) { Fail(11); return; }
    if (!HoldCxMx()) { Fail(11); return; }
    StageIs(11);

    Say("[%6lu ms] votes held, no AOP message\n", Ms());
    ULONG votesAt = Ms();

    PHYSICAL_ADDRESS lo = {0}, hi, bd = {0}; hi.QuadPart = 0xffffffffLL;
    PasMeta = MmAllocateContiguousMemorySpecifyCache(Mdt.size, lo, hi, bd, MmNonCached);
    if (!PasMeta) { Fail(13); return; }
    RtlCopyMemory(PasMeta, Mdt.data, Mdt.size);
    __asm__ volatile("dsb sy" ::: "memory");
    PasMetaPa = (ULONG64)MmGetPhysicalAddress(PasMeta).QuadPart;
    SCM_RES r = Pas(1, 0x82, PAS_SLPI, PasMetaPa, 0, "init_image");
    if (r.a0 || r.a1) { Fail(13); return; }
    StageIs(13);
    r = Pas(2, 3, PAS_SLPI, SLPI_MEM, SLPI_MEM_SIZE, "mem_setup");
    if (r.a0 || r.a1) { Fail(14); return; }
    StageIs(14);

    PHYSICAL_ADDRESS rp; rp.QuadPart = (LONGLONG)SLPI_MEM;
    PUCHAR dst = MmMapIoSpaceEx(rp, (SIZE_T)SLPI_MEM_SIZE, PAGE_READWRITE | PAGE_WRITECOMBINE);
    if (!dst) { Fail(15); return; }
    ULONG wrong = 0, written = 0;
    for (ULONG s = 0; s < Loads; s++) {
        PUCHAR to = dst + Load[s].at;
        if (Load[s].blob >= 0) RtlCopyMemory(to, Seg[Load[s].blob].data, Load[s].file);
        RtlZeroMemory(to + Load[s].file, Load[s].mem - Load[s].file);
        written += Load[s].file;
    }
    __asm__ volatile("dsb sy" ::: "memory");
    for (ULONG s = 0; s < Loads; s++)
        if (Load[s].blob >= 0 && RtlCompareMemory(dst + Load[s].at, Seg[Load[s].blob].data, Load[s].file) != Load[s].file) wrong++;
    MmUnmapIoSpace(dst, (SIZE_T)SLPI_MEM_SIZE);
    Say("copied %lu bytes in %lu segments, %lu segments read back wrong\n", written, Loads, wrong);
    FirmwareFree();
    if (wrong) { Fail(15); return; }
    StageIs(15);

    if (!Smp2pPublish()) { Fail(16); return; }
    IpccSend(IPCC_SLPI, SIG_SMP2P);
    StageIs(16);

    /* At least 100 ms between the votes and authentication. */
    if (!AlsBoard()) { Fail(0x51); return; }
    while (Ms() < votesAt + 100) Sleep(5000);
    Say("[%6lu ms] auth %lu ms after the votes\n", Ms(), Ms() - votesAt);

    SmmuSnap(FALSE, "before auth");
    r = Pas(5, 1, PAS_SLPI, 0, 0, "auth_and_reset");
    SmmuSnap(TRUE, "after auth");
    for (ULONG until = Ms() + 2000, k = 0; Ms() < until; k++) {   /* sample the stream table for up to 2 s */
        SmmuSnap(TRUE, "watch");
        if (k > 40) break;
        Sleep(50000);
    }
    if (r.a0 || r.a1) { Fail(18); return; }
    StageIs(18);
    /* EL2 clock or security setup errors issue PAS shutdown and stop here. */
    if (El2Path && !El2Start()) return;

    ULONG state = ~0u, last = ~0u, beat = Ms();
    volatile UCHAR *smmu = Map(SMMU_PHYS, 0x1000);
    ULONG gsize = 0, gpart = PartFind(0xfffe, 0xfffe, &gsize);
    for (ULONG until = Ms() + 10000; Ms() < until && !Stop;) {   /* 10 s */
        if (Ms() >= beat) {   /* heartbeat: how far the SLPI got and whether its accesses fault in the apps SMMU */
            ULONG b424 = 0, a424 = gpart ? ItemFind(gpart, gsize, 424, &b424) : 0;
            Say("[%6lu ms] beat: 481 %#lx state %#lx ipcc %#lx sGFSR %#lx syn %#lx/%#lx/%#lx 424 %s\n", Ms(), Theirs,
                Theirs ? EntryValue(Theirs, "slave-kernel") : 0, Rd(Ipcc, 0x10), smmu ? Rd(smmu, 0x48) : 0,
                smmu ? Rd(smmu, 0x50) : 0, smmu ? Rd(smmu, 0x54) : 0, smmu ? Rd(smmu, 0x58) : 0, a424 ? "PRESENT" : "-");
            if (a424 && b424) {
                CHAR txt[81] = {0};
                for (ULONG i = 0; i < 80 && i < b424; i++) txt[i] = (CHAR)(S32((a424 + i) & ~3u) >> (((a424 + i) & 3) * 8));
                Say("  SLPI crash reason: \"%s\"\n", txt);
            }
            beat = Ms() + 100;
        }
        IpccPoll();
        Smp2pListen();
        if (Theirs) {
            state = EntryValue(Theirs, "slave-kernel");
            if (state != last) { Say("[%6lu ms] slave-kernel = %#lx\n", Ms(), state); last = state; }
            if (state != ~0u && (state & 1)) { Fail(0x19); break; }
            if (Agreed && state != ~0u && (state & 2)) { StageIs(19); break; }
        }
        Sleep(200);
    }
    if (Stage != 19 && !Err) Fail(0x18);
    Say("doorbells from SLPI: glink %lu smp2p %lu; their item %#lx\n", Doorbells[SIG_GLINK], Doorbells[SIG_SMP2P], Theirs);
    if (Theirs) ShowSmp2p(Theirs, "SLPI's (481)");
    PartList(Part, PartSize, "APSS<->SLPI after");
    Put(L"SlpiState", state);
    LogFlush();
    if (Stage == 19) AttachAls();
}
