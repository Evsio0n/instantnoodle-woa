// SPDX-License-Identifier: MIT
/* IN2010 board bring-up driver. See README.md for resource ownership and scope. */
#include <ntddk.h>

#define GCC_PHYS   0x00100000ULL
#define TLMM_SOUTH 0x0f500000ULL
#define SE15_PHYS  0x00884000ULL
#define VOTE_REG   0x52010u
#define VOTES      (1u << 0 | 1u << 1 | 1u << 2 | 1u << 3 | 1u << 5)
static const ULONG Cbcr[5] = {0x1e004, 0x1e008, 0x23270, 0x23278, 0x1e13c};
#define RCG         0x1e140u
#define PIN_SDA     44
#define PIN_SCL     45
#define PIN_RESET34 91 /* SOUTH */
#define PIN_RESET35 99 /* NORTH */
#define TLMM_NORTH  0x0f900000ULL

#define GENI_FORCE_DEFAULT    0x020
#define GENI_OUTPUT_CTRL      0x024
#define GENI_CGC_CTRL         0x028
#define GENI_STATUS           0x040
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

#define M_CMD_DONE          (1u << 0)
#define M_CMD_OVERRUN       (1u << 1)
#define M_ILLEGAL_CMD       (1u << 2)
#define M_CMD_FAILURE       (1u << 3)
#define M_CMD_CANCEL        (1u << 4)
#define M_CMD_ABORT         (1u << 5)
#define M_GP_IRQ_1          (1u << 10)
#define M_GP_IRQ_3          (1u << 12)
#define M_GP_IRQ_4          (1u << 13)
#define M_RX_FIFO_WATERMARK (1u << 26)
#define M_RX_FIFO_LAST      (1u << 27)
#define M_TX_FIFO_WATERMARK (1u << 30)
#define M_COMMON_IRQS       (0x7eu | 1u << 22 | 1u << 23 | 1u << 24 | 1u << 25 | 1u << 28 | 1u << 29)
#define S_COMMON_IRQS       (0x3eu | 0x3e00u | 1u << 24 | 1u << 25)
#define M_ERRORS            (M_CMD_OVERRUN | M_ILLEGAL_CMD | M_CMD_FAILURE | M_GP_IRQ_1 | M_GP_IRQ_3 | M_GP_IRQ_4)
#define OP_I2C_WRITE        1u
#define OP_I2C_READ         2u
#define STOP_STRETCH        (1u << 2)
#define SLV_ADDR_SHIFT      9

static volatile UCHAR *Gcc, *Tlmm, *TlmmN, *Se;
static UCHAR Addr; /* Seven-bit address of the selected SE15 amplifier. */
static ULONG TxWm;

static ULONG ReadReg(volatile UCHAR *base, ULONG off) { return READ_REGISTER_ULONG((volatile ULONG *)(base + off)); }

static VOID WriteReg(volatile UCHAR *base, ULONG off, ULONG v)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(base + off), v);
    KeMemoryBarrier();
}

static volatile UCHAR *GccAt(ULONG off) { return Gcc + off; }

static ULONG GccRd(ULONG off) { return READ_REGISTER_ULONG((volatile ULONG *)GccAt(off)); }

static VOID GccWr(ULONG off, ULONG v)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)GccAt(off), v);
    KeMemoryBarrier();
}

static ULONG PinCfgOff(ULONG pin) { return 0x1000u * pin; }

static ULONG ReadSeReg(ULONG off) { return ReadReg(Se, off); }

static VOID WriteSeReg(ULONG off, ULONG v) { WriteReg(Se, off, v); }

static VOID DelayUs(ULONG us) { KeStallExecutionProcessor(us); }

static VOID SleepMs(ULONG ms)
{
    LARGE_INTEGER t;
    t.QuadPart = -(LONGLONG)ms * 10000;
    KeDelayExecutionThread(KernelMode, FALSE, &t);
}

static PUNICODE_STRING ServiceKey;

static VOID SaveValue(PCWSTR name, ULONG v)
{
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, ServiceKey->Buffer, name, REG_DWORD, &v, sizeof(v));
}

static BOOLEAN ClocksOn(VOID)
{
    GccWr(VOTE_REG, GccRd(VOTE_REG) | VOTES);
    for (ULONG t = 0; t < 1000; t++) {
        BOOLEAN on = TRUE;
        for (ULONG c = 0; c < 5; c++) {
            ULONG v = GccRd(Cbcr[c]);
            on &= !(v & (1u << 31)) || (v & (1u << 1)); /* CLK_OFF clear, or under hardware control */
        }
        if (on)
            return TRUE;
        DelayUs(10);
    }
    return FALSE;
}

/* rcg2: a level's rate (only to find the 19.2 MHz one in DFS mode) */
static ULONG RcgRate(ULONG cfg, ULONG m, ULONG nmm)
{
    static const ULONG parent[8] = {19200000, 600000000, 0, 0, 0, 0, 300000000, 0};
    ULONGLONG hz = parent[cfg >> 8 & 7];
    ULONG div = cfg & 0x1f, mode = cfg >> 12 & 3;
    if (div)
        hz = hz * 2 / (div + 1);
    if (mode) {
        ULONG n = (~nmm & 0xffff) + (m & 0xffff);
        if (n)
            hz = hz * (m & 0xffff) / n;
    }
    return (ULONG)hz;
}

static LONG ClockLevel(VOID)
{
    if (GccRd(RCG + 0x14) & 1) {
        for (ULONG l = 0; l < 8; l++)
            if (RcgRate(GccRd(RCG + 0x1c + 4 * l), GccRd(RCG + 0x5c + 4 * l), GccRd(RCG + 0x9c + 4 * l)) == 19200000)
                return (LONG)l;
        return -1;
    }
    GccWr(RCG + 4, (GccRd(RCG + 4) & ~(0x1fu | 7u << 8 | 3u << 12 | 1u << 20)) | 1u);
    GccWr(RCG, GccRd(RCG) | 1);
    for (ULONG t = 0; t < 500 && (GccRd(RCG) & 1); t++)
        DelayUs(2);
    return (GccRd(RCG) & 1) ? -1 : 0;
}

/* One polled FIFO message. 0, 1 NACK, 2 bus error, 3 timeout. */
static ULONG Message(BOOLEAN reading, UCHAR *rx, const UCHAR *tx, ULONG len, BOOLEAN stretch)
{
    ULONG at = 0, seen = 0;
    WriteSeReg(GENI_M_IRQ_CLEAR, 0xffffffff);
    WriteSeReg(reading ? I2C_RX_TRANS_LEN : I2C_TX_TRANS_LEN, len);
    WriteSeReg(GENI_M_CMD0, (reading ? OP_I2C_READ : OP_I2C_WRITE) << 27 | (stretch ? STOP_STRETCH : 0) |
                                (ULONG)Addr << SLV_ADDR_SHIFT);
    if (!reading)
        WriteSeReg(GENI_TX_WATERMARK, 1);
    for (ULONG t = 0; t < 20000; t++) { /* 20000 x 20 us = 400 ms */
        ULONG m = ReadSeReg(GENI_M_IRQ_STATUS), rxs = ReadSeReg(GENI_RX_FIFO_STATUS);
        if (reading && (m & (M_RX_FIFO_WATERMARK | M_RX_FIFO_LAST))) {
            for (ULONG j = 0; j < (rxs & 0x01ffffff) && at < len; j++) {
                ULONG w = ReadSeReg(GENI_RX_FIFO);
                for (ULONG p = 0; p < 4 && at < len; p++, w >>= 8)
                    rx[at++] = (UCHAR)w;
            }
        } else if (!reading && (m & M_TX_FIFO_WATERMARK)) {
            for (ULONG j = 0; j < TxWm && at < len; j++) {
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
        DelayUs(20);
    }
    WriteSeReg(GENI_TX_WATERMARK, 0);
    if (!(seen & M_CMD_DONE)) { /* cancel, then abort */
        WriteSeReg(GENI_M_CMD_CTRL, 1u << 2);
        for (ULONG t = 0; t < 5000 && !(ReadSeReg(GENI_M_IRQ_STATUS) & M_CMD_CANCEL); t++)
            DelayUs(20);
        if (!(ReadSeReg(GENI_M_IRQ_STATUS) & M_CMD_CANCEL)) {
            WriteSeReg(GENI_M_CMD_CTRL, 1u << 1);
            for (ULONG t = 0; t < 5000 && !(ReadSeReg(GENI_M_IRQ_STATUS) & M_CMD_ABORT); t++)
                DelayUs(20);
        }
        WriteSeReg(GENI_M_IRQ_CLEAR, 0xffffffff);
        return 3;
    }
    if (seen & M_ERRORS)
        return (seen & M_ERRORS) == M_GP_IRQ_1 ? 1 : 2;
    return (reading && at != len) ? 2 : 0;
}

static ULONG ReadRegs(UCHAR reg, UCHAR *out, ULONG count)
{
    ULONG e = Message(FALSE, NULL, &reg, 1, TRUE);
    return e ? e : Message(TRUE, out, NULL, count, FALSE);
}

/* ---- the TFA9874s (XNU instantnoodle_speaker.c reset_and_identify): 16-bit registers, MSB first ---- */
static ULONG TfaRead(UCHAR a, UCHAR reg, USHORT *v)
{
    UCHAR b[2] = {0, 0};
    Addr = a;
    ULONG e = ReadRegs(reg, b, 2);
    *v = (USHORT)(b[0] << 8 | b[1]);
    return e;
}

static VOID ResetPin(volatile UCHAR *tile, ULONG pin, BOOLEAN high) /* GPIO function, output, 2 mA, no pull */
{
    WriteReg(tile, PinCfgOff(pin) + 4, high ? 2 : 0);
    WriteReg(tile, PinCfgOff(pin), 1u << 9);
}

/* TFA9874 control registers used by the silent MI2S clock check. */
#define TFA_CONTROL  0x00
#define TFA_CONFIG   0x01
#define TFA_PWDN     (1u << 0)
#define TFA_AMPE     (1u << 3)
#define TFA_MANSCONF (1u << 2)
#define TFA_CLKS     (1u << 7)

/* Mask only the selected bits; require their value to read back. */
static ULONG UpdateControl(UCHAR address, UCHAR reg, USHORT mask, USHORT bits)
{
    USHORT old = 0, value, observed = 0;
    ULONG err = TfaRead(address, reg, &old);
    if (err)
        return err;
    value = (USHORT)((old & ~mask) | (bits & mask));
    if (value != old) {
        UCHAR data[] = {reg, (UCHAR)(value >> 8), (UCHAR)value};
        Addr = address;
        err = Message(FALSE, NULL, data, sizeof(data), FALSE);
        if (err)
            return err;
    }
    err = TfaRead(address, reg, &observed);
    if (err)
        return err;
    return (observed & mask) == (value & mask) ? 0 : 4;
}

/* Run while the AFE, if active, is supplying only silence. Hardware reset
   is asserted by the caller immediately upon return, including error paths. */
static ULONG ProbeClock(UCHAR address, PCWSTR clksName, PCWSTR msName, PCWSTR stateName)
{
    USHORT status = 0, state = 0, control = 0;
    ULONG elapsed = 0;
    ULONG err = UpdateControl(address, TFA_CONTROL, TFA_AMPE | TFA_PWDN, TFA_PWDN);
    if (!err)
        err = UpdateControl(address, TFA_CONFIG, TFA_MANSCONF, TFA_MANSCONF);
    if (!err)
        err = UpdateControl(address, TFA_CONTROL, TFA_AMPE | TFA_PWDN, 0);
    while (!err && elapsed < 50) {
        err = TfaRead(address, 0x11, &status);
        if (err || (status & TFA_CLKS))
            break;
        SleepMs(1);
        elapsed++;
    }
    if (!err)
        err = TfaRead(address, 0x14, &state);
    if (!err)
        err = TfaRead(address, TFA_CONTROL, &control);
    if (!err && (control & TFA_AMPE))
        err = 4;
    ULONG powerDownError = UpdateControl(address, TFA_CONTROL, TFA_AMPE | TFA_PWDN, TFA_PWDN);
    SaveValue(clksName, !!(status & TFA_CLKS));
    SaveValue(msName, elapsed);
    SaveValue(stateName, ((state >> 3) & 0xf) | (!!(control & TFA_AMPE) << 8));
    return err ? err : powerDownError;
}

static VOID Unload(PDRIVER_OBJECT d)
{
    UNREFERENCED_PARAMETER(d);
    if (Se)
        MmUnmapIoSpace((PVOID)Se, 0x4000);
    if (Tlmm)
        MmUnmapIoSpace((PVOID)Tlmm, 0x1000 * (PIN_RESET34 + 1));
    if (TlmmN)
        MmUnmapIoSpace((PVOID)TlmmN, 0x1000 * (PIN_RESET35 + 1));
    if (Gcc)
        MmUnmapIoSpace((PVOID)Gcc, 0x60000);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    ULONG mode = 0, deflt = 0, stage = 0, err = 0;
    RTL_QUERY_REGISTRY_TABLE q[2] = {0};
    PHYSICAL_ADDRESS pa;
    ServiceKey = registry;
    driver->DriverUnload = Unload;
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    q[0].Name = L"Mode";
    q[0].EntryContext = &mode;
    q[0].DefaultType = REG_DWORD | (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT);
    q[0].DefaultData = &deflt;
    q[0].DefaultLength = sizeof(deflt);
    NTSTATUS readMode = RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, registry->Buffer, q, NULL, NULL);
    if (!NT_SUCCESS(readMode))
        return readMode;
    SaveValue(L"Mode", mode);
    if (!mode)
        return STATUS_SUCCESS;
    if (mode > 2)
        return STATUS_INVALID_PARAMETER;
    pa.QuadPart = GCC_PHYS;
    Gcc = MmMapIoSpaceEx(pa, 0x60000, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = TLMM_SOUTH;
    Tlmm = MmMapIoSpaceEx(pa, 0x1000 * (PIN_RESET34 + 1), PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = TLMM_NORTH;
    TlmmN = MmMapIoSpaceEx(pa, 0x1000 * (PIN_RESET35 + 1), PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = SE15_PHYS;
    Se = MmMapIoSpaceEx(pa, 0x4000, PAGE_READWRITE | PAGE_NOCACHE);
    if (!Gcc || !Tlmm || !TlmmN || !Se) {
        err = 1;
        goto done;
    }
    stage = 1;
    SaveValue(L"PinCfgSda", ReadReg(Tlmm, PinCfgOff(PIN_SDA)));
    SaveValue(L"PinCfgScl", ReadReg(Tlmm, PinCfgOff(PIN_SCL)));
    SaveValue(L"PinCfgReset34", ReadReg(Tlmm, PinCfgOff(PIN_RESET34)));
    SaveValue(L"PinIoReset34", ReadReg(Tlmm, PinCfgOff(PIN_RESET34) + 4));
    SaveValue(L"PinCfgReset35", ReadReg(TlmmN, PinCfgOff(PIN_RESET35)));
    SaveValue(L"PinIoReset35", ReadReg(TlmmN, PinCfgOff(PIN_RESET35) + 4));
    SaveValue(L"VoteBefore", GccRd(VOTE_REG));
    SaveValue(L"CbcrSe", GccRd(Cbcr[4]));
    if (!ClocksOn()) {
        err = 2;
        goto done;
    }
    stage = 2;
    ULONG proto = ReadSeReg(GENI_FW_REVISION_RO) >> 8 & 0xff, ifd = ReadSeReg(GENI_IF_DISABLE_RO),
          depth = ReadSeReg(SE_HW_PARAM_0) >> 16 & 0x3f;
    SaveValue(L"Proto", proto);
    SaveValue(L"IfDisable", ifd);
    SaveValue(L"FifoDepth", depth);
    SaveValue(L"GeniStatus", ReadSeReg(GENI_STATUS));
    if (proto != 3 || (ifd & 1) || depth < 2) {
        err = 3;
        goto done;
    }
    stage = 3;
    LONG level = ClockLevel();
    SaveValue(L"ClkLevel", (ULONG)level);
    if (level < 0) {
        err = 4;
        goto done;
    }
    TxWm = depth - 1;
    /* geni_se_init(), packing 8 bits x 4 MSB-first, FIFO mode, qcom_geni_i2c_conf() for 400 kHz */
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
    WriteSeReg(GENI_RX_WATERMARK, TxWm);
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
    WriteSeReg(GENI_DMA_MODE_EN, ReadSeReg(GENI_DMA_MODE_EN) & ~1u);
    WriteSeReg(GENI_CLK_SEL, (ULONG)level);
    WriteSeReg(GENI_SER_M_CLK_CFG, 2u << 4 | 1);
    WriteSeReg(I2C_SCL_COUNTERS, 5u << 20 | 12u << 10 | 24u);
    /* the pins to the engine: function 1 (qup15), pull-up as XNU, 2 mA */
    WriteReg(Tlmm, PinCfgOff(PIN_SDA), 1u << 2 | 3);
    WriteReg(Tlmm, PinCfgOff(PIN_SCL), 1u << 2 | 3);
    stage = 4;

    /* each amplifier: reset pulse (high 5 ms, low 5 ms, as tfa98xx_ext_reset), then revision (0x03) and status (0x10) */
    static const struct {
        UCHAR addr;
        BOOLEAN north;
        ULONG pin;
        PCWSTR rev, st, e;
    } amp[2] = {{0x34, FALSE, PIN_RESET34, L"Rev34", L"Status34", L"Err34"},
                {0x35, TRUE, PIN_RESET35, L"Rev35", L"Status35", L"Err35"}};

    ULONG found = 0;
    for (ULONG i = 0; i < 2; i++) {
        volatile UCHAR *tile = amp[i].north ? TlmmN : Tlmm;
        ResetPin(tile, amp[i].pin, TRUE);
        SleepMs(5);
        ResetPin(tile, amp[i].pin, FALSE);
        SleepMs(5);
        USHORT rev = 0, st = 0;
        ULONG e = TfaRead(amp[i].addr, 0x03, &rev);
        if (!e)
            e = TfaRead(amp[i].addr, 0x10, &st) << 4;
        SaveValue(amp[i].rev, rev);
        SaveValue(amp[i].st, st);
        SaveValue(amp[i].e, e);
        if (!e && (rev & 0xff) == 0x74)
            found++;
    }
    if (mode == 2 && found == 2) {
        static const PCWSTR names[2][3] = {{L"Clks34", L"ClksMs34", L"State34"}, {L"Clks35", L"ClksMs35", L"State35"}};
        for (ULONG i = 0; i < 2; i++) {
            volatile UCHAR *tile = amp[i].north ? TlmmN : Tlmm;
            ResetPin(tile, amp[i].pin, TRUE);
            SleepMs(5);
            ResetPin(tile, amp[i].pin, FALSE);
            SleepMs(5);
            ULONG e = ProbeClock(amp[i].addr, names[i][0], names[i][1], names[i][2]);
            ResetPin(tile, amp[i].pin, TRUE);
            SaveValue(amp[i].e, e);
            if (e) {
                err = 0x20 + i;
                break;
            }
        }
    }
    /* both held in reset again until a configured start (silent) */
    ResetPin(Tlmm, PIN_RESET34, TRUE);
    ResetPin(TlmmN, PIN_RESET35, TRUE);
    SaveValue(L"Found", found);
    stage = found == 2 ? 5 : 4;
    if (found != 2)
        err = 0x10 + found;
done:
    SaveValue(L"Stage", stage);
    SaveValue(L"Err", err);
    return STATUS_SUCCESS;
}
