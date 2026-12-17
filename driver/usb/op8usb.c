/* SPDX-License-Identifier: MIT */
/* op8usb.sys -- OnePlus 8 (IN2010) primary USB (DWC3 at 0x0A600000) on Windows.
   URS0 (QCOM0497 / PNP0CA1) is _STA 0 in the board DSDT since Windows' USBXHCI start ended in 900E (#96).
   Mode 0 (read only): GCC power and clocks (Linux gcc-sm8250.c: usb30_prim_gdsc 0xf004 bit 31 PWR_ON; CBCRs master 0xf010,
     sleep 0xf018, mock_utmi 0xf01c, phy_aux 0xf054, phy_com_aux 0xf058, phy_pipe 0xf05c, cfg_noc_usb3_prim_axi 0xf07c,
     aggre_usb3_prim_axi 0xf080; bit 31 CLK_OFF); if powered: DWC3 globals, xHCI capability/operational registers, QSCRATCH;
     the apps SMMU's stream-match entries for the controller's stream 0 (sm8250.dtsi usb_1 iommus <&apps_smmu 0x0 0x0>).
     Found 2026-12-02: SMMU sCR0.USFCFG = 1 (unmatched streams fault) and no entry matches stream 0, so any DMA the
     controller does under Windows faults.
   Mode 1 (host start test, no interrupts, everything put back): stream 0 -> a free context bank with SCTLR.M 0 (bypass
     emulation, as op8adsp does for 0x1801); GCTL soft reset + PRTCAPDIR host (exactly what urssynopsys.sys does);
     xHCI HCRST; DCBAA (+ scratchpad pages), command ring, one event ring segment in non-cached memory below 4 GB; RS 1;
     a No Op command through doorbell 0 and its Command Completion Event read back (DMA both ways through the SMMU); ports;
     then RS 0, HCRST, GCTL back to what it was, the SMMU entry and bank back to what they were.
   Mode 2: Mode 1's stream route only (left in place; SMMU registers only; idempotent, registry Routed 1 when an entry
     covers stream 0 afterwards) -- before URS switches to host (C:\op8\usb-start.cmd at boot). Never take
     the route away again while the controller may DMA: the test's teardown (route removed, back to device mode) was
     followed ~3 min later by an interrupt storm on CPU0 and 0x133 DPC_WATCHDOG_VIOLATION (2026-12-02 12:13).
   Modes 0/1 touch the DWC3 only with ReadController = 1 (see Survey).
   Mode 3 (read only): PM8150B Type-C (SID 2 peripheral 0x15) and DCDC/OTG (0x11) registers over the SPMI arbiter.
   Mode 4: VBUS on (Linux qcom_usb_vbus-regulator: OTG_CFG 0x53 bit 1 EN_SRC_CFG 0, CMD_OTG 0x40 bit 0; then
     Type-C SM_STATUS 0x0A vSafe5V within 250 ms) -- only with a sink attached to us as source and no VBUS coming in.
   Mode 5: VBUS off (CMD_OTG bit 0 cleared, vSafe0V).
   Mode 6: Type-C MODE_CFG to dual role + try-sink (TypecMode, default 0x10), wait for a sink (no VBUS change).
   Mode 8: SMMU fault watch (thread on CPU 4..7, 50 ms, changes to the marker); stays loaded until sc stop.
   Mode 7: VBUS by the PMIC's Type-C hardware (EN_SRC_CFG 1, CMD_OTG 0) after restarting dual-role toggling; this is
     the one that works (Mode 4's register enable dropped VBUS on this board).
   Log: C:\op8\op8usb.log and the UEFI marker (ACPI 'OP8H' +36) +0xF000 'OP8USB01' (0x1000 bytes, survives 900E). */
#include <ntddk.h>
#include <ntstrsafe.h>

#define GCC_USB     0x0010f000ULL
#define DWC3_PHYS   0x0a600000ULL
#define QSCR_PHYS   0x0a6f8000ULL
#define SMMU_PHYS   0x15000000ULL
#define USB_SID     0x0u
#define MARK_OFF    0xf000u
#define MARK_SIZE   0x1000u

static PUNICODE_STRING Key;
static CHAR Log[16384]; static SIZE_T At;
static volatile UCHAR *Mark; static ULONG MarkUsed;
static VOID Put(PCWSTR n, ULONG v) { RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, Key->Buffer, n, REG_DWORD, &v, sizeof(v)); }
static ULONG Get(PCWSTR n, ULONG def)
{
    ULONG v = def, z = def; RTL_QUERY_REGISTRY_TABLE q[2]; RtlZeroMemory(q, sizeof(q));
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK; q[0].Name = (PWSTR)n; q[0].EntryContext = &v;
    q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD; q[0].DefaultData = &z; q[0].DefaultLength = sizeof(z);
    RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, Key->Buffer, q, NULL, NULL);
    return v;
}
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
    ULONG64 head = READ_REGISTER_ULONG64((volatile ULONG64 *)m);
    if (head != 0 && head != 0x313042535538504fULL) { MmUnmapIoSpace((PVOID)m, MARK_SIZE); return; }
    WRITE_REGISTER_ULONG64((volatile ULONG64 *)m, 0x313042535538504fULL);   /* 'OP8USB01' */
    WRITE_REGISTER_ULONG64((volatile ULONG64 *)(m + 8), 0);
    Mark = m;
}
static KSPIN_LOCK SayLock;
static VOID Say(PCSTR f, ...)
{
    va_list a; size_t left; KIRQL irql; KeAcquireSpinLock(&SayLock, &irql); SIZE_T from = At;
    va_start(a, f); RtlStringCbVPrintfExA(Log + At, sizeof(Log) - At, NULL, &left, 0, f, a); va_end(a);
    At = sizeof(Log) - left;
    if (Mark) {
        for (SIZE_T i = from; i < At && MarkUsed < MARK_SIZE - 0x10; i++) WRITE_REGISTER_UCHAR(Mark + 0x10 + MarkUsed++, (UCHAR)Log[i]);
        WRITE_REGISTER_ULONG64((volatile ULONG64 *)(Mark + 8), MarkUsed);
        __asm__ volatile("dsb sy" ::: "memory");
    }
    KeReleaseSpinLock(&SayLock, irql);
}
static VOID Flush(VOID)
{
    UNICODE_STRING n; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h;
    RtlInitUnicodeString(&n, L"\\??\\C:\\op8\\op8usb.log");
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OVERWRITE_IF,
                                FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_WRITE_THROUGH, NULL, 0))) {
        ZwWriteFile(h, NULL, NULL, NULL, &io, Log, (ULONG)At, NULL, NULL); ZwClose(h);
    }
}
static volatile UCHAR *Map(ULONGLONG p, SIZE_T n, BOOLEAN rw) { PHYSICAL_ADDRESS a; a.QuadPart = (LONGLONG)p; return MmMapIoSpaceEx(a, n, (rw ? PAGE_READWRITE : PAGE_READONLY) | PAGE_NOCACHE); }
static ULONG Rd(volatile UCHAR *b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }
static VOID Wr(volatile UCHAR *b, ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(b + o), v); __asm__ volatile("dsb sy" ::: "memory"); }
static VOID Wr64(volatile UCHAR *b, ULONG o, ULONG64 v) { Wr(b, o, (ULONG)v); Wr(b, o + 4, (ULONG)(v >> 32)); }
static VOID Sleep(ULONG ms) { LARGE_INTEGER t; t.QuadPart = -(LONGLONG)ms * 10000; KeDelayExecutionThread(KernelMode, FALSE, &t); }
static ULONG Now(VOID) { return (ULONG)(KeQueryInterruptTime() / 10000); }

/* ---- read-only survey ---- */
static BOOLEAN Survey(BOOLEAN full)
{
    static const struct { ULONG off; PCSTR name; PCWSTR reg; } c[] = {
        { 0xf004, "usb30_prim_gdsc", L"Gdsc" }, { 0xf010, "master", L"Master" }, { 0xf018, "sleep", L"Sleep" },
        { 0xf01c, "mock_utmi", L"MockUtmi" }, { 0xf054, "phy_aux", L"PhyAux" }, { 0xf058, "phy_com_aux", L"PhyComAux" },
        { 0xf05c, "phy_pipe", L"PhyPipe" }, { 0xf07c, "cfg_noc_axi", L"CfgNocAxi" }, { 0xf080, "aggre_axi", L"AggreAxi" } };
    volatile UCHAR *gcc = Map(GCC_USB, 0x1000, FALSE);
    if (!gcc) { Put(L"Err", 1); return FALSE; }
    ULONG v[9];
    for (ULONG i = 0; i < 9; i++) { v[i] = Rd(gcc, c[i].off - 0xf000); Put(c[i].reg, v[i]); if (full) Say("gcc %-12s +%#06lx = %08lx\n", c[i].name, c[i].off, v[i]); }
    MmUnmapIoSpace((PVOID)gcc, 0x1000);
    BOOLEAN on = (v[0] >> 31) & 1 && !(v[1] >> 31) && !(v[6] >> 31) && !(v[7] >> 31) && !(v[8] >> 31);
    Say("power: gdsc %s, master %s, pipe %s, axi %s\n", v[0] >> 31 ? "ON" : "off", v[1] >> 31 ? "OFF" : "running",
        v[6] >> 31 ? "OFF" : "running", (v[7] | v[8]) >> 31 ? "OFF" : "running");
    Put(L"Readable", on);
    if (!on) { Say("controller registers NOT read (power or clocks off)\n"); return FALSE; }
    if (!full) return TRUE;
    /* Once URS0 is visible, UrsSynopsys + the Qualcomm PEP own the controller's power: with the device idle the PEP drops
       the bus votes while the GCC bits still read "on", and a read of 0x0A600000 then hangs the bus (2026-12-02 12:25,
       hard hang, no 900E). Controller registers are read only with ReadController = 1 (before URS0 is visible). */
    if (Get(L"ReadController", 0) != 1) { Say("controller registers not read (ReadController 0: URS/PEP own its power)\n"); return TRUE; }
    volatile UCHAR *u = Map(DWC3_PHYS, 0xd000, FALSE), *q = Map(QSCR_PHYS, 0x1000, FALSE);
    if (u) {
        static const struct { ULONG off; PCSTR name; } g[] = { { 0xc120, "GSNPSID" }, { 0xc110, "GCTL" }, { 0xc118, "GSTS" },
            { 0xc200, "GUSB2PHYCFG" }, { 0xc2c0, "GUSB3PIPECTL" }, { 0xc704, "DCTL" }, { 0xc70c, "DSTS" } };
        for (ULONG i = 0; i < 7; i++) Say("dwc3 %-12s +%#06lx = %08lx\n", g[i].name, g[i].off, Rd(u, g[i].off));
        Say("dwc3 GEVNTADR %08lx:%08lx GEVNTSIZ %08lx GEVNTCOUNT %08lx DCFG %08lx DEVTEN %08lx GSBUSCFG0 %08lx\n", Rd(u, 0xc404), Rd(u, 0xc400),
            Rd(u, 0xc408), Rd(u, 0xc40c), Rd(u, 0xc700), Rd(u, 0xc708), Rd(u, 0xc100));
        ULONG cap = Rd(u, 0) & 0xff;
        Say("xhci CAPLENGTH %#lx HCIVERSION %#lx HCSPARAMS1 %08lx HCSPARAMS2 %08lx HCCPARAMS1 %08lx\n", cap, Rd(u, 0) >> 16, Rd(u, 4), Rd(u, 8), Rd(u, 0x10));
        if (cap >= 0x20 && cap < 0x100) Say("xhci USBCMD %08lx USBSTS %08lx PORTSC1 %08lx PORTSC2 %08lx\n", Rd(u, cap), Rd(u, cap + 4), Rd(u, cap + 0x400), Rd(u, cap + 0x410));
        MmUnmapIoSpace((PVOID)u, 0xd000);
    }
    if (q) { Say("qscratch HS_PHY_CTRL %08lx SS_PHY_CTRL %08lx PWR_EVNT_IRQ_STAT %08lx\n", Rd(q, 0x810), Rd(q, 0x830), Rd(q, 0x858)); MmUnmapIoSpace((PVOID)q, 0x1000); }
    return TRUE;
}

/* ---- SMMU: stream 0 ---- */
static ULONG SmSlot = ~0u, SmBank, SmOldSmr, SmOldS2cr, SmOldCbar, SmOldSctlr;
static ULONG SmPage, SmGroups, SmCbBase;
static volatile UCHAR *SmMap; static SIZE_T SmSpan;
static LONG SmmuSurvey(VOID)   /* returns the slot already matching stream 0, -1 if none; logs sCR0 */
{
    volatile UCHAR *g = Map(SMMU_PHYS, 0x2000, FALSE);
    if (!g) return -2;
    ULONG scr0 = Rd(g, 0), idr0 = Rd(g, 0x20), idr1 = Rd(g, 0x24), groups = idr0 & 0xff; LONG hit = -1;
    Say("smmu sCR0 %08lx (USFCFG %lu CLIENTPD %lu) IDR0 %08lx IDR1 %08lx, %lu stream groups\n", scr0, scr0 >> 10 & 1, scr0 & 1, idr0, idr1, groups);
    Put(L"SmmuScr0", scr0);
    Say("smmu sGFSR %08lx sGFSYNR0 %08lx sGFSYNR1 %08lx (stream %#lx) sGFSYNR2 %08lx sGFAR %08lx:%08lx\n", Rd(g, 0x48), Rd(g, 0x50), Rd(g, 0x54), Rd(g, 0x54) & 0xffff, Rd(g, 0x58), Rd(g, 0x44), Rd(g, 0x40));
    Put(L"SmmuGfsr", Rd(g, 0x48)); Put(L"SmmuGfsynr1", Rd(g, 0x54));
    for (ULONG i = 0; i < groups && i < 128; i++) {
        ULONG smr = Rd(g, 0x800 + 4 * i), id = smr & 0x7fff, mask = smr >> 16 & 0x7fff;
        if (!(smr & 1u << 31) || ((id ^ USB_SID) & ~mask & 0x7fff)) continue;
        ULONG s2cr = Rd(g, 0xc00 + 4 * i);
        Say("smmu slot %lu smr %08lx (id %#lx mask %#lx) s2cr %08lx (type %lu bank %lu) cbar %08lx\n", i, smr, id, mask, s2cr, s2cr >> 16 & 3, s2cr & 0xff, Rd(g, 0x1000 + 4 * (s2cr & 0xff)));
        if (hit < 0) hit = (LONG)i;
    }
    if (hit < 0) Say("smmu: no stream-match entry covers stream 0\n");
    Put(L"SmmuHit", (ULONG)hit);
    MmUnmapIoSpace((PVOID)g, 0x2000);
    return hit;
}
static BOOLEAN RouteUsb(VOID)
{
    volatile UCHAR *g = Map(SMMU_PHYS, 0x2000, FALSE);
    if (!g) return FALSE;
    ULONG scr0 = Rd(g, 0), idr0 = Rd(g, 0x20), idr1 = Rd(g, 0x24);
    SmGroups = idr0 & 0xff; SmPage = (idr1 & 1u << 31) ? 0x10000 : 0x1000;
    ULONG banks = idr1 & 0xff;
    MmUnmapIoSpace((PVOID)g, 0x2000);
    if (idr0 == 0xffffffff || !(idr0 & 1u << 27) || (scr0 & 1u << 3) || !SmGroups || SmGroups > 128 || banks < 63) {
        Say("smmu: unexpected scr0 %#lx idr0 %#lx idr1 %#lx\n", scr0, idr0, idr1); return FALSE;
    }
    SmSpan = (SIZE_T)SmPage * (2u << (idr1 >> 28 & 7)) * 2;
    SmCbBase = SmPage * (2u << (idr1 >> 28 & 7));
    volatile UCHAR *m = Map(SMMU_PHYS, SmSpan, TRUE);
    if (!m) return FALSE;
    LONG slot = -1;
    for (LONG i = (LONG)SmGroups - 1; i >= 0; i--) {
        ULONG smr = Rd(m, 0x800 + 4 * i);
        if (!(smr & 1u << 31)) { if (slot < 0) slot = i; continue; }
        if ((((smr & 0x7fff) ^ USB_SID) & ~(smr >> 16 & 0x7fff) & 0x7fff) == 0) { Say("smmu: slot %ld already matches stream 0: left alone\n", i); MmUnmapIoSpace((PVOID)m, SmSpan); return FALSE; }
    }
    ULONG cb = 0;
    for (ULONG c = 62; c >= 57 && !cb; c--) {
        if (Rd(m, SmPage + 4 * c) != 0) continue;
        BOOLEAN routed = FALSE;
        for (ULONG i = 0; i < SmGroups && !routed; i++) routed = (Rd(m, 0x800 + 4 * i) & 1u << 31) && (Rd(m, 0xc00 + 4 * i) & 0x300ff) == c;
        if (!routed) cb = c;
    }
    if (slot < 0 || !cb) { Say("smmu: no free slot (%ld) or bank in 57..62\n", slot); MmUnmapIoSpace((PVOID)m, SmSpan); return FALSE; }
    SmSlot = (ULONG)slot; SmBank = cb;
    SmOldSmr = Rd(m, 0x800 + 4 * slot); SmOldS2cr = Rd(m, 0xc00 + 4 * slot); SmOldCbar = Rd(m, SmPage + 4 * cb); SmOldSctlr = Rd(m, SmCbBase + SmPage * cb);
    Wr(m, SmCbBase + SmPage * cb, 2u << 22 | 1u << 20 | 0xfu << 16);   /* SCTLR: M 0, bypass attributes Normal WB, inner shareable */
    Wr(m, SmPage + 4 * cb, 1u << 16);                                    /* CBAR: S1 translate, S2 bypass */
    Wr(m, 0xc00 + 4 * slot, cb);
    Wr(m, 0x800 + 4 * slot, 1u << 31 | USB_SID);
    __asm__ volatile("dsb sy; isb" ::: "memory");
    Say("smmu: stream 0 -> slot %ld (smr %#lx s2cr %#lx) -> bank %lu (cbar %#lx sctlr %#lx fsr %#lx)\n", slot,
        Rd(m, 0x800 + 4 * slot), Rd(m, 0xc00 + 4 * slot), cb, Rd(m, SmPage + 4 * cb), Rd(m, SmCbBase + SmPage * cb), Rd(m, SmCbBase + SmPage * cb + 0x58));
    Put(L"UsbSlot", (ULONG)slot); Put(L"UsbBank", cb);
    SmMap = m;
    return TRUE;
}
static VOID SmmuFaults(PCSTR when)
{
    if (!SmMap) return;
    Say("smmu %s: sGFSR %#lx sGFSYNR0 %#lx sGFSYNR1 %#lx; bank %lu FSR %#lx FAR %#llx\n", when, Rd(SmMap, 0x48), Rd(SmMap, 0x50), Rd(SmMap, 0x54),
        SmBank, Rd(SmMap, SmCbBase + SmPage * SmBank + 0x58), (ULONG64)Rd(SmMap, SmCbBase + SmPage * SmBank + 0x60) | (ULONG64)Rd(SmMap, SmCbBase + SmPage * SmBank + 0x64) << 32);
}
static VOID UnrouteUsb(VOID)
{
    if (!SmMap || SmSlot == ~0u) return;
    Wr(SmMap, 0x800 + 4 * SmSlot, SmOldSmr);
    Wr(SmMap, 0xc00 + 4 * SmSlot, SmOldS2cr);
    Wr(SmMap, SmPage + 4 * SmBank, SmOldCbar);
    Wr(SmMap, SmCbBase + SmPage * SmBank, SmOldSctlr);
    __asm__ volatile("dsb sy; isb" ::: "memory");
    Say("smmu: slot %lu and bank %lu put back (smr %#lx)\n", SmSlot, SmBank, Rd(SmMap, 0x800 + 4 * SmSlot));
    MmUnmapIoSpace((PVOID)SmMap, SmSpan); SmMap = NULL; SmSlot = ~0u;
}

/* ---- GCTL role (as urssynopsys.sys: CORESOFTRESET pulse, then PRTCAPDIR) ---- */
static VOID SetPrtcap(volatile UCHAR *u, ULONG dir)
{
    ULONG v = Rd(u, 0xc110) | 0x800;
    Wr(u, 0xc110, v); Sleep(1); Wr(u, 0xc110, v & ~0x800u);
    v = Rd(u, 0xc110);
    Wr(u, 0xc110, (v & ~0x3000u) | (dir & 3) << 12);
}
static BOOLEAN WaitBits(volatile UCHAR *b, ULONG o, ULONG mask, ULONG want, ULONG ms, ULONG *last)
{
    ULONG t0 = Now(), v;
    for (;;) { v = Rd(b, o); if ((v & mask) == want) break; if (Now() - t0 > ms) { *last = v; return FALSE; } KeStallExecutionProcessor(50); }
    *last = v; return TRUE;
}


/* ---- PM8150B over the SPMI arbiter v5 (as the firmware's ReturnFastboot.c): Type-C 0x215, DCDC/OTG 0x211 ---- */
#define SPMI_CORE   0x0c440000ULL   /* channel n's peripheral: 0x900 + 4n, [19:8] */
#define SPMI_CNFG   0x0c40a000ULL   /* channel n's owner: 0x700 + 4n, [2:0] (0 = apps) */
#define SPMI_OBS    0x0e600000ULL   /* reads: 0x80 per channel */
#define SPMI_CHNLS  0x0c600000ULL   /* writes: 0x10000 per channel */
static LONG SpmiChannel(ULONG id, BOOLEAN writable)
{
    volatile UCHAR *core = Map(SPMI_CORE, 0x2000, FALSE), *cnfg = Map(SPMI_CNFG, 0x1000, FALSE); LONG ch = -1;
    if (core && cnfg && (Rd(core, 0) >> 28) == 5)
        for (ULONG n = 0; n < 512 && ch < 0; n++) {
            ULONG map = Rd(core, 0x900 + 4 * n);
            if (map && (map >> 8 & 0xfff) == id && (!writable || (Rd(cnfg, 0x700 + 4 * n) & 7) == 0)) ch = (LONG)n;
        }
    if (core) MmUnmapIoSpace((PVOID)core, 0x2000);
    if (cnfg) MmUnmapIoSpace((PVOID)cnfg, 0x1000);
    return ch;
}
static BOOLEAN SpmiDone(volatile UCHAR *c)
{
    for (ULONG i = 0; i < 2000; i++) { ULONG st = Rd(c, 8); if (st & 1) return (st & 0xe) == 0; KeStallExecutionProcessor(1); }
    return FALSE;
}
static BOOLEAN SpmiRead(LONG ch, UCHAR reg, UCHAR *v)
{
    if (ch < 0) return FALSE;
    ULONGLONG a = SPMI_OBS + 0x80ULL * (ULONG)ch;
    volatile UCHAR *page = Map(a & ~0xfffULL, 0x1000, TRUE); if (!page) return FALSE;
    volatile UCHAR *r = page + (a & 0xfff);
    Wr(r, 0, 1u << 27 | (ULONG)reg << 4);
    BOOLEAN ok = SpmiDone(r); if (ok) *v = (UCHAR)Rd(r, 0x18);
    MmUnmapIoSpace((PVOID)page, 0x1000); return ok;
}
static BOOLEAN SpmiWrite(LONG ch, UCHAR reg, UCHAR v)
{
    if (ch < 0) return FALSE;
    volatile UCHAR *w = Map(SPMI_CHNLS + 0x10000ULL * (ULONG)ch, 0x1000, TRUE); if (!w) return FALSE;
    Wr(w, 0x10, v); Wr(w, 0, (ULONG)reg << 4);
    BOOLEAN ok = SpmiDone(w);
    MmUnmapIoSpace((PVOID)w, 0x1000);
    UCHAR back = 0; return ok && SpmiRead(ch, reg, &back) && back == v;
}
static LONG TcCh = -1, OtgCh = -1;
static UCHAR Tc(UCHAR r) { UCHAR v = 0xee; SpmiRead(TcCh, r, &v); return v; }
static UCHAR Otg(UCHAR r) { UCHAR v = 0xee; SpmiRead(OtgCh, r, &v); return v; }
static VOID TypecSay(PCSTR when)
{
    UCHAR snk = Tc(0x06), src = Tc(0x08), sm = Tc(0x09), sms = Tc(0x0a), misc = Tc(0x0b), mode = Tc(0x44);
    Say("[%lu] typec %s: SNK %02x SRC %02x SM %02x (attached %u) SM_STATUS %02x (vsafe5v %u vsafe0v %u) MISC %02x (cc %u orientation %u %s, vbus %u) MODE_CFG %02x\n",
        Now(), when, snk, src, sm, sm >> 5 & 1, sms, sms >> 5 & 1, sms >> 6 & 1, misc, misc & 1, misc >> 1 & 1, misc >> 6 & 1 ? "source" : "sink", misc >> 5 & 1, mode);
    Say("[%lu] otg %s: STATUS %02x CMD_OTG %02x CURRENT_LIMIT %02x OTG_CFG %02x\n", Now(), when, Otg(0x09), Otg(0x40), Otg(0x52), Otg(0x53));
    Put(L"TcMisc", misc); Put(L"TcSrc", src); Put(L"OtgCmd", Otg(0x40));
}
static ULONG Vbus(BOOLEAN on, BOOLEAN force)
{
    TcCh = SpmiChannel(0x215, FALSE); OtgCh = SpmiChannel(0x211, TRUE);
    Say("spmi: Type-C 0x215 channel %ld, DCDC 0x211 channel %ld (apps-owned)\n", TcCh, OtgCh);
    if (TcCh < 0 || OtgCh < 0) return 20;
    TypecSay("before");
    if (!on) {
        UCHAR c = Otg(0x40);
        if (!SpmiWrite(OtgCh, 0x40, c & ~1)) return 21;
        for (ULONG t0 = Now(); !(Tc(0x0a) >> 6 & 1) && Now() - t0 < 250; ) KeStallExecutionProcessor(100);
        TypecSay("after off"); return 0;
    }
    UCHAR misc = Tc(0x0b), src = Tc(0x08);
    BOOLEAN sinkThere = (misc & 1) && (misc >> 6 & 1) && (src & 0x0c), vbusIn = misc >> 5 & 1;
    if (vbusIn || (!sinkThere && !force)) { Say("vbus: not switched on (sink attached as source %u, VBUS already present %u)\n", sinkThere, vbusIn); return 22; }
    UCHAR cfg = Otg(0x53);
    if ((cfg & 2) && !SpmiWrite(OtgCh, 0x53, cfg & ~2)) return 23;   /* OTG enable source: the command register */
    if (!SpmiWrite(OtgCh, 0x40, Otg(0x40) | 1)) return 24;
    ULONG t0 = Now(); while (!(Tc(0x0a) >> 5 & 1) && Now() - t0 < 250) KeStallExecutionProcessor(100);
    TypecSay("after on");
    Put(L"VbusMs", Now() - t0);
    return (Tc(0x0a) >> 5 & 1) ? 0 : 25;
}
/* Mode 6: the Type-C port out of sink-only (found MODE_CFG 0x02 = EN_SNK_ONLY under Windows, so an OTG adapter's Rd is
   never seen) into dual role with try-sink (0x10, the firmware TrySink value: a charger or a host still makes us the
   sink), wait up to 2 s for a sink to attach to us as source, then VBUS on as Mode 4. */
static ULONG TypecDrp(VOID)
{
    LONG w = SpmiChannel(0x215, TRUE);
    TcCh = SpmiChannel(0x215, FALSE); OtgCh = SpmiChannel(0x211, TRUE);
    Say("spmi: Type-C channel %ld (writable %ld), DCDC channel %ld\n", TcCh, w, OtgCh);
    if (w < 0 || OtgCh < 0) return 30;
    TypecSay("before");
    UCHAR want = (UCHAR)Get(L"TypecMode", 0x10), m = Tc(0x44);
    Say("typec cfg: VCONN %02x CRUDE %02x EXIT_STATE %02x CURRSRC %02x INT_EN %02x %02x DEBOUNCE %02x SBU %02x U_USB %02x WATER %02x %02x\n",
        Tc(0x46), Tc(0x4e), Tc(0x50), Tc(0x52), Tc(0x5e), Tc(0x60), Tc(0x62), Tc(0x6a), Tc(0x70), Tc(0x72), Tc(0x73));
    /* as Linux qcom_pmic_typec_port_start(): VCONN under software control and off (found 0x03 = on: an HDMI adapter
       then read as Ra-Ra "audio accessory" and never answered PD), CC threshold 1.6 V + tPD debounce (EXIT_STATE |= 0x06) */
    UCHAR vc = Tc(0x46), ex = Tc(0x50);
    UCHAR vwant = Get(L"VconnHw", 0) == 1 ? (UCHAR)(vc & ~7) : (UCHAR)((vc & ~3) | 1);   /* VconnHw: the Type-C state machine applies VCONN at attach */
    SpmiWrite(w, 0x46, vwant); SpmiWrite(w, 0x50, (UCHAR)(ex | 6));
    Say("typec: VCONN %02x -> %02x, EXIT_STATE %02x -> %02x\n", vc, Tc(0x46), ex, Tc(0x50));
    /* as Linux qcom_pmic_typec_port_start_toggling: TYPEC_DISABLE_CMD first so the state machine toggles at least once */
    if (!SpmiWrite(w, 0x44, (UCHAR)((m & 0xe0) | 0x01))) return 31;
    Sleep(50);
    if (!SpmiWrite(w, 0x44, (UCHAR)((m & 0xe0) | (want & 0x1f)))) return 32;
    ULONG t0 = Now();
    while (Now() - t0 < 3000) { UCHAR misc = Tc(0x0b); if ((misc & 1) && (misc >> 6 & 1)) break; Sleep(20); }
    Say("[%lu] MODE_CFG %02x -> %02x; %lu ms\n", Now(), m, Tc(0x44), Now() - t0);
    TypecSay("after mode");
    return 0;
}
/* Mode 7: VBUS by the PMIC's own Type-C hardware (as the board leaves it: OTG_CFG 0x53 bit 1 EN_SRC_CFG 1). Seen
   2026-12-02 12:42: with MODE_CFG 0x10 the OTG adapter attached (SRC 0x24, MISC 0xcb source) and vSafe5V came up by
   itself; moving the enable to CMD_OTG (Linux's way) dropped VBUS instead. So: CMD_OTG 0, EN_SRC_CFG 1, restart toggling
   in dual role + try-sink, wait up to 5 s for attach and vSafe5V. */
static ULONG HwVbus(VOID)
{
    LONG w = SpmiChannel(0x215, TRUE);
    TcCh = SpmiChannel(0x215, FALSE); OtgCh = SpmiChannel(0x211, TRUE);
    if (w < 0 || OtgCh < 0) return 40;
    TypecSay("before");
    UCHAR c = Otg(0x40), cfg = Otg(0x53);
    if ((c & 1) && !SpmiWrite(OtgCh, 0x40, c & ~1)) return 41;
    if (!(cfg & 2) && !SpmiWrite(OtgCh, 0x53, cfg | 2)) return 42;
    UCHAR m = Tc(0x44), want = (UCHAR)Get(L"TypecMode", 0x10);
    if (!SpmiWrite(w, 0x44, (UCHAR)((m & 0xe0) | 0x01))) return 43;
    Sleep(50);
    if (!SpmiWrite(w, 0x44, (UCHAR)((m & 0xe0) | (want & 0x1f)))) return 44;
    ULONG t0 = Now(), at = 0;
    while (Now() - t0 < 5000) {
        UCHAR misc = Tc(0x0b), sms = Tc(0x0a);
        if (!at && (misc & 1)) { at = Now() - t0; Say("[%lu] attached after %lu ms (MISC %02x SRC %02x)\n", Now(), at, misc, Tc(0x08)); }
        if ((misc & 1) && (sms >> 5 & 1)) { Say("[%lu] vSafe5V after %lu ms\n", Now(), Now() - t0); break; }
        Sleep(20);
    }
    TypecSay("after");
    Put(L"VbusMs", Now() - t0);
    return (Tc(0x0a) >> 5 & 1) ? 0 : 45;
}
/* ---- Mode 8: SMMU fault watch (2026-12-02) ----
   Both 0x133s (12:13, 13:17) were CPU0 interrupt storms inside qcsmmu8250's ISR (+0x35d0: WPP + WdfInterruptQueueDpcForIsr,
   nothing that silences the source), i.e. some SMMU fault kept the interrupt asserted. This mode leaves a system thread
   on CPU 4..7 that every 50 ms reads sGFSR/sGFSYNR0..2/sGFAR, every context bank's FSR (+FAR, FSYNR0, CBFRSYNRA stream)
   and the SMR/S2CR entries that cover stream 0, and logs each change (to the marker, so a 900E keeps it). Read only.
   The driver stays loaded until sc stop. */
static HANDLE WatchThread; static volatile LONG WatchStop; static PVOID WatchObj;
static VOID WatchMain(PVOID ctx)
{
    UNREFERENCED_PARAMETER(ctx);
    KAFFINITY aff = 0xf0; KeSetSystemAffinityThreadEx(aff);
    volatile UCHAR *g = Map(SMMU_PHYS, 0x2000, FALSE);
    if (!g) { Say("watch: no map\n"); PsTerminateSystemThread(STATUS_SUCCESS); }
    ULONG idr0 = Rd(g, 0x20), idr1 = Rd(g, 0x24), groups = idr0 & 0xff, banks = idr1 & 0xff, page = (idr1 & 1u << 31) ? 0x10000 : 0x1000;
    MmUnmapIoSpace((PVOID)g, 0x2000);
    if (banks > 128 || groups > 128) PsTerminateSystemThread(STATUS_SUCCESS);
    SIZE_T span = (SIZE_T)page * (2u << (idr1 >> 28 & 7)) * 2; ULONG cbBase = page * (2u << (idr1 >> 28 & 7));
    volatile UCHAR *m = Map(SMMU_PHYS, span, FALSE);
    if (!m) { Say("watch: no map of %#llx bytes\n", (ULONG64)span); PsTerminateSystemThread(STATUS_SUCCESS); }
    static ULONG lastFsr[128], lastGfsr, lastSmr0 = ~0u, lastS2cr0 = ~0u; ULONG polls = 0, events = 0, base = 0;
    /* baseline taken silently: many banks show FSR 0x400 (format field) and hypervisor-looking values from boot */
    lastGfsr = Rd(m, 0x48);
    for (ULONG c = 0; c < banks; c++) if (Rd(m, page + 4 * c)) { lastFsr[c] = Rd(m, cbBase + page * c + 0x58); if (lastFsr[c]) base++; }
    Say("[%lu] watch: %lu banks, %lu groups, cb base %#lx, polling every 50 ms on CPU %lu; baseline sGFSR %08lx, %lu banks with FSR set\n",
        Now(), banks, groups, cbBase, KeGetCurrentProcessorNumberEx(NULL), lastGfsr, base);
    while (!WatchStop) {
        ULONG gfsr = Rd(m, 0x48);
        if (gfsr != lastGfsr) {
            Say("[%lu] sGFSR %08lx sGFSYNR0 %08lx sGFSYNR1 %08lx (stream %#lx) sGFSYNR2 %08lx sGFAR %08lx:%08lx\n", Now(), gfsr,
                Rd(m, 0x50), Rd(m, 0x54), Rd(m, 0x54) & 0xffff, Rd(m, 0x58), Rd(m, 0x44), Rd(m, 0x40));
            lastGfsr = gfsr; events++;
        }
        for (ULONG c = 0; c < banks; c++) {
            if (!Rd(m, page + 4 * c) && !lastFsr[c]) continue;   /* only banks in use (GR1 CBAR set) */
            ULONG fsr = Rd(m, cbBase + page * c + 0x58);
            if (fsr != lastFsr[c]) {
                Say("[%lu] bank %lu FSR %08lx FAR %08lx:%08lx FSYNR0 %08lx stream %#lx SCTLR %08lx CBAR %08lx\n", Now(), c, fsr,
                    Rd(m, cbBase + page * c + 0x64), Rd(m, cbBase + page * c + 0x60), Rd(m, cbBase + page * c + 0x68),
                    Rd(m, page + 0x400 + 4 * c) & 0xffff, Rd(m, cbBase + page * c), Rd(m, page + 4 * c));
                lastFsr[c] = fsr; events++;
            }
        }
        ULONG smr0 = 0, s2cr0 = 0, n = 0;
        for (ULONG i = 0; i < groups; i++) {
            ULONG smr = Rd(m, 0x800 + 4 * i);
            if ((smr & 1u << 31) && !((smr & 0x7fff) & ~(smr >> 16 & 0x7fff))) { n++; smr0 = (i << 24) ^ smr; s2cr0 = Rd(m, 0xc00 + 4 * i); }
        }
        if (smr0 != lastSmr0 || s2cr0 != lastS2cr0) {
            Say("[%lu] stream 0: %lu matching entries, last slot %lu smr %08lx s2cr %08lx\n", Now(), n, smr0 >> 24, (smr0 & 0xffffff) | (1u << 31), s2cr0);
            lastSmr0 = smr0; lastS2cr0 = s2cr0; events++;
        }
        if (++polls % 1200 == 0) Say("[%lu] watch alive: %lu polls, %lu events\n", Now(), polls, events);   /* no Put here: DriverEntry's registry path is freed (0x1E, 13:29) */
        if (events > 400) { Say("[%lu] watch: too many events, stopping\n", Now()); break; }
        Sleep(50);
    }
    MmUnmapIoSpace((PVOID)m, span);
    PsTerminateSystemThread(STATUS_SUCCESS);
}
static ULONG WatchStart(VOID)
{
    OBJECT_ATTRIBUTES oa; InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(PsCreateSystemThread(&WatchThread, THREAD_ALL_ACCESS, &oa, NULL, NULL, WatchMain, NULL))) return 50;
    ObReferenceObjectByHandle(WatchThread, SYNCHRONIZE, *PsThreadType, KernelMode, &WatchObj, NULL);
    return 0;
}
/* ---- Mode 1 ---- */
static ULONG HostTest(VOID)
{
    ULONG err = 0, v = 0;
    volatile UCHAR *u = Map(DWC3_PHYS, 0xd000, TRUE);
    if (!u) return 1;
    ULONG gctl0 = Rd(u, 0xc110);
    ULONG cap = Rd(u, 0) & 0xff, hcs1 = Rd(u, 4), hcs2 = Rd(u, 8), hcc1 = Rd(u, 0x10), dboff = Rd(u, 0x14) & ~3u, rtsoff = Rd(u, 0x18) & ~0x1fu;
    ULONG ports = hcs1 >> 24, slots = hcs1 & 0xff, sp = (hcs2 >> 27 & 0x1f) | (hcs2 >> 21 & 0x1f) << 5;
    Say("[%lu] xhci: cap %#lx dboff %#lx rtsoff %#lx, %lu ports, %lu slots, %lu scratchpad pages, AC64 %lu, CSZ %lu, GCTL %08lx\n", Now(),
        cap, dboff, rtsoff, ports, slots, sp, hcc1 & 1, hcc1 >> 2 & 1, gctl0);
    if (cap < 0x20 || cap > 0x40 || !ports || ports > 15 || sp > 64) { MmUnmapIoSpace((PVOID)u, 0xd000); return 2; }
    for (ULONG x = hcc1 >> 16 << 2, n = 0; x && x < 0xc000 && n < 16; n++) {   /* extended capabilities: supported protocols */
        ULONG h = Rd(u, x);
        if ((h & 0xff) == 2) Say("xecp %#lx: USB %lx.%02lx ports %lu..%lu\n", x, h >> 24, h >> 16 & 0xff, Rd(u, x + 8) & 0xff, (Rd(u, x + 8) & 0xff) + (Rd(u, x + 8) >> 8 & 0xff) - 1);
        if (!(h >> 8 & 0xff)) break;
        x += (h >> 8 & 0xff) << 2;
    }
    PHYSICAL_ADDRESS lo, hi, none; lo.QuadPart = 0; hi.QuadPart = 0xffffffffLL; none.QuadPart = 0;
    SIZE_T bytes = 0x6000 + (SIZE_T)sp * 0x1000;
    UCHAR *mem = MmAllocateContiguousMemorySpecifyCache(bytes, lo, hi, none, MmNonCached);
    if (!mem) { MmUnmapIoSpace((PVOID)u, 0xd000); return 3; }
    RtlZeroMemory(mem, bytes);
    ULONG64 pa = (ULONG64)MmGetPhysicalAddress(mem).QuadPart;
    ULONG64 dcbaa = pa, cmd = pa + 0x1000, erst = pa + 0x2000, evt = pa + 0x3000, spa = pa + 0x4000, spp = pa + 0x6000;
    if (sp) { ((ULONG64 *)mem)[0] = spa; for (ULONG i = 0; i < sp; i++) ((ULONG64 *)(mem + 0x4000))[i] = spp + 0x1000ull * i; }
    ((ULONG64 *)(mem + 0x2000))[0] = evt; ((ULONG *)(mem + 0x2000))[2] = 64;   /* ERST entry: 64 TRBs */
    ULONG *c0 = (ULONG *)(mem + 0x1000);   /* No Op Command, cycle 1 */
    c0[0] = 0; c0[1] = 0; c0[2] = 0; c0[3] = 23u << 10 | 1;
    __asm__ volatile("dsb sy" ::: "memory");
    Say("[%lu] memory at %#llx (%lu bytes)\n", Now(), pa, (ULONG)bytes);

    Say("[%lu] step: SMMU route\n", Now()); Flush();
    if (!RouteUsb()) { err = 4; goto free; }
    Say("[%lu] step: GCTL host\n", Now()); Flush();
    SetPrtcap(u, 1);
    Say("[%lu] GCTL %08lx; USBCMD %08lx USBSTS %08lx\n", Now(), Rd(u, 0xc110), Rd(u, cap), Rd(u, cap + 4));
    if (!WaitBits(u, cap + 4, 1u << 11, 0, 200, &v)) { Say("CNR stays set: USBSTS %08lx\n", v); err = 5; goto role; }
    Say("[%lu] step: HCRST\n", Now()); Flush();
    Wr(u, cap, 1u << 1);
    Sleep(1);
    if (!WaitBits(u, cap, 1u << 1, 0, 1000, &v)) { Say("HCRST stays set: USBCMD %08lx USBSTS %08lx\n", v, Rd(u, cap + 4)); err = 6; goto role; }
    if (!WaitBits(u, cap + 4, 1u << 11, 0, 1000, &v)) { Say("CNR after reset: USBSTS %08lx\n", v); err = 7; goto role; }
    Say("[%lu] reset done: USBCMD %08lx USBSTS %08lx PAGESIZE %#lx\n", Now(), Rd(u, cap), Rd(u, cap + 4), Rd(u, cap + 8));
    Wr(u, cap + 0x38, slots < 8 ? slots : 8);                  /* CONFIG.MaxSlotsEn */
    Wr64(u, cap + 0x30, dcbaa);                                 /* DCBAAP */
    Wr64(u, cap + 0x18, cmd | 1);                               /* CRCR, RCS 1 */
    Wr(u, rtsoff + 0x20, 0);                                    /* IMAN: IE 0 */
    Wr(u, rtsoff + 0x28, 1);                                    /* ERSTSZ */
    Wr64(u, rtsoff + 0x38, evt);                                /* ERDP */
    Wr64(u, rtsoff + 0x30, erst);                               /* ERSTBA */
    Say("[%lu] step: RS 1\n", Now()); Flush();
    Wr(u, cap, 1u << 0);
    if (!WaitBits(u, cap + 4, 1u << 0, 0, 200, &v)) { Say("still halted: USBSTS %08lx\n", v); err = 8; goto stop; }
    Say("[%lu] running: USBCMD %08lx USBSTS %08lx\n", Now(), Rd(u, cap), Rd(u, cap + 4));
    SmmuFaults("after run");
    Say("[%lu] step: No Op command\n", Now()); Flush();
    Wr(u, dboff, 0);
    {
        volatile ULONG *e = (volatile ULONG *)(mem + 0x3000); ULONG t0 = Now();
        while (!(e[3] & 1) && Now() - t0 < 200) KeStallExecutionProcessor(50);
        if (e[3] & 1) {
            ULONG64 ptr = (ULONG64)e[0] | (ULONG64)e[1] << 32;
            Say("[%lu] event: type %lu, completion code %lu, command %#llx (sent %#llx)%s\n", Now(), e[3] >> 10 & 0x3f, e[2] >> 24, ptr, cmd,
                (e[3] >> 10 & 0x3f) == 33 && e[2] >> 24 == 1 && ptr == cmd ? " -- DMA both ways works" : "");
            Put(L"NoOpCode", e[2] >> 24); Put(L"NoOpType", e[3] >> 10 & 0x3f);
            if (!((e[3] >> 10 & 0x3f) == 33 && e[2] >> 24 == 1)) err = 10;
            Wr64(u, rtsoff + 0x38, (evt + 16) | 8);   /* ERDP past it, EHB cleared */
        } else { Say("no event within 200 ms: USBSTS %08lx CRCR %08lx\n", Rd(u, cap + 4), Rd(u, cap + 0x18)); err = 9; }
    }
    SmmuFaults("after command");
    for (ULONG p = 0; p < ports; p++) {
        ULONG s = Rd(u, cap + 0x400 + 0x10 * p);
        Say("port %lu: PORTSC %08lx (CCS %lu PED %lu PLS %lu PP %lu speed %lu)\n", p + 1, s, s & 1, s >> 1 & 1, s >> 5 & 0xf, s >> 9 & 1, s >> 10 & 0xf);
    }
stop:
    Say("[%lu] step: RS 0, HCRST\n", Now()); Flush();
    Wr(u, cap, 0);
    WaitBits(u, cap + 4, 1u << 0, 1, 100, &v);
    Wr(u, cap, 1u << 1); Sleep(1);
    WaitBits(u, cap, 1u << 1, 0, 1000, &v);
    Say("[%lu] stopped: USBCMD %08lx USBSTS %08lx\n", Now(), Rd(u, cap), Rd(u, cap + 4));
role:
    SetPrtcap(u, gctl0 >> 12 & 3);
    Say("[%lu] GCTL back to %08lx (was %08lx)\n", Now(), Rd(u, 0xc110), gctl0);
    SmmuFaults("at the end");
    UnrouteUsb();
free:
    MmFreeContiguousMemorySpecifyCache(mem, bytes, MmNonCached);
    MmUnmapIoSpace((PVOID)u, 0xd000);
    return err;
}

static VOID Unload(PDRIVER_OBJECT d)
{
    UNREFERENCED_PARAMETER(d);
    if (WatchObj) { InterlockedExchange(&WatchStop, 1); KeWaitForSingleObject(WatchObj, Executive, KernelMode, FALSE, NULL); ObDereferenceObject(WatchObj); ZwClose(WatchThread); }
    if (Mark) MmUnmapIoSpace((PVOID)Mark, MARK_SIZE);
}
NTSTATUS DriverEntry(PDRIVER_OBJECT d, PUNICODE_STRING r)
{
    Key = r; d->DriverUnload = Unload; KeInitializeSpinLock(&SayLock);
    ULONG mode = Get(L"Mode", 0), err = 0;
    if (mode == 9) {   /* read-only copy of the marker +0xF000 (e.g. the running watch's log) to C:\op8\op8usb-marker.txt; no reset */
        UCHAR table[44] = {0}; ULONG length = 0; UINT64 address = 0;
        if (NT_SUCCESS(ExGetSystemFirmwareTable('ACPI', 'H8PO', table, sizeof(table), &length)) && length == sizeof(table)) RtlCopyMemory(&address, table + 36, 8);
        if (address >= 0x80000000ULL && address <= 0xffff0000ULL && !(address & 4095)) {
            volatile UCHAR *m = Map(address + MARK_OFF, MARK_SIZE, FALSE);
            if (m) {
                ULONG64 used = READ_REGISTER_ULONG64((volatile ULONG64 *)(m + 8)); if (used > MARK_SIZE - 0x10) used = MARK_SIZE - 0x10;
                for (ULONG i = 0; i < used; i++) Log[i] = (CHAR)READ_REGISTER_UCHAR(m + 0x10 + i);
                At = (SIZE_T)used; MmUnmapIoSpace((PVOID)m, MARK_SIZE);
                UNICODE_STRING n; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h;
                RtlInitUnicodeString(&n, L"\\??\\C:\\op8\\op8usb-marker.txt");
                InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
                if (NT_SUCCESS(ZwCreateFile(&h, GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OVERWRITE_IF,
                                            FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) { ZwWriteFile(h, NULL, NULL, NULL, &io, Log, (ULONG)At, NULL, NULL); ZwClose(h); }
            }
        }
        return STATUS_SUCCESS;
    }
    MarkerMap();
    Say("op8usb mode %lu (marker %s)\n", mode, Mark ? "+0xF000" : "not mapped");
    BOOLEAN on = Survey(mode == 0);
    LONG hit = SmmuSurvey();
    if (mode == 1) err = on && Get(L"ReadController", 0) == 1 ? HostTest() : 11;
    else if (mode == 2) {   /* idempotent: an entry that already covers stream 0 counts; Routed tells the boot script */
        BOOLEAN routed = hit >= 0 || (on && RouteUsb());
        err = routed ? 0 : (on ? 4 : 11);
        Put(L"Routed", routed);
        Say("stream 0 %s\n", hit >= 0 ? "was already routed" : routed ? "routed now" : "NOT routed");
    }
    else if (mode == 3) { TcCh = SpmiChannel(0x215, FALSE); OtgCh = SpmiChannel(0x211, TRUE); Say("spmi: Type-C channel %ld, DCDC channel %ld\n", TcCh, OtgCh); TypecSay("now"); }
    else if (mode == 4) err = Vbus(TRUE, Get(L"Force", 0) == 1);
    else if (mode == 5) err = Vbus(FALSE, FALSE);
    else if (mode == 6) err = TypecDrp();
    else if (mode == 7) err = HwVbus();
    else if (mode == 8) { Put(L"Err", 0); Say("starting the watch\n"); Flush(); return WatchStart() ? STATUS_UNSUCCESSFUL : STATUS_SUCCESS; }
    if (SmMap) { MmUnmapIoSpace((PVOID)SmMap, SmSpan); SmMap = NULL; }
    Put(L"Err", err);
    Say("done: error %lu\n", err);
    Flush();
    if (Mark && mode != 8) { MmUnmapIoSpace((PVOID)Mark, MARK_SIZE); Mark = NULL; }
    return STATUS_SUCCESS;
}
