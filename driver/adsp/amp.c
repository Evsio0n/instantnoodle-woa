/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (instantnoodle_speaker.c, instantnoodle_i2c.c). Modified 2026-12-02 to 2026-12-24; see NOTICE.md and LICENSE-APSL-2.0.txt. */
/*
 * Program the TFA9874 earpiece (0x34) and bottom speaker (0x35) over
 * polled GENI I2C on SE15. Apply register and bitfield entries from
 * C:\op8\adsp\tfa98xx.cnt and its speaker profile. No volume control.
 * Power-down preserves configuration. AmpStop asserts both reset pins when
 * both pin blocks are mapped.
 * See OnePlus tfa_dsp_v6.c, tfa_init_v6.c and tfa_container_v6.c.
 */
#include "op8adsp.h"
#include "amp.h"
#include "sat.h"

#define GCC_PHYS   0x00100000ULL
#define TLMM_SOUTH 0x0f500000ULL
#define TLMM_NORTH 0x0f900000ULL
#define SE15_PHYS  0x00884000ULL
#define VOTE_REG   0x52010u
#define VOTES      (1u << 0 | 1u << 1 | 1u << 2 | 1u << 3 | 1u << 5)
static const ULONG Cbcr[5] = {0x1e004, 0x1e008, 0x23270, 0x23278, 0x1e13c};
#define RCG         0x1e140u
#define PIN_SDA     44
#define PIN_SCL     45
#define PIN_RESET34 91
#define PIN_RESET35 99

#define GENI_FORCE_DEFAULT    0x020
#define GENI_OUTPUT_CTRL      0x024
#define GENI_CGC_CTRL         0x028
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
#define OP_I2C_WRITE          1u
#define OP_I2C_READ           2u
#define STOP_STRETCH          (1u << 2)
#define SLV_ADDR_SHIFT        9

static volatile UCHAR *Gcc, *TlmmS, *TlmmN, *Se;
static UCHAR Addr;
static ULONG TxWm;
static BOOLEAN BusUp, AmpBroken;

static ULONG ReadSeReg(ULONG off) { return ReadReg(Se, off); }

static VOID WriteSeReg(ULONG off, ULONG v) { WriteReg(Se, off, v); }

static VOID DelayUs(ULONG us) { KeStallExecutionProcessor(us); }

static VOID AmpSleep(ULONG ms)
{
    LARGE_INTEGER t;
    t.QuadPart = -(LONGLONG)ms * 10000;
    KeDelayExecutionThread(KernelMode, FALSE, &t);
}

static BOOLEAN SeClocksOn(VOID)
{
    WriteReg(Gcc, VOTE_REG, ReadReg(Gcc, VOTE_REG) | VOTES);
    for (ULONG t = 0; t < 1000; t++) {
        BOOLEAN on = TRUE;
        for (ULONG c = 0; c < 5; c++) {
            ULONG v = ReadReg(Gcc, Cbcr[c]);
            on &= !(v & (1u << 31)) || (v & (1u << 1));
        }
        if (on)
            return TRUE;
        DelayUs(10);
    }
    return FALSE;
}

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

static LONG SeClockLevel(VOID)
{
    if (ReadReg(Gcc, RCG + 0x14) & 1) {
        for (ULONG l = 0; l < 8; l++)
            if (RcgRate(ReadReg(Gcc, RCG + 0x1c + 4 * l), ReadReg(Gcc, RCG + 0x5c + 4 * l),
                        ReadReg(Gcc, RCG + 0x9c + 4 * l)) == 19200000)
                return (LONG)l;
        return -1;
    }
    WriteReg(Gcc, RCG + 4, (ReadReg(Gcc, RCG + 4) & ~(0x1fu | 7u << 8 | 3u << 12 | 1u << 20)) | 1u);
    WriteReg(Gcc, RCG, ReadReg(Gcc, RCG) | 1);
    for (ULONG t = 0; t < 500 && (ReadReg(Gcc, RCG) & 1); t++)
        DelayUs(2);
    return (ReadReg(Gcc, RCG) & 1) ? -1 : 0;
}

static ULONG Message(BOOLEAN reading, UCHAR *rx, const UCHAR *tx, ULONG len, BOOLEAN stretch)
{
    ULONG at = 0, seen = 0;
    WriteSeReg(GENI_M_IRQ_CLEAR, 0xffffffff);
    WriteSeReg(reading ? I2C_RX_TRANS_LEN : I2C_TX_TRANS_LEN, len);
    WriteSeReg(GENI_M_CMD0, (reading ? OP_I2C_READ : OP_I2C_WRITE) << 27 | (stretch ? STOP_STRETCH : 0) |
                                (ULONG)Addr << SLV_ADDR_SHIFT);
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
    if (!(seen & M_CMD_DONE)) {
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

static VOID ResetPin(volatile UCHAR *tile, ULONG pin, BOOLEAN high) /* GPIO function, output, 2 mA, no pull */
{
    WriteReg(tile, 0x1000u * pin + 4, high ? 2 : 0);
    WriteReg(tile, 0x1000u * pin, 1u << 9);
}

static VOID AmpHold(PCSTR why)
{
    if (!TlmmS || !TlmmN)
        return;
    ResetPin(TlmmS, PIN_RESET34, TRUE);
    ResetPin(TlmmN, PIN_RESET35, TRUE);
    LogPrint("[%6lu ms] amp: both held in reset (%s)\n", ElapsedMs(), why);
}

static BOOLEAN AmpBus(VOID)
{
    if (BusUp)
        return TRUE;
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = GCC_PHYS;
    Gcc = MmMapIoSpaceEx(pa, 0x60000, PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = TLMM_SOUTH;
    TlmmS = MmMapIoSpaceEx(pa, 0x1000 * (PIN_RESET34 + 1), PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = TLMM_NORTH;
    TlmmN = MmMapIoSpaceEx(pa, 0x1000 * (PIN_RESET35 + 1), PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = SE15_PHYS;
    Se = MmMapIoSpaceEx(pa, 0x4000, PAGE_READWRITE | PAGE_NOCACHE);
    if (!Gcc || !TlmmS || !TlmmN || !Se) {
        LogPrint("amp: mapping failed\n");
        return FALSE;
    }
    if (!SeClocksOn()) {
        LogPrint("amp: SE15 clocks do not come on\n");
        return FALSE;
    }
    ULONG proto = ReadSeReg(GENI_FW_REVISION_RO) >> 8 & 0xff, ifd = ReadSeReg(GENI_IF_DISABLE_RO),
          depth = ReadSeReg(SE_HW_PARAM_0) >> 16 & 0x3f;
    LONG level = SeClockLevel();
    if (proto != 3 || (ifd & 1) || depth < 2 || level < 0) {
        LogPrint("amp: SE15 proto %lu ifd %#lx depth %lu level %ld\n", proto, ifd, depth, level);
        return FALSE;
    }
    TxWm = depth - 1;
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
    WriteReg(TlmmS, 0x1000u * PIN_SDA, 1u << 2 | 3);
    WriteReg(TlmmS, 0x1000u * PIN_SCL, 1u << 2 | 3);
    BusUp = TRUE;
    return TRUE;
}

/* ---- registers and NXP bit fields ([15:8] register, [7:4] lowest bit, [3:0] width - 1) ---- */
#define BF_PWDN        0x0000
#define BF_I2CR        0x0010
#define BF_AMPE        0x0030
#define BF_MANSCONF    0x0120
#define BF_AUDFS       0x0203
#define BF_FRACTDEL    0x0255
#define BF_CLKS        0x1170
#define BF_MANSTATE    0x1433
#define BF_RST         0x9000
#define REG_REV        0x03
#define REG_KEY_HIDDEN 0x0f
#define REG_KEY1       0xa0
#define REG_KEY2       0xa1
#define REG_KEY1_XOR   0xfb

static BOOLEAN TfaGet(UCHAR a, UCHAR reg, USHORT *v)
{
    UCHAR b[2] = {0};
    Addr = a;
    ULONG e = Message(FALSE, NULL, &reg, 1, TRUE);
    if (!e)
        e = Message(TRUE, b, NULL, 2, FALSE);
    *v = (USHORT)(b[0] << 8 | b[1]);
    if (e)
        LogPrint("amp %#x: register %#04x: read error %lu\n", a, reg, e);
    return e == 0;
}

static BOOLEAN Readable(UCHAR reg)
{
    return reg != REG_KEY_HIDDEN && reg != REG_KEY1 && reg != REG_KEY2 && reg != (BF_RST >> 8);
}

static BOOLEAN TfaPut(UCHAR a, UCHAR reg, USHORT v, BOOLEAN check)
{
    UCHAR b[3] = {reg, (UCHAR)(v >> 8), (UCHAR)v};
    Addr = a;
    ULONG e = Message(FALSE, NULL, b, 3, FALSE);
    if (e) {
        LogPrint("amp %#x: register %#04x = %#06x: write error %lu\n", a, reg, v, e);
        return FALSE;
    }
    if (check) {
        USHORT back = 0;
        if (!TfaGet(a, reg, &back) || back != v) {
            LogPrint("amp %#x: register %#04x = %#06x reads back %#06x\n", a, reg, v, back);
            return FALSE;
        }
    }
    return TRUE;
}

static USHORT FieldMask(USHORT f) { return (USHORT)(((1u << ((f & 15) + 1)) - 1) << (f >> 4 & 15)); }

static BOOLEAN FieldGet(UCHAR a, USHORT f, USHORT *v)
{
    USHORT r = 0;
    if (!TfaGet(a, (UCHAR)(f >> 8), &r))
        return FALSE;
    *v = (USHORT)((r & FieldMask(f)) >> (f >> 4 & 15));
    return TRUE;
}

static BOOLEAN FieldSet(UCHAR a, USHORT f, USHORT v)
{
    UCHAR reg = (UCHAR)(f >> 8);
    USHORT old = 0, m = FieldMask(f);
    if (!TfaGet(a, reg, &old))
        return FALSE;
    USHORT n = (USHORT)((old & ~m) | ((v << (f >> 4 & 15)) & m));
    return n == old || TfaPut(a, reg, n, Readable(reg));
}

static BOOLEAN SetMasked(UCHAR a, UCHAR reg, USHORT v, USHORT m)
{
    USHORT old = 0;
    if (!TfaGet(a, reg, &old))
        return FALSE;
    return TfaPut(a, reg, (USHORT)((old & ~m) | (v & m)), Readable(reg));
}

/* ---- the container C:\op8\adsp\tfa98xx.cnt (the phone's own /vendor/firmware/tfa98xx.cnt) ---- */
#define DSC_PROFILE     1
#define DSC_REGISTER    2
#define DSC_FILE        4
#define DSC_PATCH       5
#define DSC_BITFIELD    16
#define DSC_DEFAULT     17
#define DSC_NO_INIT     24
#define CONTAINER_INDEX 46
static UCHAR *Cnt;
static ULONG CntSize;

static ULONG ReadLe32(ULONG at)
{
    return (ULONG)Cnt[at] | (ULONG)Cnt[at + 1] << 8 | (ULONG)Cnt[at + 2] << 16 | (ULONG)Cnt[at + 3] << 24;
}

static USHORT ReadLe16(ULONG at) { return (USHORT)(Cnt[at] | Cnt[at + 1] << 8); }

static BOOLEAN ContainerValid(VOID)
{
    if (CntSize < CONTAINER_INDEX || CntSize > 65536 || Cnt[0] != 'P' || Cnt[1] != 'M' ||
        ReadLe32(6) < CONTAINER_INDEX || ReadLe32(6) > CntSize) {
        LogPrint("amp: not an NXP container\n");
        return FALSE;
    }
    CntSize = ReadLe32(6); /* Keep descriptors inside the checked container. */
    /* tfaContCrcCheckContainer_v6: ~crc32_le(~0u, &CRC + 4 bytes, size - 14). */
    ULONG crc = ~0u;
    for (ULONG i = 14; i < CntSize; i++) {
        crc ^= Cnt[i];
        for (ULONG bit = 0; bit < 8; bit++)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
    }
    if (~crc != ReadLe32(10)) {
        LogPrint("amp: container CRC mismatch (stored %#lx, computed %#lx)\n", ReadLe32(10), ~crc);
        return FALSE;
    }
    return TRUE;
}

static BOOLEAN ReadDescriptor(ULONG at, ULONG *offset, UCHAR *type)
{
    if (at + 4 > CntSize)
        return FALSE;
    *offset = ReadLe32(at) & 0xffffff;
    *type = (UCHAR)(ReadLe32(at) >> 24);
    return *offset < CntSize;
}

static BOOLEAN DeviceList(UCHAR address, ULONG *list, ULONG *length)
{
    USHORT devices = ReadLe16(40);
    for (ULONG d = 0; d < devices; d++) {
        ULONG off;
        UCHAR type;
        if (!ReadDescriptor(CONTAINER_INDEX + 4 * d, &off, &type) || type != 0 || off + 12 > CntSize)
            return FALSE;
        if (Cnt[off + 1] == 0 && Cnt[off + 2] == address) {
            *list = off;
            *length = Cnt[off];
            return off + 12 + 4 * *length <= CntSize;
        }
    }
    LogPrint("amp: the container has no device %#x\n", address);
    return FALSE;
}

static BOOLEAN WriteItem(UCHAR a, ULONG off, UCHAR type, BOOLEAN *was)
{
    *was = TRUE;
    if (type == DSC_REGISTER && off + 5 <= CntSize)
        return SetMasked(a, Cnt[off], ReadLe16(off + 1), ReadLe16(off + 3));
    if (type == DSC_BITFIELD && off + 4 <= CntSize)
        return FieldSet(a, ReadLe16(off + 2), ReadLe16(off));
    /* Ignore descriptors without a complete register or bitfield entry. */
    *was = FALSE;
    return TRUE;
}

static BOOLEAN WriteContainer(UCHAR a, ULONG list, ULONG length)
{
    static const CHAR want[] = "speaker";
    ULONG written = 0, off;
    UCHAR type;
    BOOLEAN was, inDevice = TRUE;
    for (ULONG i = 0; i < length; i++) {
        if (!ReadDescriptor(list + 12 + 4 * i, &off, &type))
            return FALSE;
        if (type == DSC_PATCH || type == DSC_FILE || type == DSC_PROFILE)
            inDevice = FALSE;
        if (inDevice) {
            if (!WriteItem(a, off, type, &was))
                return FALSE;
            written += was;
            continue;
        }
        if (type != DSC_PROFILE || off + 8 > CntSize)
            continue;
        ULONG items = Cnt[off], noff;
        UCHAR ntype;
        if (!ReadDescriptor(off + 4, &noff, &ntype))
            continue;
        BOOLEAN same = TRUE;
        for (ULONG k = 0; k < sizeof(want); k++)
            if (noff + k >= CntSize || Cnt[noff + k] != (UCHAR)want[k]) {
                same = FALSE;
                break;
            }
        if (!same)
            continue;
        if (!items || off + 8 + 4 * (items - 1) > CntSize)
            return FALSE;
        ULONG pw = 0;
        for (ULONG k = 0; k + 1 < items; k++) {
            ULONG io;
            UCHAR it;
            if (!ReadDescriptor(off + 8 + 4 * k, &io, &it))
                return FALSE;
            if (it == DSC_DEFAULT)
                break;
            if (!WriteItem(a, io, it, &was))
                return FALSE;
            pw += was;
        }
        LogPrint("amp %#x: %lu device items and %lu items of the profile \"speaker\" written\n", a, written, pw);
        return TRUE;
    }
    LogPrint("amp %#x: no profile \"speaker\"\n", a);
    return FALSE;
}

static const struct {
    USHORT rev;
    UCHAR count;

    struct {
        UCHAR reg;
        USHORT value;
    } w[16];
} Optimal[] = {
    {0x0a74,
     16,
     {{0x02, 0x22a8},
      {0x51, 0x0020},
      {0x52, 0x57dc},
      {0x58, 0x16a4},
      {0x61, 0x0110},
      {0x66, 0x0701},
      {0x6f, 0x00a3},
      {0x70, 0x07f8},
      {0x73, 0x0007},
      {0x74, 0x5068},
      {0x75, 0x0d28},
      {0x83, 0x0594},
      {0x84, 0x0001},
      {0x85, 0x0001},
      {0x88, 0x0000},
      {0xc4, 0x2001}}},
    {0x0b74,
     16,
     {{0x02, 0x22a8},
      {0x51, 0x0020},
      {0x52, 0x57dc},
      {0x58, 0x16a4},
      {0x61, 0x0110},
      {0x66, 0x0701},
      {0x6f, 0x00a3},
      {0x70, 0x07f8},
      {0x73, 0x0047},
      {0x74, 0x5068},
      {0x75, 0x0d28},
      {0x83, 0x0595},
      {0x84, 0x0001},
      {0x85, 0x0001},
      {0x88, 0x0000},
      {0xc4, 0x2001}}},
    {0x0c74,
     13,
     {{0x02, 0x22c8},
      {0x52, 0x57dc},
      {0x53, 0x003e},
      {0x56, 0x0400},
      {0x61, 0x0110},
      {0x6f, 0x00a5},
      {0x70, 0x07f8},
      {0x73, 0x0047},
      {0x74, 0x5098},
      {0x75, 0x8d28},
      {0x80, 0x0000},
      {0x83, 0x0799},
      {0x84, 0x0081}}},
};

static const struct {
    UCHAR addr;
    BOOLEAN north;
    ULONG pin;
    PCSTR where;
} Amps[2] = {{0x34, FALSE, PIN_RESET34, "0x34 earpiece (left)"}, {0x35, TRUE, PIN_RESET35, "0x35 bottom (right)"}};

static BOOLEAN AmpPrepared[2], AmpStarted[2];

/* Routes: the amplifier at 0x34 drives the earpiece. Android's "handset" path is that chip alone with the container's
   profile "receiver", against both chips with "speaker" for everything else. The two profiles set the same few bit
   fields to opposite values (the boost converter off and another gain for the earpiece); they are written with the chip
   in powerdown, as NXP's driver changes a profile. The fields of both are remembered at the set-up; AmpStart() writes the
   wanted ones while both chips are down, and leaves 0x35 down for the earpiece. A write that fails holds both in reset.
   Hands-free is a call on both speakers: a call's sound does not pass the guard (the DSP mixes it in after it), so both
   chips get the earpiece profile's fields; 0x35 only those its own "speaker" profile also sets, which put it back. */
#define FIELDS_CHIP1   2u /* (a slot of RouteFields: 0x35's own "speaker" profile) */
#define PROFILE_FIELDS 8u
#define BF_DCA         0x0040 /* the boost converter */
#define BF_TDMSPKG     0x6163 /* the gain */

static struct {
    USHORT field, value;
} RouteFields[3][PROFILE_FIELDS];

static ULONG RouteCount[3], AmpRouteNow = ROUTE_BOTH, AmpRouteWanted = ROUTE_BOTH;
static BOOLEAN AmpLow[2]; /* the chip has the earpiece profile's fields now */

static BOOLEAN RememberProfile(ULONG list, ULONG length, PCSTR want, ULONG route)
{
    ULONG off;
    UCHAR type;
    RouteCount[route] = 0;
    for (ULONG i = 0; i < length; i++) {
        if (!ReadDescriptor(list + 12 + 4 * i, &off, &type) || type != DSC_PROFILE || off + 8 > CntSize)
            continue;
        ULONG items = Cnt[off], noff;
        UCHAR ntype;
        BOOLEAN same = TRUE;
        if (!ReadDescriptor(off + 4, &noff, &ntype))
            continue;
        for (ULONG k = 0; same; k++) {
            if (noff + k >= CntSize || Cnt[noff + k] != (UCHAR)want[k])
                same = FALSE;
            else if (!want[k])
                break;
        }
        if (!same)
            continue;
        if (!items || off + 8 + 4 * (items - 1) > CntSize)
            return FALSE;
        for (ULONG k = 0; k + 1 < items; k++) {
            ULONG io;
            UCHAR it;
            if (!ReadDescriptor(off + 8 + 4 * k, &io, &it) || it == DSC_DEFAULT)
                break;
            if (it != DSC_BITFIELD || io + 4 > CntSize || RouteCount[route] == PROFILE_FIELDS) {
                RouteCount[route] = 0;
                return FALSE;
            }
            RouteFields[route][RouteCount[route]].field = ReadLe16(io + 2);
            RouteFields[route][RouteCount[route]].value = ReadLe16(io);
            RouteCount[route]++;
        }
        return RouteCount[route] != 0;
    }
    return FALSE;
}

static BOOLEAN PrepareOne(ULONG i)
{
    UCHAR a = Amps[i].addr;
    ULONG list = 0, length = 0, off;
    UCHAR type;
    BOOLEAN init = TRUE;
    USHORT rev = 0, audfs = 0, fractdel = 0, v = 0, state = 0;
    if (!DeviceList(a, &list, &length))
        return FALSE;
    for (ULONG k = 0; k < length; k++)
        if (ReadDescriptor(list + 12 + 4 * k, &off, &type) && type == DSC_NO_INIT)
            init = FALSE;
    volatile UCHAR *tile = Amps[i].north ? TlmmN : TlmmS;
    ResetPin(tile, Amps[i].pin, TRUE);
    AmpSleep(5);
    ResetPin(tile, Amps[i].pin, FALSE);
    AmpSleep(5);
    if (!TfaGet(a, REG_REV, &rev) || (rev & 0xff) != 0x74) {
        LogPrint("amp %s: revision %#x, not a TFA9874\n", Amps[i].where, rev);
        return FALSE;
    }
    if (!FieldGet(a, BF_AUDFS, &audfs) || !FieldGet(a, BF_FRACTDEL, &fractdel))
        return FALSE;
    if (init) {
        if (!TfaPut(a, BF_I2CR >> 8, 1u << (BF_I2CR >> 4 & 15), FALSE) || !FieldSet(a, BF_RST, 1) ||
            !TfaPut(a, REG_KEY_HIDDEN, 0x5a6b, FALSE) || !TfaGet(a, REG_KEY1_XOR, &v) ||
            !TfaPut(a, REG_KEY1, (USHORT)(v ^ 0x005a), FALSE) || !TfaPut(a, REG_KEY_HIDDEN, 0x5a6b, FALSE) ||
            !TfaPut(a, REG_KEY2, 0x005a, FALSE) || !TfaPut(a, REG_KEY_HIDDEN, 0, FALSE))
            return FALSE;
        ULONG r = 0;
        for (; r < sizeof(Optimal) / sizeof(Optimal[0]) && Optimal[r].rev != rev; r++) {
        }
        if (r == sizeof(Optimal) / sizeof(Optimal[0]))
            LogPrint("amp %s: no optimal settings for revision %#x\n", Amps[i].where, rev);
        for (ULONG w = 0; r < sizeof(Optimal) / sizeof(Optimal[0]) && w < Optimal[r].count; w++)
            if (!TfaPut(a, Optimal[r].w[w].reg, Optimal[r].w[w].value, TRUE))
                return FALSE;
        if (!FieldSet(a, BF_AUDFS, audfs) || !FieldSet(a, BF_FRACTDEL, fractdel))
            return FALSE;
    }
    if (!WriteContainer(a, list, length))
        return FALSE;
    AmpLow[i] = FALSE;
    if (i == 1 && VoiceArmed && !RememberProfile(list, length, "speaker", FIELDS_CHIP1))
        RouteCount[FIELDS_CHIP1] = 0;
    if (i == 0) {
        AmpRouteNow = ROUTE_BOTH;
        if (VoiceArmed && (!RememberProfile(list, length, "speaker", ROUTE_BOTH) ||
                           !RememberProfile(list, length, "receiver", ROUTE_EARPIECE))) {
            LogPrint("amp %s: no profiles to change its route with: it stays on the speakers\n", Amps[i].where);
            RouteCount[ROUTE_EARPIECE] = 0;
        }
    }
    if (!FieldGet(a, BF_PWDN, &v) || !FieldGet(a, BF_MANSTATE, &state) || v != 1 || state != 0) {
        LogPrint("amp %s: PWDN %u state %u after the set-up\n", Amps[i].where, v, state);
        return FALSE;
    }
    FieldGet(a, BF_AUDFS, &audfs);
    LogPrint("[%6lu ms] amp %s: revision %#x set up from the container, powered down, AUDFS %u\n", ElapsedMs(),
             Amps[i].where, rev, audfs);
    return TRUE;
}

/* 0x35 can be given the earpiece's boost and gain, and its own back */
BOOLEAN HandsfreeCan(VOID)
{
    BOOLEAN dca = FALSE, gain = FALSE;
    for (ULONG i = 0; i < RouteCount[ROUTE_EARPIECE]; i++)
        for (ULONG k = 0; k < RouteCount[FIELDS_CHIP1]; k++)
            if (RouteFields[ROUTE_EARPIECE][i].field == RouteFields[FIELDS_CHIP1][k].field) {
                if (RouteFields[ROUTE_EARPIECE][i].field == BF_DCA)
                    dca = TRUE;
                if (RouteFields[ROUTE_EARPIECE][i].field == BF_TDMSPKG)
                    gain = TRUE;
            }
    return dca && gain && RouteCount[ROUTE_BOTH] != 0;
}

BOOLEAN AmpPrepare(VOID)
{
    if (AmpBroken)
        return FALSE;
    if (AmpPrepared[0] && AmpPrepared[1])
        return TRUE; /* set up once; power-down keeps the registers */
    if (!AmpBus()) {
        AmpBroken = TRUE;
        return FALSE;
    }
    if (!Cnt) {
        BLOB b;
        if (!ReadAll(L"\\??\\C:\\op8\\adsp\\tfa98xx.cnt", &b)) {
            LogPrint("amp: C:\\op8\\adsp\\tfa98xx.cnt not readable\n");
            return FALSE;
        }
        Cnt = b.data;
        CntSize = b.size;
        if (!ContainerValid()) {
            ExFreePool(Cnt);
            Cnt = NULL;
            CntSize = 0;
            return FALSE;
        }
    }
    for (ULONG i = 0; i < 2; i++) {
        AmpPrepared[i] = PrepareOne(i);
        if (!AmpPrepared[i]) {
            AmpHold("set-up failed");
            AmpBroken = TRUE;
            return FALSE;
        }
    }
    if (VoiceArmed)
        LogPrint("amp: hands-free %s (0x35's own profile sets %lu fields)\n",
                 HandsfreeCan() ? "can be had" : "cannot be had", RouteCount[FIELDS_CHIP1]);
    return TRUE;
}

static BOOLEAN Reach(UCHAR a, USHORT want, ULONG ms, USHORT *state)
{
    for (ULONG waited = 0;; waited += 2) {
        if (!FieldGet(a, BF_MANSTATE, state))
            return FALSE;
        if (*state == want || waited >= ms)
            return *state == want;
        AmpSleep(2);
    }
}

/* the fields of one remembered profile to one chip; `only`: just those that this other profile sets too (~0: all) */
static BOOLEAN FieldsWrite(ULONG chip, ULONG slot, ULONG only)
{
    for (ULONG i = 0; i < RouteCount[slot]; i++) {
        BOOLEAN in = only == ~0u;
        for (ULONG k = 0; !in && k < RouteCount[only]; k++)
            in = RouteFields[only][k].field == RouteFields[slot][i].field;
        if (in && !FieldSet(Amps[chip].addr, RouteFields[slot][i].field, RouteFields[slot][i].value))
            return FALSE;
    }
    return TRUE;
}

/* Only with both powered down. FALSE: the route is as it was (no such profile), or both are held in reset. */
static BOOLEAN AmpRoute(ULONG route)
{
    BOOLEAN low0 = route != ROUTE_BOTH, low1 = route == ROUTE_HANDSFREE;
    if (AmpBroken || !AmpPrepared[0] || !AmpPrepared[1] || AmpStarted[0] || AmpStarted[1] || route > ROUTE_HANDSFREE)
        return FALSE;
    if (route == AmpRouteNow)
        return TRUE;
    if (!RouteCount[ROUTE_BOTH] || !RouteCount[ROUTE_EARPIECE]) {
        LogPrint("amp: no profile for the route %lu: it stays as it is\n", route);
        return FALSE;
    }
    if (low1 && !HandsfreeCan()) {
        LogPrint("amp: 0x35's profile does not set the boost and the gain: no hands-free, the route stays as it is\n");
        return FALSE;
    }
    if (low0 != AmpLow[0]) {
        if (!FieldsWrite(0, low0 ? ROUTE_EARPIECE : ROUTE_BOTH, ~0u))
            goto bad;
        AmpLow[0] = low0;
    }
    if (low1 != AmpLow[1]) {
        if (!(low1 ? FieldsWrite(1, ROUTE_EARPIECE, FIELDS_CHIP1) : FieldsWrite(1, FIELDS_CHIP1, ~0u)))
            goto bad;
        AmpLow[1] = low1;
    }
    AmpRouteNow = route;
    LogPrint("[%6lu ms] amp: the route is now %s\n", ElapsedMs(),
             route == ROUTE_EARPIECE    ? "the earpiece (0x34 alone, profile \"receiver\")"
             : route == ROUTE_HANDSFREE ? "hands-free (both chips with the earpiece profile's boost and gain)"
                                        : "both speakers (profile \"speaker\")");
    return TRUE;
bad:
    AmpHold("a route's field could not be written");
    AmpBroken = TRUE;
    AmpPrepared[0] = AmpPrepared[1] = FALSE;
    return FALSE;
}

BOOLEAN AmpStart(VOID)
{
    if (!AmpStarted[0] && !AmpStarted[1] && AmpRouteWanted != AmpRouteNow)
        AmpRoute(AmpRouteWanted);
    for (ULONG i = 0; i < 2; i++) {
        UCHAR a = Amps[i].addr;
        USHORT clks = 0, state = 0;
        ULONG t = 0;
        if (AmpBroken || !AmpPrepared[i])
            return FALSE;
        if (AmpStarted[i] || (i == 1 && AmpRouteNow == ROUTE_EARPIECE))
            continue;
        if (!FieldSet(a, BF_MANSCONF, 1) || !FieldSet(a, BF_PWDN, 0))
            goto bad;
        for (; t < 50 && FieldGet(a, BF_CLKS, &clks) && !clks; t++)
            AmpSleep(1);
        if (!clks) {
            LogPrint("amp %s: no stable clocks\n", Amps[i].where);
            goto bad;
        }
        if (!FieldSet(a, BF_AMPE, 1))
            goto bad;
        AmpStarted[i] = TRUE;
        if (!Reach(a, 9, 200, &state)) {
            LogPrint("amp %s: state %u, not operating, 200 ms after AMPE\n", Amps[i].where, state);
            goto bad;
        }
        LogPrint("[%6lu ms] amp %s: OPERATING (state 9), clocks after %lu ms\n", ElapsedMs(), Amps[i].where, t);
        continue;
bad:
        AmpHold("start failed");
        AmpBroken = TRUE;
        AmpStarted[0] = AmpStarted[1] = FALSE;
        return FALSE;
    }
    return TRUE;
}

/* powerdown only (PWDN 1, AMPE 0, state 0): the set-up stays, the next start needs no container */
VOID AmpPowerDown(VOID)
{
    for (ULONG i = 0; i < 2; i++) {
        UCHAR a = Amps[i].addr;
        USHORT state = 0;
        if (!AmpStarted[i] || AmpBroken)
            continue;
        AmpStarted[i] = FALSE;
        if (!FieldSet(a, BF_PWDN, 1) || !FieldSet(a, BF_AMPE, 0) || !Reach(a, 0, 200, &state)) {
            LogPrint("amp %s: did not power down (state %u)\n", Amps[i].where, state);
            AmpHold("power-down failed");
            AmpBroken = TRUE;
            AmpPrepared[0] = AmpPrepared[1] = FALSE;
            return;
        }
    }
    LogPrint("[%6lu ms] amp: both powered down (kept set up)\n", ElapsedMs());
}

VOID AmpStop(VOID)
{
    for (ULONG i = 0; i < 2; i++) {
        UCHAR a = Amps[i].addr;
        USHORT state = 0;
        if (!AmpStarted[i] || AmpBroken)
            continue;
        AmpStarted[i] = FALSE;
        if (!FieldSet(a, BF_PWDN, 1) || !FieldSet(a, BF_AMPE, 0) || !Reach(a, 0, 200, &state))
            LogPrint("amp %s: did not power down (state %u)\n", Amps[i].where, state);
        else
            LogPrint("[%6lu ms] amp %s: powered down\n", ElapsedMs(), Amps[i].where);
    }
    AmpHold("after use");
    AmpPrepared[0] = AmpPrepared[1] = FALSE;
}

VOID AmpWant(ULONG route) { AmpRouteWanted = route; }

VOID AmpSwitch(ULONG route)
{
    AmpRouteWanted = route;
    if (AmpRouteNow == route)
        return;
    AmpPowerDown();
    AmpStart();
}

BOOLEAN AmpRouteIs(ULONG route)
{
    return AmpRouteNow == route && AmpStarted[0] && AmpStarted[1] == (route != ROUTE_EARPIECE);
}
