/* SPDX-License-Identifier: MIT */
/* op8pd.sys -- OnePlus 8 (IN2010) Windows: USB Power Delivery on the PM8150B PD PHY (SID 2 peripheral 0x17, Linux
   qcom_pmic_typec_pdphy.c), towards USB-C DisplayPort Alt Mode (qcdx takes HPD through ACPI HPDF/Notify(GPU0) and asks
   GPU0.DPCC/DPIN, as in Qualcomm's SM8250 MTP DSDT). Everything goes over the SPMI arbiter v5 apps channels (as
   ReturnFastboot.c / op8usb); PMIC interrupts are polled (LATCHED_STS), never forwarded: the arbiter's per-channel
   ACC_ENABLE (chnls + 0x100 + 0x10000 n) is left as found.
   Mode 1: PD PHY on as sink/UFP for ListenMs (default 3000), log every message; Respond = 1 answers the first
     Source_Capabilities with a Request for PDO 1 if it is 5 V fixed (500 mA). PD PHY off again at the end.
   Mode 2: Mode 1 after sending a Hard Reset (a source that gave up on PD starts over: VBUS off ~1 s, then caps).
   Mode 3: source/DFP probe of an attached sink (USB-C to HDMI adapter): 5 V 900 mA Source_Capabilities -> Request ->
     Accept -> PS_RDY, then Discover Identity / SVIDs / Modes (DP 0xFF01), all logged; no Enter Mode, PD PHY off at the end.
   Mode 9: PM8150 PON SOFT_RB_SPARE (SID 0 0x88F) [7:1] = 2 "bootloader" (as the firmware's ArmWindowsReturn / ReturnFastboot,
     value 4 mask 0xfe), so any later reset -- 900E capture reset, watchdog, power key -- lands in fastboot; the -untimed
     image no longer arms it and resets went to the normal boot menu. Run at every boot (service op8pon).
   Mode 5: as power sink (a display powering us): Hard Reset (Reset 1) -> 5 V contract -> DR_Swap -> DFP -> Discover
     Identity / SVIDs / Modes. Never above 5 V.
   Mode 0 (read only): peripheral ids, ownership, interrupt enables and forwarding for Type-C 0x215, PD PHY 0x217,
   DCDC 0x211; PD PHY registers. Log: C:\op8\op8pd.log. */
#include <ntifs.h>
#include "Op8BclClaim.h"
#include <ntstrsafe.h>
#define SPMI_CORE   0x0c440000ULL
#define SPMI_CNFG   0x0c40a000ULL
#define SPMI_OBS    0x0e600000ULL
#define SPMI_CHNLS  0x0c600000ULL
static PUNICODE_STRING Key;
static CHAR Log[16384]; static SIZE_T At;
static VOID Put(PCWSTR n, ULONG v) { RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, Key->Buffer, n, REG_DWORD, &v, sizeof(v)); }
static ULONG Get(PCWSTR n, ULONG def)
{
    ULONG v = def, z = def; RTL_QUERY_REGISTRY_TABLE q[2]; RtlZeroMemory(q, sizeof(q));
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK; q[0].Name = (PWSTR)n; q[0].EntryContext = &v;
    q[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD; q[0].DefaultData = &z; q[0].DefaultLength = sizeof(z);
    RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, Key->Buffer, q, NULL, NULL);
    return v;
}
static VOID Say(PCSTR f, ...) { va_list a; size_t left; va_start(a, f); RtlStringCbVPrintfExA(Log + At, sizeof(Log) - At, NULL, &left, 0, f, a); va_end(a); At = sizeof(Log) - left; }
static VOID Flush(VOID)
{
    UNICODE_STRING n; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h;
    RtlInitUnicodeString(&n, L"\\??\\C:\\op8\\op8pd.log");
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OVERWRITE_IF,
                                FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) { ZwWriteFile(h, NULL, NULL, NULL, &io, Log, (ULONG)At, NULL, NULL); ZwClose(h); }
}
static volatile UCHAR *Map(ULONGLONG p, SIZE_T n, BOOLEAN rw) { PHYSICAL_ADDRESS a; a.QuadPart = (LONGLONG)p; return MmMapIoSpaceEx(a, n, (rw ? PAGE_READWRITE : PAGE_READONLY) | PAGE_NOCACHE); }
static ULONG Rd(volatile UCHAR *b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }
static VOID Wr(volatile UCHAR *b, ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(b + o), v); __asm__ volatile("dsb sy" ::: "memory"); }

static LONG SpmiChannel(ULONG id, BOOLEAN writable, ULONG *owner)
{
    volatile UCHAR *core = Map(SPMI_CORE, 0x2000, FALSE), *cnfg = Map(SPMI_CNFG, 0x1000, FALSE); LONG ch = -1;
    if (core && cnfg && (Rd(core, 0) >> 28) == 5)
        for (ULONG n = 0; n < 512 && ch < 0; n++) {
            ULONG map = Rd(core, 0x900 + 4 * n);
            if (map && (map >> 8 & 0xfff) == id && (!writable || (Rd(cnfg, 0x700 + 4 * n) & 7) == 0)) { ch = (LONG)n; if (owner) *owner = Rd(cnfg, 0x700 + 4 * n) & 7; }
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
/* pages stay mapped for the driver's life (the keeper polls; map/unmap per access means a TLB flush each time) */
static struct { ULONGLONG pa; volatile UCHAR *va; } Pages[16];
static volatile UCHAR *Page(ULONGLONG pa)
{
    for (ULONG i = 0; i < 16; i++) if (Pages[i].va && Pages[i].pa == pa) return Pages[i].va;
    for (ULONG i = 0; i < 16; i++) if (!Pages[i].va) { Pages[i].va = Map(pa, 0x1000, TRUE); Pages[i].pa = pa; return Pages[i].va; }
    return NULL;
}
static VOID UnmapPages(VOID) { for (ULONG i = 0; i < 16; i++) if (Pages[i].va) { MmUnmapIoSpace((PVOID)Pages[i].va, 0x1000); Pages[i].va = NULL; } }
static BOOLEAN SpmiRead(LONG ch, UCHAR reg, UCHAR *v)
{
    if (ch < 0) return FALSE;
    ULONGLONG a = SPMI_OBS + 0x80ULL * (ULONG)ch;
    volatile UCHAR *page = Page(a & ~0xfffULL); if (!page) return FALSE;
    volatile UCHAR *r = page + (a & 0xfff);
    Wr(r, 0, 1u << 27 | (ULONG)reg << 4);
    BOOLEAN ok = SpmiDone(r); if (ok) *v = (UCHAR)Rd(r, 0x18);
    return ok;
}
static ULONG SpmiFails;
static UCHAR R8(LONG ch, UCHAR r)   /* a busy arbiter now and then fails a read: try three times before reporting 0xee */
{
    UCHAR v = 0xee;
    for (ULONG i = 0; i < 3; i++) { if (SpmiRead(ch, r, &v)) return v; SpmiFails++; KeStallExecutionProcessor(50); }
    return 0xee;
}

static BOOLEAN SpmiWriteRaw(LONG ch, UCHAR reg, UCHAR v)
{
    if (ch < 0) return FALSE;
    volatile UCHAR *w = Page(SPMI_CHNLS + 0x10000ULL * (ULONG)ch); if (!w) return FALSE;
    Wr(w, 0x10, v); Wr(w, 0, (ULONG)reg << 4);
    return SpmiDone(w);
}
static ULONG Now(VOID) { return (ULONG)(KeQueryInterruptTime() / 10000); }

/* ---- PD PHY (Linux qcom_pmic_typec_pdphy.c register map) ---- */
#define PD_MSG_CONFIG   0x40   /* bit3 data role DFP, bit2 power role source, [1:0] spec rev (1 = 2.0, 2 = 3.0) */
#define PD_TX_SIZE      0x42
#define PD_TX_CONTROL   0x44   /* [6:5] retries, [4:2] frame type, bit1 send signal, bit0 send message */
#define PD_EN_CONTROL   0x46
#define PD_RX_SIZE      0x48   /* bytes - 1 */
#define PD_RX_STATUS    0x4a   /* [2:0] frame type */
#define PD_RX_ACK       0x4b   /* write 0: buffer back to hardware */
#define PD_FILTER       0x4c   /* bit0 SOP, bit5 hard reset */
#define PD_TX_HDR       0x60
#define PD_TX_DATA      0x62
#define PD_RX_BUF       0x80
#define INT_LATCHED_CLR 0x14
#define INT_EN_SET      0x15
#define INT_EN_CLR      0x16
#define INT_LATCHED     0x18   /* 0 sig tx, 1 sig rx (hard reset), 2 msg tx ok, 3 msg rx, 4 tx fail, 5 tx discard, 6 rx discard */
static LONG Pd = -1; static UCHAR TxId, PdRole, PdRev = 1;   /* PdRev: 1 = PD 2.0, 2 = PD 3.0 (header bits 7:6 and MSG_CONFIG [1:0]) */   /* PdRole: MSG_CONFIG role bits */
static ULONG T0; static volatile BOOLEAN GotHardReset;
static const char *CtrlName(ULONG t)
{
    static const char *n[] = { "?", "GoodCRC", "GotoMin", "Accept", "Reject", "Ping", "PS_RDY", "Get_Source_Cap", "Get_Sink_Cap",
        "DR_Swap", "PR_Swap", "VCONN_Swap", "Wait", "Soft_Reset", "Data_Reset", "Data_Reset_Complete", "Not_Supported",
        "Get_Source_Cap_Extended", "Get_Status", "FR_Swap", "Get_PPS_Status", "Get_Country_Codes", "Get_Sink_Cap_Extended" };
    return t < sizeof(n) / sizeof(n[0]) ? n[t] : "?";
}
static const char *DataName(ULONG t)
{
    static const char *n[] = { "?", "Source_Capabilities", "Request", "BIST", "Sink_Capabilities", "Battery_Status", "Alert",
        "Get_Country_Info", "Enter_USB", "EPR_Request", "EPR_Mode", "Source_Info", "Revision", "?", "?", "Vendor_Defined" };
    return t < sizeof(n) / sizeof(n[0]) ? n[t] : "?";
}
static VOID SayMsg(PCSTR dir, USHORT hdr, const ULONG *obj)
{
    ULONG n = hdr >> 12 & 7, t = hdr & 0x1f;
    Say("[%5lu] %s %s%s id %lu rev %lu %s/%s", Now() - T0, dir, n ? DataName(t) : CtrlName(t), (hdr & 0x8000) ? " (extended)" : "",
        hdr >> 9 & 7, (hdr >> 6 & 3) + 1, hdr & 0x100 ? "src" : "snk", hdr & 0x20 ? "DFP" : "UFP");
    for (ULONG i = 0; i < n; i++) Say(" %08lx", obj[i]);
    Say("\n");
    if (n && t == 1) for (ULONG i = 0; i < n; i++) {
        ULONG o = obj[i];
        if ((o >> 30) == 0) Say("        PDO %lu fixed %lu mV %lu mA%s%s%s\n", i + 1, (o >> 10 & 0x3ff) * 50, (o & 0x3ff) * 10,
            o >> 29 & 1 ? " dual-role-power" : "", o >> 26 & 1 ? " usb-comm" : "", o >> 25 & 1 ? " dual-role-data" : "");
        else Say("        PDO %lu type %lu raw %08lx\n", i + 1, o >> 30, o);
    }
}
static BOOLEAN PdSend(USHORT type, ULONG nobj, const ULONG *obj, ULONG *ms)
{
    USHORT hdr = (USHORT)(type | (PdRole & 8 ? 0x20 : 0) | ((ULONG)PdRev << 6) | (PdRole & 4 ? 0x100 : 0) | (TxId & 7) << 9 | (nobj & 7) << 12);
    UCHAR ack = 0; SpmiRead(Pd, PD_RX_ACK, &ack);
    SpmiWriteRaw(Pd, PD_TX_CONTROL, 0); UCHAR dummy; SpmiRead(Pd, PD_TX_CONTROL, &dummy);
    SpmiWriteRaw(Pd, PD_TX_HDR, (UCHAR)hdr); SpmiWriteRaw(Pd, PD_TX_HDR + 1, (UCHAR)(hdr >> 8));
    for (ULONG i = 0; i < nobj * 4; i++) SpmiWriteRaw(Pd, (UCHAR)(PD_TX_DATA + i), (UCHAR)(obj[i / 4] >> (8 * (i % 4))));
    SpmiWriteRaw(Pd, PD_TX_SIZE, (UCHAR)(2 + nobj * 4 - 1));
    SpmiWriteRaw(Pd, INT_LATCHED_CLR, 0x34);
    SpmiWriteRaw(Pd, PD_TX_CONTROL, 0); SpmiRead(Pd, PD_TX_CONTROL, &dummy);
    SpmiWriteRaw(Pd, PD_TX_CONTROL, (UCHAR)((PdRev == 2 ? 2u : 3u) << 5 | 0u << 2 | 1));
    ULONG t = Now(); UCHAR st = 0;
    while (Now() - t < 30) { SpmiRead(Pd, INT_LATCHED, &st); if (st & 0x34) break; KeStallExecutionProcessor(50); }
    SpmiWriteRaw(Pd, INT_LATCHED_CLR, st & 0x34);
    if (ms) *ms = Now() - t;
    SayMsg(st & 4 ? "TX" : (st & 0x10 ? "TX FAILED" : (st & 0x20 ? "TX DISCARDED" : "TX NO ANSWER")), hdr, obj);
    if (st & 4) TxId = (TxId + 1) & 7;
    UNREFERENCED_PARAMETER(ack);
    return (st & 4) != 0;
}
static BOOLEAN PdRecv(USHORT *hdr, ULONG *obj, ULONG *frame)
{
    UCHAR st = 0; SpmiRead(Pd, INT_LATCHED, &st);
    if (st & 2) { Say("[%5lu] RX hard reset signal\n", Now() - T0); SpmiWriteRaw(Pd, INT_LATCHED_CLR, 2); GotHardReset = TRUE; }
    if (st & 0x40) { Say("[%5lu] RX discarded\n", Now() - T0); SpmiWriteRaw(Pd, INT_LATCHED_CLR, 0x40); }
    if (!(st & 8)) return FALSE;
    UCHAR size = 0, fs = 0, b[32] = {0};
    SpmiRead(Pd, PD_RX_SIZE, &size); SpmiRead(Pd, PD_RX_STATUS, &fs);
    ULONG n = (ULONG)size + 1; if (n > 30) n = 30;
    for (ULONG i = 0; i < n; i++) SpmiRead(Pd, (UCHAR)(PD_RX_BUF + i), &b[i]);
    SpmiWriteRaw(Pd, INT_LATCHED_CLR, 8);
    SpmiWriteRaw(Pd, PD_RX_ACK, 0);
    *hdr = (USHORT)(b[0] | b[1] << 8);
    for (ULONG i = 0; i < 7; i++) obj[i] = (ULONG)b[2 + 4 * i] | (ULONG)b[3 + 4 * i] << 8 | (ULONG)b[4 + 4 * i] << 16 | (ULONG)b[5 + 4 * i] << 24;
    *frame = fs & 7;
    return TRUE;
}
static VOID PdOn(UCHAR role)
{
    PdRole = role; TxId = 0;
    SpmiWriteRaw(Pd, PD_MSG_CONFIG, (UCHAR)(role | PdRev));
    SpmiWriteRaw(Pd, PD_EN_CONTROL, 0); KeStallExecutionProcessor(500);
    SpmiWriteRaw(Pd, PD_EN_CONTROL, 1);
    SpmiWriteRaw(Pd, PD_FILTER, 0x21);
    /* found TYPE/POL_H/POL_L = 0 (level, no polarity): every bit then latches all the time. Linux: edge rising. */
    SpmiWriteRaw(Pd, 0x11, 0x7f); SpmiWriteRaw(Pd, 0x12, 0x7f); SpmiWriteRaw(Pd, 0x13, 0x00);
    SpmiWriteRaw(Pd, INT_LATCHED_CLR, 0x7f);
    SpmiWriteRaw(Pd, INT_EN_SET, 0x7f);          /* latch only: the arbiter's ACC_ENABLE stays 0, nothing reaches a CPU */
    SpmiWriteRaw(Pd, INT_LATCHED_CLR, 0x7f);
    SpmiWriteRaw(Pd, PD_RX_ACK, 0);
    Say("[%5lu] pdphy on: MSG_CONFIG %02x EN %02x FILTER %02x INT_EN %02x TYPE %02x POL %02x/%02x LATCHED %02x RT %02x\n", Now() - T0, R8(Pd, PD_MSG_CONFIG),
        R8(Pd, PD_EN_CONTROL), R8(Pd, PD_FILTER), R8(Pd, INT_EN_SET), R8(Pd, 0x11), R8(Pd, 0x12), R8(Pd, 0x13), R8(Pd, INT_LATCHED), R8(Pd, 0x10));
}
static VOID PdOff(VOID)
{
    SpmiWriteRaw(Pd, PD_TX_CONTROL, 0); SpmiWriteRaw(Pd, PD_FILTER, 0);
    SpmiWriteRaw(Pd, PD_EN_CONTROL, 0);
    SpmiWriteRaw(Pd, INT_EN_CLR, 0x7f); SpmiWriteRaw(Pd, INT_LATCHED_CLR, 0x7f);
    SpmiWriteRaw(Pd, 0x11, 0); SpmiWriteRaw(Pd, 0x12, 0); SpmiWriteRaw(Pd, 0x13, 0);   /* as found */
    Say("[%5lu] pdphy off\n", Now() - T0);
}
static BOOLEAN PdHardReset(VOID);
/* ---- source / DFP side (Mode 3): an adapter (sink) is attached to us as source; PMIC hardware already gives VBUS ---- */
static BOOLEAN WaitMsg(ULONG ms, USHORT *hdr, ULONG *obj)
{
    ULONG t = Now(), frame;
    while (Now() - t < ms) {
        if (PdRecv(hdr, obj, &frame)) {
            SayMsg("RX", *hdr, obj);
            if ((*hdr & 0x1f) == 1 && !(*hdr >> 12 & 7)) continue;   /* GoodCRC never reaches us; skip just in case */
            return TRUE;
        }
        KeStallExecutionProcessor(100);
    }
    return FALSE;
}
#define VDM_HDR(svid, cmd, pos) ((ULONG)(svid) << 16 | 1u << 15 | ((pos) & 7) << 8 | ((cmd) & 0x1f))
static BOOLEAN Vdm(ULONG svid, ULONG cmd, ULONG pos, const ULONG *extra, ULONG nextra, ULONG *reply, ULONG *nreply)
{
    ULONG o[7] = { VDM_HDR(svid, cmd, pos) }; ULONG took;
    for (ULONG i = 0; i < nextra && i < 6; i++) o[1 + i] = extra[i];
    if (!PdSend(15, 1 + nextra, o, &took)) return FALSE;
    USHORT hdr; ULONG obj[7];
    ULONG t = Now();
    while (Now() - t < 100) {
        if (!WaitMsg(100 - (Now() - t), &hdr, obj)) break;
        ULONG n = hdr >> 12 & 7, type = hdr & 0x1f;
        if (n && type == 15 && (obj[0] & 0x1f) == cmd && (obj[0] >> 15 & 1)) {
            ULONG ct = obj[0] >> 6 & 3;
            Say("        VDM %s for command %lu\n", ct == 1 ? "ACK" : ct == 2 ? "NAK" : ct == 3 ? "BUSY" : "REQ?", cmd);
            for (ULONG i = 0; i < n; i++) reply[i] = obj[i]; *nreply = n;
            return ct == 1;
        }
    }
    Say("        no VDM answer for command %lu\n", cmd);
    return FALSE;
}
static VOID VconnOff(VOID)
{
    LONG tc = SpmiChannel(0x215, FALSE, NULL), tw = SpmiChannel(0x215, TRUE, NULL); UCHAR vc = R8(tc, 0x46);
    SpmiWriteRaw(tw, 0x46, (UCHAR)((vc & ~3) | 1));   /* software control, off */
    Say("[%5lu] VCONN off: %02x -> %02x\n", Now() - T0, vc, R8(tc, 0x46));
}
static VOID SayDpStatus(PCSTR what, ULONG v)
{
    static const char *conn[] = { "neither", "DFP_D", "UFP_D", "both" };
    Say("        %s DP status %08lx: connected %s%s%s%s%s%s, HPD %s%s\n", what, v, conn[v & 3], v >> 2 & 1 ? ", power low" : "", v >> 3 & 1 ? ", enabled" : "",
        v >> 4 & 1 ? ", multi-function preferred" : "", v >> 5 & 1 ? ", USB config requested" : "", v >> 6 & 1 ? ", exit requested" : "",
        v >> 7 & 1 ? "HIGH" : "low", v >> 8 & 1 ? " + IRQ_HPD" : "");
}
static ULONG SourceProbe(VOID)
{
    LONG tc = SpmiChannel(0x215, FALSE, NULL); BOOLEAN pdIsOn = FALSE;
    if (Get(L"Reattach", 1)) {
        /* a sink that waited too long for Source_Capabilities may have given up on PD (billboard only):
           detach (MODE_CFG DISABLE drops Rp and VBUS), then attach again and talk right away */
        LONG tw = SpmiChannel(0x215, TRUE, NULL); UCHAR m = R8(tc, 0x44);
        ULONG rp = Get(L"Rp", 9); if (rp <= 2) SpmiWriteRaw(tw, 0x52, (UCHAR)rp);
        SpmiWriteRaw(tw, 0x44, 0x01);
        Say("[%5lu] detach: MODE_CFG %02x -> 01 (CURRSRC %02x)\n", Now() - T0, m, R8(tc, 0x52));
        { LARGE_INTEGER d; d.QuadPart = -(LONGLONG)Get(L"OffMs", 1500) * 10000; KeDelayExecutionThread(KernelMode, FALSE, &d); }
        Say("[%5lu] off: MISC %02x SM_STATUS %02x\n", Now() - T0, R8(tc, 0x0b), R8(tc, 0x0a));
        SpmiWriteRaw(tw, 0x44, m == 0x01 ? 0x10 : m);
        PdRev = (UCHAR)(Get(L"Rev3", 1) ? 2 : 1);
        PdOn(0x0c); pdIsOn = TRUE;     /* listen from the first moment */
        ULONG t = Now(); UCHAR mi = 0;
        while (Now() - t < 3000) { mi = R8(tc, 0x0b); if ((mi & 1) && (mi >> 6 & 1) && (R8(tc, 0x0a) >> 5 & 1)) break; KeStallExecutionProcessor(1000); }
        Say("[%5lu] attach after %lu ms: MISC %02x SRC %02x SM_STATUS %02x MODE_CFG %02x VCONN %02x\n", Now() - T0, Now() - t, mi, R8(tc, 0x08),
            R8(tc, 0x0a), R8(tc, 0x44), R8(tc, 0x46));
        USHORT h; ULONG o[7];
        while (WaitMsg(5, &h, o)) {}
    }
    UCHAR misc = R8(tc, 0x0b), src = R8(tc, 0x08);
    Say("[%5lu] typec: MISC %02x SRC %02x (attached %u, %s)\n", Now() - T0, misc, src, misc & 1, misc >> 6 & 1 ? "we are source" : "we are sink");
    if (!(misc & 1) || !(misc >> 6 & 1)) { Say("not attached as source: nothing done\n"); return 60; }
    ULONG settle = Get(L"SettleMs", 2000), vfirst = Get(L"VconnFirst", 0);
    PdRev = (UCHAR)(Get(L"Rev3", 1) ? 2 : 1);
    { ULONG t = Now(); while (!(R8(tc, 0x0a) >> 5 & 1) && Now() - t < 1000) KeStallExecutionProcessor(1000); }
    Say("[%5lu] vSafe5V %u; settling %lu ms (VCONN %s, PD rev %u.0)\n", Now() - T0, R8(tc, 0x0a) >> 5 & 1, settle, vfirst ? "first" : "only if caps fail", PdRev + 1);
    if (pdIsOn) { ULONG t = Now(); USHORT h; ULONG o[7]; while (Now() - t < settle) WaitMsg(20, &h, o); }   /* watch for the sink's Hard Reset */
    else { LARGE_INTEGER d; d.QuadPart = -(LONGLONG)settle * 10000; KeDelayExecutionThread(KernelMode, FALSE, &d); }
    if ((src & 4) && vfirst) {   /* Rd-Ra: an active adapter that wants VCONN on the other CC pin (Linux tcpm set_vconn) */
        LONG tw = SpmiChannel(0x215, TRUE, NULL); UCHAR vc = R8(tc, 0x46);
        /* bit2 VCONN_EN_ORIENTATION: VCONN on the inverse of the active CC (Linux set_vconn); 0x03 put it on the PD line */
        SpmiWriteRaw(tw, 0x46, (UCHAR)((vc & ~7) | 3 | ((misc >> 1 & 1) ? 0 : 4)));
        LARGE_INTEGER d; d.QuadPart = -500000; KeDelayExecutionThread(KernelMode, FALSE, &d);
        Say("[%5lu] VCONN on: %02x -> %02x\n", Now() - T0, vc, R8(tc, 0x46));
    }
    UCHAR sms = R8(tc, 0x0a);
    Say("[%5lu] SM_STATUS %02x (vSafe5V %u)\n", Now() - T0, sms, sms >> 5 & 1);
    if (!pdIsOn) PdOn(0x0c);   /* DFP + source */
    /* Source_Capabilities: one fixed PDO, 5 V 900 mA, dual-role power/data, USB communications capable */
    ULONG pdo = 1u << 29 | 1u << 26 | 1u << 25 | 100u << 10 | 90u, took; USHORT hdr; ULONG obj[7];
    BOOLEAN got = FALSE, sentOk = FALSE;
    for (ULONG i = 0; i < 50 && !got; i++) {
        if (i == 5 && !sentOk && (src & 4) && !vfirst && Get(L"LateVconn", 1)) {   /* no GoodCRC without VCONN: power the adapter's VCONN pin and retry */
            LONG tw = SpmiChannel(0x215, TRUE, NULL); UCHAR vc = R8(tc, 0x46);
            SpmiWriteRaw(tw, 0x46, (UCHAR)((vc & ~7) | 3 | ((misc >> 1 & 1) ? 0 : 4)));
            LARGE_INTEGER d; d.QuadPart = -5000000; KeDelayExecutionThread(KernelMode, FALSE, &d);
            Say("[%5lu] VCONN on after 5 failed caps: %02x -> %02x\n", Now() - T0, vc, R8(tc, 0x46));
        }
        if (PdSend(1, 1, &pdo, &took)) { sentOk = TRUE;
            ULONG tw0 = Now();
            while (!got && Now() - tw0 < Get(L"ReqWaitMs", 150))
                if (WaitMsg(10, &hdr, obj) && (hdr >> 12 & 7) && (hdr & 0x1f) == 2) got = TRUE;
            if (!got) Say("        no Request within %lu ms after caps\n", Now() - tw0);
        } else { LARGE_INTEGER d; d.QuadPart = -1500000; KeDelayExecutionThread(KernelMode, FALSE, &d); }
    }
    if (!got) { PdOff(); VconnOff(); return 61; }
    Say("        Request: object %lu, operating %lu mA, max %lu mA%s\n", obj[0] >> 28 & 7, (obj[0] >> 10 & 0x3ff) * 10, (obj[0] & 0x3ff) * 10,
        obj[0] >> 26 & 1 ? ", capability mismatch" : "");
    PdSend(3, 0, NULL, &took);                         /* Accept */
    LARGE_INTEGER d; d.QuadPart = -300000; KeDelayExecutionThread(KernelMode, FALSE, &d);
    PdSend(6, 0, NULL, &took);                         /* PS_RDY: 5 V was already there */
    while (WaitMsg(60, &hdr, obj)) {}                 /* whatever the sink says after the contract */
    ULONG r[7], nr = 0;
    if (Vdm(0xff00, 1, 0, NULL, 0, r, &nr) && nr >= 2) {
        Say("        ID header %08lx: VID %04lx, product type %lu, %s%s\n", r[1], r[1] & 0xffff, r[1] >> 27 & 7, r[1] >> 31 & 1 ? "USB host capable " : "",
            r[1] >> 30 & 1 ? "USB device capable" : "");
        if (nr >= 4) Say("        cert %08lx product %08lx (PID %04lx bcd %04lx)\n", r[2], r[3], r[3] >> 16, r[3] & 0xffff);
    }
    ULONG svids[12], ns = 0;
    if (Vdm(0xff00, 2, 0, NULL, 0, r, &nr))
        for (ULONG i = 1; i < nr; i++) { if (r[i] >> 16) svids[ns++] = r[i] >> 16; if (r[i] & 0xffff) svids[ns++] = r[i] & 0xffff; }
    Say("        SVIDs:"); for (ULONG i = 0; i < ns; i++) Say(" %04lx", svids[i]); Say("\n");
    ULONG dpvdo = 0;
    for (ULONG i = 0; i < ns; i++) if (svids[i] == 0xff01 && Vdm(0xff01, 3, 0, NULL, 0, r, &nr))
        for (ULONG m = 1; m < nr; m++) {
            Say("        DP mode %lu: VDO %08lx caps %lu (1 UFP_D 2 DFP_D 3 both), signalling %lx, %s, DFP_D pins %02lx UFP_D pins %02lx\n", m, r[m], r[m] & 3,
                r[m] >> 2 & 0xf, r[m] >> 6 & 1 ? "receptacle" : "plug", r[m] >> 8 & 0xff, r[m] >> 16 & 0xff);
            if (m == 1) dpvdo = r[m];
        }
    if (dpvdo && Get(L"EnterDp", 1)) {
        /* a plug (receptacle bit 0) reports its UFP_D pin assignments in the DFP_D field (Linux DP_CAP_PIN_ASSIGN_UFP_D) */
        ULONG pins = dpvdo >> 6 & 1 ? dpvdo >> 16 & 0xff : dpvdo >> 8 & 0xff, pin = pins & 4 ? 4 : pins & 0x10 ? 0x10 : pins & 8 ? 8 : pins & 0x20 ? 0x20 : 0;
        Say("[%5lu] UFP_D pin assignments %02lx -> using %c\n", Now() - T0, pins, pin == 4 ? 'C' : pin == 0x10 ? 'E' : pin == 8 ? 'D' : pin == 0x20 ? 'F' : '?');
        if (pin && Vdm(0xff01, 4, 1, NULL, 0, r, &nr)) {
            Say("[%5lu] entered DisplayPort mode 1\n", Now() - T0);
            ULONG st = 1;   /* DFP_D connected */
            if (Vdm(0xff01, 0x10, 1, &st, 1, r, &nr) && nr >= 2) SayDpStatus("adapter", r[1]);
            ULONG cfg = pin << 8 | 1u << 2 | 2u;   /* pin assignment, DP 1.3 signalling, configure UFP_U as UFP_D */
            if (Vdm(0xff01, 0x11, 1, &cfg, 1, r, &nr)) { Say("[%5lu] configured %08lx\n", Now() - T0, cfg); Put(L"DpConfigured", cfg); }
            ULONG t = Now(), lm = Get(L"ListenMs", 6000), hpd = 0;
            while (Now() - t < lm) {
                if (!WaitMsg(50, &hdr, obj)) continue;
                ULONG n = hdr >> 12 & 7, type = hdr & 0x1f;
                if (n && type == 15 && (obj[0] & 0x1f) == 6 && n >= 2) { SayDpStatus("Attention", obj[1]); hpd = obj[1] >> 7 & 1; }
                else if (n && type == 15 && !(obj[0] >> 6 & 3) && (obj[0] & 0x1f) != 6) { ULONG nak = (obj[0] & ~0xc0u) | 2u << 6; PdSend(15, 1, &nak, &took); }
                else if (!n && (hdr & 0x1f) == 7) PdSend(1, 1, &pdo, &took);   /* Get_Source_Cap */
            }
            Put(L"Hpd", hpd);
        }
    }
    while (WaitMsg(200, &hdr, obj)) {}
    Put(L"Svids", ns);
    PdOff();
    VconnOff();
    return 0;
}
/* Mode 5: we are the power sink (a display that powers us, e.g. Apple Studio Display): 5 V contract, then DR_Swap to
   become the data host (DFP), then Discover Identity / SVIDs / Modes like Mode 3. Never asks for more than 5 V. */
static VOID DiscoverAll(VOID)
{
    ULONG r[7], nr = 0;
    if (Vdm(0xff00, 1, 0, NULL, 0, r, &nr) && nr >= 2) {
        Say("        ID header %08lx: VID %04lx, product type %lu, %s%s\n", r[1], r[1] & 0xffff, r[1] >> 27 & 7, r[1] >> 31 & 1 ? "USB host capable " : "",
            r[1] >> 30 & 1 ? "USB device capable" : "");
        if (nr >= 4) Say("        cert %08lx product %08lx (PID %04lx bcd %04lx)\n", r[2], r[3], r[3] >> 16, r[3] & 0xffff);
    }
    ULONG svids[12], ns = 0;
    if (Vdm(0xff00, 2, 0, NULL, 0, r, &nr))
        for (ULONG i = 1; i < nr; i++) { if (r[i] >> 16) svids[ns++] = r[i] >> 16; if (r[i] & 0xffff) svids[ns++] = r[i] & 0xffff; }
    Say("        SVIDs:"); for (ULONG i = 0; i < ns; i++) Say(" %04lx", svids[i]); Say("\n");
    for (ULONG i = 0; i < ns; i++) if (Vdm(svids[i], 3, 0, NULL, 0, r, &nr))
        for (ULONG m = 1; m < nr; m++) {
            if (svids[i] == 0xff01)
                Say("        DP mode %lu: VDO %08lx caps %lu (1 UFP_D 2 DFP_D 3 both), signalling %lx, %s, DFP_D pins %02lx UFP_D pins %02lx\n", m, r[m], r[m] & 3,
                    r[m] >> 2 & 0xf, r[m] >> 6 & 1 ? "receptacle" : "plug", r[m] >> 8 & 0xff, r[m] >> 16 & 0xff);
            else Say("        SVID %04lx mode %lu: VDO %08lx\n", svids[i], m, r[m]);
        }
    Put(L"Svids", ns);
}
static ULONG SinkSwap(VOID)
{
    USHORT hdr; ULONG obj[7], took; BOOLEAN contract = FALSE;
    PdRev = (UCHAR)(Get(L"Rev3", 1) ? 2 : 1);
    PdOn(0);
    if (Get(L"Reset", 1)) PdHardReset();
    ULONG t = Now();
    while (Now() - t < 6000 && !contract) {
        if (!WaitMsg(200, &hdr, obj)) continue;
        ULONG n = hdr >> 12 & 7, type = hdr & 0x1f;
        if (n && type == 1) {
            if ((hdr >> 6 & 3) == 1) PdRev = 1;    /* follow a PD 2.0 source */
            ULONG pdo = obj[0];
            if ((pdo >> 30) == 0 && (pdo >> 10 & 0x3ff) * 50 == 5000) {
                ULONG rdo = 1u << 28 | 1u << 25 | 50u << 10 | 50u; PdSend(2, 1, &rdo, &took);
            } else { Say("        PDO 1 is not 5 V fixed: no request\n"); break; }
        }
        if (!n && type == 6) contract = TRUE;   /* PS_RDY */
    }
    if (!contract) { Say("no 5 V contract\n"); PdOff(); return 70; }
    LARGE_INTEGER d; d.QuadPart = -500000; KeDelayExecutionThread(KernelMode, FALSE, &d);
    while (WaitMsg(100, &hdr, obj)) {
        ULONG n = hdr >> 12 & 7, type = hdr & 0x1f;   /* answer what the source asks right after the contract */
        if (!n && type == 8) { ULONG snk = 1u << 26 | 100u << 10 | 50u; PdSend(4, 1, &snk, &took); }       /* Get_Sink_Cap */
        else if (n && type == 15 && !(obj[0] >> 6 & 3)) { ULONG nak = (obj[0] & ~0xc0u) | 2u << 6; PdSend(15, 1, &nak, &took); }   /* VDM REQ -> NAK */
    }
    Say("[%5lu] contract done; asking DR_Swap\n", Now() - T0);
    BOOLEAN swapped = FALSE;
    for (ULONG tries = 0; tries < 3 && !swapped; tries++) {
        PdSend(9, 0, NULL, &took);   /* DR_Swap */
        ULONG t2 = Now();
        while (Now() - t2 < 100 && WaitMsg(100, &hdr, obj)) {
            ULONG n = hdr >> 12 & 7, type = hdr & 0x1f;
            if (!n && type == 3) { swapped = TRUE; break; }                    /* Accept */
            if (!n && (type == 4 || type == 12 || type == 16)) break;          /* Reject / Wait / Not_Supported */
        }
        if (!swapped) { LARGE_INTEGER w; w.QuadPart = -1000000; KeDelayExecutionThread(KernelMode, FALSE, &w); }
    }
    if (!swapped) { Say("DR_Swap not accepted\n"); PdOff(); return 71; }
    PdRole |= 8; SpmiWriteRaw(Pd, PD_MSG_CONFIG, (UCHAR)(PdRole | PdRev));
    Say("[%5lu] now DFP: MSG_CONFIG %02x\n", Now() - T0, R8(Pd, PD_MSG_CONFIG));
    DiscoverAll();
    while (WaitMsg(300, &hdr, obj)) {}
    PdOff();
    return 0;
}
/* Mode 1: as sink/UFP (we are attached to a source, e.g. the Mac): listen; if Respond = 1 answer Source_Capabilities
   with a Request for PDO 1 (5 V, 500 mA) -- never anything above 5 V (the OnePlus charger path is not PD-qualified here). */
static BOOLEAN PdHardReset(VOID)
{
    UCHAR st = 0, dummy;
    SpmiWriteRaw(Pd, INT_LATCHED_CLR, 0x01);
    SpmiWriteRaw(Pd, PD_TX_CONTROL, 0); SpmiRead(Pd, PD_TX_CONTROL, &dummy);
    SpmiWriteRaw(Pd, PD_TX_CONTROL, (UCHAR)(3u << 5 | 1u << 2 | 2));   /* send signal, hard reset (Linux: frame type 1) */
    ULONG t = Now();
    while (Now() - t < 20) { SpmiRead(Pd, INT_LATCHED, &st); if (st & 1) break; KeStallExecutionProcessor(50); }
    SpmiWriteRaw(Pd, INT_LATCHED_CLR, st & 1);
    SpmiWriteRaw(Pd, PD_TX_CONTROL, 0);
    Say("[%5lu] TX hard reset: %s after %lu ms (latched %02x)\n", Now() - T0, st & 1 ? "sent" : "NOT confirmed", Now() - t, st);
    TxId = 0;
    return (st & 1) != 0;
}
static VOID SinkListen(ULONG ms, BOOLEAN respond, BOOLEAN reset)
{
    USHORT hdr; ULONG obj[7], frame, msgs = 0; BOOLEAN asked = FALSE;
    PdOn(0);
    if (reset) PdHardReset();
    ULONG t = Now();
    while (Now() - t < ms && msgs < 200) {
        if (!PdRecv(&hdr, obj, &frame)) { KeStallExecutionProcessor(200); continue; }
        msgs++;
        SayMsg("RX", hdr, obj);
        ULONG n = hdr >> 12 & 7, type = hdr & 0x1f;
        if (respond && n && type == 1 && !asked) {
            ULONG pdo = obj[0];
            if ((pdo >> 30) == 0 && (pdo >> 10 & 0x3ff) * 50 == 5000) {
                ULONG rdo = 1u << 28 | 1u << 25 /* usb comm capable */ | 50u << 10 | 50u;   /* object 1, 500 mA operating / max */
                ULONG took; PdSend(2, 1, &rdo, &took); asked = TRUE;
            } else Say("        PDO 1 is not 5 V fixed: no request\n");
        }
    }
    Say("[%5lu] %lu messages\n", Now() - T0, msgs);
    PdOff();
}
static VOID Peripheral(PCSTR name, ULONG id)
{
    ULONG own = 9; LONG ch = SpmiChannel(id, FALSE, &own), wch = SpmiChannel(id, TRUE, NULL);
    Say("%-6s %#05lx: channel %ld owner %lu (apps-writable channel %ld)", name, id, ch, own, wch);
    if (ch < 0) { Say("\n"); return; }
    Say(" TYPE %02x SUBTYPE %02x  INT RT %02x EN %02x LATCHED %02x POL_H %02x POL_L %02x TYPE %02x", R8(ch, 4), R8(ch, 5),
        R8(ch, 0x10), R8(ch, 0x15), R8(ch, 0x18), R8(ch, 0x12), R8(ch, 0x13), R8(ch, 0x11));
    volatile UCHAR *w = Map(SPMI_CHNLS + 0x10000ULL * (ULONG)ch, 0x1000, FALSE);
    if (w) { Say("  arb ACC_ENABLE %lx IRQ_STATUS %lx", Rd(w, 0x100), Rd(w, 0x104)); MmUnmapIoSpace((PVOID)w, 0x1000); }
    Say("\n");
}
#include "fsa.inc"
#include "acpi.inc"
#include "keeper.inc"
static UNICODE_STRING KeyCopy;
static VOID Unload(PDRIVER_OBJECT d)
{
    UNREFERENCED_PARAMETER(d);
    if (KeeperThread) {
        InterlockedExchange(&KStop, 1);
        KeSetEvent(&KWake, 0, FALSE);
        ZwWaitForSingleObject(KeeperThread, FALSE, NULL);
        ZwClose(KeeperThread);
        KeeperThread=NULL;
    }
    NativeCloseSource();
    if (GpuPdo) { ObDereferenceObject(GpuPdo); GpuPdo = NULL; }
    if (FsaSe) MmUnmapIoSpace((PVOID)FsaSe, 0x4000);
    if (FsaTlmm) MmUnmapIoSpace((PVOID)FsaTlmm, 0x1000 * 46);
    if (FsaGcc) MmUnmapIoSpace((PVOID)FsaGcc, 0x60000);
    UnmapPages();
    if (KeyCopy.Buffer) ExFreePoolWithTag(KeyCopy.Buffer, 'dp8o');
}
NTSTATUS DriverEntry(PDRIVER_OBJECT d, PUNICODE_STRING r)
{
    /* a private copy of the service key: the keeper thread outlives DriverEntry's registry path buffer */
    KeyCopy.Buffer = ExAllocatePool2(POOL_FLAG_NON_PAGED, r->Length + sizeof(WCHAR), 'dp8o');
    if (!KeyCopy.Buffer) return STATUS_INSUFFICIENT_RESOURCES;
    RtlCopyMemory(KeyCopy.Buffer, r->Buffer, r->Length); KeyCopy.Buffer[r->Length / sizeof(WCHAR)] = 0;
    KeyCopy.Length = r->Length; KeyCopy.MaximumLength = r->Length + sizeof(WCHAR);
    Key = &KeyCopy; d->DriverUnload = Unload;
    ULONG mode = Get(L"Mode", 0);
    Say("op8pd mode %lu\n", mode);
    Peripheral("typec", 0x215); Peripheral("pdphy", 0x217); Peripheral("dcdc", 0x211); Peripheral("usbin", 0x213);
    {   /* PM8150 LDO2 (SID 0 0x4100): vdd-pdphy and USB HS PHY vdda33 */
        LONG l2 = SpmiChannel(0x041, FALSE, NULL);
        if (l2 >= 0) Say("pm8150 L2: TYPE %02x SUBTYPE %02x STATUS1 %02x STATUS2 %02x VSET %02x%02x MODE %02x EN_CTL %02x\n", R8(l2, 4), R8(l2, 5),
                         R8(l2, 8), R8(l2, 9), R8(l2, 0x41), R8(l2, 0x40), R8(l2, 0x45), R8(l2, 0x46));
        else Say("pm8150 L2: no channel\n");
    }
    LONG pd = SpmiChannel(0x217, FALSE, NULL), tc = SpmiChannel(0x215, FALSE, NULL);
    if (pd >= 0) {
        Say("pdphy: MSG_CONFIG %02x TX_SIZE %02x TX_CONTROL %02x EN_CONTROL %02x RX_SIZE %02x RX_STATUS %02x RX_ACK %02x FRAME_FILTER %02x BIST %02x\n",
            R8(pd, 0x40), R8(pd, 0x42), R8(pd, 0x44), R8(pd, 0x46), R8(pd, 0x48), R8(pd, 0x4a), R8(pd, 0x4b), R8(pd, 0x4c), R8(pd, 0x4e));
        Say("pdphy RX buffer:"); for (UCHAR i = 0; i < 16; i++) Say(" %02x", R8(pd, 0x80 + i)); Say("\n");
    }
    if (tc >= 0) {
        UCHAR misc = R8(tc, 0x0b);
        Say("typec: SNK %02x SRC %02x SM %02x SM_STATUS %02x MISC %02x (cc %u orientation %u %s vbus %u) MODE_CFG %02x VCONN %02x\n", R8(tc, 6), R8(tc, 8),
            R8(tc, 9), R8(tc, 0x0a), misc, misc & 1, misc >> 1 & 1, misc >> 6 & 1 ? "source" : "sink", misc >> 5 & 1, R8(tc, 0x44), R8(tc, 0x46));
        Say("typec: CCOUT %02x CRUDE %02x EXIT %02x CURRSRC %02x DEBUG_ACCESS %02x  0x40..0x4f:", R8(tc, 0x48), R8(tc, 0x4e), R8(tc, 0x50), R8(tc, 0x52), R8(tc, 0x4c));
        for (UCHAR r = 0x40; r < 0x50; r++) Say(" %02x", R8(tc, r)); Say("\n");
    }
    T0 = Now(); Pd = SpmiChannel(0x217, TRUE, NULL);
    if (mode == 9) {   /* reboot reason "bootloader" for every later reset (Linux qcom-pon: SOFT_RB_SPARE 0x8F, [7:1], bootloader 2) */
        LONG pon = SpmiChannel(0x008, TRUE, NULL); UCHAR type = R8(pon, 4), sub = R8(pon, 5), v = R8(pon, 0x8f), back = 0xee;
        if (pon >= 0 && type == 1) { SpmiWriteRaw(pon, 0x8f, (UCHAR)((v & 1) | 4)); back = R8(pon, 0x8f); }
        Say("pon: channel %ld type %02x subtype %02x SOFT_RB_SPARE %02x -> %02x (%s)\n", pon, type, sub, v, back, (back & 0xfe) == 4 ? "next reset -> fastboot" : "NOT set");
        Put(L"PonSpare", back); Put(L"Err", (back & 0xfe) == 4 ? 0 : 90);
        Flush(); return STATUS_SUCCESS;
    }
    if (mode == 10 || mode == 13) {   /* 10 ACPI display4, 13 native USB-C connector */
        NativeKeeper=(mode==13);
        if (NativeKeeper) {
            NTSTATUS s=Get(L"NoNotify",0) ? STATUS_INVALID_DEVICE_STATE : NativeOpenSource();
            if (!NT_SUCCESS(s)) { Unload(d); return s; }
        }
        RtlInitUnicodeString(&LogName, L"\\??\\C:\\op8\\op8pdk.log");
        Say("keeper start\n"); KFlush();
        KeInitializeEvent(&KWake, NotificationEvent, FALSE);
        OBJECT_ATTRIBUTES oa;
        InitializeObjectAttributes(&oa,NULL,OBJ_KERNEL_HANDLE,NULL,NULL);
        NTSTATUS s=PsCreateSystemThread(&KeeperThread,SYNCHRONIZE,&oa,NULL,NULL,KeeperMain,NULL);
        if (!NT_SUCCESS(s)) { Unload(d); return s; }
        Put(L"Err", NT_SUCCESS(s) ? 0 : 99);
        return STATUS_SUCCESS;
    }
    if (mode == 12) {   /* read-only register dump: Periph (PPID), From, Count */
        ULONG id = Get(L"Periph", 0x211), from = Get(L"From", 0), cnt = Get(L"Count", 0x100);
        LONG ch = SpmiChannel(id, FALSE, NULL);
        /* 2026-12-14: Mode 12 is
         * the only caller-selected PPID. Do not contend with the PEP. */
        HANDLE claim = NULL;
        if (Op8BclChannel(id,(ULONG)ch) && Op8BclTryClaim(&claim)!=STATUS_SUCCESS) {
            Say("BCL dump unavailable\n"); Put(L"Err",(ULONG)STATUS_DEVICE_BUSY);
            Flush(); return STATUS_SUCCESS;
        }
        Say("dump %#05lx (channel %ld) %#lx..%#lx\n", id, ch, from, from + cnt - 1);
        for (ULONG r = from; r < from + cnt && r < 0x100; r++) { if (!((r - from) & 15)) Say("%s%02lx:", r == from ? "" : "\n", r); Say(" %02x", R8(ch, (UCHAR)r)); }
        if (claim && Op8BclDropClaim(&claim)!=STATUS_SUCCESS) Put(L"Err",(ULONG)STATUS_UNSUCCESSFUL);
        Say("\n"); Flush(); return STATUS_SUCCESS;
    }
    if (mode == 11) {
        GpuEvalTest('_' | 'R' << 8 | 'O' << 16 | (ULONG)'M' << 24, 3, 0, 16, 0);
        GpuEvalTest('O' | 'P' << 8 | 'D' << 16 | (ULONG)'N' << 24, 3, 0x92, 0, 3);
        GpuEvalTest('Z' | 'Z' << 8 | 'Z' << 16 | (ULONG)'Z' << 24, 0, 0, 0, 0);
        GpuEvalTest('R' | 'O' << 8 | 'E' << 16 | (ULONG)'1' << 24, 3, 0, 0x1000, 0);
        GpuEvalTest('R' | 'O' << 8 | 'E' << 16 | (ULONG)'4' << 24, 3, 0, 0x1000, 0);
        GpuEvalTest('R' | 'E' << 8 | 'G' << 16 | (ULONG)'R' << 24, 0, 0, 0, 0);
        Flush(); return STATUS_SUCCESS;
    }
    if (mode == 5 && Pd >= 0) { KeSetPriorityThread(KeGetCurrentThread(), 24); Put(L"Err", SinkSwap()); KeSetPriorityThread(KeGetCurrentThread(), 8); }
    if (mode == 3 && Pd >= 0) { KeSetPriorityThread(KeGetCurrentThread(), 24); Put(L"Err", SourceProbe()); KeSetPriorityThread(KeGetCurrentThread(), 8); }
    if ((mode == 1 || mode == 2) && Pd >= 0) {
        KeSetPriorityThread(KeGetCurrentThread(), 24);
        SinkListen(Get(L"ListenMs", 3000), Get(L"Respond", 0) == 1, mode == 2);
        KeSetPriorityThread(KeGetCurrentThread(), 8);
    }
    if (tc >= 0) Say("typec after: SNK %02x SRC %02x MISC %02x SM_STATUS %02x\n", R8(tc, 6), R8(tc, 8), R8(tc, 0x0b), R8(tc, 0x0a));
    Flush();
    return STATUS_SUCCESS;
}
