/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_mic.c). Modified 2026-12-23 to 2026-12-24; see NOTICE.md and LICENSE-APSL-2.0.txt. */
/*
 * A call's sound (order of the commands as Android's dsp/q6voice.c and dsp/voice_mhi.c).
 * The modem's voice and the DSP's exchange their packets by themselves: over the modem's MHI channels the DSP drives
 * (sat.c carries its requests for them) and a mailbox, memory both read and write. The processor's side
 *   1. tells the DSP's voice manager (MVM) where the mailbox is, once per run of the modem: 128 KB in one piece below
 *      4 GB, never touched by the processor after it is cleared; for the DSP at PA | 1 << 32 through its stream 0x1801
 *      (stream.c checks the firmware's route first), for the modem at its physical address, which op8mdm's window
 *      covers. Until the DSP has taken it no session is made: a call without it has no sound.
 *   2. while a call wants its sound (op8mdm says so): the route, the playback path and the microphone's path up, then
 *      the sessions in the order of Android's voc_start_voice_call(): MVM and CVS passive under the name of the modem's
 *      voice on this SoC ("11C05000" for the first subscription's calls, "11DC5000" for the second's), CVP from the
 *      microphone's port to the speakers' port, no calibration; START VOICE. At the call's end the same down, the
 *      speakers' route back.
 * The DSP mixes the call into the speakers' port after our guard (guard.c), so a call is never played at the speakers'
 * own level: on the earpiece, or hands-free on both chips with the earpiece profile's boost and gain. Without that
 * profile there is no call sound. The endpoint's recording stops for the length of a call and starts again after it.
 * To op8mdm: Sound 0 down, 1 coming, 2 up, 3 failed (Step: 1 playback path, 2 route, 3 microphone, 4 MVM, 5 CVS,
 * 6 dual control, 7 CVP, 8 CVP enable, 9 attach, 10 START VOICE; Status the DSP's).
 */
#include "op8adsp.h"
#include "aprlink.h"
#include "stream.h"
#include "amp.h"
#include "ring.h"
#include "mic.h"
#include "sat.h"
#include "voice.h"

#define APR_SVC_MVM            9
#define APR_SVC_CVS            10
#define APR_SVC_CVP            11
#define VSS_IVERSION_CMD_GET   0x00011378u
#define VSS_IVERSION_RSP_GET   0x00011379u
#define VSS_SET_MAILBOX_MEMORY 0x0001333Bu
#define VOICE_MAILBOX_BYTES    0x20000u
#define VOICE_TX_PORT          0xb037u
#define VOICE_RX_PORT          0x1004u

static BOOLEAN VoiceUp, VoiceMicUp, VoiceFailed, VoiceVersion;
static ULONG VoiceRouteAsked; /* the route last tried for this call */
static USHORT VoiceMvm, VoiceCvs, VoiceCvp;
static ULONG VoiceOf, VoiceCvsOf; /* the subscription the path is up for; the one a kept CVS session belongs to */
static ULONG VoiceRun, MailboxRun, MailboxNext, VoiceStatus, VoiceCalls;
static PUCHAR Mailbox;
static ULONG64 MailboxPa;

static VOID VoiceWait(ULONG ms)
{
    for (ULONG until = ElapsedMs() + ms; ElapsedMs() < until && !GlBroken();) {
        RingOrLinkPump();
        Sleep(1000);
    }
}

/* One command and its result; the DSP says "accepted" first (0x100be), which is passed over. `handle': the session made. */
static BOOLEAN VoiceCmd(PCSTR what, UCHAR svc, USHORT port, ULONG opcode, const VOID *payload, ULONG plen,
                        USHORT *handle)
{
    ULONG token = AprBegin(), status;
    USHORT from;
    for (ULONG until = ElapsedMs() + 1000; !AprSend(svc, port, token, opcode, payload, plen);) {
        if (ElapsedMs() > until || GlBroken()) {
            VoiceStatus = ~0u;
            LogPrint("[%6lu ms] voice: %s: not sent\n", ElapsedMs(), what);
            return FALSE;
        }
        RingOrLinkPump();
        Sleep(2000);
    }
    for (ULONG until = ElapsedMs() + 2000; ElapsedMs() < until && !GlBroken();) {
        RingOrLinkPump();
        if (AprAnswered(token, opcode, &status, &from)) {
            VoiceStatus = status;
            if (status) {
                LogPrint("[%6lu ms] voice: %s: REFUSED, status %#lx\n", ElapsedMs(), what, status);
                return FALSE;
            }
            if (handle)
                *handle = from;
            LogPrint("[%6lu ms] voice: %s: done%s\n", ElapsedMs(), what, handle ? " (a handle)" : "");
            return TRUE;
        }
        Sleep(1000);
    }
    VoiceStatus = ~0u;
    LogPrint("[%6lu ms] voice: %s: no answer\n", ElapsedMs(), what);
    return FALSE;
}

/* a parameter of the vocproc, in the command: no memory handle, no address, the size, the module, the parameter, its data */
static BOOLEAN VoiceParam(PCSTR what, ULONG param, const VOID *data, USHORT size)
{
#pragma pack(push, 1)

    struct {
        ULONG mem_handle;
        ULONG64 mem_address;
        ULONG mem_size, module, param;
        USHORT size, reserved;
        UCHAR data[64];
    } c;

#pragma pack(pop)
    if (size > sizeof(c.data))
        return FALSE;
    RtlZeroMemory(&c, sizeof(c));
    c.mem_size = 12u + size;
    c.module = 0x0001316Eu;
    c.param = param;
    c.size = size;
    RtlCopyMemory(c.data, data, size);
    return VoiceCmd(what, APR_SVC_CVP, VoiceCvp, 0x0001133Du, &c, 16u + 12u + size, NULL);
}

static VOID VoiceStop(VOID)
{
    USHORT cvp = VoiceCvp;
    LogPrint("[%6lu ms] voice: the sound's path down\n", ElapsedMs());
    if (!GlBroken() && GlinkIsUp()) {
        if (VoiceMvm) {
            VoiceCmd("stop voice", APR_SVC_MVM, VoiceMvm, 0x00011192u, NULL, 0, NULL);
            if (VoiceCvp)
                VoiceCmd("CVP detached", APR_SVC_MVM, VoiceMvm, 0x0001123Fu, &cvp, sizeof(cvp), NULL);
        }
        if (VoiceCvp) {
            VoiceCmd("CVP disable", APR_SVC_CVP, VoiceCvp, 0x000110E1u, NULL, 0, NULL);
            VoiceCmd("CVP destroyed", APR_SVC_CVP, VoiceCvp, 0x0001003Cu, NULL, 0, NULL);
        }
        /* After a call the DSP may refuse this for a moment (the modem's side still closing), and then the next call's
           CVS session is refused too. So: again a little later, and if it still will not go, the handle is kept for
           the next call. */
        if (VoiceCvs) {
            BOOLEAN gone = FALSE;
            for (ULONG tries = 0; tries < 4 && !gone; tries++) {
                if (tries)
                    VoiceWait(500);
                gone = VoiceCmd("CVS destroyed", APR_SVC_CVS, VoiceCvs, 0x0001003Cu, NULL, 0, NULL);
            }
            if (gone)
                VoiceCvs = 0;
            else
                LogPrint("[%6lu ms] voice: the CVS session stays, for the next call\n", ElapsedMs());
        }
        if (VoiceMvm)
            VoiceCmd("MVM destroyed", APR_SVC_MVM, VoiceMvm, 0x0001003Cu, NULL, 0, NULL);
    }
    VoiceMvm = VoiceCvp = 0;
    /* the speakers' route again; nothing playing: the path cools at once rather than after its hold */
    RingCallEnd();
    if (VoiceMicUp) {
        MicDown();
        VoiceMicUp = FALSE;
    }
    MicForCall = FALSE;
    VoiceUp = FALSE;
    PubSound = 0;
    PubRoute = 0;
    LogFlush();
}

static BOOLEAN VoiceFail(ULONG step, ULONG status)
{
    LogPrint("[%6lu ms] voice: NO CALL SOUND: stopped at step %lu, status %#lx\n", ElapsedMs(), step, status);
    VoiceStop();
    VoiceFailed = TRUE; /* (not again for this call) */
    PubStep = step;
    PubStatus = status;
    PubSound = 3;
    return FALSE;
}

static BOOLEAN VoiceStart(ULONG of)
{
#pragma pack(push, 1)

    struct {
        USHORT direction, tx_port;
        ULONG tx_topology;
        USHORT rx_port;
        ULONG rx_topology, profile, mode;
        USHORT ec_port;
        CHAR name[20];
    } create;

    struct {
        ULONG port;
        USHORT channels, bits;
        ULONG rate;
        UCHAR map[8];
    } media;

    struct {
        USHORT direction;
        ULONG value;
        USHORT ramp;
    } volume = {1, 5, 20};

    struct {
        USHORT direction, flag, ramp;
    } mute = {0, 0, 20};

#pragma pack(pop)

    struct {
        ULONG channels, bits;
        UCHAR map[8];
    } info;

    static const CHAR names[2][20] = {"11C05000", "11DC5000"};
    CHAR name[20];
    USHORT one = 1, cvp;
    ULONG st = 0, tty = 0, step, t0 = ElapsedMs();
    ULONG route = WantSpeaker && HandsfreeCan() ? ROUTE_HANDSFREE : ROUTE_EARPIECE;

    RtlCopyMemory(name, names[of == 2], sizeof(name));
    VoiceOf = of;
    LogPrint("[%6lu ms] voice: a call (%lu) of subscription %lu: the sound's path up\n", ElapsedMs(), ++VoiceCalls, of);
    VoiceUp = TRUE;
    PubSound = 1;
    PubStep = 0;
    PubStatus = 0;
    VoiceStatus = 0;
    /* the earpiece, or hands-free when asked and possible (before the first set-up of the amplifiers it is not known:
       VoiceStep() then switches once they are); the port, the stream and the amplifier kept up as if Windows were playing */
    MicCapStop();
    MicForCall = TRUE;
    if (!RingCallStart(route))
        return VoiceFail(1, 0);
    if (!AmpRouteIs(route))
        return VoiceFail(2, 0);
    VoiceRouteAsked = route;
    PubRoute = route;
    /* the microphone's path, as for a recording: unmuted after 50 ms, settled after 300 ms */
    VoiceMicUp = TRUE;
    step = MicUp(&st);
    if (step != 10)
        return VoiceFail(3, st ? st : step);
    VoiceWait(50);
    DmicUnmute();
    VoiceWait(250);
    DmicSettled();
    VoiceWait(300);
    if (!VoiceCmd("MVM passive session", APR_SVC_MVM, 0, 0x000110FFu, name, sizeof(name), &VoiceMvm))
        return VoiceFail(4, VoiceStatus);
    /* (a CVS session the DSP would not destroy after the last call is still ours: see VoiceStop()) */
    if (VoiceCvs && VoiceCvsOf != of) { /* the other subscription's: of no use here, one more try to end it */
        VoiceCmd("the other card's CVS destroyed", APR_SVC_CVS, VoiceCvs, 0x0001003Cu, NULL, 0, NULL);
        VoiceCvs = 0;
    }
    VoiceCvsOf = of;
    if (!VoiceCvs && !VoiceCmd("CVS passive session", APR_SVC_CVS, 0, 0x00011140u, name, sizeof(name), &VoiceCvs))
        return VoiceFail(5, VoiceStatus);
    if (!VoiceCmd("dual control", APR_SVC_MVM, VoiceMvm, 0x00011327u, &one, sizeof(one), NULL))
        return VoiceFail(6, VoiceStatus);
    RtlZeroMemory(&create, sizeof(create));
    create.direction = 2;
    create.tx_port = VOICE_TX_PORT;
    create.tx_topology = 0x00010F70u; /* VSS_IVOCPROC_TOPOLOGY_ID_NONE */
    create.rx_port = VOICE_RX_PORT;
    create.rx_topology = 0x00010F77u; /* ..._RX_DEFAULT */
    create.profile = 0x0001135Eu;     /* VSS_ICOMMON_CAL_NETWORK_ID_NONE */
    create.mode = 0x00010F7Cu;        /* VSS_IVOCPROC_VOCPROC_MODE_EC_INT_MIXING */
    create.ec_port = 0xffff;
    if (!VoiceCmd("CVP session, microphone to earpiece", APR_SVC_CVP, 0, 0x00013169u, &create, sizeof(create),
                  &VoiceCvp))
        return VoiceFail(7, VoiceStatus);
    /* As Android on this phone: one channel to the speakers' port, centre, in ALSA's
       format numbers (6 S24_LE, 2 S16_LE). These five are not needed for a sound; a refusal only costs a line. */
    RtlZeroMemory(&info, sizeof(info));
    info.channels = 1;
    info.bits = 6;
    info.map[0] = 3;
    VoiceParam("rx channels", 0x0001328Fu, &info, sizeof(info));
    RtlZeroMemory(&info, sizeof(info));
    info.channels = 1;
    info.bits = 2;
    info.map[0] = 1;
    VoiceParam("tx channels", 0x0001328Eu, &info, sizeof(info));
    RtlZeroMemory(&info, sizeof(info));
    info.channels = 1;
    info.bits = 6;
    info.map[0] = 3;
    VoiceParam("echo reference channels", 0x00013290u, &info, sizeof(info));
    RtlZeroMemory(&media, sizeof(media));
    media.port = VOICE_RX_PORT;
    media.channels = 1;
    media.bits = 6;
    media.rate = 48000;
    media.map[0] = 3;
    VoiceParam("rx port's format", 0x00013254u, &media, sizeof(media));
    RtlZeroMemory(&media, sizeof(media));
    media.port = VOICE_TX_PORT;
    media.channels = 1;
    media.bits = 2;
    media.rate = 48000;
    media.map[0] = 1;
    VoiceParam("tx port's format", 0x00013253u, &media, sizeof(media));
    VoiceCmd("topology commit", APR_SVC_CVP, VoiceCvp, 0x00013198u, NULL, 0, NULL);
    if (!VoiceCmd("CVP enable", APR_SVC_CVP, VoiceCvp, 0x000100C6u, NULL, 0, NULL))
        return VoiceFail(8, VoiceStatus);
    cvp = VoiceCvp;
    if (!VoiceCmd("CVP attached to MVM", APR_SVC_MVM, VoiceMvm, 0x0001123Eu, &cvp, sizeof(cvp), NULL))
        return VoiceFail(9, VoiceStatus);
    VoiceCmd("TTY off", APR_SVC_CVS, VoiceCvs, 0x00011196u, &tty, sizeof(tty), NULL);
    VoiceCmd("not muted", APR_SVC_CVS, VoiceCvs, 0x0001138Bu, &mute, sizeof(mute), NULL);
    /* as Android's call (the DSP refuses it without Android's calibration, which only costs a line of the log) */
    VoiceCmd("volume step", APR_SVC_CVP, VoiceCvp, 0x000112C2u, &volume, sizeof(volume), NULL);
    if (!VoiceCmd("START VOICE", APR_SVC_MVM, VoiceMvm, 0x00011190u, NULL, 0, NULL))
        return VoiceFail(10, VoiceStatus);
    PubSound = 2;
    LogPrint("[%6lu ms] voice: THE SOUND'S PATH IS UP (%lu ms)\n", ElapsedMs(), ElapsedMs() - t0);
    LogFlush();
    return TRUE;
}

/* The other route in the middle of a call: the amplifiers go down, get the fields and come up; the DSP's sessions stay. */
static VOID VoiceRoute(ULONG want)
{
    VoiceRouteAsked = want;
    if (want == ROUTE_HANDSFREE && !HandsfreeCan()) {
        LogPrint("[%6lu ms] voice: no hands-free with this amplifier set-up: the earpiece stays\n", ElapsedMs());
        return;
    }
    AmpSwitch(want);
    if (!AmpRouteIs(want)) {
        VoiceFail(2, 0);
        return;
    }
    PubRoute = want;
    LogPrint("[%6lu ms] voice: the call's sound is now on %s\n", ElapsedMs(),
             want == ROUTE_HANDSFREE ? "both speakers (hands-free)" : "the earpiece");
    LogFlush();
}

/* The mailbox, for this run of the modem. Its memory is never given back: the DSP and the modem know where it is. */
static VOID MailboxTell(ULONG run)
{
#pragma pack(push, 1)

    struct {
        ULONG64 adsp, pcie;
        ULONG size;
    } config;

#pragma pack(pop)
    ULONG st = 0;
    if (!Mailbox) {
        PHYSICAL_ADDRESS lo, hi, bd = {0};
        lo.QuadPart = 0x80000000LL;
        hi.QuadPart = 0xF7FFFFFFLL;
        Mailbox = MmAllocateContiguousMemorySpecifyCache(VOICE_MAILBOX_BYTES, lo, hi, bd, MmNonCached);
        if (!Mailbox) {
            LogPrint("[%6lu ms] voice: no memory for the mailbox\n", ElapsedMs());
            return;
        }
        RtlZeroMemory(Mailbox, VOICE_MAILBOX_BYTES);
        __asm__ volatile("dsb sy" ::: "memory");
        MailboxPa = (ULONG64)MmGetPhysicalAddress(Mailbox).QuadPart;
    }
    if (!RouteAudio()) {
        LogPrint("[%6lu ms] voice: the DSP's route is not the firmware's: the mailbox is not told\n", ElapsedMs());
        return;
    }
    config.adsp = MailboxPa | 1ull << 32;
    config.pcie = MailboxPa;
    config.size = VOICE_MAILBOX_BYTES;
    if (AprCallEx(APR_SVC_MVM, 0, VSS_SET_MAILBOX_MEMORY, &config, sizeof(config), 0, &st)) {
        MailboxRun = run;
        PubMailbox = run;
    }
    LogPrint("[%6lu ms] voice: the mailbox (%u KB at %#llx) for this run of the modem: the DSP says %#lx\n",
             ElapsedMs(), VOICE_MAILBOX_BYTES / 1024, MailboxPa, st);
    LogFlush();
}

/* The serve loop, every 100 ms. */
VOID VoiceStep(VOID)
{
    ULONG run = WantRun, call = WantCall, at = WantAt, now = ElapsedMs(), st = 0;
    if (!VoiceArmed)
        return;
    SatConfirm();
    if ((LONG)(now - at) > 3000)
        run = call = 0; /* the modem's driver has not spoken for 3 s: as if the modem were gone */
    if (!GlinkIsUp() || AdspReady != 1)
        return;
    if (!VoiceVersion) {
        VoiceVersion = TRUE;
        if (AprCallEx(APR_SVC_MVM, 0, VSS_IVERSION_CMD_GET, NULL, 0, VSS_IVERSION_RSP_GET, &st)) {
            CHAR v[17] = {0};
            RtlCopyMemory(v, LastWords, 16);
            for (ULONG i = 0; i < 16; i++)
                if (v[i] && (v[i] < 0x20 || v[i] > 0x7e))
                    v[i] = '?';
            LogPrint("[%6lu ms] voice: the DSP's voice service answers: version \"%s\"\n", ElapsedMs(), v);
        } else
            LogPrint("[%6lu ms] voice: no version from the DSP's voice service (status %#lx)\n", ElapsedMs(), st);
    }
    if (run != VoiceRun) {
        /* another run of the modem (or none): the old address of the mailbox means nothing to it, and no CVS session
           is left to keep */
        LogPrint("[%6lu ms] voice: the modem %s\n", ElapsedMs(), run ? "is up: a new run" : "is gone");
        if (VoiceUp)
            VoiceStop();
        VoiceRun = run;
        VoiceCvs = 0;
        MailboxRun = 0;
        PubMailbox = 0;
        MailboxNext = 0;
        VoiceFailed = FALSE;
    }
    if (run && MailboxRun != run && ElapsedMs() >= MailboxNext) {
        MailboxNext = ElapsedMs() + 5000;
        MailboxTell(run);
    }
    if (!call) {
        VoiceFailed = FALSE;
        if (PubSound == 3)
            PubSound = 0;
    }
    if (call && !VoiceUp && !VoiceFailed && run && MailboxRun == run)
        VoiceStart(call == 2 ? 2 : 1);
    else if (VoiceUp && (!call || (call == 2 ? 2u : 1u) != VoiceOf))
        VoiceStop(); /* (the other card's call: up again at the next step) */
    else if (call && VoiceUp && PubSound == 2 && (WantSpeaker ? ROUTE_HANDSFREE : ROUTE_EARPIECE) != VoiceRouteAsked)
        VoiceRoute(WantSpeaker ? ROUTE_HANDSFREE : ROUTE_EARPIECE);
}

VOID VoiceEnd(VOID)
{
    if (VoiceUp)
        VoiceStop();
}
