/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_adsp.c). Modified 2026-12-02 to 2026-12-18; see NOTICE.md and LICENSE-APSL-2.0.txt. */
/*
 * Cold boot only. Copy C:\op8\adsp\adsp.mdt into a metadata buffer for PAS 1
 * init_image, load the adsp.bNN segments into the reserved region,
 * authenticate and wait for SMP2P READY before APR.
 * QHE2 selects who releases the Q6. The EL2 path requires a firmware SMMU
 * route and watchdog coverage. Stage, Err and El2* report progress.
 */
#include "op8adsp.h"
#include "adsp.h"
#include "smem.h"
#include "aprlink.h"
#include <ntstrsafe.h>

#define ADSP_MEM   0x91B00000ULL
#define AOSS_PHYS  0x0c300000ULL
#define SMEM_PHYS  0x80900000ULL
#define CMDDB_PHYS 0x80860000ULL
#define CMDDB_SIZE 0x00020000u
#define RSC_PHYS   0x18220000ULL
#define IPCC_PHYS  0x00408000ULL
#define MUTEX_PHYS 0x01f43000ULL

#define PAS_ADSP 1

static volatile UCHAR *Aoss, *Rsc;

static volatile UCHAR *MapMemory(ULONGLONG phys, SIZE_T bytes)
{
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)phys;
    return (volatile UCHAR *)MmMapIoSpaceEx(pa, bytes, PAGE_READONLY | PAGE_NOCACHE);
}

static BOOLEAN InRam(ULONGLONG phys, ULONGLONG bytes)
{
    PPHYSICAL_MEMORY_RANGE r = MmGetPhysicalMemoryRanges();
    BOOLEAN hit = FALSE;
    if (!r)
        return TRUE;
    for (ULONG i = 0; r[i].BaseAddress.QuadPart || r[i].NumberOfBytes.QuadPart; i++) {
        ULONGLONG b = (ULONGLONG)r[i].BaseAddress.QuadPart, n = (ULONGLONG)r[i].NumberOfBytes.QuadPart;
        if (b < phys + bytes && phys < b + n)
            hit = TRUE;
    }
    ExFreePool(r);
    return hit;
}

/* ---- SCM (op8pil's calling sequence, qcom_scm-smc.c) ---- */
typedef struct {
    UINT64 a0, a1, a2, a3;
} SCM_RES;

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

static SCM_RES ScmCall(UINT32 svc, UINT32 cmd, UINT64 arginfo, UINT64 a0, UINT64 a1, UINT64 a2)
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

static SCM_RES PasCall(ULONG cmd, UINT64 arginfo, UINT64 a0, UINT64 a1, UINT64 a2, PCSTR what)
{
    LogPrint("[%6lu ms] PAS %s: calling\n", ElapsedMs(), what);
    SCM_RES r = ScmCall(2, cmd, arginfo, a0, a1, a2);
    LogPrint("[%6lu ms] PAS %s: x0 %#llx x1 %#llx\n", ElapsedMs(), what, r.a0, r.a1);
    return r;
}

/* ---- firmware: C:\op8\adsp\adsp.mdt + adsp.bNN ---- */
#define MAXSEG 48
static BLOB Mdt, Seg[MAXSEG];

static struct {
    ULONG at, file, mem;
    LONG blob;
} Load[MAXSEG];

static ULONG Loads;

static BOOLEAN Firmware(VOID)
{
    ULONG lowest = ~0u, highest = 0, base = (ULONG)ADSP_MEM, hashes = 0, count;
    if (!ReadAll(L"\\??\\C:\\op8\\adsp\\adsp.mdt", &Mdt)) {
        LogPrint("adsp.mdt not readable\n");
        return FALSE;
    }
    const UCHAR *h = Mdt.data;
    count = Mdt.size >= 116 ? (ULONG)(h[44] | h[45] << 8) : 0;
    if (h[0] != 0x7f || h[1] != 'E' || h[2] != 'L' || h[3] != 'F' || h[4] != 1 || count < 3 || count > MAXSEG ||
        52 + 32 * count > Mdt.size || Mdt.size > PAGE_SIZE * 4) {
        LogPrint("adsp.mdt: not an ELF32 header (%lu segments)\n", count);
        return FALSE;
    }
    for (ULONG i = 0; i < count; i++) {
        const ULONG *ph = (const ULONG *)(h + 52 + 32 * i); /* type offset vaddr paddr filesz memsz flags align */
        BOOLEAN hash = (ph[6] >> 24 & 7) == 2;
        if (ph[0] == 1 && !hash && ph[5] && (ph[6] >> 27 & 1) && ph[3] < lowest)
            lowest = ph[3];
    }
    if (lowest != ~0u) {
        LogPrint("relocatable, linked at %#lx, placed at %#llx\n", lowest, ADSP_MEM);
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
        if (ph[3] < base || ph[4] > ph[5] || (ULONGLONG)ph[3] + ph[5] > (ULONGLONG)base + ADSP_MEM_SIZE) {
            LogPrint("segment %lu (%#lx + %#lx) outside the region\n", i, ph[3], ph[5]);
            return FALSE;
        }
        Load[Loads].at = ph[3] - base;
        Load[Loads].file = ph[4];
        Load[Loads].mem = ph[5];
        Load[Loads].blob = -1;
        if (ph[4]) {
            WCHAR path[64];
            RtlStringCbPrintfW(path, sizeof(path), L"\\??\\C:\\op8\\adsp\\adsp.b%02lu", i);
            if (!ReadAll(path, &Seg[i]) || Seg[i].size != ph[4]) {
                LogPrint("adsp.b%02lu: missing or %lu bytes, the header says %lu\n", i, Seg[i].size, ph[4]);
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
             hashes, size, ADSP_MEM_SIZE);
    if (!Loads || lowest != base || 52 + 32 * count + hashes != Mdt.size || size != ADSP_MEM_SIZE) {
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

/* ---- cmd-db ---- */
static ULONG ArcLv[16];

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
            if (levels) {
                *levels = 0;
                for (ULONG j = 0; j < len / 2 && j < 16; j++) {
                    ULONG at = 144 + d + off + j * 2, v = ReadReg(db, at & ~3u) >> ((at & 2) * 8) & 0xffff;
                    ArcLv[j] = v;
                    if (v)
                        *levels = j + 1;
                }
            }
            return addr;
        }
    }
    return 0;
}

/* RPMh votes use DRV2 TCS 2. Leave TCS 0 and 1 alone. */
#define TCS_FREE 2u

static BOOLEAN RpmhVote(const ULONG *addr, const ULONG *val, ULONG n)
{
    const ULONG b = 0xd00 + 0x2a0 * TCS_FREE, mask = (1u << n) - 1;
    for (ULONG wait = 0; wait < 200 && (ReadReg(Rsc, b + 0x18) != 1 || ReadReg(Rsc, b + 0x1c) != 0); wait++)
        Sleep(1000);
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
        if (!a[k] || !v[k] || ArcLv[v[k]] < 128) {
            MmUnmapIoSpace(dbm, CMDDB_SIZE);
            return FALSE;
        }
    }
    MmUnmapIoSpace(dbm, CMDDB_SIZE);
    LogPrint("[%6lu ms] RPMh: holding cx %lu mx %lu on TCS %lu\n", ElapsedMs(), v[0], v[1], TCS_FREE);
    return RpmhVote(a, v, 2);
}

/* At EL1 QHEE lpass_bring_up (0x8004F200) releases the Q6 after PAS
   authentication. At EL2 El2Start performs the register sequence here.
   See also Linux drivers/remoteproc/qcom_q6v5_adsp.c, adsp_start(). */
#define QHE2_EL2 0x8u /* QHE2 +32 = CurrentEL as read by the firmware: 0x8 EL2, 0x4 EL1 (Qhe2.c) */
ULONG El2Path;
static ULONG QheEl;
static ULONG64 El2Boot;

static ULONG QheCurrentEl(VOID)
{
    UCHAR small[64];
    PUCHAR t = small;
    ULONG length = 0, el = 0;
    NTSTATUS s = ExGetSystemFirmwareTable('ACPI', '2EHQ', small, sizeof(small), &length);
    if (s == STATUS_BUFFER_TOO_SMALL && length > sizeof(small) && length <= 0x10000) {
        t = ExAllocatePool2(POOL_FLAG_NON_PAGED, length, 'psda');
        if (!t) {
            LogPrint("QHE2: no memory for %lu bytes -> EL1 path\n", length);
            return 0;
        }
        s = ExGetSystemFirmwareTable('ACPI', '2EHQ', t, length, &length);
    }
    if (!NT_SUCCESS(s) || length < 36) {
        LogPrint("QHE2: not present (status %#lx, %lu bytes) -> EL1 path (the hypervisor starts the ADSP)\n", (ULONG)s,
                 length);
    } else {
        UCHAR sum = 0;
        ULONG declared, creator, cel;
        for (ULONG i = 0; i < length; i++)
            sum = (UCHAR)(sum + t[i]);
        RtlCopyMemory(&declared, t + 4, 4);
        RtlCopyMemory(&creator, t + 28, 4);
        RtlCopyMemory(&cel, t + 32, 4);
        BOOLEAN ours = t[0] == 'Q' && t[1] == 'H' && t[2] == 'E' && t[3] == '2' && declared == length && !sum &&
                       RtlCompareMemory(t + 16, "QHEEEL2D", 8) == 8 && creator == 0x45454851u; /* 'QHEE' */
        LogPrint("QHE2: %lu bytes, length field %lu, checksum %s, table id %s, CurrentEL field %#lx -> %s\n", length,
                 declared, sum ? "BAD" : "ok", ours ? "QHEEEL2D/QHEE" : "unexpected", cel,
                 ours && cel == QHE2_EL2 ? "EL2 path (no hypervisor: this driver does its post-auth ADSP start)"
                                         : "EL1 path");
        if (ours)
            el = cel;
    }
    if (t != small)
        ExFreePool(t);
    return el;
}

/* Round the lowest eligible PT_LOAD address down to a page boundary
   before relocating e_entry. Skip hashes and the types excluded by QHEE. */
static VOID El2BootAddress(VOID)
{
    const UCHAR *h = Mdt.data;
    ULONG entry, phoff, lowest = ~0u, count = (ULONG)(h[44] | h[45] << 8);
    RtlCopyMemory(&entry, h + 24, 4);
    RtlCopyMemory(&phoff, h + 28, 4);
    El2Boot = 0;
    if (phoff != 52 || 52 + 32 * count > Mdt.size) {
        LogPrint("el2: adsp.mdt program headers at %lu: no boot address\n", phoff);
        return;
    }
    for (ULONG i = 0; i < count; i++) {
        const ULONG *ph = (const ULONG *)(h + 52 + 32 * i), f = ph[6], seg = f >> 21 & 7;
        if (ph[0] != 1 || (f & 0x100000) || (f & 0x7000000) == 0x2000000 || seg == 3 || seg == 4)
            continue;
        if (ph[3] < lowest)
            lowest = ph[3];
    }
    if (lowest == ~0u) {
        LogPrint("el2: no loadable segment: no boot address\n");
        return;
    }
    lowest &= ~0xfffu;
    ULONG64 boot = (ULONG64)entry + ADSP_MEM - lowest;
    LogPrint(
        "el2: boot address = e_entry %#lx + (mem_setup %#llx - lowest paddr %#lx) = %#llx (carveout %#llx + %#llx)%s\n",
        entry, ADSP_MEM, lowest, boot, ADSP_MEM, ADSP_MEM_SIZE, boot == ADSP_MEM ? ", the carveout base" : "");
    if (boot < ADSP_MEM || boot >= ADSP_MEM + ADSP_MEM_SIZE) {
        LogPrint("el2: boot address outside the carveout: not used\n");
        return;
    }
    El2Boot = boot;
}

/* LPASS register windows (physical; QHEE maps 0x20000-0x1D000000 VA = PA, so its addresses are physical) */
static const struct {
    ULONG64 pa;
    ULONG size;
} El2Win[5] = {
    {0x03C04000ULL, 0x5000}, /* LPASS TOP_CC: 0x03C04000 Q6 AXIM CBCR, 0x03C08000 HW_CTL register */
    {0x03383000ULL, 0x8000}, /* LPASS AON CC: 0x03383090, 0x0338901C/20 Q6SS AHBM/AHBS, 0x0338A00C/14 */
    {0x03000000ULL, 0x1000}, /* QDSP6SS: RST_EVB 0x10, +0x18, CBCRs 0x20/0x38/0x3C, CORE_START 0x400, BOOT_CMD 0x404,
                                    BOOT_STATUS 0x408 */
    {0x03555000ULL, 0x1000}, /* 0x03555014/18/20 */
    {0x0355B000ULL, 0x1000}, /* LPASS_EFUSE_Q6SS_EVB_SEL */
};

static volatile UCHAR *El2Va[5];

static volatile ULONG *El2Reg(ULONG64 pa)
{
    for (ULONG i = 0; i < 5; i++)
        if (El2Va[i] && pa >= El2Win[i].pa && pa < El2Win[i].pa + El2Win[i].size)
            return (volatile ULONG *)(El2Va[i] + (pa - El2Win[i].pa));
    return NULL;
}

static ULONG ReadPhys32(ULONG64 pa) { return READ_REGISTER_ULONG(El2Reg(pa)); }

static VOID WritePhys32(ULONG64 pa, ULONG v) { WRITE_REGISTER_ULONG(El2Reg(pa), v); }

static ULONG El2Step;

static VOID El2Done(ULONG step) { El2Step = step; }

/* RMW(&keep)|set, log before / written / readback */
static VOID El2Rmw(ULONG step, ULONG64 pa, ULONG keep, ULONG set)
{
    ULONG before = ReadPhys32(pa), w = (before & keep) | set;
    WritePhys32(pa, w);
    LogPrint("[%6lu ms] el2 A%-2lu %08llx: %#010lx -> wrote %#010lx -> %#010lx\n", ElapsedMs(), step, pa, before, w,
             ReadPhys32(pa));
    El2Done(step);
}

/* Poll CLK_OFF (bit 31) unless HW_CTL (bit 1) owns the clock.
   Q6 AXIM at 0x03C04000 always needs the poll. */
static BOOLEAN El2Cbcr(ULONG step, ULONG64 pa, ULONG keep, BOOLEAN hwskip)
{
    ULONG before = ReadPhys32(pa), w = (before & keep) | 1, v, polls = 0;
    BOOLEAN on = FALSE;
    WritePhys32(pa, w);
    v = ReadPhys32(pa);
    if (hwskip && (v & 2)) {
        LogPrint("[%6lu ms] el2 A%-2lu %08llx: %#010lx -> wrote %#010lx -> %#010lx (HW_CTL set: no poll)\n",
                 ElapsedMs(), step, pa, before, w, v);
        El2Done(step);
        return TRUE;
    }
    for (; polls < 500; polls++) {
        if (!(ReadPhys32(pa) & 0x80000000u)) {
            on = TRUE;
            break;
        }
        KeStallExecutionProcessor(1);
    }
    v = ReadPhys32(pa);
    LogPrint("[%6lu ms] el2 A%-2lu %08llx: %#010lx -> wrote %#010lx -> %#010lx (%s after %lu polls)\n", ElapsedMs(),
             step, pa, before, w, v, on ? "clock on" : "CLK_OFF STILL SET", polls);
    if (on)
        El2Done(step);
    return on;
}

/* The common watchdog thread calls AdspWdBeat for C:\op8\op8adsp-wd.log. */
#define ADSP_SID 0x1800u
static volatile UCHAR *SmmuG, *SmmuCb;
static ULONG SmmuBank = ~0u;
PDRIVER_OBJECT DrvObj;
OP8_WD Wd;
static CHAR WdCrash[64];

/* the APPS SMMU registers the beat lines show, as one text piece (reads only) */
static VOID SmmuNow(PCHAR out, size_t cb)
{
    if (!SmmuG) {
        RtlStringCbCopyA(out, cb, "smmu -");
        return;
    }
    ULONG fsr = SmmuCb ? ReadReg(SmmuCb, 0x58) : 0;
    ULONG64 far = SmmuCb ? ((ULONG64)ReadReg(SmmuCb, 0x64) << 32 | ReadReg(SmmuCb, 0x60)) : 0,
            gfar = (ULONG64)ReadReg(SmmuG, 0x44) << 32 | ReadReg(SmmuG, 0x40);
    RtlStringCbPrintfA(out, cb,
                       "sGFSR %#lx sGFSYNR0 %#lx sGFSYNR1 %#lx sGFSYNR2 %#lx sGFAR %#llx | b%lu FSR %#lx FAR %#llx "
                       "FSYNR0 %#lx CBFRSYNRA %#lx",
                       ReadReg(SmmuG, 0x48), ReadReg(SmmuG, 0x50), ReadReg(SmmuG, 0x54), ReadReg(SmmuG, 0x58), gfar,
                       SmmuBank, fsr, far, SmmuCb ? ReadReg(SmmuCb, 0x68) : 0,
                       SmmuBank < 128 ? ReadReg(SmmuG, 0x1000 + 0x400 + 4 * SmmuBank)
                                      : 0); /* GR1 is the second 4 KB page (SmmuLook) */
}

/* the firmware's entries in the ADSP's stream range 0x1800-0x1BFF, and the bank of the one that matches SID 0x1800 */
static BOOLEAN SmmuLook(VOID)
{
    SmmuG = MapMemory(SMMU_PHYS, 0x2000); /* GR0 + GR1 */
    if (!SmmuG) {
        LogPrint("[%6lu ms] wd: SMMU map failed\n", ElapsedMs());
        return FALSE;
    }
    ULONG idr0 = ReadReg(SmmuG, 0x20), idr1 = ReadReg(SmmuG, 0x24), groups = idr0 & 0xff,
          page = (idr1 & 1u << 31) ? 0x10000 : 0x1000;
    ULONG cbase = page * (2u << (idr1 >> 28 & 7)), slot = ~0u, smr0 = 0, n = 0;
    LogPrint("[%6lu ms] wd: SMMU sCR0 %#lx IDR0 %#lx IDR1 %#lx: %lu groups, banks from %#lx\n", ElapsedMs(),
             ReadReg(SmmuG, 0), idr0, idr1, groups, cbase);
    if (idr0 == 0xffffffff || page != 0x1000 || groups > 256) {
        LogPrint("[%6lu ms] wd: unexpected SMMU layout\n", ElapsedMs());
        return FALSE;
    }
    for (ULONG i = 0; i < groups; i++) {
        ULONG smr = ReadReg(SmmuG, 0x800 + 4 * i), id = smr & 0x7fff, mask = smr >> 16 & 0x7fff;
        if (!(smr & 1u << 31) || (id & ~mask) > 0x1bff || (id | mask) < 0x1800)
            continue;
        LogPrint("  SMR[%lu] %#010lx (id %#lx mask %#lx) S2CR %#010lx\n", i, smr, id, mask,
                 ReadReg(SmmuG, 0xc00 + 4 * i));
        n++;
        if (slot == ~0u && ((id ^ ADSP_SID) & ~mask & 0x7fff) == 0) {
            slot = i;
            smr0 = smr;
        }
    }
    if (slot == ~0u) {
        LogPrint(
            "[%6lu ms] wd: %lu entries in 0x1800-0x1bff, none matches SID %#x: the firmware's ADSP routes are absent\n",
            ElapsedMs(), n, ADSP_SID);
        return FALSE;
    }
    ULONG s2cr = ReadReg(SmmuG, 0xc00 + 4 * slot);
    SmmuBank = s2cr & 0xff;
    if ((s2cr >> 16 & 3) != 0 || SmmuBank >= (idr1 & 0xff)) {
        LogPrint("[%6lu ms] wd: SID %#x entry SMR[%lu] %#lx S2CR %#lx is not a bank route\n", ElapsedMs(), ADSP_SID,
                 slot, smr0, s2cr);
        return FALSE;
    }
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)(SMMU_PHYS + cbase + (ULONG64)page * SmmuBank);
    SmmuCb = (volatile UCHAR *)MmMapIoSpaceEx(pa, 0x1000, PAGE_READONLY | PAGE_NOCACHE);
    LogPrint(
        "[%6lu ms] wd: SID %#x -> SMR[%lu] %#lx -> bank %lu: CBAR %#lx SCTLR %#lx FSR %#lx (%lu entries in the ADSP range)\n",
        ElapsedMs(), ADSP_SID, slot, smr0, SmmuBank, ReadReg(SmmuG, page + 4 * SmmuBank),
        SmmuCb ? ReadReg(SmmuCb, 0) : 0, SmmuCb ? ReadReg(SmmuCb, 0x58) : 0, n);
    SaveValue(L"WdBank", SmmuBank);
    return TRUE;
}

/* Sample SMMU faults and slave-kernel on each beat. Log the crash text once. */
static VOID AdspWdBeat(OP8_WD *wd, PCHAR text, size_t cb)
{
    CHAR smmu[320];
    ULONG b = 0, at = 0, sk = ~0u;
    SmmuNow(smmu, sizeof(smmu));
    if (Part && (at = ItemFind(Part, PartSize, SMP2P_THEIRS, &b)) != 0 && ReadSmem32(at) == 0x504d5324)
        sk = EntryValue(at, "slave-kernel");
    if (!WdCrash[0]) {
        ULONG gsize = 0, g = PartFind(0xfffe, 0xfffe, &gsize), ccb = 0,
              ct = g ? ItemFind(g, gsize, CRASH_ITEM, &ccb) : 0;
        for (ULONG i = 0; ct && i < sizeof(WdCrash) - 1 && i < ccb; i++)
            WdCrash[i] = (CHAR)(ReadSmem32((ct + i) & ~3u) >> (((ct + i) & 3) * 8));
        if (WdCrash[0])
            Op8WdLine(wd, "[%6lu ms] wd: ADSP crash reason (item %u): \"%s\"\n", ElapsedMs(), CRASH_ITEM, WdCrash);
    }
    RtlStringCbPrintfA(text, cb, "%s | 443 %s %#lx slave-kernel %#lx", smmu, at ? "at" : "-", at, sk);
}

static ULONG AdspWdSgfsr(VOID) { return SmmuG ? ReadReg(SmmuG, 0x48) : 0; }

/* Check SID 0x1800 before arming or joining the APSS watchdog. */
static BOOLEAN WdStart(VOID)
{
    if (!SmmuLook())
        return FALSE;
    Wd.Driver = DrvObj;
    Wd.LogPath = L"\\??\\C:\\op8\\op8adsp-wd.log";
    Wd.Tag = 'psda';
    Wd.Ms = ElapsedMs;
    Wd.Say = LogPrint;
    Wd.Put = SaveValue;
    Wd.Beat = AdspWdBeat;
    Wd.Sgfsr = AdspWdSgfsr;
    Wd.Stop = &Stop;
    Wd.Stage = &Stage;
    Wd.Err = &Err;
    return Op8WdStart(&Wd);
}

/* TRUE means continue to the SMP2P wait, even if release could not be
   attempted. Only a clock failure sends PAS shutdown and ends boot here. */
static BOOLEAN El2Start(VOID)
{
    BOOLEAN ok = TRUE;
    ULONG fail = 0, save = 0, cs = 0;
    LogPrint("[%6lu ms] el2: auth_and_reset x0 0 x1 0 -> the hypervisor's post-auth ADSP start, boot %#llx\n",
             ElapsedMs(), El2Boot);
    if (!El2Boot) {
        LogPrint("[%6lu ms] el2: no boot address: start not done, waiting as before\n", ElapsedMs());
        LogFlush();
        return TRUE;
    }
    for (ULONG i = 0; i < 5; i++) {
        PHYSICAL_ADDRESS pa;
        pa.QuadPart = (LONGLONG)El2Win[i].pa;
        El2Va[i] = MmMapIoSpaceEx(pa, El2Win[i].size, PAGE_READWRITE | PAGE_NOCACHE);
        if (!El2Va[i]) {
            LogPrint("[%6lu ms] el2: map %#llx failed: start not done, waiting as before\n", ElapsedMs(), El2Win[i].pa);
            LogFlush();
            return TRUE;
        }
    }
    SaveValue(L"El2BootAddr", (ULONG)El2Boot);
    /* Require both the firmware route and the watchdog before the first LPASS write. */
    if (!WdStart()) {
        LogPrint("[%6lu ms] el2: watchdog not armed or ADSP routes absent: start not done, waiting as before\n",
                 ElapsedMs());
        LogSync();
        return TRUE;
    }
    LogSync();
    /* ClockSetup(0), QHEE sub_80063EB8 case 0 */
    El2Rmw(1, 0x03C08000ULL, 0x80000001u, 0); /* A1  HW_CTL off */
    if (!El2Cbcr(2, 0x0338901CULL, 0x80000006u, TRUE)) {
        fail = 2;
        goto out;
    } /* A2  Q6SS AHBM */
    if (!El2Cbcr(3, 0x03389020ULL, 0x80000006u, TRUE)) {
        fail = 3;
        goto out;
    }                                               /* A3  Q6SS AHBS */
    save = ReadPhys32(0x03000018ULL) & 0xFFFF0002u; /* A4  keep QDSP6SS+0x18 */
    LogPrint("[%6lu ms] el2 A4  03000018: saved %#010lx\n", ElapsedMs(), save);
    El2Done(4);
    El2Rmw(5, 0x03383090ULL, 0xF8FFFFFFu, 0xF000u); /* A5 */
    if (!El2Cbcr(6, 0x03C04000ULL, 0x80000000u, FALSE)) {
        fail = 6;
        goto out;
    } /* A6  Q6 AXIM, always polled */
    if (!El2Cbcr(7, 0x0338901CULL, 0x80000006u, TRUE)) {
        fail = 7;
        goto out;
    } /* A7  = A2 again */
    if (!El2Cbcr(8, 0x03389020ULL, 0x80000006u, TRUE)) {
        fail = 8;
        goto out;
    }                                          /* A8  = A3 again */
    El2Rmw(9, 0x03000038ULL, 0x80000000u, 1);  /* A9  QDSP6SS_XO_CBCR */
    El2Rmw(10, 0x0300003CULL, 0x80000000u, 1); /* A10 QDSP6SS_SLEEP_CBCR */
    El2Rmw(11, 0x03000020ULL, 0x80000000u, 1); /* A11 QDSP6SS_CORE_CBCR */
    WritePhys32(0x03000018ULL, save);          /* A12 restore */
    LogPrint("[%6lu ms] el2 A12 03000018: wrote %#010lx -> %#010lx\n", ElapsedMs(), save, ReadPhys32(0x03000018ULL));
    El2Done(12);
    if (save) {
        El2Rmw(13, 0x0338A00CULL, 0x80007FF4u, 1);
        El2Rmw(14, 0x0338A014ULL, 0x80000004u, 1);
    } /* A13/A14 */
    else {
        LogPrint("[%6lu ms] el2 A13/A14: saved value 0, skipped as QHEE does\n", ElapsedMs());
        El2Done(14);
    }
    El2Rmw(15, 0x03555014ULL, 0x3u, 0x4u);
    El2Rmw(15, 0x03555018ULL, 0x3u, 0x4u);
    El2Rmw(15, 0x03555020ULL, 0x3u, 0x4u); /* A15 */
    {
        ULONG polls = 0, v;
        for (; polls < 1000 && !(ReadPhys32(0x03555020ULL) & 1); polls++)
            KeStallExecutionProcessor(1);
        v = ReadPhys32(0x03555020ULL);
        SaveValue(L"El2Q6Ready", v);
        LogPrint("[%6lu ms] el2 A15 03555020 bit 0 %s after %lu polls (%#010lx; a timeout is not an error for QHEE)\n",
                 ElapsedMs(), (v & 1) ? "set" : "NOT set", polls, v);
    }
    El2Rmw(16, 0x03C08000ULL, 0x80000001u, 0x2u); /* A16 HW_CTL back on */
    /* sub_8004F610 */
    {
        ULONG before = ReadPhys32(0x03000010ULL), w = (before & 0xF000000Fu) | ((ULONG)(El2Boot >> 8) & 0xFFFFFFu) << 4;
        WritePhys32(0x03000010ULL, w); /* A17 RST_EVB [27:4] = boot[31:8] */
        LogPrint("[%6lu ms] el2 A17 03000010 RST_EVB: %#010lx -> wrote %#010lx -> %#010lx (boot %#llx)\n", ElapsedMs(),
                 before, w, ReadPhys32(0x03000010ULL), El2Boot);
        El2Done(17);
    }
    El2Rmw(18, 0x0355B000ULL, ~1u, 0); /* A18 EVB_SEL bit 0 cleared */
    __asm__ volatile("dsb sy" ::: "memory");
    El2Done(19); /* A19 */
    /* ClockEnable(0), QHEE sub_80064B7C */
    cs = ReadPhys32(0x03000400ULL); /* A20 dummy read, then CORE_START */
    WritePhys32(0x03000400ULL, 1);
    El2Done(20);
    WritePhys32(0x03000404ULL, 1);
    El2Done(21); /* A21 BOOT_CMD */
    {
        LARGE_INTEGER f, t0 = KeQueryPerformanceCounter(&f), t1;
        ULONG polls = 0, v = ReadPhys32(0x03000408ULL), us;
        while (!(v & 1) && polls < 200000) { /* A22 BOOT_STATUS, ~1 s */
            KeStallExecutionProcessor(5);
            v = ReadPhys32(0x03000408ULL);
            polls++;
            t1 = KeQueryPerformanceCounter(NULL);
            if ((t1.QuadPart - t0.QuadPart) * 1000000 / f.QuadPart >= 1000000)
                break;
        }
        t1 = KeQueryPerformanceCounter(NULL);
        us = (ULONG)((t1.QuadPart - t0.QuadPart) * 1000000 / f.QuadPart);
        KeStallExecutionProcessor(5);
        El2Done(22);
        SaveValue(L"El2BootStatus", v);
        SaveValue(L"El2BootUs", us);
        LogPrint(
            "[%6lu ms] el2 A20-A22 CORE_START (read %#lx) = 1, BOOT_CMD = 1 -> BOOT_STATUS %#010lx bit 0 %s after %lu us (%lu polls)\n",
            ElapsedMs(), cs, v, (v & 1) ? "SET" : "not set", us, polls);
    }
out:
    SaveValue(L"El2Step", El2Step);
    if (fail) {
        ok = FALSE;
        SaveValue(L"El2Fail", fail);
        LogPrint(
            "[%6lu ms] el2: clock of step A%lu did not come on: stop, PAS shutdown as QHEE does (clocks left as they are)\n",
            ElapsedMs(), fail);
        SCM_RES r = PasCall(6, 1, PAS_ADSP, 0, 0, "shutdown");
        SaveValue(L"El2ShutdownX0", (ULONG)r.a0);
        SetFailed(0xE2);
    }
    LogFlush();
    return ok;
}

/* If APR setup fails after READY, keep observing SMP2P for one minute. */
static VOID Watch(ULONG ms)
{
    ULONG last = ~0u;
    for (ULONG until = ElapsedMs() + ms, beat = 0; ElapsedMs() < until && !Stop;) {
        ULONG st = Theirs ? EntryValue(Theirs, "slave-kernel") : ~0u;
        if (ElapsedMs() >= beat || st != last) {
            LogPrint("[%6lu ms] watch: slave-kernel %#lx flags %#lx free_uncached %#lx\n", ElapsedMs(), st,
                     Theirs ? ReadSmem32(Theirs + 16) : 0, ReadSmem32(Part + 12));
            CrashReason();
            last = st;
            beat = ElapsedMs() + 5000;
        }
        Smp2pListen();
        Sleep(20000);
    }
    LogPrint("[%6lu ms] watch: done\n", ElapsedMs());
    LogFlush();
}

VOID BootDsp(VOID)
{
    ULONG b = 0;
    T0 = KeQueryInterruptTime();
    LogPrint("op8adsp boot (mode %lu)\n", Mode);
    QheEl = QheCurrentEl();
    El2Path = QheEl == QHE2_EL2; /* EL2 only when QHE2 says so; anything else: EL1 path */
    SaveValue(L"QheCurrentEl", QheEl);
    SaveValue(L"El2Path", El2Path);
    LogCopyEl2 = El2Path;
    BOOLEAN inRam = InRam(ADSP_MEM, ADSP_MEM_SIZE);
    SaveValue(L"AdspInRam", inRam);
    /* The AOSS mapping is a boot precondition even though no AOP message is sent. */
    Aoss = MapRegisters(AOSS_PHYS, 0x1000);
    Ipcc = MapRegisters(IPCC_PHYS, 0x1000);
    Rsc = MapRegisters(RSC_PHYS, 0x10000);
    Mutex = MapRegisters(MUTEX_PHYS, 0x1000);
    Smem = MapRegisters(SMEM_PHYS, SMEM_SIZE);
    if (!Aoss || !Ipcc || !Rsc || !Mutex || !Smem || inRam || InRam(SMEM_PHYS, SMEM_SIZE)) {
        SetFailed(1);
        return;
    }
    Part = PartFind(0, HOST_ADSP, &PartSize);
    if (!Part || ReadSmem32(Part) != 0x54525024 || ReadSmem32(Part + 12) != 32 ||
        ItemFind(Part, PartSize, SMP2P_THEIRS, &b)) {
        LogPrint("preflight: APSS<->ADSP partition %#lx size %#lx free_uncached %#lx: not the empty cold one\n", Part,
                 PartSize, Part ? ReadSmem32(Part + 12) : 0);
        if (Part)
            PartList(Part, PartSize, "APSS<->ADSP");
        SetFailed(2);
        return;
    }
    LogPrint("APSS<->ADSP partition %#lx size %#lx (empty)\n", Part, PartSize);
    if (!Firmware()) {
        SetFailed(10);
        return;
    }
    if (El2Path)
        El2BootAddress(); /* EL2 only: from adsp.mdt, before FirmwareFree */
    SetStage(10);

    static const ULONG va[2] = {0x30030, 0x30040}, vv[2] = {6, 4}; /* lcx.lvl, lmx.lvl: highest levels */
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

    PHYSICAL_ADDRESS lo = {0}, hi, bd = {0};
    hi.QuadPart = 0xffffffffLL;
    PVOID meta = MmAllocateContiguousMemorySpecifyCache(Mdt.size, lo, hi, bd, MmNonCached);
    if (!meta) {
        SetFailed(13);
        return;
    }
    RtlCopyMemory(meta, Mdt.data, Mdt.size);
    __asm__ volatile("dsb sy" ::: "memory");
    ULONG64 metaPa = (ULONG64)MmGetPhysicalAddress(meta).QuadPart;
    SCM_RES r = PasCall(1, 0x82, PAS_ADSP, metaPa, 0, "init_image");
    if (r.a0 || r.a1) {
        SetFailed(13);
        return;
    }
    SetStage(13);
    r = PasCall(2, 3, PAS_ADSP, ADSP_MEM, ADSP_MEM_SIZE, "mem_setup");
    if (r.a0 || r.a1) {
        SetFailed(14);
        return;
    }
    SetStage(14);

    PHYSICAL_ADDRESS rp;
    rp.QuadPart = (LONGLONG)ADSP_MEM;
    PUCHAR dst = MmMapIoSpaceEx(rp, (SIZE_T)ADSP_MEM_SIZE, PAGE_READWRITE | PAGE_WRITECOMBINE);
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
    MmUnmapIoSpace(dst, (SIZE_T)ADSP_MEM_SIZE);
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
    IpccSend(IPCC_LPASS, SIG_SMP2P);
    SetStage(16);

    r = PasCall(5, 1, PAS_ADSP, 0, 0, "auth_and_reset");
    if (r.a0 || r.a1) {
        SetFailed(18);
        return;
    }
    SetStage(18);
    /* TrustZone must accept the image before any EL2 release step. */
    if (El2Path && !El2Start())
        return;

    ULONG state = ~0u, last = ~0u, beat = ElapsedMs();
    for (ULONG until = ElapsedMs() + 10000; ElapsedMs() < until && !Stop;) {
        if (ElapsedMs() >= beat) {
            LogPrint("[%6lu ms] beat: %u %#lx state %#lx ipcc %#lx\n", ElapsedMs(), SMP2P_THEIRS, Theirs,
                     Theirs ? EntryValue(Theirs, "slave-kernel") : 0, ReadReg(Ipcc, 0x10));
            CrashReason();
            /* Write through the SMMU snapshot while waiting for READY. */
            if (El2Path && SmmuG) {
                CHAR sm[320];
                SmmuNow(sm, sizeof(sm));
                LogPrint("[%6lu ms]   %s\n", ElapsedMs(), sm);
                LogSync();
            }
            beat = ElapsedMs() + 250;
        }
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
    if (Theirs)
        ShowSmp2p(Theirs, "ADSP's (443)");
    PartList(Part, PartSize, "APSS<->ADSP after");
    CrashReason();
    SaveValue(L"AdspState", state);
    LogFlush();
    if (Stage == 19)
        AprLink();
    if (AdspReady == 1 && !Err)
        Serve();
    else if (Stage >= 19)
        Watch(60000);
}
