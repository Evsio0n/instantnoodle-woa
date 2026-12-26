/* SPDX-License-Identifier: MIT */
/*
 * Venus core control for EL2 boots without the Qualcomm hypervisor.
 * PIL handles TrustZone authentication. UEFI supplies the SMMU route
 * for SID 0x2102. This module checks the route but does not create it
 * or reproduce QHEE's VMID transfers or last-page PRNG fill.
 *
 * QHE2 reports the boot exception level. At EL2, use the PAS 9 ELF
 * window to program the video wrapper and release XTSS after authentication.
 * See QHEE video_bring_up (0x8004FD40) and Linux venus_reset_cpu in
 * drivers/media/platform/qcom/venus/firmware.c for the wrapper registers.
 *
 * Log register readbacks and SMMU fault changes through PIL. The APSS
 * watchdog writes setup messages to C:\op8\op8pil-venus.log and periodic
 * status to C:\op8\op8pil-wd.log.
 */
#include "venus_el2.h"
#include "../common/op8route.h"
#include "../common/op8wd.h"
#include <ntstrsafe.h>

#define QHE2_EL2           0x8u          /* QHE2 +32 = CurrentEL as the firmware read it: 0x8 EL2, 0x4 EL1 (Qhe2.c) */
#define VENUS_FW_SID       0x2102u       /* QHEE's SMR 0x84002102, the video firmware's own stream */
#define VENUS_WRAPPER_PHYS 0x0AAB0000ULL /* DT qcom,venus@aab0000 (pil-tz-generic) reg: wrapper, HW version at +0 */
#define VENUS_TZ_PHYS      0x0AAC0000ULL /* video wrapper TZ block: XTSS reset +0x1000, windows +0x1020, SIDs +0x2000 */
#define VENUS_TZ_BYTES     0x3000u

static ULONG VenusQheEl = 0xFFFFFFFFu; /* QHE2 CurrentEL field, read once */
static ULONG64 VenusFwBase = ~0ULL, VenusFwEnd;
static BOOLEAN VenusStarted; /* halt only a core released here */

static ULONG VenusQheCurrentEl(VOID)
{
    UCHAR small[64];
    PUCHAR t = small;
    ULONG length = 0, el = 0;
    NTSTATUS s = ExGetSystemFirmwareTable('ACPI', '2EHQ', small, sizeof(small), &length);
    if (s == STATUS_BUFFER_TOO_SMALL && length > sizeof(small) && length <= 0x10000) {
        t = ExAllocatePool2(POOL_FLAG_NON_PAGED, length, 'liPO');
        if (!t) {
            LogLine("venus-el2-qhe2", 0, length, 0, 1);
            return 0;
        }
        s = ExGetSystemFirmwareTable('ACPI', '2EHQ', t, length, &length);
    }
    if (NT_SUCCESS(s) && length >= 36) {
        UCHAR sum = 0;
        ULONG declared, creator, cel;
        for (ULONG i = 0; i < length; i++)
            sum = (UCHAR)(sum + t[i]);
        RtlCopyMemory(&declared, t + 4, 4);
        RtlCopyMemory(&creator, t + 28, 4);
        RtlCopyMemory(&cel, t + 32, 4);
        BOOLEAN ours = t[0] == 'Q' && t[1] == 'H' && t[2] == 'E' && t[3] == '2' && declared == length && !sum &&
                       RtlCompareMemory(t + 16, "QHEEEL2D", 8) == 8 && creator == 0x45454851u; /* 'QHEE' */
        if (ours)
            el = cel;
        LogLine("venus-el2-qhe2", cel, length, ours, 0);
    } else {
        LogLine("venus-el2-qhe2", 0, length, (ULONG)s, 2);
    }
    if (t != small)
        ExFreePool(t);
    return el;
}

static BOOLEAN VenusEl2(VOID)
{
    if (VenusQheEl == 0xFFFFFFFFu)
        VenusQheEl = VenusQheCurrentEl();
    return VenusQheEl == QHE2_EL2;
}

/* QHEE video_bring_up uses p_vaddr (sub_80072258). The SMMU maps device
   address zero to the start of the reserved region. Each segment must land
   at the offset PasLoad uses for its physical copy, p_paddr - base. */
VOID VenusEl2Window(const UCHAR *img, ULONG bytes, ULONG64 base)
{
    ULONG64 lo = ~0ULL, hi = 0, phoff = 0;
    ULONG n = 0, bad = 0, e64;
    USHORT phent = 0, phnum = 0;
    VenusFwBase = ~0ULL;
    VenusFwEnd = 0;
    if (bytes < 0x40 || img[0] != 0x7f || img[1] != 'E' || img[2] != 'L' || img[3] != 'F' ||
        (img[4] != 1 && img[4] != 2)) {
        LogLine("venus-el2-elf", ~0ULL, bytes, 0, 1);
        return;
    }
    e64 = img[4] == 2;
    if (e64) {
        RtlCopyMemory(&phoff, img + 0x20, 8);
        RtlCopyMemory(&phent, img + 0x36, 2);
        RtlCopyMemory(&phnum, img + 0x38, 2);
    } else {
        ULONG o;
        RtlCopyMemory(&o, img + 0x1C, 4);
        phoff = o;
        RtlCopyMemory(&phent, img + 0x2A, 2);
        RtlCopyMemory(&phnum, img + 0x2C, 2);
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
            RtlCopyMemory(&flags, p + 4, 4);
            RtlCopyMemory(&vaddr, p + 16, 8);
            RtlCopyMemory(&paddr, p + 24, 8);
            RtlCopyMemory(&memsz, p + 40, 8);
        } else {
            ULONG v, a, m;
            RtlCopyMemory(&v, p + 8, 4);
            RtlCopyMemory(&a, p + 12, 4);
            RtlCopyMemory(&m, p + 20, 4);
            RtlCopyMemory(&flags, p + 24, 4);
            vaddr = v;
            paddr = a;
            memsz = m;
        }
        /* sub_800554F0 excludes bit 20, hash segments and types 3 and 4. */
        if (type != 1 || (flags & 0x100000u) || (flags & 0x7000000u) == 0x2000000u || ((flags >> 21 & 7u) - 3u) <= 1u ||
            !memsz)
            continue;
        n++;
        if (vaddr < lo)
            lo = vaddr;
        if (memsz > ~0ULL - 0xfff - vaddr) {
            bad++;
            continue;
        }
        ULONG64 end = (vaddr + memsz + 0xfff) & ~0xfffULL;
        if (end > hi)
            hi = end;
        if (paddr < base || vaddr != paddr - base)
            bad++;
    }
    LogLine("venus-el2-elf", lo, hi, n, bad);
    if (n && !bad) {
        VenusFwBase = lo; /* QHEE: must be 0 (checked in VenusEl2Start) */
        VenusFwEnd = hi;
    }
}

PDRIVER_OBJECT VenusDriver;
static OP8_WD VenusWd;
static volatile LONG VenusWdStopFlag;
static ULONG VenusWdStage, VenusWdErr;
static ULONG64 VenusT0;                          /* watchdog start time in 100 ns units */
static volatile UCHAR *VenusSmmuG, *VenusSmmuCb; /* APPS SMMU GR0 (read-only) and the firmware bank's page */
static ULONG VenusBank = 0xFFFFFFFFu, VenusLastFsr = 0xFFFFFFFFu, VenusLastFsynr = 0xFFFFFFFFu,
             VenusLastGfsr = 0xFFFFFFFFu;
static ULONG64 VenusLastFar = ~0ULL;

static ULONG VenusRd(volatile UCHAR *b, ULONG off) { return READ_REGISTER_ULONG((volatile ULONG *)(b + off)); }

static ULONG VenusMs(VOID) { return (ULONG)((KeQueryInterruptTime() - VenusT0) / 10000); }

static VOID VenusSay(PCSTR fmt, ...)
{
    CHAR line[512];
    va_list a;
    size_t left = 0;
    IO_STATUS_BLOCK io;
    HANDLE h;
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING n = RTL_CONSTANT_STRING(L"\\??\\C:\\op8\\op8pil-venus.log");
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    va_start(a, fmt);
    RtlStringCbVPrintfExA(line, sizeof(line), NULL, &left, 0, fmt, a);
    va_end(a);
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                                 FILE_SHARE_READ, FILE_OPEN_IF,
                                 FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH | FILE_NON_DIRECTORY_FILE, NULL, 0)))
        return;
    LARGE_INTEGER end;
    end.HighPart = -1;
    end.LowPart = FILE_WRITE_TO_END_OF_FILE;
    ZwWriteFile(h, NULL, NULL, NULL, &io, line, (ULONG)(sizeof(line) - left), &end, NULL);
    ZwClose(h);
}

/* SMMU global fault status (sGFSR) for the shared watchdog's fault check. */
static ULONG VenusSgfsr(VOID) { return VenusSmmuG ? VenusRd(VenusSmmuG, 0x48) : 0; }

/* The watchdog thread samples SMMU faults without touching the video block,
   whose clocks can be off between requests. */
static VOID VenusBeat(OP8_WD *wd, PCHAR text, size_t cb)
{
    UNREFERENCED_PARAMETER(wd);
    ULONG fsr = VenusSmmuCb ? VenusRd(VenusSmmuCb, 0x58) : 0, fsynr = VenusSmmuCb ? VenusRd(VenusSmmuCb, 0x68) : 0;
    ULONG64 far = VenusSmmuCb ? ((ULONG64)VenusRd(VenusSmmuCb, 0x64) << 32 | VenusRd(VenusSmmuCb, 0x60)) : 0;
    ULONG gfsr = VenusSgfsr();
    if (fsr != VenusLastFsr || far != VenusLastFar || fsynr != VenusLastFsynr || gfsr != VenusLastGfsr) {
        VenusLastFsr = fsr;
        VenusLastFar = far;
        VenusLastFsynr = fsynr;
        VenusLastGfsr = gfsr;
        LogLine("venus-el2-fault", fsr, far, fsynr, ((ULONG64)VenusBank << 32) | gfsr);
    }
    RtlStringCbPrintfA(text, cb, "b%lu FSR %#lx FAR %#llx FSYNR0 %#lx sGFSR %#lx", VenusBank, fsr, far, fsynr, gfsr);
}

/* Stop the previous thread before Op8WdStart reinitializes its Quit event.
   The caller holds PilLock at PASSIVE_LEVEL. The thread never takes PilLock. */
static VOID VenusWdRetire(VOID)
{
    if (!VenusWd.Thread)
        return;
    ULONG owner = VenusWd.Owner, waited = 0;
    Op8WdStop(&VenusWd); /* sets Quit, waits for the thread; an owner turns the watchdog off here */
    while (VenusWd.ItemBusy && waited < 2000) {
        LARGE_INTEGER t;
        t.QuadPart = -10LL * 10000;
        KeDelayExecutionThread(KernelMode, FALSE, &t);
        waited += 10;
    }
    BOOLEAN leak = VenusWd.ItemBusy != 0; /* the liveness item has not cleared its busy flag: its memory must stay */
    if (!leak && VenusWd.Item) {
        IoUninitializeWorkItem(VenusWd.Item);
        ExFreePoolWithTag(VenusWd.Item, 'dwPO');
    }
    if (VenusWd.Wdt)
        MmUnmapIoSpace((PVOID)VenusWd.Wdt, 0x1000);
    VenusWd.Item = NULL;
    VenusWd.Wdt = NULL;
    VenusWd.Owner = 0;
    LogLine("venus-el2-rearm", owner, waited, leak, VenusWd.ItemRuns);
}

/* Map the SMMU fault registers and arm or join the watchdog before any wrapper write. */
static BOOLEAN VenusWdArm(const OP8_ROUTE_INFO *ri)
{
    PHYSICAL_ADDRESS pa;
    VenusWdRetire();
    if (VenusSmmuG) {
        MmUnmapIoSpace((PVOID)VenusSmmuG, 0x1000);
        VenusSmmuG = NULL;
    } /* mapped again below; no reader left */
    if (VenusSmmuCb) {
        MmUnmapIoSpace((PVOID)VenusSmmuCb, 0x1000);
        VenusSmmuCb = NULL;
    }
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
            VenusSmmuCb ? VenusRd(VenusSmmuCb, 0x00) : ~0ULL,
            VenusSmmuCb ? VenusRd(VenusSmmuCb, 0x58) : ~0ULL); /* SCTLR, FSR */
    VenusWd.Driver = VenusDriver;
    VenusWd.LogPath = L"\\??\\C:\\op8\\op8pil-wd.log";
    VenusWd.Tag = 'dwPO';
    VenusWd.Ms = VenusMs;
    VenusWd.Say = VenusSay;
    VenusWd.Put = NULL;
    VenusWd.Beat = VenusBeat;
    VenusWd.Sgfsr = VenusSgfsr;
    VenusWd.Stop = &VenusWdStopFlag;
    VenusWd.Stage = &VenusWdStage;
    VenusWd.Err = &VenusWdErr;
    BOOLEAN ok = VenusDriver && Op8WdStart(&VenusWd);
    LogLine("venus-el2-wd", ok, VenusWd.Owner, VenusWd.Wdt ? Op8WdRd(&VenusWd, 0x08) : ~0ULL,
            VenusWd.Wdt ? Op8WdRd(&VenusWd, 0x14) : ~0ULL);
    return ok;
}

/* QHEE video_init_and_start (0x8004FE8C) after successful PAS 9 authentication. */
NTSTATUS VenusEl2Start(VOID)
{
    if (!VenusEl2())
        return STATUS_SUCCESS; /* no local reset sequence outside EL2 */
    OP8_ROUTE_INFO ri;
    RtlZeroMemory(&ri, sizeof(ri));
    BOOLEAN routed = Op8RouteEl2Verify(VENUS_FW_SID, &ri);
    LogLine("venus-el2-route", ri.Why, ri.Bank, ri.Smr, routed);
    if (!routed)
        return STATUS_DEVICE_NOT_READY;
    LogLine("venus-el2-fw", VenusFwBase, VenusFwEnd, 0, 0);
    if (VenusFwBase != 0 || !VenusFwEnd || VenusFwEnd > VENUS_BYTES)
        return STATUS_INVALID_IMAGE_FORMAT;
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)VENUS_WRAPPER_PHYS;
    volatile ULONG *wr = MmMapIoSpaceEx(pa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = (LONGLONG)VENUS_TZ_PHYS;
    volatile ULONG *tz = MmMapIoSpaceEx(pa, VENUS_TZ_BYTES, PAGE_READWRITE | PAGE_NOCACHE);
    if (!wr || !tz) {
        LogLine("venus-el2-map", (ULONG64)wr, (ULONG64)tz, 0, 0);
        if (wr)
            MmUnmapIoSpace((PVOID)wr, 0x1000);
        if (tz)
            MmUnmapIoSpace((PVOID)tz, VENUS_TZ_BYTES);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
#define ReadTzReg(o)     READ_REGISTER_ULONG((volatile ULONG *)&tz[(o) / 4])
#define WriteTzReg(o, v) WRITE_REGISTER_ULONG((volatile ULONG *)&tz[(o) / 4], (ULONG)(v))
    KeStallExecutionProcessor(1); /* QHEE delay(1) before the halted test */
    ULONG rst = ReadTzReg(0x1000);
    ULONG ver = READ_REGISTER_ULONG((volatile ULONG *)&wr[0]);
    NTSTATUS status = STATUS_DEVICE_NOT_READY;
    LogLine("venus-el2-halted", rst, ver, 0, 0);
    if ((rst & 1) && !VenusWdArm(&ri)) {
        LogLine("venus-el2-nowd", rst, 0, 0, 0);
    } else if (rst & 1) {
        /* sub_800500AC: firmware, CPA and (version >> 17 >= 0x801) non-pixel windows */
        WriteTzReg(0x1028, 0);
        WriteTzReg(0x102C, VenusFwEnd);
        WriteTzReg(0x1020, 0);
        WriteTzReg(0x1024, VenusFwEnd);
        if ((ver >> 17) >= 0x801) {
            WriteTzReg(0x1030, 0);
            WriteTzReg(0x1034, 0);
        }
        /* sub_800501B8 video_program_sec_sid_register, in the asm's order, dummy reads included */
        WriteTzReg(0x2090, 0);
        WriteTzReg(0x2040, 0);
        for (ULONG o = 0x2044; o <= 0x207C; o += 4)
            WriteTzReg(o, 0);
        static const USHORT so[] = {0x2024, 0x2004, 0x2008, 0x200C, 0x2018, 0x201C,
                                    0x2020, 0x2098, 0x209C, 0x207C, 0x2044};
        static const ULONG sv[] = {3, 0x540, 0x10E, 0x2E, 0xED8, 0x3138, 0x640, 0, 0, 1, 1};
        for (ULONG i = 0; i < sizeof(so) / sizeof(so[0]); i++) {
            (VOID) ReadTzReg(so[i]);
            WriteTzReg(so[i], sv[i]);
        }
        ULONG sid0 = ReadTzReg(0x2044);
        (VOID) ReadTzReg(0x205C);
        WriteTzReg(0x205C, 1);
        ULONG sid1 = ReadTzReg(0x205C);
        LogLine("venus-el2-sid", sid0, sid1, 0, 0);
        /* sub_8005036C: out of reset (dummy read first, as the asm) */
        (VOID) ReadTzReg(0x1000);
        WriteTzReg(0x1000, 0);
        KeMemoryBarrier();
        ULONG end = ReadTzReg(0x102C);
        ULONG base = ReadTzReg(0x1028);
        rst = ReadTzReg(0x1000);
        LogLine("venus-el2-start", rst, base, end, 0);
        if (!(rst & 1)) {
            VenusStarted = TRUE;
            status = STATUS_SUCCESS;
        }
    }
#undef ReadTzReg
#undef WriteTzReg
    MmUnmapIoSpace((PVOID)wr, 0x1000);
    MmUnmapIoSpace((PVOID)tz, VENUS_TZ_BYTES);
    return status;
}

/* QHEE tear_down 0x8004FD04 after PAS shutdown(9): the core back in reset, so the next start sees it halted */
VOID VenusEl2Halt(VOID)
{
    if (!VenusStarted || !VenusEl2())
        return;
    VenusStarted = FALSE;
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)VENUS_TZ_PHYS;
    volatile ULONG *tz = MmMapIoSpaceEx(pa, VENUS_TZ_BYTES, PAGE_READWRITE | PAGE_NOCACHE);
    if (!tz) {
        LogLine("venus-el2-map", 0, 0, 0, 1);
        return;
    }
    (VOID) READ_REGISTER_ULONG((volatile ULONG *)&tz[0x1000 / 4]); /* sub_80050300: dummy read, then 1 */
    WRITE_REGISTER_ULONG((volatile ULONG *)&tz[0x1000 / 4], 1);
    KeMemoryBarrier();
    LogLine("venus-el2-halt", READ_REGISTER_ULONG((volatile ULONG *)&tz[0x1000 / 4]), 0, 0, 0);
    MmUnmapIoSpace((PVOID)tz, VENUS_TZ_BYTES);
}
