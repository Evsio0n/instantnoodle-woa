/* SPDX-License-Identifier: MIT */
/* fsa.c -- the FSA4480 switch (0x42 on SE15) that leads the plug's side-band pins to AUX,
   checked on both plug sides. Values from fsa4480-i2c.c: SWITCH_ENABLE 0x04, SWITCH_SELECT 0x05; CC1 0xf8 / 0x18, CC2
   0xf8 / 0x78, off 0x98 / 0x18. The speaker amplifiers share this bus: an update is three 2-byte writes, under 1 ms. */
#include "op8dp.h"
#define FSA_GCC_PHYS   0x00100000ULL
#define FSA_TLMM_SOUTH 0x0f500000ULL
#define FSA_SE15_PHYS  0x00884000ULL
#define FSA_VOTE_REG   0x52010u
#define FSA_VOTES      (1u << 0 | 1u << 1 | 1u << 2 | 1u << 3 | 1u << 5)
#define FSA_RCG        0x1e140u
static const ULONG FsaCbcr[5] = {0x1e004, 0x1e008, 0x23270, 0x23278, 0x1e13c};
#define GENI_FORCE_DEFAULT    0x020
#define GENI_OUTPUT_CTRL      0x024
#define GENI_CGC_CTRL         0x028
#define GENI_STATUS           0x040 /* bit 0: a transfer is running */
#define GENI_SER_M_CLK_CFG    0x048
#define GENI_IF_DISABLE_RO    0x064
#define GENI_FW_REVISION_RO   0x068
#define GENI_CLK_SEL          0x07c
#define GENI_BYTE_GRAN        0x254
#define GENI_DMA_MODE_EN      0x258
#define GENI_TX_PACKING_CFG0  0x260
#define GENI_TX_PACKING_CFG1  0x264
#define I2C_TX_TRANS_LEN      0x26c
#define I2C_RX_TRANS_LEN      0x270
#define I2C_SCL_COUNTERS      0x278
#define GENI_RX_PACKING_CFG0  0x284
#define GENI_RX_PACKING_CFG1  0x288
#define GENI_M_CMD0           0x600
#define GENI_M_CMD_CTRL       0x604
#define GENI_M_IRQ_STATUS     0x610
#define GENI_M_IRQ_EN         0x614
#define GENI_M_IRQ_CLEAR      0x618
#define GENI_S_IRQ_EN         0x644
#define GENI_S_IRQ_CLEAR      0x648
#define GENI_TX_FIFO          0x700
#define GENI_RX_FIFO          0x780
#define GENI_RX_FIFO_STATUS   0x804
#define GENI_TX_WATERMARK     0x80c
#define GENI_RX_WATERMARK     0x810
#define GENI_RX_RFR_WATERMARK 0x814
#define SE_DMA_TX_IRQ_CLR     0xc44
#define SE_DMA_RX_IRQ_CLR     0xd44
#define SE_GSI_EVENT_EN       0xe18
#define SE_IRQ_EN             0xe1c
#define SE_HW_PARAM_0         0xe24
#define SE_DMA_GENERAL_CFG    0xe30
#define M_CMD_DONE            (1u << 0)
#define M_CMD_OVERRUN         (1u << 1)
#define M_ILLEGAL_CMD         (1u << 2)
#define M_CMD_FAILURE         (1u << 3)
#define M_CMD_CANCEL          (1u << 4)
#define M_CMD_ABORT           (1u << 5)
#define M_GP_IRQ_1            (1u << 10)
#define M_GP_IRQ_3            (1u << 12)
#define M_GP_IRQ_4            (1u << 13)
#define M_RX_FIFO_WATERMARK   (1u << 26)
#define M_RX_FIFO_LAST        (1u << 27)
#define M_TX_FIFO_WATERMARK   (1u << 30)
#define M_COMMON_IRQS         (0x7eu | 1u << 22 | 1u << 23 | 1u << 24 | 1u << 25 | 1u << 28 | 1u << 29)
#define S_COMMON_IRQS         (0x3eu | 0x3e00u | 1u << 24 | 1u << 25)
#define M_ERRORS              (M_CMD_OVERRUN | M_ILLEGAL_CMD | M_CMD_FAILURE | M_GP_IRQ_1 | M_GP_IRQ_3 | M_GP_IRQ_4)

static volatile UCHAR *FsaGcc, *FsaTlmm, *FsaSe;
static ULONG FsaTxWm;
static BOOLEAN FsaUp;

static ULONG ReadGccReg(ULONG o) { return ReadReg(FsaGcc, o); }

static VOID WriteGccReg(ULONG o, ULONG v) { WriteReg(FsaGcc, o, v); }

static ULONG ReadSeReg(ULONG o) { return ReadReg(FsaSe, o); }

static VOID WriteSeReg(ULONG o, ULONG v) { WriteReg(FsaSe, o, v); }

static BOOLEAN FsaClocksOn(VOID)
{
    WriteGccReg(FSA_VOTE_REG, ReadGccReg(FSA_VOTE_REG) | FSA_VOTES);
    for (ULONG t = 0; t < 1000; t++) {
        BOOLEAN on = TRUE;
        for (ULONG c = 0; c < 5; c++) {
            ULONG v = ReadGccReg(FsaCbcr[c]);
            on &= !(v & (1u << 31)) || (v & (1u << 1));
        }
        if (on)
            return TRUE;
        KeStallExecutionProcessor(10);
    }
    return FALSE;
}

static ULONG FsaRcgRate(ULONG cfg, ULONG m, ULONG nmm)
{
    static const ULONG parent[8] = {19200000, 600000000, 0, 0, 0, 0, 300000000, 0};
    ULONGLONG hz = parent[cfg >> 8 & 7];
    ULONG div = cfg & 0x1f, md = cfg >> 12 & 3;
    if (div)
        hz = hz * 2 / (div + 1);
    if (md) {
        ULONG n = (~nmm & 0xffff) + (m & 0xffff);
        if (n)
            hz = hz * (m & 0xffff) / n;
    }
    return (ULONG)hz;
}

static LONG FsaClockLevel(VOID)
{
    if (ReadGccReg(FSA_RCG + 0x14) & 1) {
        for (ULONG l = 0; l < 8; l++)
            if (FsaRcgRate(ReadGccReg(FSA_RCG + 0x1c + 4 * l), ReadGccReg(FSA_RCG + 0x5c + 4 * l),
                           ReadGccReg(FSA_RCG + 0x9c + 4 * l)) == 19200000)
                return (LONG)l;
        return -1;
    }
    WriteGccReg(FSA_RCG + 4, (ReadGccReg(FSA_RCG + 4) & ~(0x1fu | 7u << 8 | 3u << 12 | 1u << 20)) | 1u);
    WriteGccReg(FSA_RCG, ReadGccReg(FSA_RCG) | 1);
    for (ULONG t = 0; t < 500 && (ReadGccReg(FSA_RCG) & 1); t++)
        KeStallExecutionProcessor(2);
    return (ReadGccReg(FSA_RCG) & 1) ? -1 : 0;
}

/* one polled FIFO message to 0x42: 0 ok, 1 NACK, 2 bus error, 3 timeout */
static ULONG FsaMessage(BOOLEAN reading, UCHAR *rx, const UCHAR *tx, ULONG len, BOOLEAN stretch)
{
    ULONG at = 0, seen = 0;
    WriteSeReg(GENI_M_IRQ_CLEAR, 0xffffffff);
    WriteSeReg(reading ? I2C_RX_TRANS_LEN : I2C_TX_TRANS_LEN, len);
    WriteSeReg(GENI_M_CMD0, (reading ? 2u : 1u) << 27 | (stretch ? 1u << 2 : 0) | 0x42u << 9);
    if (!reading)
        WriteSeReg(GENI_TX_WATERMARK, 1);
    for (ULONG t = 0; t < 20000; t++) {
        ULONG m = ReadSeReg(GENI_M_IRQ_STATUS), rxs = ReadSeReg(GENI_RX_FIFO_STATUS);
        if (reading && (m & (M_RX_FIFO_WATERMARK | M_RX_FIFO_LAST))) {
            for (ULONG j = 0; j < (rxs & 0x01ffffff) && at < len; j++) {
                ULONG w = ReadSeReg(GENI_RX_FIFO);
                for (ULONG p = 0; p < 4 && at < len; p++, w >>= 8)
                    rx[at++] = (UCHAR)w;
            }
        } else if (!reading && (m & M_TX_FIFO_WATERMARK)) {
            for (ULONG j = 0; j < FsaTxWm && at < len; j++) {
                ULONG w = 0;
                for (ULONG p = 0; p < 4 && at < len; p++)
                    w |= (ULONG)tx[at++] << (8 * p);
                WriteSeReg(GENI_TX_FIFO, w);
            }
            if (at == len)
                WriteSeReg(GENI_TX_WATERMARK, 0);
        }
        if (m)
            WriteSeReg(GENI_M_IRQ_CLEAR, m);
        seen |= m;
        if (seen & (M_CMD_DONE | M_CMD_CANCEL | M_CMD_ABORT))
            break;
        KeStallExecutionProcessor(20);
    }
    WriteSeReg(GENI_TX_WATERMARK, 0);
    if (!(seen & M_CMD_DONE)) {
        WriteSeReg(GENI_M_CMD_CTRL, 1u << 2);
        for (ULONG t = 0; t < 5000 && !(ReadSeReg(GENI_M_IRQ_STATUS) & M_CMD_CANCEL); t++)
            KeStallExecutionProcessor(20);
        if (!(ReadSeReg(GENI_M_IRQ_STATUS) & M_CMD_CANCEL)) {
            WriteSeReg(GENI_M_CMD_CTRL, 1u << 1);
            for (ULONG t = 0; t < 5000 && !(ReadSeReg(GENI_M_IRQ_STATUS) & M_CMD_ABORT); t++)
                KeStallExecutionProcessor(20);
        }
        WriteSeReg(GENI_M_IRQ_CLEAR, 0xffffffff);
        return 3;
    }
    if (seen & M_ERRORS)
        return (seen & M_ERRORS) == M_GP_IRQ_1 ? 1 : 2;
    return (reading && at != len) ? 2 : 0;
}

/* The sound driver (op8adsp) uses the same bus without a lock. When an update of ours meets the amplifiers' start, a read
   fails and the sound stays off until the next restart. Their start takes about 160 ms with pauses of up to one timer tick (16 ms),
   so ours waits for 40 ms without a transfer. A start within our own 2 ms is still possible; only a lock in both drivers ends that. */
static BOOLEAN FsaQuiet(VOID)
{
    ULONG t0 = NowMs(), still = 0, busy = 0;
    while (NowMs() - t0 < 2000) {
        if (ReadSeReg(GENI_STATUS) & 1) {
            still = 0;
            busy++;
        } else if (++still >= 2000) {
            if (busy)
                LogPrint("[%5lu] fsa: waited %lu ms for the amplifiers\n", NowMs() - T0, NowMs() - t0);
            return TRUE;
        }
        KeStallExecutionProcessor(20);
    }
    LogPrint("[%5lu] fsa: the bus stays busy, not touched\n", NowMs() - T0);
    return FALSE;
}

static BOOLEAN FsaBus(VOID)
{
    if (!FsaGcc)
        FsaGcc = MapRegisters(FSA_GCC_PHYS, 0x60000);
    if (!FsaTlmm)
        FsaTlmm = MapRegisters(FSA_TLMM_SOUTH, 0x1000 * 46);
    if (!FsaSe)
        FsaSe = MapRegisters(FSA_SE15_PHYS, 0x4000);
    if (!FsaGcc || !FsaTlmm || !FsaSe) {
        LogPrint("fsa: map failed\n");
        return FALSE;
    }
    if (!FsaClocksOn()) {
        LogPrint("fsa: SE15 clocks do not come on\n");
        return FALSE;
    }
    if (!FsaQuiet())
        return FALSE;
    if (FsaUp)
        return TRUE;
    ULONG proto = ReadSeReg(GENI_FW_REVISION_RO) >> 8 & 0xff, ifd = ReadSeReg(GENI_IF_DISABLE_RO),
          depth = ReadSeReg(SE_HW_PARAM_0) >> 16 & 0x3f;
    LONG level = FsaClockLevel();
    if (proto != 3 || (ifd & 1) || depth < 2 || level < 0) {
        LogPrint("fsa: SE15 proto %lu ifd %lx depth %lu level %ld\n", proto, ifd, depth, level);
        return FALSE;
    }
    FsaTxWm = depth - 1;
    WriteSeReg(SE_GSI_EVENT_EN, 0);
    WriteSeReg(GENI_M_IRQ_CLEAR, 0xffffffff);
    WriteSeReg(GENI_S_IRQ_CLEAR, 0xffffffff);
    WriteSeReg(SE_DMA_TX_IRQ_CLR, 0xffffffff);
    WriteSeReg(SE_DMA_RX_IRQ_CLR, 0xffffffff);
    WriteSeReg(SE_IRQ_EN, 0xffffffff);
    WriteSeReg(GENI_CGC_CTRL, ReadSeReg(GENI_CGC_CTRL) | 0x7f);
    WriteSeReg(SE_DMA_GENERAL_CFG, ReadSeReg(SE_DMA_GENERAL_CFG) | 0xf);
    WriteSeReg(GENI_OUTPUT_CTRL, 0x7f);
    WriteSeReg(GENI_FORCE_DEFAULT, 1);
    WriteSeReg(SE_IRQ_EN, ReadSeReg(SE_IRQ_EN) | 0xf);
    WriteSeReg(GENI_DMA_MODE_EN, ReadSeReg(GENI_DMA_MODE_EN) & ~1u);
    WriteSeReg(SE_GSI_EVENT_EN, 0);
    WriteSeReg(GENI_RX_WATERMARK, FsaTxWm);
    WriteSeReg(GENI_RX_RFR_WATERMARK, depth);
    WriteSeReg(GENI_M_IRQ_EN, ReadSeReg(GENI_M_IRQ_EN) | M_COMMON_IRQS);
    WriteSeReg(GENI_S_IRQ_EN, ReadSeReg(GENI_S_IRQ_EN) | S_COMMON_IRQS);
    WriteSeReg(GENI_TX_PACKING_CFG0, 0x7f8fe);
    WriteSeReg(GENI_TX_PACKING_CFG1, 0xffefe);
    WriteSeReg(GENI_RX_PACKING_CFG0, 0x7f8fe);
    WriteSeReg(GENI_RX_PACKING_CFG1, 0xffefe);
    WriteSeReg(GENI_BYTE_GRAN, 0);
    WriteSeReg(GENI_M_IRQ_CLEAR, 0xffffffff);
    WriteSeReg(GENI_M_IRQ_EN,
               ReadSeReg(GENI_M_IRQ_EN) | M_CMD_DONE | M_TX_FIFO_WATERMARK | M_RX_FIFO_WATERMARK | M_RX_FIFO_LAST);
    WriteSeReg(GENI_CLK_SEL, (ULONG)level);
    WriteSeReg(GENI_SER_M_CLK_CFG, 2u << 4 | 1);
    WriteSeReg(I2C_SCL_COUNTERS, 5u << 20 | 12u << 10 | 24u);
    WriteReg(FsaTlmm, 0x1000u * 44, 1u << 2 | 3);
    WriteReg(FsaTlmm, 0x1000u * 45, 1u << 2 | 3);
    FsaUp = TRUE;
    return TRUE;
}

#define FSA_ROUTE_UNCONFIRMED 4u

/* Registers 4..7 are SWITCH_SETTINGS, SWITCH_CONTROL and the two status bytes. */
static ULONG FsaReadSwitch(UCHAR state[4])
{
    UCHAR start = 0x04;
    ULONG error = FsaMessage(FALSE, NULL, &start, 1, TRUE);
    if (error)
        return error;
    return FsaMessage(TRUE, state, NULL, 4, FALSE);
}

static BOOLEAN FsaRouteMatches(const UCHAR state[4], UCHAR enable, UCHAR select, BOOLEAN dp)
{
    if (state[0] != enable || state[1] != select)
        return FALSE;
    return !dp || state[3] == 0x23 || state[3] == 0x1c;
}

/* Route 0 restores USB, 1 selects CC1 AUX, and 2 selects CC2 AUX. */
ULONG FsaSet(ULONG what)
{
    UCHAR before[4] = {0}, after[4] = {0};
    UCHAR select = what == 2 ? 0x78 : 0x18;
    UCHAR enable = what ? 0xf8 : 0x98;
    UCHAR disable[2] = {0x04, 0x80}, choose[2] = {0x05, select}, apply[2] = {0x04, enable};
    BOOLEAN dp = what != 0;
    if (!FsaBus())
        return 9;
    ULONG error = FsaReadSwitch(before);
    if (error) {
        LogPrint("[%5lu] fsa: read error %lu\n", NowMs() - T0, error);
        return error;
    }
    if (FsaRouteMatches(before, enable, select, dp)) {
        LogPrint("[%5lu] fsa: already %02x/%02x status %02x %02x\n", NowMs() - T0, enable, select, before[2],
                 before[3]);
        return 0;
    }
    error = FsaMessage(FALSE, NULL, disable, 2, FALSE);
    if (!error)
        error = FsaMessage(FALSE, NULL, choose, 2, FALSE);
    if (!error) {
        /* OnePlus FSA4480 sequence requires settling after select, before enable. */
        KeStallExecutionProcessor(50);
        error = FsaMessage(FALSE, NULL, apply, 2, FALSE);
    }
    if (!error) {
        KeStallExecutionProcessor(500);
        error = FsaReadSwitch(after);
        if (!error && !FsaRouteMatches(after, enable, select, dp))
            error = FSA_ROUTE_UNCONFIRMED;
    }
    LogPrint("[%5lu] fsa: %s: enable/select %02x/%02x -> %02x/%02x status %02x %02x (error %lu)\n", NowMs() - T0,
             !dp         ? "USB"
             : what == 1 ? "DP CC1"
                         : "DP CC2",
             before[0], before[1], after[0], after[1], after[2], after[3], error);
    return error;
}

VOID FsaUnmap(VOID)
{
    if (FsaSe)
        MmUnmapIoSpace((PVOID)FsaSe, 0x4000);
    if (FsaTlmm)
        MmUnmapIoSpace((PVOID)FsaTlmm, 0x1000 * 46);
    if (FsaGcc)
        MmUnmapIoSpace((PVOID)FsaGcc, 0x60000);
}
