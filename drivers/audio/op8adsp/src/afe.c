/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_adsp.c, hk_sound.c). Modified 2026-12-02 to 2026-12-18;
 * see NOTICE.md and LICENSES/APSL-2.0.txt. */
/*
 * Configure the tertiary MI2S speaker pins and request a 3.072 MHz
 * bit clock and 48 kHz stereo port over APR. The microphone uses the
 * same AFE parameter messages with a separate codec DMA port.
 */
#include "op8adsp.h"
#include "aprlink.h"
#include "afe.h"

#define AFE_PORT_CMD_SET_PARAM_V2 0x000100EFu
#define AFE_SVC_CMD_SET_PARAM     0x000100F3u
#define AFE_PARAM_ID_I2S_CONFIG   0x0001020Du
#define CLK_TER_MI2S_IBIT         0x104u
#define TLMM_WEST                 0x0f100000ULL

BOOLEAN AfeServiceParam(ULONG module, ULONG param, const VOID *data, USHORT size, ULONG *status)
{
    UCHAR p[16 + 12 + 64] = {0};
    ULONG psize = 12u + size;
    USHORT ps = size;
    if (size > 64)
        return FALSE;
    RtlCopyMemory(p, &psize, 4); /* payload size; address 0, handle 0: in band */
    RtlCopyMemory(p + 16, &module, 4);
    RtlCopyMemory(p + 20, &param, 4);
    RtlCopyMemory(p + 24, &ps, 2);
    RtlCopyMemory(p + 28, data, size);
    return AprCall(APR_SVC_AFE, AFE_SVC_CMD_SET_PARAM, p, 28u + size, status);
}

BOOLEAN AfePortParam(USHORT port, ULONG module, ULONG param, const VOID *data, USHORT size, ULONG *status)
{
    UCHAR p[16 + 12 + 64] = {0};
    USHORT psize = (USHORT)(12u + size), ps = size;
    if (size > 64)
        return FALSE;
    RtlCopyMemory(p, &port, 2);
    RtlCopyMemory(p + 2, &psize, 2);
    RtlCopyMemory(p + 16, &module, 4);
    RtlCopyMemory(p + 20, &param, 4);
    RtlCopyMemory(p + 24, &ps, 2);
    RtlCopyMemory(p + 28, data, size);
    return AprCall(APR_SVC_AFE, AFE_PORT_CMD_SET_PARAM_V2, p, 28u + size, status);
}

static volatile UCHAR *Tlmm; /* WEST tile, GPIO 133..137 */

static const struct {
    ULONG pin, cfg;
    PCSTR name;
} MiPins[4] = {
    {133, 1u << 2 | 3u << 6, "133 bit clock"},
    {135, 1u << 2 | 3u << 6, "135 word select"},
    {134, 1u << 2 | 3u << 6, "134 data in"},
    {137, 3u << 2 | 3u << 6, "137 data out"},
};

static ULONG MiSaved[4][2];
static BOOLEAN MiTaken, ClockOn;
BOOLEAN PortOn;

static ULONG PinOff(ULONG pin) { return 0x1000u * (pin - 133); }

static VOID PinsOn(VOID)
{
    if (!Tlmm && !(Tlmm = MapRegisters(TLMM_WEST + 0x1000u * 133, 0x5000)))
        return;
    for (ULONG i = 0; i < 4; i++) {
        if (!MiTaken) {
            MiSaved[i][0] = ReadReg(Tlmm, PinOff(MiPins[i].pin));
            MiSaved[i][1] = ReadReg(Tlmm, PinOff(MiPins[i].pin) + 4);
        }
        WriteReg(Tlmm, PinOff(MiPins[i].pin) + 4, 0);
        WriteReg(Tlmm, PinOff(MiPins[i].pin), MiPins[i].cfg);
        LogPrint("  pin %s: cfg %#lx -> %#lx (io was %#lx)\n", MiPins[i].name, MiSaved[i][0],
                 ReadReg(Tlmm, PinOff(MiPins[i].pin)), MiSaved[i][1]);
    }
    MiTaken = TRUE;
}

static VOID PinsBack(VOID)
{
    if (!Tlmm || !MiTaken)
        return;
    for (ULONG i = 0; i < 4; i++) {
        WriteReg(Tlmm, PinOff(MiPins[i].pin), MiSaved[i][0]);
        WriteReg(Tlmm, PinOff(MiPins[i].pin) + 4, MiSaved[i][1] & 2);
    }
    MiTaken = FALSE;
    LogPrint("  pins back to cfg %#lx %#lx %#lx %#lx\n", MiSaved[0][0], MiSaved[1][0], MiSaved[2][0], MiSaved[3][0]);
}

/* Serve calls AfeOff on exit. Only when AfeOn was never entered (no playback
   attempt, or capture alone) does that publish the three pin counters. */
static BOOLEAN RenderAttempted;

static ULONG Activity(ULONG pin)
{
    if (!Tlmm && !(Tlmm = MapRegisters(TLMM_WEST + 0x1000u * 133, 0x5000)))
        return ~0u;
    ULONG last = ReadReg(Tlmm, PinOff(pin) + 4) & 1, flips = 0;
    for (ULONG i = 0; i < 20000; i++) {
        ULONG now = ReadReg(Tlmm, PinOff(pin) + 4) & 1;
        flips += now != last;
        last = now;
    }
    return flips;
}

static VOID ShowActivity(PCSTR when)
{
    ULONG a = Activity(133), b = Activity(135), c = Activity(137);
    LogPrint("[%6lu ms] pins %s: bit clock %lu, word select %lu, data out %lu transitions in 20000 reads\n",
             ElapsedMs(), when, a, b, c);
    SaveValue(L"ActBclk", a);
    SaveValue(L"ActWs", b);
    SaveValue(L"ActData", c);
}

ULONG AfeOn(ULONG *dspStatus)
{
    struct {
        ULONG version, id, hz;
        USHORT attr, root;
        ULONG enable;
    } clk = {1, CLK_TER_MI2S_IBIT, 48000u * 2 * 32, 1, 0, 1};

    struct {
        ULONG version;
        USHORT bits, channel_mode, mono_stereo, ws_src;
        ULONG rate;
        USHORT data_format, reserved;
    } i2s = {1, 24, 2, 1, 1, 48000, 0, 0};

    USHORT start[2] = {PORT_TERT_MI2S_RX, 0};
    RenderAttempted = TRUE;
    PinsOn();
    if (!AfeServiceParam(AFE_MODULE_CLOCK_SET, AFE_PARAM_ID_CLOCK_SET, &clk, (USHORT)sizeof(clk), dspStatus))
        return 1;
    ClockOn = TRUE;
    LogPrint("[%6lu ms] afe: bit clock 0x104 at 3.072 MHz on\n", ElapsedMs());
    if (!AfePortParam(PORT_TERT_MI2S_RX, AFE_MODULE_AUDIO_DEV_INTERFACE, AFE_PARAM_ID_I2S_CONFIG, &i2s,
                      (USHORT)sizeof(i2s), dspStatus))
        return 2;
    LogPrint("[%6lu ms] afe: port 0x1004 I2S config taken\n", ElapsedMs());
    if (!AprCall(APR_SVC_AFE, AFE_PORT_CMD_DEVICE_START, start, sizeof(start), dspStatus))
        return 3;
    PortOn = TRUE;
    LogPrint("[%6lu ms] afe: port 0x1004 started\n", ElapsedMs());
    return 4;
}

VOID AfeOff(VOID)
{
    ULONG st = 0;
    USHORT stop[2] = {PORT_TERT_MI2S_RX, 0};

    struct {
        ULONG version, id, hz;
        USHORT attr, root;
        ULONG enable;
    } clk = {1, CLK_TER_MI2S_IBIT, 48000u * 2 * 32, 1, 0, 0};

    if (PortOn) {
        PortOn = !AprCall(APR_SVC_AFE, AFE_PORT_CMD_DEVICE_STOP, stop, sizeof(stop), &st);
        LogPrint("[%6lu ms] afe: port stop status %#lx\n", ElapsedMs(), st);
    }
    if (ClockOn) {
        ClockOn = !AfeServiceParam(AFE_MODULE_CLOCK_SET, AFE_PARAM_ID_CLOCK_SET, &clk, (USHORT)sizeof(clk), &st);
        LogPrint("[%6lu ms] afe: clock off status %#lx\n", ElapsedMs(), st);
    }
    if (!RenderAttempted)
        ShowActivity("after stop");
    PinsBack();
}
