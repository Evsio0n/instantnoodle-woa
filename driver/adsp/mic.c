/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_mic.c). Modified 2026-12-02 to 2026-12-24; see NOTICE.md and LICENSE-APSL-2.0.txt. */
/*
 * Main microphone only (OxygenOS handset-mic, dmic2). Request the macro
 * and digital codec votes and both TX clocks before register access.
 * Use SoundWire for WCD938x MIC BIAS1 and TX decimator 2 for PCM.
 * ASM session 2 returns eight 20 ms periods to the mono WaveRT ring.
 * MicRuns, MicErr, MicStartMs, MicReads and MicErrors report capture.
 */
#include "op8adsp.h"
#include "aprlink.h"
#include "afe.h"
#include "stream.h"
#include "ring.h"
#include "mic.h"

#define AFE_CMD_REMOTE_LPASS_CORE_HW_VOTE_REQUEST   0x000100F4u
#define AFE_CMD_REMOTE_LPASS_CORE_HW_DEVOTE_REQUEST 0x000100F6u
#define AFE_PARAM_ID_CODEC_DMA_CONFIG               0x000102B8u
#define MIC_PORT                                    0xB037u
#define ASM_STREAM_CMD_OPEN_READ_V3                 0x00010DB4u
#define ASM_STREAM_CMD_SET_ENCDEC_PARAM             0x00010C10u
#define ASM_PARAM_ID_ENCDEC_ENC_CFG_BLK_V2          0x00010DA3u
#define ASM_DATA_CMD_READ_V2                        0x00010DACu
#define MIC_STREAM_PORT                             0x0201u
#define READ_TOKEN                                  0x40000000u
#define MIC_PERIODS                                 8
#define MIC_PERIOD_FRAMES                           960
#define MIC_PERIOD_BYTES                            (MIC_PERIOD_FRAMES * 2)

/* ---- register blocks (mapped on first use, only after the votes and clocks) ---- */
typedef struct {
    ULONGLONG phys;
    ULONG size;
    volatile UCHAR *base;
    PCSTR name;
} MBLOCK;

static MBLOCK MTx = {0x03220000, 0x1000, NULL, "tx"}, MVa = {0x03370000, 0x1000, NULL, "va"},
              MSwr = {0x03230000, 0x2000, NULL, "swr"}, MLpi = {0x033c0000, 0x8000, NULL, "lpi"},
              MSlew = {0x0355a000, 0x1000, NULL, "slew"}, MRst = {0x0f500000 + 0x1000 * 32, 0x1000, NULL, "gpio32"};
static BOOLEAN MicBroken;
static ULONG MicWrites;

static volatile UCHAR *MapMicBlock(MBLOCK *b)
{
    if (!b->base)
        b->base = MapRegisters(b->phys, b->size);
    return b->base;
}

static ULONG ReadMicReg(MBLOCK *b, ULONG off) { return MapMicBlock(b) ? ReadReg(b->base, off) : 0; }

static BOOLEAN WriteMicReg(MBLOCK *b, ULONG off, ULONG v, ULONG check)
{
    if (MicBroken || !MapMicBlock(b))
        return FALSE;
    WriteReg(b->base, off, v);
    MicWrites++;
    ULONG back = ReadReg(b->base, off);
    if ((back & check) != (v & check)) {
        LogPrint("mic: %s +%#lx <- %#lx reads %#lx: STOP\n", b->name, off, v, back);
        MicBroken = TRUE;
        return FALSE;
    }
    return TRUE;
}

static BOOLEAN ChangeMicBits(MBLOCK *b, ULONG off, ULONG mask, ULONG v)
{
    return WriteMicReg(b, off, (ReadMicReg(b, off) & ~mask) | (v & mask), mask);
}

/* ---- DSP votes and clocks ---- */
static ULONG VoteHandle[5];
static BOOLEAN Voted[5];

static BOOLEAN MicVote(ULONG block, PCSTR client)
{
    struct {
        ULONG block;
        CHAR client[8];
    } req = {block, {0}};

    ULONG st = 0;
    for (ULONG i = 0; i < 7 && client[i]; i++)
        req.client[i] = client[i];
    if (!AprCallEx(APR_SVC_AFE, 0, AFE_CMD_REMOTE_LPASS_CORE_HW_VOTE_REQUEST, &req, sizeof(req),
                   AFE_CMD_RSP_REMOTE_LPASS_CORE_HW_VOTE_REQUEST, &st)) {
        LogPrint("mic: vote for block %lu refused (%#lx)\n", block, st);
        return FALSE;
    }
    VoteHandle[block] = LastWords[0];
    Voted[block] = TRUE;
    LogPrint("mic: vote for block %lu (%s): handle %lu\n", block, client, VoteHandle[block]);
    return TRUE;
}

static VOID MicDevote(ULONG block)
{
    ULONG req[2] = {block, VoteHandle[block]}, st = 0;
    if (!Voted[block])
        return;
    AprCall(APR_SVC_AFE, AFE_CMD_REMOTE_LPASS_CORE_HW_DEVOTE_REQUEST, req, sizeof(req), &st);
    Voted[block] = FALSE;
}

static BOOLEAN MicClock(ULONG id, BOOLEAN on)
{
    struct {
        ULONG version, id, hz;
        USHORT attr, root;
        ULONG enable;
    } c = {1, id, 19200000, 1, 0, on ? 1u : 0u};

    ULONG st = 0;
    return AfeServiceParam(AFE_MODULE_CLOCK_SET, AFE_PARAM_ID_CLOCK_SET, &c, (USHORT)sizeof(c), &st);
}

/* ---- codec reset, SoundWire pins, TX clocks, master ---- */
static ULONG RstCfg, RstIo, SwrPinCfg[3], SwrPinDir[3], SlewFound;
static BOOLEAN RstTaken, SwrPinsTaken, TxClkTaken, MasterTaken;

static BOOLEAN MicReset(VOID)
{
    RstCfg = ReadMicReg(&MRst, 0);
    RstIo = ReadMicReg(&MRst, 4);
    RstTaken = TRUE;
    if (!WriteMicReg(&MRst, 4, 0, 2) || !WriteMicReg(&MRst, 0, 0x3c0, 0x3ff))
        return FALSE; /* GPIO, 16 mA, no pull, output low */
    KeStallExecutionProcessor(30);
    if (!WriteMicReg(&MRst, 4, 2, 2))
        return FALSE; /* high: the codec out of reset */
    KeStallExecutionProcessor(30);
    return TRUE;
}

static BOOLEAN MicSwrPins(VOID)
{
    static const ULONG pin[3] = {0, 1, 2}, slewBit[3] = {0, 2, 4}, pull[3] = {0, 2, 2};
    for (ULONG i = 0; i < 3; i++) {
        SwrPinCfg[i] = ReadMicReg(&MLpi, 0x1000 * pin[i]);
        SwrPinDir[i] = ReadMicReg(&MLpi, 0x1000 * pin[i] + 4);
    }
    SlewFound = ReadMicReg(&MSlew, 0);
    SwrPinsTaken = TRUE;
    ULONG slew = SlewFound;
    for (ULONG i = 0; i < 3; i++)
        slew = (slew & ~(3u << slewBit[i])) | (1u << slewBit[i]);
    if (!WriteMicReg(&MSlew, 0, slew, 0xff))
        return FALSE;
    for (ULONG i = 0; i < 3; i++)
        if (!WriteMicReg(&MLpi, 0x1000 * pin[i], (SwrPinCfg[i] & ~0x3ffu) | pull[i] | 1u << 2, 0x3ff) ||
            !WriteMicReg(&MLpi, 0x1000 * pin[i] + 4, 0, 2))
            return FALSE;
    return TRUE;
}

static BOOLEAN MicTxClocks(VOID)
{
    TxClkTaken = TRUE;
    return ChangeMicBits(&MVa, 0x000, 0x01, 0x01) && ChangeMicBits(&MVa, 0x004, 0x03, 0x03) &&
           ChangeMicBits(&MVa, 0x004, 0x03, 0x01) && ChangeMicBits(&MVa, 0x080, 0x02, 0x02) &&
           WriteMicReg(&MTx, 0x090, 1, 0) && ChangeMicBits(&MTx, 0x000, 0x01, 0x01) &&
           ChangeMicBits(&MTx, 0x004, 0x01, 0x01) && ChangeMicBits(&MTx, 0x008, 0x02, 0x02) &&
           ChangeMicBits(&MTx, 0x008, 0x01, 0x01) && ChangeMicBits(&MTx, 0x008, 0x02, 0x00);
}

#define SWRM_COMP_CFG              0x0004
#define SWRM_COMP_SW_RESET         0x0008
#define SWRM_COMP_STATUS           0x0014
#define SWRM_INTERRUPT_EN          0x0204
#define SWRM_INTERRUPT_CLEAR       0x0208
#define SWRM_CPU1_INTERRUPT_EN     0x0210
#define SWRM_CMD_FIFO_WR_CMD       0x0300
#define SWRM_CMD_FIFO_RD_CMD       0x0304
#define SWRM_CMD_FIFO_STATUS       0x030c
#define SWRM_CMD_FIFO_CFG          0x0314
#define SWRM_CMD_FIFO_RD_FIFO      0x0318
#define SWRM_ENUMERATOR_CFG        0x0500
#define SWRM_MCP_FRAME_CTRL_BANK0  0x101c
#define SWRM_MCP_BUS_CTRL          0x1044
#define SWRM_MCP_CFG               0x1048
#define SWRM_MCP_SLV_STATUS        0x1090
#define SWRM_INTERRUPT_STATUS_MASK 0x1fdfd

static BOOLEAN MicMaster(VOID)
{
    ULONG ssp = 9600000u * 2 / (50 * 2 * 4000), cfg;
    BOOLEAN linked = FALSE;
    MasterTaken = TRUE;
    if (!WriteMicReg(&MSwr, SWRM_COMP_SW_RESET, 1, 0) || !WriteMicReg(&MSwr, SWRM_COMP_SW_RESET, 1, 0) ||
        !WriteMicReg(&MSwr, SWRM_MCP_BUS_CTRL, 1, 0))
        return FALSE;
    cfg = (ReadMicReg(&MSwr, SWRM_MCP_CFG) & ~0x3e0000u) | 0x1fu << 17;
    if (!WriteMicReg(&MSwr, SWRM_MCP_FRAME_CTRL_BANK0, 1u << 3 | (ssp - 1) << 16, 0xffffffff) ||
        !WriteMicReg(&MSwr, SWRM_ENUMERATOR_CFG, 1, 1) || !WriteMicReg(&MSwr, SWRM_MCP_CFG, cfg, 0x3e0000) ||
        !WriteMicReg(&MSwr, SWRM_CMD_FIFO_CFG, 3, 0xff) || !WriteMicReg(&MSwr, SWRM_MCP_BUS_CTRL, 2, 0) ||
        !WriteMicReg(&MSwr, SWRM_COMP_CFG, 2, 0) || !WriteMicReg(&MSwr, SWRM_INTERRUPT_CLEAR, 0xffffffff, 0) ||
        !WriteMicReg(&MSwr, SWRM_INTERRUPT_EN, SWRM_INTERRUPT_STATUS_MASK, 0) ||
        !WriteMicReg(&MSwr, SWRM_CPU1_INTERRUPT_EN, SWRM_INTERRUPT_STATUS_MASK, 0) ||
        !WriteMicReg(&MSwr, SWRM_COMP_CFG, 3, 0))
        return FALSE;
    for (ULONG i = 0; i < 100 && !linked; i++) {
        linked = (ReadMicReg(&MSwr, SWRM_COMP_STATUS) & 1) != 0;
        if (!linked)
            KeStallExecutionProcessor(510);
    }
    LogPrint("mic: SoundWire link %s (COMP_STATUS %#lx)\n", linked ? "up" : "DID NOT COME UP",
             ReadMicReg(&MSwr, SWRM_COMP_STATUS));
    return linked && WriteMicReg(&MSwr, SWRM_CMD_FIFO_CFG, ReadMicReg(&MSwr, SWRM_CMD_FIFO_CFG) | 0x80000000u, 0);
}

static UCHAR SwrReadId, SwrWriteId, CodecDev;

static VOID SwrWrite(UCHAR dev, USHORT reg, UCHAR v, UCHAR id)
{
    for (ULONG i = 0; i < 20 && ((ReadMicReg(&MSwr, SWRM_CMD_FIFO_STATUS) >> 8) & 0x1f) >= 16; i++)
        KeStallExecutionProcessor(500);
    WriteReg(MSwr.base, SWRM_CMD_FIFO_WR_CMD, reg | (ULONG)id << 16 | (ULONG)dev << 20 | (ULONG)v << 24);
    KeStallExecutionProcessor(155);
}

static BOOLEAN SwrRead(UCHAR dev, USHORT reg, UCHAR *v)
{
    ULONG ans = 0;
    SwrReadId = SwrReadId < 14 ? SwrReadId + 1 : 0;
    WriteReg(MSwr.base, SWRM_CMD_FIFO_RD_CMD, reg | (ULONG)SwrReadId << 16 | (ULONG)dev << 20 | 1u << 24);
    KeStallExecutionProcessor(255);
    for (ULONG tries = 0; tries < 4; tries++) {
        for (ULONG i = 0; i < 20 && ((ReadMicReg(&MSwr, SWRM_CMD_FIFO_STATUS) >> 16) & 0x1f) == 0; i++)
            KeStallExecutionProcessor(500);
        ans = ReadMicReg(&MSwr, SWRM_CMD_FIFO_RD_FIFO);
        if (((ans >> 8) & 0xf) == SwrReadId) {
            *v = (UCHAR)ans;
            return TRUE;
        }
        KeStallExecutionProcessor(505);
    }
    LogPrint("mic: SoundWire dev %u reg %#x: no answer (fifo %#lx, last %#lx)\n", dev, reg,
             ReadMicReg(&MSwr, SWRM_CMD_FIFO_STATUS), ans);
    return FALSE;
}

static UCHAR CodecWait(VOID)
{
    for (ULONG w = 0; w < 200; w++) {
        for (UCHAR d = 1; d <= 11; d++) {
            ULONG64 id = (ULONG64)ReadMicReg(&MSwr, 0x0534 + 8 * d) << 32 | ReadMicReg(&MSwr, 0x0530 + 8 * d);
            ULONG st = (ReadMicReg(&MSwr, SWRM_MCP_SLV_STATUS) >> (2 * d)) & 3;
            if ((id & 0xffffffffffffull) == 0x000d01170223ull && (st == 1 || st == 2)) {
                LogPrint("mic: codec TX device is %u after %lu ms\n", d, w);
                return d;
            }
        }
        Sleep(1000);
    }
    LogPrint("mic: the codec's TX device did not show up; slave status %#lx\n", ReadMicReg(&MSwr, SWRM_MCP_SLV_STATUS));
    for (UCHAR d = 1; d <= 11; d++) {
        ULONG lo = ReadMicReg(&MSwr, 0x0530 + 8 * d), hi = ReadMicReg(&MSwr, 0x0534 + 8 * d);
        if (lo || hi)
            LogPrint("mic:   device %u: ID %#lx%08lx\n", d, hi, lo);
    }
    return 0;
}

static BOOLEAN WriteCodecReg(USHORT reg, UCHAR v, UCHAR check)
{
    UCHAR back = 0;
    if (MicBroken)
        return FALSE;
    SwrWriteId = SwrWriteId < 14 ? SwrWriteId + 1 : 0;
    SwrWrite(CodecDev, reg, v, SwrWriteId);
    if (!check)
        return TRUE;
    if (!SwrRead(CodecDev, reg, &back) || (back & check) != (v & check)) {
        LogPrint("mic: codec %#x <- %#x reads %#x: STOP\n", reg, v, back);
        MicBroken = TRUE;
        return FALSE;
    }
    return TRUE;
}

static BOOLEAN CBits(USHORT reg, UCHAR mask, UCHAR v)
{
    UCHAR now = 0;
    if (MicBroken || !SwrRead(CodecDev, reg, &now)) {
        MicBroken = TRUE;
        return FALSE;
    }
    return (now & mask) == (v & mask) || WriteCodecReg(reg, (UCHAR)((now & ~mask) | (v & mask)), mask);
}

static BOOLEAN CodecInit(VOID) /* wcd938x_init_reg(); the OnePlus 8's biases 1800/2700/1800/1800 mV */
{
    UCHAR efuse = 0;
    const UCHAR v1 = (1800 - 1000) / 50, v2 = (2700 - 1000) / 50, v34 = (1800 - 1000) / 50;
    if (!WriteCodecReg(0x3474, 0, 0xff) || !WriteCodecReg(0x3475, 0, 0xff) || !WriteCodecReg(0x3476, 0, 0xff) ||
        !CBits(0x3022, 0x3f, v1) || !CBits(0x3023, 0x3f, v2) || !CBits(0x3025, 0x3f, v34) ||
        !CBits(0x3026, 0x3f, v34) || !CBits(0x3103, 0x0e, 0x0e) || !CBits(0x3103, 0x80, 0x80))
        return FALSE;
    Sleep(1000);
    if (!CBits(0x3103, 0x40, 0x40))
        return FALSE;
    Sleep(1000);
    if (!CBits(0x312a, 0x10, 0x00) || !CBits(0x3029, 0xf0, 0x80) || !CBits(0x3001, 0x80, 0x80) ||
        !CBits(0x3001, 0x40, 0x40))
        return FALSE;
    Sleep(10000);
    if (!CBits(0x3001, 0x40, 0x00) || !CBits(0x3132, 0xf0, 0x00) || !CBits(0x3140, 0x1f, 0x15) ||
        !CBits(0x3141, 0x1f, 0x15) || !CBits(0x30dd, 0xc0, 0x80) || !CBits(0x345b, 0x02, 0x02) ||
        !CBits(0x31e1, 0xff, 0x14) || !CBits(0x31df, 0x1f, 0x08) || !CBits(0x34d0, 0xff, 0x55) ||
        !CBits(0x34d1, 0xff, 0x44) || !CBits(0x34d2, 0xff, 0x11) || !CBits(0x34d3, 0xff, 0x00) ||
        !CBits(0x34d4, 0xff, 0x00) || !CBits(0x306b, 0xe0, 0xe0) || !CBits(0x306e, 0xe0, 0xe0) ||
        !CBits(0x3071, 0xe0, 0xe0) || !CBits(0x3074, 0xe0, 0xe0) || !CBits(0x308f, 0x01, 0x00) ||
        !SwrRead(CodecDev, 0x34ce, &efuse) || !CBits(0x3103, 0x0e, (UCHAR)((efuse & 7) << 1)) ||
        !CBits(0x30e2, 0xc0, 0x00))
        return FALSE;
    LogPrint("mic: codec set up (efuse 30 %#x)\n", efuse);
    return TRUE;
}

static BOOLEAN MicBiasOn;

static BOOLEAN MicBias1(VOID)
{
    MicBiasOn = TRUE;
    return CBits(0x3409, 0xf0, 0xf0) && CBits(0x3408, 0x10, 0x10) && CBits(0x3417, 0x01, 0x01) &&
           CBits(0x306c, 0x01, 0x01) && CBits(0x306f, 0x01, 0x01) && CBits(0x3072, 0x01, 0x01) &&
           CBits(0x3075, 0x01, 0x01) && CBits(0x3022, 0xc0, 0x40);
}

/* ---- the DMIC into decimator 2 ---- */
static ULONG DmicPin[2][2], DmicRegs[6], VaDmic[2];
static BOOLEAN DmicTaken;
static ULONG HpfCut;
static const ULONG DmicRegOff[6] = {0x110, 0x114, 0x500, 0x504, 0x50c, 0x518};

static BOOLEAN DmicOn(VOID)
{
    for (ULONG i = 0; i < 2; i++) {
        DmicPin[i][0] = ReadMicReg(&MLpi, 0x1000 * (6 + i));
        DmicPin[i][1] = ReadMicReg(&MLpi, 0x1000 * (6 + i) + 4);
    }
    for (ULONG i = 0; i < 6; i++)
        DmicRegs[i] = ReadMicReg(&MTx, DmicRegOff[i]);
    VaDmic[0] = ReadMicReg(&MVa, 0x084);
    VaDmic[1] = ReadMicReg(&MVa, 0x094);
    DmicTaken = TRUE;
    if (!WriteMicReg(&MLpi, 0x1000 * 6 + 4, 2, 2))
        return FALSE;
    for (ULONG i = 0; i < 2; i++)
        if (!WriteMicReg(&MLpi, 0x1000 * (6 + i),
                         (DmicPin[i][0] & ~0x3fcu) | 1u << 2 | 3u << 6 | (i == 0 ? 1u << 9 : 0), 0x3ff))
            return FALSE;
    if (!ChangeMicBits(&MVa, 0x094, 0x80, 0x00) || !ChangeMicBits(&MVa, 0x084, 0x0e, 2u << 1) ||
        !ChangeMicBits(&MVa, 0x084, 0x01, 0x01) || !ChangeMicBits(&MTx, 0x504, 0x80, 0x80) ||
        !ChangeMicBits(&MTx, 0x110, 0xf0, 2u << 4) || !ChangeMicBits(&MTx, 0x114, 0x03, 0x00) ||
        !ChangeMicBits(&MTx, 0x500, 0x0f, 0x04) || !ChangeMicBits(&MTx, 0x504, 0x06, 0x00) ||
        !ChangeMicBits(&MTx, 0x500, 0x10, 0x10) || !ChangeMicBits(&MTx, 0x500, 0x20, 0x20) ||
        !ChangeMicBits(&MTx, 0x518, 0x01, 0x00))
        return FALSE;
    HpfCut = (ReadMicReg(&MTx, 0x504) & 0x60) >> 5;
    if (HpfCut != 2) {
        if (!ChangeMicBits(&MTx, 0x504, 0x60, 2u << 5) || !ChangeMicBits(&MTx, 0x518, 0x03, 0x02))
            return FALSE;
        Sleep(6000);
        if (!ChangeMicBits(&MTx, 0x518, 0x03, 0x00))
            return FALSE;
    }
    return WriteMicReg(&MTx, 0x50c, 12, 0xff); /* +12 dB decimator gain */
}

BOOLEAN DmicUnmute(VOID) { return ChangeMicBits(&MTx, 0x500, 0x10, 0x00); }

BOOLEAN DmicSettled(VOID)
{
    if (!ChangeMicBits(&MTx, 0x504, 0x60, HpfCut << 5) || !ChangeMicBits(&MTx, 0x518, 0x03, 0x02))
        return FALSE;
    KeStallExecutionProcessor(21);
    return ChangeMicBits(&MTx, 0x518, 0x03, 0x01);
}

/* ---- the DSP side ---- */
static PUCHAR MicBuf;
static ULONG64 MicPa, MicDsp;
static ULONG MicHandle, MicCopp;
static BOOLEAN MicMapped, MicStreamOpen, MicCoppOpen, MicPortOn, MicClocksOn;

static BOOLEAN MicDspPath(ULONG *st)
{
    if (!MicBuf) {
        PHYSICAL_ADDRESS lo, hi, bd = {0};
        lo.QuadPart = 0x80000000LL;
        hi.QuadPart = 0xF7FFFFFFLL;
        MicBuf = MmAllocateContiguousMemorySpecifyCache(MIC_PERIODS * 4096, lo, hi, bd, MmNonCached);
        if (!MicBuf)
            return FALSE;
        MicPa = (ULONG64)MmGetPhysicalAddress(MicBuf).QuadPart;
        MicDsp = MicPa | 1ull << 32;
    }
    RtlZeroMemory(MicBuf, MIC_PERIODS * 4096);

    struct {
        USHORT pool, regions;
        ULONG property, low, high, size;
    } map = {3, 1, 0, (ULONG)MicDsp, (ULONG)(MicDsp >> 32), MIC_PERIODS * 4096};

    struct {
        USHORT flags, mode, ep1, ep2;
        ULONG topology;
        USHORT channels, bits;
        ULONG rate;
        UCHAR chmap[8];
    } open = {0, 2, MIC_PORT, 0xffff, 0x00010312u, 1, 16, 48000, {3}};

    struct {
        ULONG mode, endpoint, topology, format;
        USHORT bits, reserved;
    } rd = {0, 0, 0x00010C68u, 0x00010DA5u, 16, 0};

    struct {
        ULONG param, size, frames, block;
        USHORT channels, bits;
        ULONG rate;
        USHORT is_signed, reserved;
        UCHAR chmap[8];
    } enc = {ASM_PARAM_ID_ENCDEC_ENC_CFG_BLK_V2, 28, 0, 20, 1, 16, 48000, 1, 0, {3}};

    if (!AprCallEx(APR_SVC_ASM, 0, ASM_CMD_SHARED_MEM_MAP_REGIONS, &map, sizeof(map), ASM_CMDRSP_SHARED_MEM_MAP_REGIONS,
                   st))
        return FALSE;
    MicMapped = TRUE;
    MicHandle = LastWords[0];
    if (!AprCallEx(APR_SVC_ASM, MIC_STREAM_PORT, ASM_STREAM_CMD_OPEN_READ_V3, &rd, sizeof(rd), 0, st))
        return FALSE;
    MicStreamOpen = TRUE;
    if (!AprCallEx(APR_SVC_ASM, MIC_STREAM_PORT, ASM_STREAM_CMD_SET_ENCDEC_PARAM, &enc, sizeof(enc), 0, st))
        return FALSE;
    if (!AprCallEx(APR_SVC_ADM, MIC_PORT, ADM_CMD_DEVICE_OPEN_V5, &open, sizeof(open), ADM_CMDRSP_DEVICE_OPEN_V5, st))
        return FALSE;
    if (LastWords[0]) {
        *st = LastWords[0];
        LogPrint("mic: ADM open refused %#lx\n", LastWords[0]);
        return FALSE;
    }
    MicCoppOpen = TRUE;
    MicCopp = LastWords[1] & 0xffff;

    struct {
        ULONG matrix, sessions;
        USHORT session, copps;
        USHORT copp[2];
    } route = {1, 1, 2, 1, {(USHORT)MicCopp, 0}};

    if (!AprCallEx(APR_SVC_ADM, 0, ADM_CMD_MATRIX_MAP_ROUTINGS_V5, &route, sizeof(route), 0, st))
        return FALSE;
    LogPrint("[%6lu ms] mic: stream 2 open for reading, COPP %lu from port 0xb037, routed\n", ElapsedMs(), MicCopp);
    return TRUE;
}

static BOOLEAN MicDspPort(ULONG *st)
{
    struct {
        ULONG version, rate;
        USHORT bits, format, channels, mask;
    } cfg = {1, 48000, 16, 0, 1, 1u << 2};

    USHORT start[2] = {MIC_PORT, 0};
    if (!AfePortParam(MIC_PORT, AFE_MODULE_AUDIO_DEV_INTERFACE, AFE_PARAM_ID_CODEC_DMA_CONFIG, &cfg,
                      (USHORT)sizeof(cfg), st))
        return FALSE;
    MicPortOn = AprCall(APR_SVC_AFE, AFE_PORT_CMD_DEVICE_START, start, sizeof(start), st);
    return MicPortOn;
}

static BOOLEAN MicRead(ULONG p)
{
    ULONG64 a = MicDsp + 4096ull * p;
    ULONG r[5] = {(ULONG)a, (ULONG)(a >> 32), MicHandle, MIC_PERIOD_BYTES, p};
    for (ULONG t = 0; t < 20; t++) {
        if (AprSend(APR_SVC_ASM, MIC_STREAM_PORT, READ_TOKEN | p, ASM_DATA_CMD_READ_V2, r, sizeof(r)))
            return TRUE;
        GlPump();
        Sleep(500);
    }
    return FALSE;
}

/* Close the DSP path before releasing codec clocks and votes. */
VOID MicDown(VOID)
{
    ULONG st = 0, h = MicHandle;
    USHORT stop[2] = {MIC_PORT, 0};
    if (MicStreamOpen) {
        AprCallEx(APR_SVC_ASM, MIC_STREAM_PORT, ASM_STREAM_CMD_CLOSE, NULL, 0, 0, &st);
        MicStreamOpen = FALSE;
    }
    if (MicCoppOpen) {
        AprCallEx(APR_SVC_ADM, (USHORT)MicCopp, ADM_CMD_DEVICE_CLOSE_V5, NULL, 0, 0, &st);
        MicCoppOpen = FALSE;
    }
    if (MicPortOn) {
        AprCall(APR_SVC_AFE, AFE_PORT_CMD_DEVICE_STOP, stop, sizeof(stop), &st);
        MicPortOn = FALSE;
    }
    if (MicMapped) {
        AprCallEx(APR_SVC_ASM, 0, ASM_CMD_SHARED_MEM_UNMAP_REGIONS, &h, sizeof(h), 0, &st);
        MicMapped = FALSE;
    }
    MicBroken = FALSE; /* Allow restoration attempts after a failed setup. */
    if (DmicTaken) {
        ChangeMicBits(&MTx, 0x500, 0x10, 0x10);
        ChangeMicBits(&MTx, 0x500, 0x20, 0x00);
        for (ULONG i = 0; i < 6; i++)
            WriteMicReg(&MTx, DmicRegOff[i], DmicRegs[i], 0);
        for (ULONG i = 0; i < 2; i++) {
            WriteMicReg(&MLpi, 0x1000 * (6 + i), DmicPin[i][0], 0);
            WriteMicReg(&MLpi, 0x1000 * (6 + i) + 4, DmicPin[i][1], 0);
        }
        WriteMicReg(&MVa, 0x084, VaDmic[0], 0);
        WriteMicReg(&MVa, 0x094, VaDmic[1], 0);
        DmicTaken = FALSE;
    }
    if (MicBiasOn && CodecDev) {
        CBits(0x3022, 0xc0, 0x00);
        MicBiasOn = FALSE;
    }
    if (MasterTaken) {
        WriteMicReg(&MSwr, SWRM_COMP_CFG, 0, 0);
        WriteMicReg(&MSwr, SWRM_INTERRUPT_EN, 0, 0);
        WriteMicReg(&MSwr, SWRM_CPU1_INTERRUPT_EN, 0, 0);
        WriteMicReg(&MSwr, SWRM_COMP_SW_RESET, 1, 0);
        MasterTaken = FALSE;
    }
    if (TxClkTaken) {
        ChangeMicBits(&MTx, 0x008, 0x01, 0x00);
        ChangeMicBits(&MTx, 0x004, 0x01, 0x00);
        ChangeMicBits(&MTx, 0x000, 0x01, 0x00);
        WriteMicReg(&MTx, 0x090, 0, 0);
        ChangeMicBits(&MVa, 0x080, 0x02, 0x00);
        ChangeMicBits(&MVa, 0x004, 0x03, 0x00);
        ChangeMicBits(&MVa, 0x000, 0x01, 0x00);
        TxClkTaken = FALSE;
    }
    if (SwrPinsTaken) {
        for (ULONG i = 0; i < 3; i++) {
            WriteMicReg(&MLpi, 0x1000 * i, SwrPinCfg[i], 0);
            WriteMicReg(&MLpi, 0x1000 * i + 4, SwrPinDir[i], 0);
        }
        WriteMicReg(&MSlew, 0, SlewFound, 0);
        SwrPinsTaken = FALSE;
    }
    if (RstTaken) {
        WriteMicReg(&MRst, 4, 0, 0);
        WriteMicReg(&MRst, 0, RstCfg, 0);
        WriteMicReg(&MRst, 4, RstIo & 2, 0);
        RstTaken = FALSE;
    }
    CodecDev = 0;
    if (MicClocksOn) {
        MicClock(0x30d, FALSE);
        MicClock(0x30c, FALSE);
        MicClocksOn = FALSE;
    }
    MicDevote(4);
    MicDevote(3);
    LogPrint("[%6lu ms] mic: all down (%lu register writes)\n", ElapsedMs(), MicWrites);
}

ULONG MicUp(ULONG *st) /* 10 means ready for ASM_SESSION_CMD_RUN_V2 */
{
    MicBroken = FALSE;
    MicWrites = 0;
    if (!MicVote(3, "LPASS_HW_MACRO") || !MicVote(4, "LPASS_HW_DCODEC"))
        return 1;
    if (!MicClock(0x30c, TRUE) || !MicClock(0x30d, TRUE))
        return 2;
    MicClocksOn = TRUE;
    LogPrint("[%6lu ms] mic: votes and TX clocks given\n", ElapsedMs());
    if (!RouteAudio())
        return 3;
    if (!MicReset() || !MicSwrPins() || !MicTxClocks() || !MicMaster())
        return 4;
    Sleep(5000);
    if (!(CodecDev = CodecWait()))
        return 5;
    SwrWrite(0xf, 0x41, 0x04, 0xf); /* SCP_INT_STATUS_MASK_1, broadcast */
    Sleep(10000);
    {
        UCHAR a = 0, b = 0;
        SwrRead(CodecDev, 0x3401, &a);
        SwrRead(CodecDev, 0x3402, &b);
        LogPrint("mic: codec chip id %#x %#x\n", a, b);
    }
    ULONG id0 = ReadMicReg(&MVa, 0x0c0) & 0xff, id1 = ReadMicReg(&MVa, 0x0c4) & 0xff;
    LogPrint("mic: bolero core id %#lx %#lx\n", id0, id1);
    if (!CodecInit())
        return 6;
    if (!MicDspPath(st) || !MicDspPort(st))
        return 7;
    if (!MicBias1())
        return 8;
    if (!DmicOn())
        return 9;
    return 10;
}

/* ReadPos marks the end of captured data. Requeue each completed
   period after copying it, in order, to the endpoint buffer. */
static BOOLEAN MicOn, MicUnmuted, MicSettled;
static ULONG MicT0, MicNext, MicRuns;
BOOLEAN MicForCall;

VOID MicCapStop(VOID)
{
    if (!MicOn)
        return;
    MicDown();
    ExSetTimerResolution(0, FALSE);
    MicOn = FALSE;
    RingRelease(&MicShared);
    SaveValue(L"MicReads", MicReadsDone);
    SaveValue(L"MicErrors", MicReadErrors);
    LogPrint("[%6lu ms] mic endpoint: stopped (%lu reads, %lu errors)\n", ElapsedMs(), MicReadsDone, MicReadErrors);
    LogFlush();
}

static BOOLEAN MicCapStart(VOID)
{
    OP8_AUDIO_SHARED *s = MicShared;
    ULONG st = 0, run[3] = {0, 0, 0}, t0 = ElapsedMs(), step;
    if (!s)
        return FALSE;
    step = MicUp(&st);
    if (step != 10)
        goto failed;
    MicReady = 0;
    MicReadsDone = 0;
    MicReadErrors = 0;
    if (!AprCallEx(APR_SVC_ASM, MIC_STREAM_PORT, ASM_SESSION_CMD_RUN_V2, run, sizeof(run), 0, &st))
        goto failed;
    for (ULONG p = 0; p < MIC_PERIODS; p++)
        if (!MicRead(p)) {
            step = 11;
            st = ~0u;
            goto failed;
        }
    MicOn = TRUE;
    MicUnmuted = MicSettled = FALSE;
    MicT0 = ElapsedMs();
    MicNext = 0;
    MicRuns++;
    ExSetTimerResolution(5000, TRUE);
    SaveValue(L"MicRuns", MicRuns);
    SaveValue(L"MicErr", 0);
    SaveValue(L"MicStartMs", ElapsedMs() - t0);
    LogPrint("[%6lu ms] mic endpoint: streaming after %lu ms\n", ElapsedMs(), ElapsedMs() - t0);
    return TRUE;
failed:
    LogPrint("[%6lu ms] mic endpoint: could not start (step %lu, DSP status %#lx)\n", ElapsedMs(), step, st);
    MicDown();
    s->Error = (LONG)step;
    SaveValue(L"MicErr", step);
    RingRelease(&MicShared);
    return FALSE;
}

static VOID MicPump(VOID)
{
    OP8_AUDIO_SHARED *s = MicShared;
    ULONG el = ElapsedMs() - MicT0;
    if (!MicUnmuted && el >= 50)
        MicUnmuted = DmicUnmute();
    if (!MicSettled && el >= 300)
        MicSettled = DmicSettled();
    GlPump();
    for (ULONG k = 0; k < MIC_PERIODS && (MicReady & (1u << MicNext)); k++) {
        InterlockedAnd((volatile LONG *)&MicReady, ~(LONG)(1u << MicNext));
        ULONG bytes = MicSizes[MicNext];
        if (bytes > MIC_PERIOD_BYTES)
            bytes = MIC_PERIOD_BYTES;
        if (s && s->Ring && s->RingBytes >= MIC_PERIOD_BYTES && bytes) {
            ULONG at = s->ReadPos % s->RingBytes;
            if (at + bytes > s->RingBytes)
                at = 0;
            RtlCopyMemory(s->Ring + at, MicBuf + 4096 * MicNext, bytes);
            __asm__ volatile("dsb sy" ::: "memory");
            s->ReadPos = (at + bytes) % s->RingBytes;
            s->ReadTotal += bytes;
            s->LastAdvance = KeQueryInterruptTime();
        }
        MicRead(MicNext);
        MicNext = (MicNext + 1) % MIC_PERIODS;
    }
}

ULONG MicStep(VOID)
{
    OP8_AUDIO_SHARED *s = ReadPointerAcquire((PVOID volatile *)&MicShared);
    BOOLEAN want = s && s->State && !MicStopAsked;
    if (MicOn) {
        if (!want) {
            MicCapStop();
            return 100000;
        }
        MicPump();
        return 1000;
    }
    if (s && !want)
        RingRelease(&MicShared);
    if (want && !MicForCall && MicCapStart())
        return 1000;
    return 100000;
}
