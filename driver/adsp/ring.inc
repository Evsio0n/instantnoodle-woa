/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_sound.c). Modified 2026-12-02 to 2026-12-11; see NOTICE.md and LICENSE-APSL-2.0.txt. */
/* op8adsp: the Windows "Speakers" endpoint's data (op8audio.sys, ..\op8audio\op8audio_shared.h). op8audio hands its WaveRT
   buffer over through \Callback\Op8Audio; while it asks to run, the serve loop keeps the ADSP stream fed from it.
     cold start: AFE on (no pin count), SMMU route, amplifiers set up (once per boot: power-down keeps the registers),
                 ASM/ADM stream, RingQueue periods of silence queued, amplifiers started (~50 ms in all)
     running:    each period the DSP gives back is refilled with the next RingPeriodFrames of the ring through the guard
                 (guard.inc: 200 Hz high-pass, power limits, -3 dBFS peak limiter, fade-in) and ReadPos advances
     warm hold:  after the endpoint stops, silence keeps the stream and the amplifiers running for HoldMs (default 3000),
                 so the next sound starts at once; then the amplifiers power down (still set up), the stream closes and
                 the AFE port stops.
   Defaults: 240 frames (5 ms) per period, 6 queued (30 ms at the DSP); the feeder runs at real-time priority 24 while
   streaming. Registry: RingRuns, RingPeriods, RingErr, RingStartMs (last cold start), Underflows, GuardLeastGain,
   GuardLimited; settings OutGainDb (extra gain 0..12 dB before the guard, default 0), RingPeriodFrames, RingQueue, HoldMs. */
#include "../windows-audio/op8audio_shared.h"

static PCALLBACK_OBJECT RingCbObj; static PVOID RingCbReg;
static OP8_AUDIO_SHARED *volatile RingShared;
static volatile LONG RingStopAsked;
static BOOLEAN RingOn, RingFeeding; static ULONG RingRuns, RingPeriods, RingPf = 240, RingQ = 6, RingHoldMs = 3000, RingIdleSince;
static ULONG RingGainDb;

static OP8_AUDIO_SHARED *volatile MicShared;
static volatile LONG MicStopAsked;
static VOID RingCallback(PVOID ctx, PVOID op, PVOID arg)
{
    UNREFERENCED_PARAMETER(ctx);
    OP8_AUDIO_SHARED *s = (OP8_AUDIO_SHARED *)arg;
    if (!s || s->Magic != OP8_AUDIO_MAGIC) return;
    if ((ULONG_PTR)op == OP8_AUDIO_RUN) { RingShared = s; InterlockedExchange(&RingStopAsked, 0); }
    else if ((ULONG_PTR)op == OP8_AUDIO_CAPTURE_RUN) { MicShared = s; InterlockedExchange(&MicStopAsked, 0); }
    else if ((ULONG_PTR)op == OP8_AUDIO_CAPTURE_STOP) {
        InterlockedExchange(&MicStopAsked, 1);
        for (ULONG i = 0; i < 300 && s->Streaming; i++) { LARGE_INTEGER t; t.QuadPart = -10000; KeDelayExecutionThread(KernelMode, FALSE, &t); }
    }
    else if ((ULONG_PTR)op == OP8_AUDIO_STOP) {
        InterlockedExchange(&RingStopAsked, 1);
        for (ULONG i = 0; i < 100 && s->Streaming; i++) { LARGE_INTEGER t; t.QuadPart = -10000; KeDelayExecutionThread(KernelMode, FALSE, &t); }
    }
}
static VOID RingAttach(VOID)
{
    UNICODE_STRING n; RtlInitUnicodeString(&n, OP8_AUDIO_CALLBACK);
    OBJECT_ATTRIBUTES oa; InitializeObjectAttributes(&oa, &n, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
    NTSTATUS s = ExCreateCallback(&RingCbObj, &oa, TRUE, TRUE);
    if (NT_SUCCESS(s)) RingCbReg = ExRegisterCallback(RingCbObj, RingCallback, NULL);
    RingGainDb = RegValue(L"OutGainDb", 0);
    RingPf = RegValue(L"RingPeriodFrames", 240); if (RingPf < 120 || RingPf > 960) RingPf = 240; RingPf &= ~3u;
    RingQ = RegValue(L"RingQueue", 6); if (RingQ < 3 || RingQ > PERIODS) RingQ = 6;
    RingHoldMs = RegValue(L"HoldMs", 3000);
    Say("[%6lu ms] ring: callback %#lx registered %p; %lu frames x %lu queued, hold %lu ms, gain +%lu dB before the guard\n", Ms(),
        (ULONG)s, RingCbReg, RingPf, RingQ, RingHoldMs, RingGainDb);
}
static VOID RingDetach(VOID)
{
    if (RingCbReg) ExUnregisterCallback(RingCbReg);
    if (RingCbObj) ObDereferenceObject(RingCbObj);
    RingCbReg = NULL; RingCbObj = NULL;
}
static BOOLEAN RingWrite(ULONG period)
{
    ULONG64 a = BufDsp + 4096ull * period;
    ULONG w[8] = { (ULONG)a, (ULONG)(a >> 32), MapHandle, RingPf * 4, period, 0, 0, 0 };
    for (ULONG tries = 0; tries < 20; tries++) {
        if (AprSend(APR_SVC_ASM, STREAM_PORT, WRITE_TOKEN | period, ASM_DATA_CMD_WRITE_V2, w, sizeof(w))) return TRUE;
        GlPump(); Sleep(500);
    }
    return FALSE;
}
static VOID RingFill(ULONG period)   /* the next period of the ring through the guard, or silence */
{
    OP8_AUDIO_SHARED *s = RingShared;
    SHORT *d = (SHORT *)(Buf + 4096 * period);
    ULONG bytes = RingPf * 4;
    if (RingFeeding && s && s->Ring && s->RingBytes >= bytes && !RingStopAsked && s->State) {
        ULONG at = s->ReadPos % s->RingBytes;
        if (at + bytes > s->RingBytes) at = 0;
        RtlCopyMemory(d, s->Ring + at, bytes);
        s->ReadPos = (at + bytes) % s->RingBytes;
        s->ReadTotal += bytes;
        s->LastAdvance = KeQueryInterruptTime();
        RingPeriods++;
    } else RtlZeroMemory(d, bytes);
    GuardProcess(d, RingPf);
    __asm__ volatile("dsb sy" ::: "memory");
}
static VOID RingCool(VOID)   /* after the hold: amplifiers powered down (set up), stream closed, AFE off */
{
    if (!RingOn) return;
    AmpPowerDown();
    StreamOff();
    AfeOff();
    ExSetTimerResolution(0, FALSE);
    KeSetPriorityThread(KeGetCurrentThread(), 8);
    RingOn = FALSE;
    Put(L"RingPeriods", RingPeriods); Put(L"Underflows", Underflows);
    Put(L"GuardLeastGain", (ULONG)(Gd.leastGain >> 14)); Put(L"GuardLimited", Gd.limited);
    Say("[%6lu ms] ring: cooled after %lu periods (%lu done, %lu write errors, %lu underflows; guard least gain %lu/65536, %lu frames limited)\n",
        Ms(), RingPeriods, WriteDone, WriteErr, Underflows, (ULONG)(Gd.leastGain >> 14), Gd.limited);
    LogFlush();
}
static VOID RingStop(VOID)   /* the driver's end: all down, amplifiers in reset */
{
    RingCool();
    if (RingShared) InterlockedExchange(&RingShared->Streaming, 0);
    RingFeeding = FALSE;
}
static BOOLEAN RingStart(VOID)
{
    OP8_AUDIO_SHARED *s = RingShared; ULONG st = 0, err = 0, t0 = Ms();
    if (!s) return FALSE;
    InterlockedExchange(&s->Streaming, 1);
    AfeQuick = TRUE;
    if (!PortOn && AfeOn(&st) != 4) err = 1;
    else if (!RouteAudio()) err = 2;
    else if (!AmpPrepare()) err = 3;
    else if (!StreamOn(&st)) err = 4;
    if (err) {
        Say("[%6lu ms] ring: could not start (step %lu, DSP status %#lx)\n", Ms(), err, st);
        StreamOff(); AmpStop(); AfeOff();
        s->Error = (LONG)err; Put(L"RingErr", err);
        LogFlush();   /* iteration 37: the error path did not flush (iteration 36's RingErr 2 left no line on disk) */
        InterlockedExchange(&s->Streaming, 0);
        RingShared = NULL;
        return FALSE;
    }
    ExSetTimerResolution(5000, TRUE);
    KeSetPriorityThread(KeGetCurrentThread(), 24);
    Returned = 0; WriteDone = 0; WriteErr = 0; Underflows = 0; RingPeriods = 0;
    GuardReset(RingGainDb);
    RingFeeding = TRUE;
    for (ULONG p = 0; p < RingQ; p++) { RingFill(p); RingWrite(p); }
    BOOLEAN amps = AmpStart();
    RingOn = TRUE; RingRuns++;
    Put(L"RingRuns", RingRuns); Put(L"RingErr", amps ? 0 : 5); Put(L"RingStartMs", Ms() - t0);
    Say("[%6lu ms] ring: cold start in %lu ms (amplifiers %s)\n", Ms(), Ms() - t0, amps ? "on" : "NOT on");
    return TRUE;
}
static VOID RingPump(VOID)
{
    GlPump();
    ULONG r = InterlockedExchange((volatile LONG *)&Returned, 0);
    for (ULONG p = 0; p < RingQ; p++) if (r >> p & 1) { RingFill(p); RingWrite(p); }
}
/* one serve-loop step: returns the sleep (us) the loop should take */
static ULONG RingStep(VOID)
{
    OP8_AUDIO_SHARED *s = RingShared;
    BOOLEAN want = s && s->State && !RingStopAsked;
    if (RingOn) {
        if (want && !RingFeeding) {   /* back during the hold: no start needed */
            InterlockedExchange(&s->Streaming, 1); RingFeeding = TRUE; RingRuns++; Put(L"RingRuns", RingRuns);
        } else if (!want && RingFeeding) {   /* the endpoint stopped: the hold begins */
            RingFeeding = FALSE; RingIdleSince = Ms();
            if (s) InterlockedExchange(&s->Streaming, 0);
            Put(L"RingPeriods", RingPeriods); Put(L"Underflows", Underflows);
        } else if (!want && Ms() - RingIdleSince >= RingHoldMs) { RingCool(); return 100000; }
        RingPump();
        return 1000;
    }
    if (want) { if (RingStart()) return 1000; }
    return 100000;
}
