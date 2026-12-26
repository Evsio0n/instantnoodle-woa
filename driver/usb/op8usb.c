/* SPDX-License-Identifier: MIT */
/*
 * op8usb.sys -- OnePlus 8 (IN2010) USB host setup. Windows URS owns DWC3.
 * This driver never touches the controller or switches VBUS directly.
 *
 * usb-start.ps1 starts the service once per operation. Mode 2 routes USB
 * stream 0 through the apps SMMU. Mode 6 configures PM8150B Type-C.
 * The service key supplies Mode, TypecMode and VconnHw and receives Err,
 * register snapshots and (in Mode 2) Routed. Both modes write
 * C:\op8\op8usb.log and, if mapped, the OP8USB01 log in the UEFI marker.
 */
#include <ntddk.h>
#include <ntstrsafe.h>

#define GCC_USB   0x0010f000ULL
#define SMMU_PHYS 0x15000000ULL
#define USB_SID   0x0u
#define MARK_OFF  0xf000u
#define MARK_SIZE 0x1000u

static PUNICODE_STRING Key;
static CHAR Log[16384];
static SIZE_T At;
static volatile UCHAR *Mark;
static ULONG MarkUsed;

static VOID SaveValue(PCWSTR n, ULONG v)
{
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, Key->Buffer, n, REG_DWORD, &v, sizeof(v));
}

static ULONG ReadValue(PCWSTR n, ULONG def)
{
    ULONG v = def, z = def;
    RTL_QUERY_REGISTRY_TABLE q[2];
    RtlZeroMemory(q, sizeof(q));
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    q[0].Name = (PWSTR)n;
    q[0].EntryContext = &v;
    q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD;
    q[0].DefaultData = &z;
    q[0].DefaultLength = sizeof(z);
    RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, Key->Buffer, q, NULL, NULL);
    return v;
}

/* ACPI OP8H holds the marker base at byte 36. The USB page starts at +0xf000. */
static VOID MarkerMap(VOID)
{
    UCHAR table[44] = {0};
    ULONG length = 0;
    UINT64 address;
    if (!NT_SUCCESS(ExGetSystemFirmwareTable('ACPI', 'H8PO', table, sizeof(table), &length)) ||
        length != sizeof(table) || table[0] != 'O' || table[1] != 'P' || table[2] != '8' || table[3] != 'H')
        return;
    RtlCopyMemory(&address, table + 36, sizeof(address));
    if (address < 0x80000000ULL || address > 0xffff0000ULL || (address & 4095))
        return;
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)address + MARK_OFF;
    volatile UCHAR *m = MmMapIoSpaceEx(pa, MARK_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (!m)
        return;
    ULONG64 head = READ_REGISTER_ULONG64((volatile ULONG64 *)m);
    if (head != 0 && head != 0x313042535538504fULL) {
        MmUnmapIoSpace((PVOID)m, MARK_SIZE);
        return;
    }
    WRITE_REGISTER_ULONG64((volatile ULONG64 *)m, 0x313042535538504fULL); /* 'OP8USB01' */
    WRITE_REGISTER_ULONG64((volatile ULONG64 *)(m + 8), 0);
    Mark = m;
}

static KSPIN_LOCK SayLock;

static VOID LogPrint(PCSTR f, ...)
{
    va_list a;
    size_t left;
    KIRQL irql;
    KeAcquireSpinLock(&SayLock, &irql);
    SIZE_T from = At;
    va_start(a, f);
    RtlStringCbVPrintfExA(Log + At, sizeof(Log) - At, NULL, &left, 0, f, a);
    va_end(a);
    At = sizeof(Log) - left;
    if (Mark) {
        for (SIZE_T i = from; i < At && MarkUsed < MARK_SIZE - 0x10; i++)
            WRITE_REGISTER_UCHAR(Mark + 0x10 + MarkUsed++, (UCHAR)Log[i]);
        WRITE_REGISTER_ULONG64((volatile ULONG64 *)(Mark + 8), MarkUsed);
        __asm__ volatile("dsb sy" ::: "memory");
    }
    KeReleaseSpinLock(&SayLock, irql);
}

static VOID LogFlush(VOID)
{
    UNICODE_STRING n;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;
    RtlInitUnicodeString(&n, L"\\??\\C:\\op8\\op8usb.log");
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(
            &h, GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OVERWRITE_IF,
            FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_WRITE_THROUGH, NULL, 0))) {
        ZwWriteFile(h, NULL, NULL, NULL, &io, Log, (ULONG)At, NULL, NULL);
        ZwClose(h);
    }
}

static volatile UCHAR *MapRegisters(ULONGLONG p, SIZE_T n, BOOLEAN rw)
{
    PHYSICAL_ADDRESS a;
    a.QuadPart = (LONGLONG)p;
    return MmMapIoSpaceEx(a, n, (rw ? PAGE_READWRITE : PAGE_READONLY) | PAGE_NOCACHE);
}

static ULONG ReadReg(volatile UCHAR *b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }

static VOID WriteReg(volatile UCHAR *b, ULONG o, ULONG v)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(b + o), v);
    __asm__ volatile("dsb sy" ::: "memory");
}

static VOID Sleep(ULONG ms)
{
    LARGE_INTEGER t;
    t.QuadPart = -(LONGLONG)ms * 10000;
    KeDelayExecutionThread(KernelMode, FALSE, &t);
}

static ULONG NowMs(VOID) { return (ULONG)(KeQueryInterruptTime() / 10000); }

/* Both modes record the GCC snapshot. Only Mode 2 gates a new route on it.
   Linux gcc-sm8250.c: usb30_prim_gdsc bit 31 is PWR_ON, CBCR bit 31 is CLK_OFF. */
static BOOLEAN Survey(VOID)
{
    static const struct {
        ULONG off;
        PCWSTR reg;
    } c[] = {{0xf004, L"Gdsc"},     {0xf010, L"Master"},    {0xf018, L"Sleep"},
             {0xf01c, L"MockUtmi"}, {0xf054, L"PhyAux"},    {0xf058, L"PhyComAux"},
             {0xf05c, L"PhyPipe"},  {0xf07c, L"CfgNocAxi"}, {0xf080, L"AggreAxi"}};

    volatile UCHAR *gcc = MapRegisters(GCC_USB, 0x1000, FALSE);
    if (!gcc) {
        SaveValue(L"Err", 1);
        return FALSE;
    }
    ULONG v[RTL_NUMBER_OF(c)];
    for (ULONG i = 0; i < RTL_NUMBER_OF(c); i++) {
        v[i] = ReadReg(gcc, c[i].off - 0xf000);
        SaveValue(c[i].reg, v[i]);
    }
    MmUnmapIoSpace((PVOID)gcc, 0x1000);
    BOOLEAN on = (v[0] >> 31) & 1 && !(v[1] >> 31) && !(v[6] >> 31) && !(v[7] >> 31) && !(v[8] >> 31);
    LogPrint("power: gdsc %s, master %s, pipe %s, axi %s\n", v[0] >> 31 ? "ON" : "off", v[1] >> 31 ? "OFF" : "running",
             v[6] >> 31 ? "OFF" : "running", (v[7] | v[8]) >> 31 ? "OFF" : "running");
    SaveValue(L"Readable", on);
    if (!on) {
        LogPrint("controller registers NOT read (power or clocks off)\n");
        return FALSE;
    }
    return TRUE;
}

/* ---- SMMU stream 0 (Linux sm8250.dtsi: usb_1 iommus <&apps_smmu 0x0 0x0>) ---- */
static ULONG SmPage, SmGroups, SmCbBase;
static volatile UCHAR *SmMap;
static SIZE_T SmSpan;

/* IDR0[7:0] gives at most 255 groups. SMR/S2CR end below 0x1000,
   and even CBAR[255] at 0x13fc fits in the 0x2000 survey mapping. */
static LONG SmmuSurvey(VOID)
{
    volatile UCHAR *g = MapRegisters(SMMU_PHYS, 0x2000, FALSE);
    if (!g)
        return -2;
    ULONG scr0 = ReadReg(g, 0), idr0 = ReadReg(g, 0x20), idr1 = ReadReg(g, 0x24), groups = idr0 & 0xff;
    LONG hit = -1;
    LogPrint("smmu sCR0 %08lx (USFCFG %lu CLIENTPD %lu) IDR0 %08lx IDR1 %08lx, %lu stream groups\n", scr0,
             scr0 >> 10 & 1, scr0 & 1, idr0, idr1, groups);
    SaveValue(L"SmmuScr0", scr0);
    LogPrint("smmu sGFSR %08lx sGFSYNR0 %08lx sGFSYNR1 %08lx (stream %#lx) sGFSYNR2 %08lx sGFAR %08lx:%08lx\n",
             ReadReg(g, 0x48), ReadReg(g, 0x50), ReadReg(g, 0x54), ReadReg(g, 0x54) & 0xffff, ReadReg(g, 0x58),
             ReadReg(g, 0x44), ReadReg(g, 0x40));
    SaveValue(L"SmmuGfsr", ReadReg(g, 0x48));
    SaveValue(L"SmmuGfsynr1", ReadReg(g, 0x54));
    if (idr0 == 0xffffffff) {
        LogPrint("smmu: invalid IDR0, skipping stream groups\n");
        SaveValue(L"SmmuHit", (ULONG)-2);
        MmUnmapIoSpace((PVOID)g, 0x2000);
        return -2;
    }
    for (ULONG i = 0; i < groups; i++) {
        ULONG smr = ReadReg(g, 0x800 + 4 * i), id = smr & 0x7fff, mask = smr >> 16 & 0x7fff;
        if (!(smr & 1u << 31) || ((id ^ USB_SID) & ~mask & 0x7fff))
            continue;
        ULONG s2cr = ReadReg(g, 0xc00 + 4 * i);
        LogPrint("smmu slot %lu smr %08lx (id %#lx mask %#lx) s2cr %08lx (type %lu bank %lu) cbar %08lx\n", i, smr, id,
                 mask, s2cr, s2cr >> 16 & 3, s2cr & 0xff, ReadReg(g, 0x1000 + 4 * (s2cr & 0xff)));
        if (hit < 0)
            hit = (LONG)i;
    }
    if (hit < 0)
        LogPrint("smmu: no stream-match entry covers stream 0\n");
    SaveValue(L"SmmuHit", (ULONG)hit);
    MmUnmapIoSpace((PVOID)g, 0x2000);
    return hit;
}

/* Install a bypass route in an unused slot and context bank. Leave it
   in place across service stops because the host can continue DMA. */
static BOOLEAN RouteUsb(VOID)
{
    volatile UCHAR *g = MapRegisters(SMMU_PHYS, 0x2000, FALSE);
    if (!g)
        return FALSE;
    ULONG scr0 = ReadReg(g, 0), idr0 = ReadReg(g, 0x20), idr1 = ReadReg(g, 0x24);
    SmGroups = idr0 & 0xff;
    SmPage = (idr1 & 1u << 31) ? 0x10000 : 0x1000;
    ULONG banks = idr1 & 0xff;
    MmUnmapIoSpace((PVOID)g, 0x2000);
    if (idr0 == 0xffffffff || !(idr0 & 1u << 27) || (scr0 & 1u << 3) || !SmGroups || banks < 63) {
        LogPrint("smmu: unexpected scr0 %#lx idr0 %#lx idr1 %#lx\n", scr0, idr0, idr1);
        return FALSE;
    }
    SmSpan = (SIZE_T)SmPage * (2u << (idr1 >> 28 & 7)) * 2;
    SmCbBase = SmPage * (2u << (idr1 >> 28 & 7));
    if (SmCbBase + 63u * SmPage > SmSpan) {
        LogPrint("smmu: bank 62 outside mapping\n");
        return FALSE;
    }
    volatile UCHAR *m = MapRegisters(SMMU_PHYS, SmSpan, TRUE);
    if (!m)
        return FALSE;
    LONG slot = -1;
    for (LONG i = (LONG)SmGroups - 1; i >= 0; i--) {
        ULONG smr = ReadReg(m, 0x800 + 4 * i);
        if (!(smr & 1u << 31)) {
            if (slot < 0)
                slot = i;
            continue;
        }
        if ((((smr & 0x7fff) ^ USB_SID) & ~(smr >> 16 & 0x7fff) & 0x7fff) == 0) {
            LogPrint("smmu: slot %ld already matches stream 0: left alone\n", i);
            MmUnmapIoSpace((PVOID)m, SmSpan);
            return FALSE;
        }
    }
    ULONG cb = 0;
    for (ULONG c = 62; c >= 57 && !cb; c--) {
        if (ReadReg(m, SmPage + 4 * c) != 0)
            continue;
        BOOLEAN routed = FALSE;
        for (ULONG i = 0; i < SmGroups && !routed; i++)
            routed = (ReadReg(m, 0x800 + 4 * i) & 1u << 31) && (ReadReg(m, 0xc00 + 4 * i) & 0x300ff) == c;
        if (!routed)
            cb = c;
    }
    if (slot < 0 || !cb) {
        LogPrint("smmu: no free slot (%ld) or bank in 57..62\n", slot);
        MmUnmapIoSpace((PVOID)m, SmSpan);
        return FALSE;
    }
    WriteReg(m, SmCbBase + SmPage * cb,
             2u << 22 | 1u << 20 | 0xfu << 16); /* SCTLR: M 0, bypass attributes Normal WB, inner shareable */
    WriteReg(m, SmPage + 4 * cb, 1u << 16);     /* CBAR: S1 translate, S2 bypass */
    WriteReg(m, 0xc00 + 4 * slot, cb);
    WriteReg(m, 0x800 + 4 * slot, 1u << 31 | USB_SID);
    __asm__ volatile("dsb sy; isb" ::: "memory");
    LogPrint("smmu: stream 0 -> slot %ld (smr %#lx s2cr %#lx) -> bank %lu (cbar %#lx sctlr %#lx fsr %#lx)\n", slot,
             ReadReg(m, 0x800 + 4 * slot), ReadReg(m, 0xc00 + 4 * slot), cb, ReadReg(m, SmPage + 4 * cb),
             ReadReg(m, SmCbBase + SmPage * cb), ReadReg(m, SmCbBase + SmPage * cb + 0x58));
    SaveValue(L"UsbSlot", (ULONG)slot);
    SaveValue(L"UsbBank", cb);
    SmMap = m;
    return TRUE;
}

/* ---- PM8150B over the SPMI arbiter v5 (as the firmware's ReturnFastboot.c): Type-C 0x215, DCDC/OTG 0x211 ---- */
#define SPMI_CORE  0x0c440000ULL /* channel n's peripheral: 0x900 + 4n, [19:8] */
#define SPMI_CNFG  0x0c40a000ULL /* channel n's owner: 0x700 + 4n, [2:0] (0 = apps) */
#define SPMI_OBS   0x0e600000ULL /* reads: 0x80 per channel */
#define SPMI_CHNLS 0x0c600000ULL /* writes: 0x10000 per channel */

static LONG SpmiChannel(ULONG id, BOOLEAN writable)
{
    volatile UCHAR *core = MapRegisters(SPMI_CORE, 0x2000, FALSE), *cnfg = MapRegisters(SPMI_CNFG, 0x1000, FALSE);
    LONG ch = -1;
    if (core && cnfg && (ReadReg(core, 0) >> 28) == 5)
        for (ULONG n = 0; n < 512 && ch < 0; n++) {
            ULONG map = ReadReg(core, 0x900 + 4 * n);
            if (map && (map >> 8 & 0xfff) == id && (!writable || (ReadReg(cnfg, 0x700 + 4 * n) & 7) == 0))
                ch = (LONG)n;
        }
    if (core)
        MmUnmapIoSpace((PVOID)core, 0x2000);
    if (cnfg)
        MmUnmapIoSpace((PVOID)cnfg, 0x1000);
    return ch;
}

static BOOLEAN SpmiDone(volatile UCHAR *c)
{
    for (ULONG i = 0; i < 2000; i++) {
        ULONG st = ReadReg(c, 8);
        if (st & 1)
            return (st & 0xe) == 0;
        KeStallExecutionProcessor(1);
    }
    return FALSE;
}

static BOOLEAN SpmiRead(LONG ch, UCHAR reg, UCHAR *v)
{
    if (ch < 0)
        return FALSE;
    ULONGLONG a = SPMI_OBS + 0x80ULL * (ULONG)ch;
    volatile UCHAR *page = MapRegisters(a & ~0xfffULL, 0x1000, TRUE);
    if (!page)
        return FALSE;
    volatile UCHAR *r = page + (a & 0xfff);
    WriteReg(r, 0, 1u << 27 | (ULONG)reg << 4);
    BOOLEAN ok = SpmiDone(r);
    if (ok)
        *v = (UCHAR)ReadReg(r, 0x18);
    MmUnmapIoSpace((PVOID)page, 0x1000);
    return ok;
}

static BOOLEAN SpmiWriteOnce(LONG ch, UCHAR reg, UCHAR v)
{
    if (ch < 0)
        return FALSE;
    volatile UCHAR *w = MapRegisters(SPMI_CHNLS + 0x10000ULL * (ULONG)ch, 0x1000, TRUE);
    if (!w)
        return FALSE;
    WriteReg(w, 0x10, v);
    WriteReg(w, 0, (ULONG)reg << 4);
    BOOLEAN ok = SpmiDone(w);
    MmUnmapIoSpace((PVOID)w, 0x1000);
    UCHAR back = 0;
    return ok && SpmiRead(ch, reg, &back) && back == v;
}

static BOOLEAN SpmiWrite(LONG ch, UCHAR reg, UCHAR v)
{
    for (ULONG i = 0; i < 3; i++)
        if (SpmiWriteOnce(ch, reg, v))
            return TRUE;
    return FALSE;
}

static LONG TcCh = -1, OtgCh = -1;

static BOOLEAN TcConfigRead(UCHAR reg, UCHAR *v)
{
    for (ULONG i = 0; i < 3; i++)
        if (SpmiRead(TcCh, reg, v))
            return TRUE;
    return FALSE;
}

static UCHAR ReadTypecReg(UCHAR r)
{
    UCHAR v = 0xee;
    SpmiRead(TcCh, r, &v);
    return v;
}

static UCHAR ReadOtgReg(UCHAR r)
{
    UCHAR v = 0xee;
    SpmiRead(OtgCh, r, &v);
    return v;
}

static VOID LogTypecState(PCSTR when)
{
    UCHAR snk = ReadTypecReg(0x06), src = ReadTypecReg(0x08), sm = ReadTypecReg(0x09), sms = ReadTypecReg(0x0a),
          misc = ReadTypecReg(0x0b), mode = ReadTypecReg(0x44);
    LogPrint(
        "[%lu] typec %s: SNK %02x SRC %02x SM %02x (attached %u) SM_STATUS %02x (vsafe5v %u vsafe0v %u) MISC %02x (cc %u orientation %u %s, vbus %u) MODE_CFG %02x\n",
        NowMs(), when, snk, src, sm, sm >> 5 & 1, sms, sms >> 5 & 1, sms >> 6 & 1, misc, misc & 1, misc >> 1 & 1,
        misc >> 6 & 1 ? "source" : "sink", misc >> 5 & 1, mode);
    LogPrint("[%lu] otg %s: STATUS %02x CMD_OTG %02x CURRENT_LIMIT %02x OTG_CFG %02x\n", NowMs(), when,
             ReadOtgReg(0x09), ReadOtgReg(0x40), ReadOtgReg(0x52), ReadOtgReg(0x53));
    SaveValue(L"TcMisc", misc);
    SaveValue(L"TcSrc", src);
    SaveValue(L"OtgCmd", ReadOtgReg(0x40));
}

/* Mode 6: restart dual-role toggling (default 0x10, Try.SNK).
   The PMIC handles VBUS. An attached sink is optional at boot. */
static ULONG TypecDrp(VOID)
{
    LONG w = SpmiChannel(0x215, TRUE);
    TcCh = SpmiChannel(0x215, FALSE);
    OtgCh = SpmiChannel(0x211, TRUE);
    LogPrint("spmi: Type-C channel %ld (writable %ld), DCDC channel %ld\n", TcCh, w, OtgCh);
    if (w < 0 || TcCh < 0 || OtgCh < 0)
        return 30;
    LogTypecState("before");
    UCHAR want = (UCHAR)ReadValue(L"TypecMode", 0x10), m;
    if (!TcConfigRead(0x44, &m))
        return 31;
    LogPrint(
        "typec cfg: VCONN %02x CRUDE %02x EXIT_STATE %02x CURRSRC %02x INT_EN %02x %02x DEBOUNCE %02x SBU %02x U_USB %02x WATER %02x %02x\n",
        ReadTypecReg(0x46), ReadTypecReg(0x4e), ReadTypecReg(0x50), ReadTypecReg(0x52), ReadTypecReg(0x5e),
        ReadTypecReg(0x60), ReadTypecReg(0x62), ReadTypecReg(0x6a), ReadTypecReg(0x70), ReadTypecReg(0x72),
        ReadTypecReg(0x73));
    /* Linux qcom_pmic_typec_port_start(): default to software control with
       VCONN off. EXIT_STATE selects the CC threshold and tPD debounce. */
    UCHAR vc, ex;
    if (!TcConfigRead(0x46, &vc))
        return 33;
    if (!TcConfigRead(0x50, &ex))
        return 34;
    UCHAR vwant = ReadValue(L"VconnHw", 0) == 1 ? (UCHAR)(vc & ~7) : (UCHAR)((vc & ~3) | 1);
    if (!SpmiWrite(w, 0x46, vwant))
        return 33;
    if (!SpmiWrite(w, 0x50, (UCHAR)(ex | 6)))
        return 34;
    LogPrint("typec: VCONN %02x -> %02x, EXIT_STATE %02x -> %02x\n", vc, ReadTypecReg(0x46), ex, ReadTypecReg(0x50));
    /* Linux qcom_pmic_typec_port_start_toggling: issue TYPEC_DISABLE_CMD before setting MODE_CFG. */
    if (!SpmiWrite(w, 0x44, (UCHAR)((m & 0xe0) | 0x01)))
        return 31;
    Sleep(50);
    if (!SpmiWrite(w, 0x44, (UCHAR)((m & 0xe0) | (want & 0x1f))))
        return 32;
    ULONG t0 = NowMs();
    while (NowMs() - t0 < 3000) {
        UCHAR misc = ReadTypecReg(0x0b);
        if ((misc & 1) && (misc >> 6 & 1))
            break;
        Sleep(20);
    }
    LogPrint("[%lu] MODE_CFG %02x -> %02x; %lu ms\n", NowMs(), m, ReadTypecReg(0x44), NowMs() - t0);
    LogTypecState("after mode");
    return 0; /* MODE_CFG set. The three-second wait only samples attachment. */
}

/* DriverEntry releases everything it maps. Windows stops a legacy service
   only if it has an unload routine, and the script stops op8usb between modes. */
static VOID Unload(PDRIVER_OBJECT d) { UNREFERENCED_PARAMETER(d); }

NTSTATUS DriverEntry(PDRIVER_OBJECT d, PUNICODE_STRING r)
{
    Key = r;
    d->DriverUnload = Unload;
    KeInitializeSpinLock(&SayLock);
    ULONG mode = ReadValue(L"Mode", 0), err;
    if (mode != 2 && mode != 6)
        return STATUS_INVALID_PARAMETER;
    MarkerMap();
    LogPrint("op8usb mode %lu (marker %s)\n", mode, Mark ? "+0xF000" : "not mapped");
    BOOLEAN on = Survey();
    LONG hit = SmmuSurvey();
    if (mode == 2) { /* An existing match counts even when the clocks are off. */
        BOOLEAN routed = hit >= 0 || (on && RouteUsb());
        err = routed ? 0 : (on ? 4 : 11);
        SaveValue(L"Routed", routed);
        LogPrint("stream 0 %s\n", hit >= 0 ? "was already routed" : routed ? "routed now" : "NOT routed");
    } else
        err = TypecDrp();
    if (SmMap) {
        MmUnmapIoSpace((PVOID)SmMap, SmSpan);
        SmMap = NULL;
    }
    SaveValue(L"Err", err);
    LogPrint("done: error %lu\n", err);
    LogFlush();
    if (Mark) {
        MmUnmapIoSpace((PVOID)Mark, MARK_SIZE);
        Mark = NULL;
    }
    return STATUS_SUCCESS; /* The service loads even on setup failure. The script reads Err. */
}
