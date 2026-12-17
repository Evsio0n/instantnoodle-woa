/* SPDX-License-Identifier: MIT */
/* venus_el2.inc -- EL2 only: the hypervisor's post-authentication start of the video core (PAS 9) and its halt after
   PAS shutdown.  Included by op8pil.c after LogLine.  Written 2026-12-15.

   Why.  On the daily EL2 boot (our firmware at EL2, no Qualcomm hypervisor) qcdxkm8250 loads and authenticates the video
   firmware through this driver at every boot, TZ's auth_and_reset(9) returns 0, and 210 ms after HFI_CTRL_INIT qcdx logs
   "FATAL:Firmware getting out of reset failed in VedHfiReset" (VED ETW trace): the core never
   leaves reset, D3D11 shows one decoder profile instead of 8-11, and Edge plays H.264 in software (D3DStatus 8).
   TrustZone's PAS 9 descriptor has no bring-up hook ; under the Qualcomm
   hypervisor (QHEE 5.8-00274 = the phone's hyp_a) the trapped auth_and_reset runs QHEE's PAS 9 object 0x80095D78 after TZ
   returned 0, and its bring_up video_bring_up 0x8004FD40 -> video_init_and_start 0x8004FE8C does, with plain 32-bit
   register writes (read again from the asm for this file):
     1. firmware window from the ELF: start = lowest loadable p_vaddr, which must be 0 ("Invalid FW addr" otherwise),
        end = highest p_vaddr + p_memsz rounded up to 4 KB (the image runs at device address 0).  2026-12-15 #71: it is
        p_vaddr, not p_paddr (sub_80072258 copies Elf32_Phdr words 1..7 to +0x00 offset, +0x18 vaddr, +0x20 paddr,
        +0x08 filesz, +0x10 memsz, +0x28 flags; video_bring_up reads +0x10 and +0x18); "loadable" is sub_800554F0:
        PT_LOAD, flags bit 20 clear, not the hash segment ([26:24] != 2), segment type [23:21] not 3 or 4, memsz != 0.
        The phone's firmware (C:\Windows\System32\drivers\op8venus\venus-in2010.mbn, D902CC69…) has p_vaddr 0..0x500000
        and p_paddr = 0x0F500000 + p_vaddr; the first version took op8pil's layout base (lowest p_paddr) and so refused
        to start in #71 (venus-el2-fw 0xF500000).
     2. delay 1 us; the core must be halted: 0x0AAC1000 bit 0 (XTSS software reset) set, else "Not halted", no start
     3. sub_800500AC: read 0x0AAB0000 (video wrapper HW version) once; 0x0AAC1028 = FW start, 0x0AAC102C = FW end,
        0x0AAC1020 = CPA start (0), 0x0AAC1024 = CPA end (FW end); if (version >> 17) >= 0x801: 0x0AAC1030 = 0,
        0x0AAC1034 = 0 (non-pixel window)
     4. sub_800501B8 "video_program_sec_sid_register" (only during bring-up): 0x0AAC2090 = 0, 0x0AAC2040..0x0AAC207C = 0
        (16 words), then each with a dummy read first: 0x2024 = 3, 0x2004 = 0x540, 0x2008 = 0x10E, 0x200C = 0x2E,
        0x2018 = 0xED8, 0x201C = 0x3138, 0x2020 = 0x640, 0x2098 = 0, 0x209C = 0, 0x207C = 1, 0x2044 = 1 (read back:
        bit 0 must be set, else QHEE only logs), 0x205C = 1 (same check)
     5. sub_8005036C: dummy read of 0x0AAC1000, then 0x0AAC1000 = 0 (the core leaves reset)
   Its tear_down (0x8004FD04, after PAS shutdown) calls sub_80050300: dummy read of 0x0AAC1000, then 0x0AAC1000 = 1.
   (The dummy reads were added after an offline check against the asm, 2026-12-15.)  QHEE's memory hand-offs (VMID 3 -> 14, the PRNG
   fill of the last page) are hypervisor bookkeeping (no stage 2 here) and are not repeated.  The video firmware reaches
   its carveout at device address 0 through its own SMMU stream (SID 0x2102); at EL2 that route is built by our firmware
   (Mu-Silicium Op8Pkg Op8El2Dxe VenusRoute.inc, QHEE_EL2_VENUS_FW) and this file only checks it (op8route.h).
   Linux does the same register work at EL2 without a hypervisor (drivers/media/platform/qcom/venus/firmware.c
   venus_reset_cpu for IRIS2: the same FW / CPA / non-pixel windows in wrapper_tz_base, then WRAPPER_TZ_XTSS_SW_RESET = 0).

   Rules kept: TrustZone still authenticates the unmodified vendor image; VenusEl2Start runs only after init_image,
   mem_setup and auth_and_reset all returned x0 = 0 and x1 = 0, and no TZ call is skipped, changed or faked.  At EL1 (no
   QHE2 table, or QHE2 does not say CurrentEL 0x8) nothing here writes anything: the hypervisor does the start.
   Logs (\SystemRoot\op8pil.log): venus-el2-qhe2 (CurrentEL field, table bytes), venus-el2-route (why, bank, SMR index),
   venus-el2-fw (start, end), venus-el2-halted (reset register, HW version), venus-el2-sid (0x2044 and 0x205C read
   back), venus-el2-start (reset register after the release), venus-el2-halt (reset register after tear-down).

   t5, 2026-12-16, after test run #73: the release worked (venus-el2-start: 0x1000 reads 0,
   0x102C 0x500000, route bank 60 SMR 109), then the boot never reached the desktop or the network for 2.5 h until the
   power key was held.  The system was not dead at once: LateCheck's 8 s delay logged "late" 21 s after
   entry (13 s late), and op8slpi / op8adsp, which arm the APSS watchdog at every EL2 boot, kept petting it (their
   DelayedWorkQueue liveness test passed) until their 12 minutes were over and they turned it off.  So this version adds
   only the way out and the evidence; the release itself is unchanged:
     - before the first write the APSS watchdog is armed or joined (shared ../common/op8wd.h;
       beat log \??\C:\op8\op8pil-wd.log); no watchdog -> no start (op8wd.h's rule for a DSP release);
     - right after the release a one-shot timer (DPC, so it runs while threads are stuck) is set VENUS_DEADLINE_S ahead;
       when it fires before the trial host has written VENUS_OK_FILE (it does as soon as the desktop answers SSH) it
       forces a bite (BITE_TIME 1 tick, EN 1, RST 1: msm_trigger_wdog_bite), which a joined driver's pets cannot delay;
       the boot then resets (a plain reset into the daily system, or 900E with the download cookie);
     - every beat (5 s) reads the firmware bank's FSR / FAR / FSYNR0 and sGFSR (SMMU reads only, never the video block,
       whose clocks qcdx may have turned off) and logs venus-el2-fault to op8pil.log when they change, and checks
       VENUS_OK_FILE (venus-el2-ok).
   t6, 2026-12-16 (hardware H.264 worked again): the daily build sets VENUS_DEADLINE_S 0 (no forced bite, no need for the
   host's OK file); everything else is t5 (watchdog join, fault beats, release).  Without the switch the t5 deadline of
   200 s is built.
   QHEE's PRNG fill of the last segment (0x4FF000, 32 bytes, through TZ) is still not done in t5: the image's placeholder
   0xDEADD00D is in TZ's hash table (so the fill can only come after auth); one variable at a time. */
#include "../common/op8route.h"
#ifndef VENUS_HARNESS
#include <ntstrsafe.h>
#include "../common/op8wd.h"                          /* t5 */
#endif

#define QHE2_EL2            0x8u            /* QHE2 +32 = CurrentEL as the firmware read it: 0x8 EL2, 0x4 EL1 (Qhe2.c) */
#define VENUS_FW_SID        0x2102u         /* QHEE's SMR 0x84002102, the video firmware's own stream */
#define VENUS_WRAPPER_PHYS  0x0AAB0000ULL   /* DT qcom,venus@aab0000 (pil-tz-generic) reg: wrapper, HW version at +0 */
#define VENUS_TZ_PHYS       0x0AAC0000ULL   /* video wrapper TZ block: XTSS reset +0x1000, windows +0x1020, SIDs +0x2000 */
#define VENUS_TZ_BYTES      0x3000u

static ULONG VenusQheEl = 0xFFFFFFFFu;      /* QHE2 CurrentEL field, read once */
static ULONG64 VenusFwBase = ~0ULL, VenusFwEnd;   /* from VenusEl2Window on the last PAS 9 image (was PasLoad's layout) */
static BOOLEAN VenusStarted;                /* 2026-12-15: set when this driver released the core; VenusEl2Halt only then,
                                               so a boot without the firmware route (daily boot_a) sees no write at all */

/* op8slpi el2.inc QheCurrentEl (op8adsp adsp.inc iteration 35), the same test with this driver's log */
static ULONG VenusQheCurrentEl(VOID)
{
    UCHAR small[64]; PUCHAR t = small; ULONG length = 0, el = 0;
    NTSTATUS s = ExGetSystemFirmwareTable('ACPI', '2EHQ', small, sizeof(small), &length);
    if (s == STATUS_BUFFER_TOO_SMALL && length > sizeof(small) && length <= 0x10000) {
        t = ExAllocatePool2(POOL_FLAG_NON_PAGED, length, 'liPO');
        if (!t) { LogLine("venus-el2-qhe2", 0, length, 0, 1); return 0; }
        s = ExGetSystemFirmwareTable('ACPI', '2EHQ', t, length, &length);
    }
    if (NT_SUCCESS(s) && length >= 36) {
        UCHAR sum = 0; ULONG declared, creator, cel;
        for (ULONG i = 0; i < length; i++) sum = (UCHAR)(sum + t[i]);
        RtlCopyMemory(&declared, t + 4, 4); RtlCopyMemory(&creator, t + 28, 4); RtlCopyMemory(&cel, t + 32, 4);
        BOOLEAN ours = t[0] == 'Q' && t[1] == 'H' && t[2] == 'E' && t[3] == '2' && declared == length && !sum &&
                       RtlCompareMemory(t + 16, "QHEEEL2D", 8) == 8 && creator == 0x45454851u;   /* 'QHEE' */
        if (ours) el = cel;
        LogLine("venus-el2-qhe2", cel, length, ours, 0);
    } else {
        LogLine("venus-el2-qhe2", 0, length, (ULONG)s, 2);
    }
    if (t != small) ExFreePool(t);
    return el;
}

static BOOLEAN VenusEl2(VOID)
{
    if (VenusQheEl == 0xFFFFFFFFu) VenusQheEl = VenusQheCurrentEl();
    return VenusQheEl == QHE2_EL2;
}

/* QHEE video_bring_up's window (step 1) from the raw ELF, called by PasLoad for PAS 9 with op8pil's layout base (the
   p_paddr that lands at the carveout start).  op8pil copies each segment to carveout + (p_paddr - base) and the
   firmware route maps device address A to carveout + A, so every loadable segment must also have
   p_vaddr == p_paddr - base; otherwise no window (no start).  2026-12-15, after #71. */
static VOID VenusEl2Window(const UCHAR *img, ULONG bytes, ULONG64 base)
{
    ULONG64 lo = ~0ULL, hi = 0, phoff = 0;
    ULONG n = 0, bad = 0, e64;
    USHORT phent = 0, phnum = 0;
    VenusFwBase = ~0ULL;
    VenusFwEnd = 0;
    if (bytes < 0x40 || img[0] != 0x7f || img[1] != 'E' || img[2] != 'L' || img[3] != 'F' || (img[4] != 1 && img[4] != 2)) {
        LogLine("venus-el2-elf", ~0ULL, bytes, 0, 1);
        return;
    }
    e64 = img[4] == 2;
    if (e64) {
        RtlCopyMemory(&phoff, img + 0x20, 8); RtlCopyMemory(&phent, img + 0x36, 2); RtlCopyMemory(&phnum, img + 0x38, 2);
    } else {
        ULONG o; RtlCopyMemory(&o, img + 0x1C, 4); phoff = o; RtlCopyMemory(&phent, img + 0x2A, 2); RtlCopyMemory(&phnum, img + 0x2C, 2);
    }
    if (phent != (e64 ? 56u : 32u) || phoff > bytes || (ULONG64)phent * phnum > bytes - phoff) {
        LogLine("venus-el2-elf", ~0ULL, bytes, phnum, 2);
        return;
    }
    for (ULONG i = 0; i < phnum; i++) {
        const UCHAR *p = img + phoff + (ULONG64)i * phent;
        ULONG type, flags;
        ULONG64 vaddr = 0, paddr = 0, memsz = 0;
        RtlCopyMemory(&type, p, 4);
        if (e64) {
            RtlCopyMemory(&flags, p + 4, 4); RtlCopyMemory(&vaddr, p + 16, 8); RtlCopyMemory(&paddr, p + 24, 8); RtlCopyMemory(&memsz, p + 40, 8);
        } else {
            ULONG v, a, m;
            RtlCopyMemory(&v, p + 8, 4); RtlCopyMemory(&a, p + 12, 4); RtlCopyMemory(&m, p + 20, 4); RtlCopyMemory(&flags, p + 24, 4);
            vaddr = v; paddr = a; memsz = m;
        }
        if (type != 1 || (flags & 0x100000u) || (flags & 0x7000000u) == 0x2000000u || ((flags >> 21 & 7u) - 3u) <= 1u || !memsz)
            continue;
        n++;
        if (vaddr < lo) lo = vaddr;
        if (memsz > ~0ULL - 0xfff - vaddr) { bad++; continue; }
        ULONG64 end = (vaddr + memsz + 0xfff) & ~0xfffULL;
        if (end > hi) hi = end;
        if (paddr < base || vaddr != paddr - base) bad++;
    }
    LogLine("venus-el2-elf", lo, hi, n, bad);
    if (n && !bad) {
        VenusFwBase = lo;      /* QHEE: must be 0 (checked in VenusEl2Start) */
        VenusFwEnd = hi;
    }
}

/* ---- t5 (2026-12-16): watchdog, deadline, firmware bank fault registers ------------------------------------------- */
#ifndef VENUS_DEADLINE_S                    /* the daily build sets 0: no forced bite */
#define VENUS_DEADLINE_S    200u            /* release -> forced bite unless the host's OK file appeared */
#endif
#define VENUS_OK_FILE       L"\\??\\C:\\op8\\claude\\venus-ok"
static PDRIVER_OBJECT VenusDriver;          /* set by DriverEntry (op8pil.c) */
#ifndef VENUS_HARNESS
static OP8_WD VenusWd;
static volatile LONG VenusWdStopFlag, VenusOk;
static ULONG VenusWdStage, VenusWdErr;
static ULONG64 VenusT0;                     /* KeQueryInterruptTime when the watchdog was armed (100 ns units) */
static volatile UCHAR *VenusSmmuG, *VenusSmmuCb;   /* APPS SMMU GR0 (read-only) and the firmware bank's page */
static ULONG VenusBank = 0xFFFFFFFFu, VenusLastFsr = 0xFFFFFFFFu, VenusLastFsynr = 0xFFFFFFFFu, VenusLastGfsr = 0xFFFFFFFFu;
static ULONG64 VenusLastFar = ~0ULL;
static KTIMER VenusTimer;
static KDPC VenusDpc;

static ULONG VenusRd(volatile UCHAR *b, ULONG off) { return READ_REGISTER_ULONG((volatile ULONG *)(b + off)); }
static ULONG VenusMs(VOID) { return (ULONG)((KeQueryInterruptTime() - VenusT0) / 10000); }

/* op8wd.h's Say: one text line appended (write-through) to \??\C:\op8\op8pil-venus.log; PASSIVE_LEVEL only */
static VOID VenusSay(PCSTR fmt, ...)
{
    CHAR line[512]; va_list a; size_t left = 0; IO_STATUS_BLOCK io; HANDLE h; OBJECT_ATTRIBUTES oa;
    UNICODE_STRING n = RTL_CONSTANT_STRING(L"\\??\\C:\\op8\\op8pil-venus.log");
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    va_start(a, fmt); RtlStringCbVPrintfExA(line, sizeof(line), NULL, &left, 0, fmt, a); va_end(a);
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                                 FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH | FILE_NON_DIRECTORY_FILE, NULL, 0)))
        return;
    LARGE_INTEGER end; end.HighPart = -1; end.LowPart = FILE_WRITE_TO_END_OF_FILE;
    ZwWriteFile(h, NULL, NULL, NULL, &io, line, (ULONG)(sizeof(line) - left), &end, NULL);
    ZwClose(h);
}
static VOID VenusPut(PCWSTR name, ULONG v) { UNREFERENCED_PARAMETER(name); UNREFERENCED_PARAMETER(v); }   /* no registry writes */
static ULONG VenusSgfsr(VOID) { return VenusSmmuG ? VenusRd(VenusSmmuG, 0x48) : 0; }

/* every beat (op8wd.h thread, PASSIVE_LEVEL): the firmware bank's fault registers, and the host's OK file */
static VOID VenusBeat(OP8_WD *wd, PCHAR text, size_t cb)
{
    UNREFERENCED_PARAMETER(wd);
    ULONG fsr = VenusSmmuCb ? VenusRd(VenusSmmuCb, 0x58) : 0, fsynr = VenusSmmuCb ? VenusRd(VenusSmmuCb, 0x68) : 0;
    ULONG64 far = VenusSmmuCb ? ((ULONG64)VenusRd(VenusSmmuCb, 0x64) << 32 | VenusRd(VenusSmmuCb, 0x60)) : 0;
    ULONG gfsr = VenusSgfsr();
    if (fsr != VenusLastFsr || far != VenusLastFar || fsynr != VenusLastFsynr || gfsr != VenusLastGfsr) {
        VenusLastFsr = fsr; VenusLastFar = far; VenusLastFsynr = fsynr; VenusLastGfsr = gfsr;
        LogLine("venus-el2-fault", fsr, far, fsynr, ((ULONG64)VenusBank << 32) | gfsr);
    }
    if (!VenusOk) {
        UNICODE_STRING n = RTL_CONSTANT_STRING(VENUS_OK_FILE); OBJECT_ATTRIBUTES oa; FILE_NETWORK_OPEN_INFORMATION bi;
        InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
        if (NT_SUCCESS(ZwQueryFullAttributesFile(&oa, &bi))) {   /* wdm.h has the Full form */
            InterlockedExchange(&VenusOk, 1);
            BOOLEAN cancelled = KeCancelTimer(&VenusTimer);
            LogLine("venus-el2-ok", VenusMs(), cancelled, 0, 0);
        }
    }
    RtlStringCbPrintfA(text, cb, "b%lu FSR %#lx FAR %#llx FSYNR0 %#lx sGFSR %#lx | ok %ld", VenusBank, fsr, far, fsynr, gfsr, VenusOk);
}

/* the deadline: no OK from the host -> force the bite (DISPATCH_LEVEL; LogLine reaches only the marker page here) */
static VOID VenusDeadline(PKDPC dpc, PVOID ctx, PVOID a1, PVOID a2)
{
    UNREFERENCED_PARAMETER(dpc); UNREFERENCED_PARAMETER(ctx); UNREFERENCED_PARAMETER(a1); UNREFERENCED_PARAMETER(a2);
    if (VenusOk || !VenusWd.Wdt) return;
    LogLine("venus-el2-bite", VenusMs(), Op8WdRd(&VenusWd, 0x08), Op8WdRd(&VenusWd, 0x14), 0);
    Op8WdWr(&VenusWd, 0x14, 1);             /* WDT_BITE_TIME: one 32 kHz tick */
    Op8WdWr(&VenusWd, 0x08, 1);             /* WDT_EN, bark interrupt masked */
    Op8WdWr(&VenusWd, 0x04, 1);             /* WDT_RST: count from 0 -> bite */
    for (ULONG i = 0; i < 1000; i++) KeStallExecutionProcessor(1000);
    LogLine("venus-el2-bite", VenusMs(), Op8WdRd(&VenusWd, 0x08), Op8WdRd(&VenusWd, 0x0c), 1);   /* only if still here */
}

#ifdef OP8PIL_REARM
/* t8 (2026-12-16, #107): a second Venus start within 12 minutes called Op8WdStart on the same OP8_WD while the first
   thread was still waiting on wd->Quit.  KeInitializeEvent emptied the wait list under it, and the thread's 5 s timeout then
   hit bugcheck 0x139 (3, corrupt LIST_ENTRY; the minidump's bad entry is this event's list head).  End the old thread and
   free its parts first.  The first start of a boot has no thread, so it runs exactly as in t6/t7.  PASSIVE_LEVEL: the caller
   holds PilLock, an event the thread never takes. */
static VOID VenusWdRetire(VOID)
{
    if (!VenusWd.Thread) return;
    ULONG owner = VenusWd.Owner, waited = 0;
    Op8WdStop(&VenusWd);                    /* sets Quit, waits for the thread; an owner turns the watchdog off here */
    while (VenusWd.ItemBusy && waited < 2000) {
        LARGE_INTEGER t; t.QuadPart = -10LL * 10000; KeDelayExecutionThread(KernelMode, FALSE, &t); waited += 10;
    }
    BOOLEAN leak = VenusWd.ItemBusy != 0;   /* the liveness item is still queued: its memory must stay */
    if (!leak && VenusWd.Item) { IoUninitializeWorkItem(VenusWd.Item); ExFreePoolWithTag(VenusWd.Item, 'dwPO'); }
    if (VenusWd.Wdt) MmUnmapIoSpace((PVOID)VenusWd.Wdt, 0x1000);
    VenusWd.Item = NULL; VenusWd.Wdt = NULL; VenusWd.Owner = 0;
    LogLine("venus-el2-rearm", owner, waited, leak, VenusWd.ItemRuns);
}
#endif

/* before the first write: map the SMMU pages the beats read, then arm or join the watchdog; FALSE = no start */
static BOOLEAN VenusWdArm(const OP8_ROUTE_INFO *ri)
{
    PHYSICAL_ADDRESS pa;
#ifdef OP8PIL_REARM
    VenusWdRetire();
    if (VenusSmmuG) { MmUnmapIoSpace((PVOID)VenusSmmuG, 0x1000); VenusSmmuG = NULL; }     /* mapped again below; no reader left */
    if (VenusSmmuCb) { MmUnmapIoSpace((PVOID)VenusSmmuCb, 0x1000); VenusSmmuCb = NULL; }
#endif
    VenusT0 = KeQueryInterruptTime();
    pa.QuadPart = (LONGLONG)OP8_ROUTE_SMMU_PHYS;
    VenusSmmuG = (volatile UCHAR *)MmMapIoSpaceEx(pa, 0x1000, PAGE_READONLY | PAGE_NOCACHE);
    ULONG idr1 = VenusSmmuG ? VenusRd(VenusSmmuG, 0x24) : 0, page = (idr1 & 1u << 31) ? 0x10000 : 0x1000;
    ULONG cbase = page * (2u << (idr1 >> 28 & 7));
    VenusBank = ri->Bank;
    if (VenusSmmuG && page == 0x1000 && ri->Bank < (idr1 & 0xff)) {
        pa.QuadPart = (LONGLONG)(OP8_ROUTE_SMMU_PHYS + cbase + (ULONG64)page * ri->Bank);
        VenusSmmuCb = (volatile UCHAR *)MmMapIoSpaceEx(pa, 0x1000, PAGE_READONLY | PAGE_NOCACHE);
    }
    LogLine("venus-el2-smmu", (ULONG64)OP8_ROUTE_SMMU_PHYS + cbase + (ULONG64)page * ri->Bank, idr1,
            VenusSmmuCb ? VenusRd(VenusSmmuCb, 0x00) : ~0ULL, VenusSmmuCb ? VenusRd(VenusSmmuCb, 0x58) : ~0ULL);   /* SCTLR, FSR */
    VenusWd.Driver = VenusDriver; VenusWd.LogPath = L"\\??\\C:\\op8\\op8pil-wd.log"; VenusWd.Tag = 'dwPO';
    VenusWd.Ms = VenusMs; VenusWd.Say = VenusSay; VenusWd.Put = VenusPut; VenusWd.Beat = VenusBeat; VenusWd.Sgfsr = VenusSgfsr;
    VenusWd.Stop = &VenusWdStopFlag; VenusWd.Stage = &VenusWdStage; VenusWd.Err = &VenusWdErr;
    KeInitializeTimer(&VenusTimer);
    KeInitializeDpc(&VenusDpc, VenusDeadline, NULL);
    BOOLEAN ok = VenusDriver && Op8WdStart(&VenusWd);
    LogLine("venus-el2-wd", ok, VenusWd.Owner, VenusWd.Wdt ? Op8WdRd(&VenusWd, 0x08) : ~0ULL, VenusWd.Wdt ? Op8WdRd(&VenusWd, 0x14) : ~0ULL);
    return ok;
}

/* right after the release */
static VOID VenusWdDeadline(VOID)
{
    if (!VENUS_DEADLINE_S) {                /* t6 daily build: no timer, so no bite; log 0 so the log says which build ran */
        LogLine("venus-el2-deadline", 0, VenusMs(), 0, 0);
        return;
    }
    LARGE_INTEGER due; due.QuadPart = -(LONGLONG)VENUS_DEADLINE_S * 10000000LL;
    KeSetTimer(&VenusTimer, due, &VenusDpc);
    LogLine("venus-el2-deadline", VENUS_DEADLINE_S, VenusMs(), 0, 0);
}
#else  /* VENUS_HARNESS: the harness supplies VenusWdArm / VenusWdDeadline that only record the order */
static BOOLEAN VenusWdArm(const OP8_ROUTE_INFO *ri);
static VOID VenusWdDeadline(VOID);
#endif

/* QHEE video_init_and_start (steps 2-5 above), after TZ's auth_and_reset(9) returned 0 */
static VOID VenusEl2Start(VOID)
{
    if (!VenusEl2()) return;
    OP8_ROUTE_INFO ri;
    RtlZeroMemory(&ri, sizeof(ri));
    BOOLEAN routed = Op8RouteEl2Verify(VENUS_FW_SID, &ri);
    LogLine("venus-el2-route", ri.Why, ri.Bank, ri.Smr, routed);
    if (!routed) return;                                    /* no firmware route: the core would fault, so no start */
    LogLine("venus-el2-fw", VenusFwBase, VenusFwEnd, 0, 0);
    if (VenusFwBase != 0 || !VenusFwEnd || VenusFwEnd > VENUS_BYTES) return;   /* QHEE: "Invalid FW addr" */
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)VENUS_WRAPPER_PHYS;
    volatile ULONG *wr = MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)VENUS_TZ_PHYS;
    volatile ULONG *tz = MmMapIoSpaceEx(pa, VENUS_TZ_BYTES, PAGE_READWRITE | PAGE_NOCACHE);
    if (!wr || !tz) {
        LogLine("venus-el2-map", (ULONG64)wr, (ULONG64)tz, 0, 0);
        if (wr) MmUnmapIoSpace((PVOID)wr, 0x1000);
        if (tz) MmUnmapIoSpace((PVOID)tz, VENUS_TZ_BYTES);
        return;
    }
#define TZR(o) READ_REGISTER_ULONG((volatile ULONG *)&tz[(o) / 4])
#define TZW(o, v) WRITE_REGISTER_ULONG((volatile ULONG *)&tz[(o) / 4], (ULONG)(v))
    KeStallExecutionProcessor(1);                           /* QHEE delay(1) before the halted test */
    ULONG rst = TZR(0x1000);
    ULONG ver = READ_REGISTER_ULONG((volatile ULONG *)&wr[0]);
    LogLine("venus-el2-halted", rst, ver, 0, 0);
    if ((rst & 1) && !VenusWdArm(&ri)) {
        LogLine("venus-el2-nowd", rst, 0, 0, 0);            /* t5: no watchdog, no start (op8wd.h's rule) */
    } else if (rst & 1) {
        /* sub_800500AC: firmware, CPA and (version >> 17 >= 0x801) non-pixel windows */
        TZW(0x1028, 0); TZW(0x102C, VenusFwEnd);
        TZW(0x1020, 0); TZW(0x1024, VenusFwEnd);
        if ((ver >> 17) >= 0x801) { TZW(0x1030, 0); TZW(0x1034, 0); }
        /* sub_800501B8 video_program_sec_sid_register, in the asm's order, dummy reads included */
        TZW(0x2090, 0);
        TZW(0x2040, 0);
        for (ULONG o = 0x2044; o <= 0x207C; o += 4) TZW(o, 0);
        static const USHORT so[] = {0x2024, 0x2004, 0x2008, 0x200C, 0x2018, 0x201C, 0x2020, 0x2098, 0x209C, 0x207C, 0x2044};
        static const ULONG sv[] = {3, 0x540, 0x10E, 0x2E, 0xED8, 0x3138, 0x640, 0, 0, 1, 1};
        for (ULONG i = 0; i < sizeof(so) / sizeof(so[0]); i++) { (VOID)TZR(so[i]); TZW(so[i], sv[i]); }
        ULONG sid0 = TZR(0x2044);
        (VOID)TZR(0x205C); TZW(0x205C, 1);
        ULONG sid1 = TZR(0x205C);
        LogLine("venus-el2-sid", sid0, sid1, 0, 0);
        /* sub_8005036C: out of reset (dummy read first, as the asm) */
        (VOID)TZR(0x1000);
        TZW(0x1000, 0);
        KeMemoryBarrier();
        VenusStarted = TRUE;
        LogLine("venus-el2-start", TZR(0x1000), TZR(0x1028), TZR(0x102C), 0);
        VenusWdDeadline();                                  /* t5: forced bite unless the host says the desktop answered */
    }
#undef TZR
#undef TZW
    MmUnmapIoSpace((PVOID)wr, 0x1000);
    MmUnmapIoSpace((PVOID)tz, VENUS_TZ_BYTES);
}

/* QHEE tear_down 0x8004FD04 after PAS shutdown(9): the core back in reset, so the next start sees it halted */
static VOID VenusEl2Halt(VOID)
{
    if (!VenusStarted || !VenusEl2()) return;   /* only a core this driver started (2026-12-15) */
    VenusStarted = FALSE;
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)VENUS_TZ_PHYS;
    volatile ULONG *tz = MmMapIoSpaceEx(pa, VENUS_TZ_BYTES, PAGE_READWRITE | PAGE_NOCACHE);
    if (!tz) { LogLine("venus-el2-map", 0, 0, 0, 1); return; }
    (VOID)READ_REGISTER_ULONG((volatile ULONG *)&tz[0x1000 / 4]);   /* sub_80050300: dummy read, then 1 */
    WRITE_REGISTER_ULONG((volatile ULONG *)&tz[0x1000 / 4], 1);
    KeMemoryBarrier();
    LogLine("venus-el2-halt", READ_REGISTER_ULONG((volatile ULONG *)&tz[0x1000 / 4]), 0, 0, 0);
    MmUnmapIoSpace((PVOID)tz, VENUS_TZ_BYTES);
}
