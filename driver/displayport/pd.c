/* SPDX-License-Identifier: MIT */
/* pd.c -- USB Power Delivery 2.0 on the PM8150B PD PHY (peripheral 0x217; Linux qcom_pmic_typec_pdphy.c), the phone as
   source and data host. Its interrupts are polled, never forwarded. */
#include "op8dp.h"
#define MSG_CONFIG      0x40u   /* bit 3 data host, bit 2 source, bits 1:0 revision (1 = 2.0) */
#define TX_SIZE         0x42u
#define TX_CONTROL      0x44u   /* bits 6:5 retries, 4:2 frame type, 0 send */
#define EN_CONTROL      0x46u
#define RX_SIZE         0x48u
#define RX_ACK          0x4bu
#define FILTER          0x4cu   /* bit 0 SOP, bit 5 hard reset */
#define TX_HEADER       0x60u
#define TX_DATA         0x62u
#define RX_BUFFER       0x80u
#define INT_TYPE        0x11u
#define INT_HIGH        0x12u
#define INT_LOW         0x13u
#define INT_CLEAR       0x14u
#define INT_SET         0x15u
#define INT_OFF         0x16u
#define INT_LATCHED     0x18u   /* 1 hard reset seen, 2 sent, 3 received, 4 failed, 5 and 6 thrown away */
#define ROLES           0x0cu

static LONG Pd = -1;
static UCHAR TxId;
static BOOLEAN Reset;

BOOLEAN PdFind(VOID) { Pd = SpmiChannel(0x217, TRUE); return Pd >= 0; }
BOOLEAN PdWasReset(VOID) { BOOLEAN r = Reset; Reset = FALSE; return r; }

static VOID LogMessage(PCSTR what, USHORT header, const ULONG *objects)
{
    ULONG n = header >> 12 & 7, k;
    LogPrint("[%5lu] pd %s: %s %lu id %lu", NowMs() - T0, what, n ? "data" : "control", header & 0x1f, header >> 9 & 7);
    for (k = 0; k < n; k++)
        LogPrint(" %08lx", objects[k]);
    LogPrint("\n");
}
VOID PdStart(VOID)
{
    TxId = 0;
    Reset = FALSE;
    SpmiWrite(Pd, MSG_CONFIG, ROLES | 1);
    SpmiWrite(Pd, EN_CONTROL, 0);
    KeStallExecutionProcessor(500);
    SpmiWrite(Pd, EN_CONTROL, 1);
    SpmiWrite(Pd, FILTER, 0x21);
    SpmiWrite(Pd, INT_TYPE, 0x7f); /* rising edges; as found every cause latches all the time */
    SpmiWrite(Pd, INT_HIGH, 0x7f);
    SpmiWrite(Pd, INT_LOW, 0);
    SpmiWrite(Pd, INT_CLEAR, 0x7f);
    SpmiWrite(Pd, INT_SET, 0x7f);
    SpmiWrite(Pd, INT_CLEAR, 0x7f);
    SpmiWrite(Pd, RX_ACK, 0);
}
VOID PdStop(VOID)
{
    SpmiWrite(Pd, TX_CONTROL, 0);
    SpmiWrite(Pd, FILTER, 0);
    SpmiWrite(Pd, EN_CONTROL, 0);
    SpmiWrite(Pd, INT_OFF, 0x7f);
    SpmiWrite(Pd, INT_CLEAR, 0x7f);
    SpmiWrite(Pd, INT_TYPE, 0);
    SpmiWrite(Pd, INT_HIGH, 0);
    SpmiWrite(Pd, INT_LOW, 0);
}
BOOLEAN PdSend(USHORT type, ULONG count, const ULONG *objects)
{
    USHORT header = (USHORT)(type | 0x20 | 1u << 6 | 0x100 | (TxId & 7) << 9 | (count & 7) << 12);
    UCHAR st = 0;
    ULONG k, t;
    SpmiWrite(Pd, TX_CONTROL, 0);
    SpmiWrite(Pd, TX_HEADER, (UCHAR)header);
    SpmiWrite(Pd, TX_HEADER + 1, (UCHAR)(header >> 8));
    for (k = 0; k < 4 * count; k++)
        SpmiWrite(Pd, (UCHAR)(TX_DATA + k), (UCHAR)(objects[k / 4] >> 8 * (k % 4)));
    SpmiWrite(Pd, TX_SIZE, (UCHAR)(1 + 4 * count));
    SpmiWrite(Pd, INT_CLEAR, 0x34);
    SpmiWrite(Pd, TX_CONTROL, 0);
    SpmiReadOnce(Pd, TX_CONTROL, &st);
    SpmiWrite(Pd, TX_CONTROL, 3u << 5 | 1);
    for (t = NowMs(), st = 0; NowMs() - t < 30 && !(st & 0x34); KeStallExecutionProcessor(50))
        if (!SpmiRead(Pd, INT_LATCHED, &st))
            st = 0;
    SpmiWrite(Pd, INT_CLEAR, st & 0x34);
    LogMessage(st & 4 ? "sent" : st & 0x10 ? "NOT TAKEN" : st & 0x20 ? "THROWN AWAY" : "NOT SENT", header, objects);
    if (st & 4)
        TxId = (TxId + 1) & 7;
    return (st & 4) != 0;
}
BOOLEAN PdReceive(USHORT *header, ULONG objects[7])
{
    UCHAR st = 0, size = 0, b[30] = {0};
    ULONG k, n;
    if (!SpmiReadOnce(Pd, INT_LATCHED, &st) || !(st & 0x4a) || !SpmiRead(Pd, INT_LATCHED, &st))
        return FALSE;
    if (st & 0x42)
        SpmiWrite(Pd, INT_CLEAR, st & 0x42);
    if (st & 2) {
        LogPrint("[%5lu] pd: hard reset from the other side\n", NowMs() - T0);
        Reset = TRUE;
    }
    if (!(st & 8) || !SpmiRead(Pd, RX_SIZE, &size))
        return FALSE;
    n = min((ULONG)size + 1, sizeof(b));
    for (k = 0; k < n; k++)
        SpmiRead(Pd, (UCHAR)(RX_BUFFER + k), &b[k]);
    SpmiWrite(Pd, INT_CLEAR, 8);
    SpmiWrite(Pd, RX_ACK, 0);
    *header = (USHORT)(b[0] | b[1] << 8);
    for (k = 0; k < 7; k++)
        objects[k] = b[2 + 4 * k] | (ULONG)b[3 + 4 * k] << 8 | (ULONG)b[4 + 4 * k] << 16 | (ULONG)b[5 + 4 * k] << 24;
    LogMessage("got", *header, objects);
    return TRUE;
}
BOOLEAN PdWait(ULONG ms, USHORT *header, ULONG objects[7])
{
    ULONG t = NowMs();
    while (NowMs() - t < ms) {
        if (PdReceive(header, objects))
            return TRUE;
        KeStallExecutionProcessor(100);
    }
    return FALSE;
}
/* a structured vendor message and its answer; TRUE: acknowledged */
BOOLEAN PdVdm(ULONG svid, ULONG command, ULONG position, const ULONG *extra, ULONG reply[7], ULONG *count)
{
    ULONG o[2] = {svid << 16 | 1u << 15 | (position & 7) << 8 | (command & 0x1f), extra ? *extra : 0}, t;
    USHORT header;
    if (!PdSend(15, extra ? 2 : 1, o))
        return FALSE;
    for (t = NowMs(); NowMs() - t < 100;) {
        if (!PdWait(100 - min(NowMs() - t, 100), &header, reply))
            break;
        *count = header >> 12 & 7;
        if (*count && (header & 0x1f) == 15 && (reply[0] & 0x1f) == command && (reply[0] >> 6 & 3))
            return (reply[0] >> 6 & 3) == 1;
    }
    return FALSE;
}
