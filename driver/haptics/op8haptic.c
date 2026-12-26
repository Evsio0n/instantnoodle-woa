// SPDX-License-Identifier: MIT
/* IN2010 board bring-up driver. See README.md for resource ownership and scope. */
#include <ntddk.h>

#define GCC_PHYS   0x00100000ULL
#define TLMM_SOUTH 0x0f500000ULL
#define SE11_PHYS  0x00a8c000ULL
#define VOTE_REG   0x52008u
#define VOTES      (1u << 18 | 1u << 19 | 1u << 20 | 1u << 21 | 1u << 25)
static const ULONG Cbcr[5] = {0x18004, 0x18008, 0x23138, 0x23140, 0x1839c};
#define RCG        0x183a0u
#define PIN_SDA    60
#define PIN_SCL    61
#define PIN_RESET  72
#define AW_ADDRESS 0x5a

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

static volatile UCHAR *Gcc, *Tlmm,
    *Se; /* GCC 0x100000..+0x60000 (vote register at +0x52008); TLMM SOUTH pins 0..72; SE11 */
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
                                (ULONG)AW_ADDRESS << SLV_ADDR_SHIFT);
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

/* ---- stage 2: the AW8697 itself (XNU hk_haptic.c configure_aw8697/load_waveforms/a7_start/a7_stop; OnePlus aw8697.c) */
static ULONG WriteRegs(UCHAR reg, const UCHAR *v, ULONG n)
{
    UCHAR buf[1 + 64];
    if (n > 64)
        return 2;
    buf[0] = reg;
    for (ULONG i = 0; i < n; i++)
        buf[1 + i] = v[i];
    return Message(FALSE, NULL, buf, n + 1, FALSE);
}

static ULONG LastErr, LastReg;

static BOOLEAN ReadChipReg(UCHAR r, UCHAR *v)
{
    ULONG e = ReadRegs(r, v, 1);
    if (e) {
        LastErr = e;
        LastReg = r;
    }
    return !e;
}

static BOOLEAN WriteChipReg(UCHAR r, UCHAR v)
{
    ULONG e = WriteRegs(r, &v, 1);
    if (e) {
        LastErr = e;
        LastReg = r;
    }
    return !e;
}

static BOOLEAN PutR(UCHAR r, UCHAR v) /* written and read back */
{
    UCHAR b = 0;
    if (!WriteChipReg(r, v) || !ReadChipReg(r, &b))
        return FALSE;
    if (b != v) {
        LastErr = 0x100 | b;
        LastReg = r;
        return FALSE;
    }
    return TRUE;
}

static BOOLEAN PutBits(UCHAR r, UCHAR mask, UCHAR v)
{
    UCHAR b = 0;
    return ReadChipReg(r, &b) && PutR(r, (UCHAR)((b & ~mask) | (v & mask)));
}

#define A7_SYSINT     0x02
#define A7_SYSINTM    0x03
#define A7_SYSCTRL    0x04
#define A7_GO         0x05
#define A7_WAVSEQ1    0x07
#define A7_WAVSEQ2    0x08
#define A7_WAVLOOP1   0x0f
#define A7_BASE_ADDRH 0x21
#define A7_FIFO_AEH   0x23
#define A7_PWMPRC     0x2d
#define A7_PWMDBG     0x2e
#define A7_BSTCFG     0x34
#define A7_ANADBG     0x35
#define A7_DATDBG     0x39
#define A7_BSTDBG4    0x3a
#define A7_PRLVL      0x3e
#define A7_RAMADDRH   0x40
#define A7_RAMDATA    0x42
#define A7_GLB_STATE  0x46
#define A7_BST_AUTO   0x47
#define A7_TRIM_LRA   0x5b
#define A7_DETCTRL    0x5f
#define A7_ADCTEST    0x66
#define A7_GAIN       0x80
static ULONG StatesSeen;

static BOOLEAN WaitStandby(ULONG ms)
{
    StatesSeen = 0;
    for (ULONG w = 0; w <= ms; w += 2) {
        UCHAR st = 0xff;
        if (!ReadChipReg(A7_GLB_STATE, &st))
            return FALSE;
        StatesSeen |= 1u << (st & 0x0f);
        if ((st & 0x0f) == 0)
            return TRUE;
        SleepMs(2);
    }
    return FALSE;
}

static BOOLEAN A7Sleep(VOID) { return PutBits(A7_SYSINTM, 0x20, 0x20) && PutBits(A7_SYSCTRL, 0x01, 0x01); }

static BOOLEAN Configure(UCHAR trim)
{
    UCHAR stale = 0, det = 1;
    if (!ReadChipReg(A7_SYSINT, &stale))
        return FALSE;
    SaveValue(L"FlagsBefore", stale);
    if (!PutBits(A7_BSTDBG4, 0x3e, 0x11 << 1) || !PutR(A7_DATDBG, A7_GAIN) || !A7Sleep() ||
        !PutBits(A7_PWMDBG, 0x60, 0x40) || !PutR(0x31, 0x30) || !PutR(0x32, 0xeb) || !PutR(0x33, 0xd4) ||
        !PutR(0x4d, 0x12) || !PutR(0x5d, 0x68) || !PutBits(A7_ANADBG, 0x0f, 0x0f) || !PutBits(A7_BSTCFG, 0x07, 0x07) ||
        !PutBits(A7_DETCTRL, 0x20, 0x20) || !PutBits(A7_PWMPRC, 0x80, 0x00) || !PutBits(A7_PRLVL, 0x80, 0x00) ||
        !PutBits(A7_BST_AUTO, 0x04, 0x00))
        return FALSE;
    if (!PutR(A7_TRIM_LRA, trim))
        return FALSE;
    if (!PutBits(A7_SYSCTRL, 0x20, 0x20) || !ReadChipReg(A7_DETCTRL, &det) ||
        !WriteChipReg(A7_DETCTRL, (UCHAR)(det | 0x01)))
        return FALSE;
    for (ULONG i = 0; i < 2000 && (det & 0x01); i++)
        if (!ReadChipReg(A7_DETCTRL, &det))
            return FALSE;
    SaveValue(L"OffsetCalDone", !(det & 0x01));
    if (det & 1)
        return FALSE;
    return PutBits(A7_SYSCTRL, 0x20, 0x00) && PutBits(A7_ADCTEST, 0x40, 0x40) && PutR(A7_WAVSEQ2, 0x00);
}

static UCHAR Wave[8192];
static ULONG WaveLen;

static BOOLEAN ReadWaveFile(VOID)
{
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;
    RtlInitUnicodeString(&name, L"\\SystemRoot\\System32\\drivers\\aw8697_haptic_170.bin");
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                                 FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0)))
        return FALSE;
    NTSTATUS st = ZwReadFile(h, NULL, NULL, NULL, &io, Wave, sizeof(Wave), NULL, NULL);
    ZwClose(h);
    if (!NT_SUCCESS(st))
        return FALSE;
    WaveLen = (ULONG)io.Information;
    return WaveLen == 6122 && Wave[0] == 0xc2 && Wave[1] == 0x2b && Wave[2] == 0x08 && Wave[3] == 0;
}

static BOOLEAN LoadWaveforms(VOID)
{
    ULONG sum = 0;
    for (ULONG i = 2; i < WaveLen; i++)
        sum += Wave[i];
    SaveValue(L"WaveSum", sum & 0xffff);
    if ((sum & 0xffff) != ((ULONG)Wave[0] << 8 | Wave[1])) {
        LastErr = 0x200;
        return FALSE;
    }
    ULONG base = (ULONG)Wave[2] << 8 | Wave[3], length = WaveLen - 4, ae = base >> 1, af = base - (base >> 2);
    UCHAR addr[2] = {(UCHAR)(base >> 8), (UCHAR)base}, back[64];
    if (!WaitStandby(250) || !PutBits(A7_SYSCTRL, 0x20, 0x20) || !PutR(A7_BASE_ADDRH, addr[0]) ||
        !PutR(A7_BASE_ADDRH + 1, addr[1]) || !PutR(A7_FIFO_AEH, (UCHAR)(ae >> 8)) ||
        !PutR(A7_FIFO_AEH + 1, (UCHAR)ae) || !PutR(A7_FIFO_AEH + 2, (UCHAR)(af >> 8)) ||
        !PutR(A7_FIFO_AEH + 3, (UCHAR)af) || WriteRegs(A7_RAMADDRH, addr, 2))
        return FALSE;
    for (ULONG at = 0; at < length; at += 32) {
        ULONG n = length - at < 32 ? length - at : 32;
        ULONG e = WriteRegs(A7_RAMDATA, Wave + 4 + at, n);
        if (e) {
            LastErr = 0x300 | e;
            LastReg = at;
            return FALSE;
        }
    }
    if (WriteRegs(A7_RAMADDRH, addr, 2))
        return FALSE;
    for (ULONG at = 0; at < length; at += sizeof(back)) {
        ULONG n = length - at < sizeof(back) ? length - at : sizeof(back);
        if (ReadRegs(A7_RAMDATA, back, n)) {
            LastErr = 0x400;
            LastReg = at;
            return FALSE;
        }
        for (ULONG i = 0; i < n; i++)
            if (back[i] != Wave[4 + at + i]) {
                LastErr = 0x500;
                LastReg = at + i;
                SaveValue(L"RamMismatchAt", base + at + i);
                return FALSE;
            }
    }
    SaveValue(L"RamBytesVerified", length);
    return PutBits(A7_SYSCTRL, 0x20, 0x00);
}

static BOOLEAN PlayOnce(VOID)
{
    UCHAR flags = 0;
    if (!WaitStandby(250) || !PutR(A7_WAVSEQ1, 1) || !PutR(A7_WAVSEQ2, 0) || !PutBits(A7_WAVLOOP1, 0xf0, 0) ||
        !PutR(A7_DATDBG, A7_GAIN) || !PutBits(A7_SYSCTRL, 0x0f, 0x00) || !ReadChipReg(A7_SYSINT, &flags))
        return FALSE;
    SaveValue(L"FlagsBeforePlay", flags);
    if (!PutBits(A7_SYSINTM, 0x20, 0x00) || !PutBits(A7_SYSCTRL, 0x02, 0x02))
        return FALSE;
    SleepMs(2);
    if (!WriteChipReg(A7_GO, 0x01))
        return FALSE;
    BOOLEAN done = WaitStandby(3000);
    SaveValue(L"PlayStates", StatesSeen);
    SaveValue(L"PlayReturnedToStandby", done);
    if (!done) {
        (void)WriteChipReg(A7_GO, 0x00);
        (void)WaitStandby(120);
    }
    (void)ReadChipReg(A7_SYSINT, &flags);
    SaveValue(L"FlagsAfterPlay", flags);
    BOOLEAN slept = A7Sleep();
    UCHAR st = 0xff;
    (void)ReadChipReg(A7_GLB_STATE, &st);
    SaveValue(L"StateAfterSleep", st);
    return done && slept;
}

static VOID Unload(PDRIVER_OBJECT driver)
{
    UNREFERENCED_PARAMETER(driver);
    if (Se)
        MmUnmapIoSpace((PVOID)Se, 0x4000);
    if (Tlmm)
        MmUnmapIoSpace((PVOID)Tlmm, 0x1000 * (PIN_RESET + 1));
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
    Tlmm = MmMapIoSpaceEx(pa, 0x1000 * (PIN_RESET + 1), PAGE_READWRITE | PAGE_NOCACHE);
    pa.QuadPart = SE11_PHYS;
    Se = MmMapIoSpaceEx(pa, 0x4000, PAGE_READWRITE | PAGE_NOCACHE);
    if (!Gcc || !Tlmm || !Se) {
        err = 1;
        goto done;
    }
    stage = 1;
    SaveValue(L"PinCfgSda", ReadReg(Tlmm, PinCfgOff(PIN_SDA)));
    SaveValue(L"PinCfgScl", ReadReg(Tlmm, PinCfgOff(PIN_SCL)));
    SaveValue(L"PinCfgReset", ReadReg(Tlmm, PinCfgOff(PIN_RESET)));
    SaveValue(L"PinIoReset", ReadReg(Tlmm, PinCfgOff(PIN_RESET) + 4));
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
    /* the pins to the engine: function 1 (qup11), no pull, 2 mA */
    WriteReg(Tlmm, PinCfgOff(PIN_SDA), 1u << 2);
    WriteReg(Tlmm, PinCfgOff(PIN_SCL), 1u << 2);
    stage = 4;
    /* reset released as Android's driver does: low 5 ms, then high (output, GPIO function, 2 mA, no pull) */
    WriteReg(Tlmm, PinCfgOff(PIN_RESET) + 4, 0);
    WriteReg(Tlmm, PinCfgOff(PIN_RESET), 1u << 9);
    SleepMs(5);
    WriteReg(Tlmm, PinCfgOff(PIN_RESET) + 4, 2);
    SleepMs(10);
    stage = 5;
    UCHAR id = 0, st[2] = {0};
    err = ReadRegs(0x00, &id, 1);
    SaveValue(L"ChipId", id);
    if (err) {
        err = 0x10 + err;
        goto done;
    }
    err = ReadRegs(0x01, st, 2);
    SaveValue(L"SysSt", st[0] | (ULONG)st[1] << 8);
    if (err) {
        err = 0x20 + err;
        goto done;
    }
    stage = 6;
    if (id != 0x97) {
        err = 0x29;
        goto done;
    }
    if (mode < 2)
        goto done;
    /* Mode 2: OnePlus's configuration, the waveforms into the chip's RAM and read back, waveform 1 played once */
    ULONG trim = 0xff;
    RTL_QUERY_REGISTRY_TABLE calibration[2] = {0};
    calibration[0].Name = L"TrimLra";
    calibration[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK | RTL_QUERY_REGISTRY_REQUIRED;
    calibration[0].DefaultType = REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT;
    calibration[0].EntryContext = &trim;
    if (!NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, registry->Buffer, calibration, NULL, NULL)) ||
        trim > 0x3f) {
        err = 0x31;
        goto done;
    }
    if (!Configure((UCHAR)trim)) {
        err = 0x30;
        goto done;
    }
    stage = 7;
    if (!ReadWaveFile()) {
        err = 0x40;
        goto done;
    }
    if (!LoadWaveforms()) {
        err = 0x41;
        goto done;
    }
    stage = 8;
    if (!PlayOnce()) {
        err = 0x50;
        goto done;
    }
    stage = 9;
done:
    if (err && stage >= 5)
        WriteReg(Tlmm, PinCfgOff(PIN_RESET) + 4, 0);
    SaveValue(L"LastErr", LastErr);
    SaveValue(L"LastReg", LastReg);
    SaveValue(L"Stage", stage);
    SaveValue(L"Err", err);
    return STATUS_SUCCESS;
}
