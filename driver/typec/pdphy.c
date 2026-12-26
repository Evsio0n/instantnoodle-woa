/* SPDX-License-Identifier: MIT */
/* PM8150B PD PHY (SID 2, peripheral 0x17). Source/DFP only, PD 2.0.
 * Poll latched interrupts for transmit completion, messages and hard resets.
 * Register map from Linux qcom_pmic_typec_pdphy.c. */
#include "op8pd.h"

#define PD_MSG_CONFIG   0x40 /* bit3 data role DFP, bit2 power role source, [1:0] spec rev (1 = 2.0, 2 = 3.0) */
#define PD_TX_SIZE      0x42
#define PD_TX_CONTROL   0x44 /* [6:5] retries, [4:2] frame type, bit1 send signal, bit0 send message */
#define PD_EN_CONTROL   0x46
#define PD_RX_SIZE      0x48 /* bytes - 1 */
#define PD_RX_STATUS    0x4a /* [2:0] frame type */
#define PD_RX_ACK       0x4b /* write 0: buffer back to hardware */
#define PD_FILTER       0x4c /* bit0 SOP, bit5 hard reset */
#define PD_TX_HDR       0x60
#define PD_TX_DATA      0x62
#define PD_RX_BUF       0x80
#define INT_LATCHED_CLR 0x14
#define INT_EN_SET      0x15
#define INT_EN_CLR      0x16
#define INT_LATCHED \
    0x18 /* 0 sig tx, 1 sig rx (hard reset), 2 msg tx ok, 3 msg rx, 4 tx fail, 5 tx discard, 6 rx discard */
#define PD_SOURCE_DFP 0x0c
#define PD_REV20      1u

LONG Pd = -1;
volatile BOOLEAN GotHardReset;
static UCHAR TxId;

static const char *CtrlName(ULONG t)
{
    static const char *n[] = {"?",
                              "GoodCRC",
                              "GotoMin",
                              "Accept",
                              "Reject",
                              "Ping",
                              "PS_RDY",
                              "Get_Source_Cap",
                              "Get_Sink_Cap",
                              "DR_Swap",
                              "PR_Swap",
                              "VCONN_Swap",
                              "Wait",
                              "Soft_Reset",
                              "Data_Reset",
                              "Data_Reset_Complete",
                              "Not_Supported",
                              "Get_Source_Cap_Extended",
                              "Get_Status",
                              "FR_Swap",
                              "Get_PPS_Status",
                              "Get_Country_Codes",
                              "Get_Sink_Cap_Extended"};
    return t < sizeof(n) / sizeof(n[0]) ? n[t] : "?";
}

static const char *DataName(ULONG t)
{
    static const char *n[] = {"?",
                              "Source_Capabilities",
                              "Request",
                              "BIST",
                              "Sink_Capabilities",
                              "Battery_Status",
                              "Alert",
                              "Get_Country_Info",
                              "Enter_USB",
                              "EPR_Request",
                              "EPR_Mode",
                              "Source_Info",
                              "Revision",
                              "?",
                              "?",
                              "Vendor_Defined"};
    return t < sizeof(n) / sizeof(n[0]) ? n[t] : "?";
}

VOID LogMessage(PCSTR dir, USHORT hdr, const ULONG *obj)
{
    ULONG n = hdr >> 12 & 7, t = hdr & 0x1f;
    LogPrint("[%5lu] %s %s%s id %lu rev %lu %s/%s", NowMs() - T0, dir, n ? DataName(t) : CtrlName(t),
             (hdr & 0x8000) ? " (extended)" : "", hdr >> 9 & 7, (hdr >> 6 & 3) + 1, hdr & 0x100 ? "src" : "snk",
             hdr & 0x20 ? "DFP" : "UFP");
    for (ULONG i = 0; i < n; i++)
        LogPrint(" %08lx", obj[i]);
    LogPrint("\n");
    if (n && t == 1)
        for (ULONG i = 0; i < n; i++) {
            ULONG o = obj[i];
            if ((o >> 30) == 0)
                LogPrint("        PDO %lu fixed %lu mV %lu mA%s%s%s\n", i + 1, (o >> 10 & 0x3ff) * 50, (o & 0x3ff) * 10,
                         o >> 29 & 1 ? " dual-role-power" : "", o >> 26 & 1 ? " usb-comm" : "",
                         o >> 25 & 1 ? " dual-role-data" : "");
            else
                LogPrint("        PDO %lu type %lu raw %08lx\n", i + 1, o >> 30, o);
        }
}

BOOLEAN PdSend(USHORT type, ULONG nobj, const ULONG *obj, ULONG *ms)
{
    /* Header bits 5 and 8 select DFP and source, respectively. */
    USHORT hdr = (USHORT)(type | 0x20 | (PD_REV20 << 6) | 0x100 | (TxId & 7) << 9 | (nobj & 7) << 12);
    UCHAR ack = 0;
    SpmiRead(Pd, PD_RX_ACK, &ack);
    SpmiWriteRaw(Pd, PD_TX_CONTROL, 0);
    UCHAR dummy;
    SpmiRead(Pd, PD_TX_CONTROL, &dummy);
    SpmiWriteRaw(Pd, PD_TX_HDR, (UCHAR)hdr);
    SpmiWriteRaw(Pd, PD_TX_HDR + 1, (UCHAR)(hdr >> 8));
    for (ULONG i = 0; i < nobj * 4; i++)
        SpmiWriteRaw(Pd, (UCHAR)(PD_TX_DATA + i), (UCHAR)(obj[i / 4] >> (8 * (i % 4))));
    SpmiWriteRaw(Pd, PD_TX_SIZE, (UCHAR)(2 + nobj * 4 - 1));
    SpmiWriteRaw(Pd, INT_LATCHED_CLR, 0x34);
    SpmiWriteRaw(Pd, PD_TX_CONTROL, 0);
    SpmiRead(Pd, PD_TX_CONTROL, &dummy);
    SpmiWriteRaw(Pd, PD_TX_CONTROL, (UCHAR)(3u << 5 | 1));
    ULONG t = NowMs();
    UCHAR st = 0;
    while (NowMs() - t < 30) {
        SpmiRead(Pd, INT_LATCHED, &st);
        if (st & 0x34)
            break;
        KeStallExecutionProcessor(50);
    }
    SpmiWriteRaw(Pd, INT_LATCHED_CLR, st & 0x34);
    if (ms)
        *ms = NowMs() - t;
    LogMessage(st & 4 ? "TX" : (st & 0x10 ? "TX FAILED" : (st & 0x20 ? "TX DISCARDED" : "TX NO ANSWER")), hdr, obj);
    if (st & 4)
        TxId = (TxId + 1) & 7;
    UNREFERENCED_PARAMETER(ack);
    return (st & 4) != 0;
}

BOOLEAN PdReceive(USHORT *hdr, ULONG *obj, ULONG *frame)
{
    UCHAR st = 0;
    SpmiRead(Pd, INT_LATCHED, &st);
    if (st & 2) {
        LogPrint("[%5lu] RX hard reset signal\n", NowMs() - T0);
        SpmiWriteRaw(Pd, INT_LATCHED_CLR, 2);
        GotHardReset = TRUE;
    }
    if (st & 0x40) {
        LogPrint("[%5lu] RX discarded\n", NowMs() - T0);
        SpmiWriteRaw(Pd, INT_LATCHED_CLR, 0x40);
    }
    if (!(st & 8))
        return FALSE;
    UCHAR size = 0, fs = 0, b[32] = {0};
    SpmiRead(Pd, PD_RX_SIZE, &size);
    SpmiRead(Pd, PD_RX_STATUS, &fs);
    ULONG n = (ULONG)size + 1;
    if (n > 30)
        n = 30;
    for (ULONG i = 0; i < n; i++)
        SpmiRead(Pd, (UCHAR)(PD_RX_BUF + i), &b[i]);
    SpmiWriteRaw(Pd, INT_LATCHED_CLR, 8);
    SpmiWriteRaw(Pd, PD_RX_ACK, 0);
    *hdr = (USHORT)(b[0] | b[1] << 8);
    for (ULONG i = 0; i < 7; i++)
        obj[i] = (ULONG)b[2 + 4 * i] | (ULONG)b[3 + 4 * i] << 8 | (ULONG)b[4 + 4 * i] << 16 | (ULONG)b[5 + 4 * i] << 24;
    *frame = fs & 7;
    return TRUE;
}

VOID PdStart(VOID)
{
    TxId = 0;
    SpmiWriteRaw(Pd, PD_MSG_CONFIG, (UCHAR)(PD_SOURCE_DFP | PD_REV20));
    SpmiWriteRaw(Pd, PD_EN_CONTROL, 0);
    KeStallExecutionProcessor(500);
    SpmiWriteRaw(Pd, PD_EN_CONTROL, 1);
    SpmiWriteRaw(Pd, PD_FILTER, 0x21);
    /* Select rising edges in TYPE, POL_H and POL_L as in Linux. */
    SpmiWriteRaw(Pd, 0x11, 0x7f);
    SpmiWriteRaw(Pd, 0x12, 0x7f);
    SpmiWriteRaw(Pd, 0x13, 0x00);
    SpmiWriteRaw(Pd, INT_LATCHED_CLR, 0x7f);
    SpmiWriteRaw(Pd, INT_EN_SET, 0x7f); /* Do not change ACC_ENABLE in the arbiter. */
    SpmiWriteRaw(Pd, INT_LATCHED_CLR, 0x7f);
    SpmiWriteRaw(Pd, PD_RX_ACK, 0);
    LogPrint(
        "[%5lu] pdphy on: MSG_CONFIG %02x EN %02x FILTER %02x INT_EN %02x TYPE %02x POL %02x/%02x LATCHED %02x RT %02x\n",
        NowMs() - T0, ReadPmicReg(Pd, PD_MSG_CONFIG), ReadPmicReg(Pd, PD_EN_CONTROL), ReadPmicReg(Pd, PD_FILTER),
        ReadPmicReg(Pd, INT_EN_SET), ReadPmicReg(Pd, 0x11), ReadPmicReg(Pd, 0x12), ReadPmicReg(Pd, 0x13),
        ReadPmicReg(Pd, INT_LATCHED), ReadPmicReg(Pd, 0x10));
}

VOID PdStop(VOID)
{
    SpmiWriteRaw(Pd, PD_TX_CONTROL, 0);
    SpmiWriteRaw(Pd, PD_FILTER, 0);
    SpmiWriteRaw(Pd, PD_EN_CONTROL, 0);
    SpmiWriteRaw(Pd, INT_EN_CLR, 0x7f);
    SpmiWriteRaw(Pd, INT_LATCHED_CLR, 0x7f);
    SpmiWriteRaw(Pd, 0x11, 0);
    SpmiWriteRaw(Pd, 0x12, 0);
    SpmiWriteRaw(Pd, 0x13, 0);
    LogPrint("[%5lu] pdphy off\n", NowMs() - T0);
}

BOOLEAN PdWait(ULONG ms, USHORT *hdr, ULONG *obj)
{
    ULONG t = NowMs(), frame;
    while (NowMs() - t < ms) {
        if (PdReceive(hdr, obj, &frame)) {
            LogMessage("RX", *hdr, obj);
            if ((*hdr & 0x1f) == 1 && !(*hdr >> 12 & 7))
                continue; /* Skip GoodCRC. */
            return TRUE;
        }
        KeStallExecutionProcessor(100);
    }
    return FALSE;
}

#define VDM_HDR(svid, cmd, pos) ((ULONG)(svid) << 16 | 1u << 15 | ((pos) & 7) << 8 | ((cmd) & 0x1f))

BOOLEAN PdVdm(ULONG svid, ULONG cmd, ULONG pos, const ULONG *extra, ULONG nextra, ULONG *reply, ULONG *nreply)
{
    ULONG o[7] = {VDM_HDR(svid, cmd, pos)};
    ULONG took;
    for (ULONG i = 0; i < nextra && i < 6; i++)
        o[1 + i] = extra[i];
    if (!PdSend(15, 1 + nextra, o, &took))
        return FALSE;
    USHORT hdr;
    ULONG obj[7];
    ULONG t = NowMs(), elapsed;
    while ((elapsed = NowMs() - t) < 100) {
        if (!PdWait(100 - elapsed, &hdr, obj))
            break;
        ULONG n = hdr >> 12 & 7, type = hdr & 0x1f;
        if (n && type == 15 && (obj[0] & 0x1f) == cmd && (obj[0] >> 15 & 1)) {
            ULONG ct = obj[0] >> 6 & 3;
            LogPrint("        VDM %s for command %lu\n",
                     ct == 1   ? "ACK"
                     : ct == 2 ? "NAK"
                     : ct == 3 ? "BUSY"
                               : "REQ?",
                     cmd);
            for (ULONG i = 0; i < n; i++)
                reply[i] = obj[i];
            *nreply = n;
            return ct == 1;
        }
    }
    LogPrint("        no VDM answer for command %lu\n", cmd);
    return FALSE;
}

VOID VconnOff(VOID)
{
    LONG tc = SpmiChannel(0x215, FALSE, NULL), tw = SpmiChannel(0x215, TRUE, NULL);
    UCHAR vc = ReadPmicReg(tc, 0x46);
    SpmiWriteRaw(tw, 0x46, (UCHAR)((vc & ~3) | 1)); /* software control, off */
    LogPrint("[%5lu] VCONN off: %02x -> %02x\n", NowMs() - T0, vc, ReadPmicReg(tc, 0x46));
}

VOID LogDpStatus(PCSTR what, ULONG v)
{
    static const char *conn[] = {"neither", "DFP_D", "UFP_D", "both"};
    LogPrint("        %s DP status %08lx: connected %s%s%s%s%s%s, HPD %s%s\n", what, v, conn[v & 3],
             v >> 2 & 1 ? ", power low" : "", v >> 3 & 1 ? ", enabled" : "",
             v >> 4 & 1 ? ", multi-function preferred" : "", v >> 5 & 1 ? ", USB config requested" : "",
             v >> 6 & 1 ? ", exit requested" : "", v >> 7 & 1 ? "HIGH" : "low", v >> 8 & 1 ? " + IRQ_HPD" : "");
}
