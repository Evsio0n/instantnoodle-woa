/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_sound.c). Modified 2026-12-02 to 2026-12-24; see NOTICE.md
 * and LICENSES/APSL-2.0.txt. */
/*
 * \Callback\Op8Audio hands the worker one WaveRT buffer per direction.
 * Feed six 5 ms stereo periods through the guard. During the three-second
 * hold feed silence, then power down and report render and guard counters.
 * The callback only requests state changes and waits briefly on STOP.
 */
#include "op8adsp.h"
#include "aprlink.h"
#include "afe.h"
#include "stream.h"
#include "amp.h"
#include "guard.h"
#include "ring.h"

#define ASM_DATA_CMD_WRITE_V2 0x00010DABu
#define WRITE_TOKEN           0x80000000u

static PCALLBACK_OBJECT RingCbObj;
static PVOID RingCbReg;
static OP8_AUDIO_SHARED *volatile RingShared;
static volatile LONG RingStopAsked;
static BOOLEAN RingOn, RingFeeding, RingAmpFailed;
static BOOLEAN RingForCall; /* the port, the stream and the amplifiers stay up as if Windows were playing */
static ULONG RingRuns, RingPeriods, RingIdleSince;
static const ULONG RingPf = 240, RingQ = 6, RingHoldMs = 3000, RingGainDb = 0;

OP8_AUDIO_SHARED *volatile MicShared;
volatile LONG MicStopAsked;

static VOID RingCallback(PVOID ctx, PVOID op, PVOID arg)
{
    UNREFERENCED_PARAMETER(ctx);
    OP8_AUDIO_SHARED *s = (OP8_AUDIO_SHARED *)arg;
    if (!s || s->Magic != OP8_AUDIO_MAGIC)
        return;
    /* Claim the buffer before publishing it, even if STOP beats the worker. */
    if ((ULONG_PTR)op == OP8_AUDIO_RUN || (ULONG_PTR)op == OP8_AUDIO_CAPTURE_RUN) {
        BOOLEAN mic = (ULONG_PTR)op == OP8_AUDIO_CAPTURE_RUN;
        InterlockedExchange(&s->Streaming, 1);
        InterlockedExchange(mic ? &MicStopAsked : &RingStopAsked, 0);
        InterlockedExchangePointer((PVOID volatile *)(mic ? &MicShared : &RingShared), s);
    } else if ((ULONG_PTR)op == OP8_AUDIO_CAPTURE_STOP) {
        InterlockedExchange(&MicStopAsked, 1);
        for (ULONG i = 0; i < 300 && s->Streaming; i++) {
            LARGE_INTEGER t;
            t.QuadPart = -10000;
            KeDelayExecutionThread(KernelMode, FALSE, &t);
        }
    } else if ((ULONG_PTR)op == OP8_AUDIO_STOP) {
        InterlockedExchange(&RingStopAsked, 1);
        for (ULONG i = 0; i < 100 && s->Streaming; i++) {
            LARGE_INTEGER t;
            t.QuadPart = -10000;
            KeDelayExecutionThread(KernelMode, FALSE, &t);
        }
    }
}

VOID RingRelease(OP8_AUDIO_SHARED *volatile *slot)
{
    OP8_AUDIO_SHARED *s = InterlockedExchangePointer((PVOID volatile *)slot, NULL);
    if (s)
        InterlockedExchange(&s->Streaming, 0);
}

VOID RingAttach(VOID)
{
    UNICODE_STRING n;
    RtlInitUnicodeString(&n, OP8_AUDIO_CALLBACK);
    OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa, &n, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
    NTSTATUS s = ExCreateCallback(&RingCbObj, &oa, TRUE, TRUE);
    if (NT_SUCCESS(s))
        RingCbReg = ExRegisterCallback(RingCbObj, RingCallback, NULL);
    LogPrint(
        "[%6lu ms] ring: callback %#lx registered %p; %lu frames x %lu queued, hold %lu ms, gain +%lu dB before the guard\n",
        ElapsedMs(), (ULONG)s, RingCbReg, RingPf, RingQ, RingHoldMs, RingGainDb);
}

VOID RingDetach(VOID)
{
    if (RingCbReg)
        ExUnregisterCallback(RingCbReg);
    /* Release any RUN published during worker shutdown. */
    RingRelease(&RingShared);
    RingRelease(&MicShared);
    if (RingCbObj)
        ObDereferenceObject(RingCbObj);
    RingCbReg = NULL;
    RingCbObj = NULL;
}

static BOOLEAN RingWrite(ULONG period)
{
    ULONG64 a = BufDsp + 4096ull * period;
    ULONG w[8] = {(ULONG)a, (ULONG)(a >> 32), MapHandle, RingPf * 4, period, 0, 0, 0};
    for (ULONG tries = 0; tries < 20; tries++) {
        if (AprSend(APR_SVC_ASM, STREAM_PORT, WRITE_TOKEN | period, ASM_DATA_CMD_WRITE_V2, w, sizeof(w)))
            return TRUE;
        GlPump();
        Sleep(500);
    }
    return FALSE;
}

static VOID RingFill(ULONG period) /* the next period of the ring through the guard, or silence */
{
    OP8_AUDIO_SHARED *s = RingShared;
    SHORT *d = (SHORT *)(Buf + 4096 * period);
    ULONG bytes = RingPf * 4;
    if (RingFeeding && s && s->Ring && s->RingBytes >= bytes && !RingStopAsked && s->State) {
        ULONG at = s->ReadPos % s->RingBytes;
        if (at + bytes > s->RingBytes)
            at = 0;
        RtlCopyMemory(d, s->Ring + at, bytes);
        s->ReadPos = (at + bytes) % s->RingBytes;
        s->ReadTotal += bytes;
        s->LastAdvance = KeQueryInterruptTime();
        RingPeriods++;
    } else
        RtlZeroMemory(d, bytes);
    GuardProcess(d, RingPf);
    __asm__ volatile("dsb sy" ::: "memory");
}

static VOID RingCool(VOID) /* after the hold: amplifiers powered down (set up), stream closed, AFE off */
{
    if (!RingOn)
        return;
    if (!RingAmpFailed)
        AmpPowerDown();
    StreamOff();
    AfeOff();
    ExSetTimerResolution(0, FALSE);
    KeSetPriorityThread(KeGetCurrentThread(), 8);
    RingOn = FALSE;
    SaveValue(L"RingPeriods", RingPeriods);
    SaveValue(L"Underflows", Underflows);
    SaveValue(L"GuardLeastGain", (ULONG)(Gd.leastGain >> 14));
    SaveValue(L"GuardLimited", Gd.limited);
    LogPrint(
        "[%6lu ms] ring: cooled after %lu periods (%lu done, %lu write errors, %lu underflows; guard least gain %lu/65536, %lu frames limited)\n",
        ElapsedMs(), RingPeriods, WriteDone, WriteErr, Underflows, (ULONG)(Gd.leastGain >> 14), Gd.limited);
    LogFlush();
}

VOID RingStop(VOID) /* Serve calls AmpStop after detaching the callback. */
{
    RingCool();
    RingRelease(&RingShared);
    RingFeeding = FALSE;
}

/* feeding: for the endpoint, which asked to run. Not feeding: for a call, on silence until the endpoint plays. */
static BOOLEAN RingStart(BOOLEAN feeding)
{
    OP8_AUDIO_SHARED *s = feeding ? RingShared : NULL;
    ULONG st = 0, err = 0, t0 = ElapsedMs();
    if (feeding && !s)
        return FALSE;
    if (!PortOn && AfeOn(&st) != 4)
        err = 1;
    else if (!RouteAudio())
        err = 2;
    else if (!AmpPrepare())
        err = 3;
    else if (!StreamOn(&st))
        err = 4;
    if (err) {
        LogPrint("[%6lu ms] ring: could not start (step %lu, DSP status %#lx)\n", ElapsedMs(), err, st);
        StreamOff();
        AmpStop();
        AfeOff();
        SaveValue(L"RingErr", err);
        LogFlush();
        if (s) {
            s->Error = (LONG)err;
            RingRelease(&RingShared);
        }
        return FALSE;
    }
    ExSetTimerResolution(5000, TRUE);
    KeSetPriorityThread(KeGetCurrentThread(), 24);
    Returned = 0;
    WriteDone = 0;
    WriteErr = 0;
    Underflows = 0;
    RingPeriods = 0;
    GuardReset(RingGainDb);
    RingFeeding = feeding;
    RingIdleSince = ElapsedMs();
    for (ULONG p = 0; p < RingQ; p++) {
        RingFill(p);
        RingWrite(p);
    }
    RingAmpFailed = !AmpStart();
    RingOn = TRUE; /* ASM still owns the periods and needs pumping and teardown. */
    if (RingAmpFailed) {
        if (s)
            s->Error = 5;
        SaveValue(L"RingErr", 5);
        LogPrint("[%6lu ms] ring: amplifier start failed (step 5), continuing DSP periods\n", ElapsedMs());
        LogFlush();
        return FALSE;
    }
    RingRuns++;
    SaveValue(L"RingRuns", RingRuns);
    SaveValue(L"RingErr", 0);
    SaveValue(L"RingStartMs", ElapsedMs() - t0);
    LogPrint("[%6lu ms] ring: cold start in %lu ms (amplifiers on%s)\n", ElapsedMs(), ElapsedMs() - t0,
             feeding ? "" : ", for a call");
    return TRUE;
}

static VOID RingPump(VOID)
{
    GlPump();
    ULONG r = InterlockedExchange((volatile LONG *)&Returned, 0);
    for (ULONG p = 0; p < RingQ; p++)
        if (r >> p & 1) {
            RingFill(p);
            RingWrite(p);
        }
}

/* one serve-loop step: returns the sleep (us) the loop should take */
ULONG RingStep(VOID)
{
    OP8_AUDIO_SHARED *s = ReadPointerAcquire((PVOID volatile *)&RingShared);
    BOOLEAN want = s && s->State && !RingStopAsked;
    if (s && !want)
        RingRelease(&RingShared);
    if (RingOn) {
        if (want && !RingFeeding) { /* back during the hold: no start needed */
            RingFeeding = TRUE;
            if (RingAmpFailed)
                s->Error = 5;
            else {
                RingRuns++;
                SaveValue(L"RingRuns", RingRuns);
            }
        } else if (!want && RingFeeding) { /* the endpoint stopped: the hold begins */
            RingFeeding = FALSE;
            RingIdleSince = ElapsedMs();
            SaveValue(L"RingPeriods", RingPeriods);
            SaveValue(L"Underflows", Underflows);
        } else if (!want && !RingForCall && ElapsedMs() - RingIdleSince >= RingHoldMs) {
            RingCool();
            return 100000;
        }
        RingPump();
        return 1000;
    }
    if (want && (RingStart(TRUE) || RingOn))
        return 1000;
    return 100000;
}

VOID RingOrLinkPump(VOID)
{
    if (RingOn)
        RingPump();
    else
        GlPump();
}

BOOLEAN RingCallStart(ULONG route)
{
    RingForCall = TRUE;
    if (RingOn) {
        AmpSwitch(route);
        return TRUE;
    }
    AmpWant(route);
    return RingStart(FALSE);
}

VOID RingCallEnd(VOID)
{
    RingForCall = FALSE;
    /* Nothing playing: the path cools at once rather than after its hold. */
    if (RingOn && !RingFeeding)
        RingCool();
    if (RingOn)
        AmpSwitch(ROUTE_BOTH);
    else
        AmpWant(ROUTE_BOTH);
}
