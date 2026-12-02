/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 adaptation. Derived from instantnoodle-xnu hk_sound.c.
 * Modified 2026-12-02 for board-bounded firmware, translated DMA and the synchronous endpoint contract.
 * See NOTICE.md and LICENSE-APSL-2.0.txt.
 */
#include "../windows-audio/op8audio_shared.h"

static PCALLBACK_OBJECT RingCbObj; static PVOID RingCbReg;
static OP8_AUDIO_SHARED *volatile RingShared;
static volatile LONG RingStopAsked;
static BOOLEAN RingOn, RingFeeding; static ULONG RingRuns, RingPeriods, RingPf = 240, RingQ = 6, RingHoldMs = 3000, RingIdleSince;
static ULONG RingGainDb;

static OP8_AUDIO_SHARED *volatile MicShared;
static volatile LONG MicStopAsked;
static BOOLEAN MicRestart;
static VOID RingCallback(PVOID ctx, PVOID op, PVOID arg)
{
    UNREFERENCED_PARAMETER(ctx);
    OP8_AUDIO_SHARED *s = (OP8_AUDIO_SHARED *)arg;
    if (!s || s->Magic != OP8_AUDIO_MAGIC || s->Size != sizeof(*s)) return;
    ULONG_PTR command = (ULONG_PTR)op;
    BOOLEAN capture = command == OP8_AUDIO_CAPTURE_RUN || command == OP8_AUDIO_CAPTURE_STOP;
    if (!capture && command != OP8_AUDIO_RUN && command != OP8_AUDIO_STOP) return;
    BOOLEAN run = command == OP8_AUDIO_RUN || command == OP8_AUDIO_CAPTURE_RUN;
    OP8_AUDIO_SHARED *volatile *slot = capture ? &MicShared : &RingShared;
    volatile LONG *stop = capture ? &MicStopAsked : &RingStopAsked;
    KeWaitForSingleObject(&EndpointLock, Executive, KernelMode, FALSE, NULL);
    if (run && !Stop && (!*slot || *slot == s) && s->State && s->Ring &&
        s->RingBytes >= (capture ? 1920UL : RingPf * 4) && s->RingBytes <= 16u * 1024 * 1024 && s->RingBytes % (capture ? 2 : 4) == 0) {
        *slot = s;
        InterlockedExchange(stop, 0);
        InterlockedExchange(&s->Accepted, 1);
    } else if (!run && *slot == s) {
        InterlockedExchange(stop, 1);
        *slot = NULL;
        if (capture) MicRestart = TRUE;
        else { RingFeeding = FALSE; RingIdleSince = Ms(); }
        InterlockedExchange(&s->Streaming, 0);
        InterlockedExchange(&s->Accepted, 0);
    }
    KeReleaseMutex(&EndpointLock, FALSE);
}
static VOID RingAttach(VOID)
{
    UNICODE_STRING n; RtlInitUnicodeString(&n, OP8_AUDIO_CALLBACK);
    OBJECT_ATTRIBUTES oa; InitializeObjectAttributes(&oa, &n, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS s = ExCreateCallback(&RingCbObj, &oa, TRUE, TRUE);
    if (NT_SUCCESS(s)) RingCbReg = ExRegisterCallback(RingCbObj, RingCallback, NULL);
    RingGainDb = 0;
    RingPf = RegValue(L"RingPeriodFrames", 240); if (RingPf < 120 || RingPf > 960) RingPf = 240; RingPf &= ~3u;
    RingQ = RegValue(L"RingQueue", 6); if (RingQ < 3 || RingQ > PERIODS) RingQ = 6;
    RingHoldMs = RegValue(L"HoldMs", 3000);
    if (RingHoldMs > 5000) RingHoldMs = 5000;
    Say("[%6lu ms] ring: callback %#lx registered %p; %lu frames x %lu queued, hold %lu ms, gain +%lu dB before the guard\n", Ms(),
        (ULONG)s, RingCbReg, RingPf, RingQ, RingHoldMs, RingGainDb);
}
static VOID RingDetach(VOID)
{
    KeWaitForSingleObject(&EndpointLock, Executive, KernelMode, FALSE, NULL);
    InterlockedExchange(&Stop, 1);
    if (RingShared) { RingShared->Streaming = 0; InterlockedExchange(&RingShared->Accepted, 0); RingShared = NULL; }
    if (MicShared) { MicShared->Streaming = 0; InterlockedExchange(&MicShared->Accepted, 0); MicShared = NULL; }
    KeReleaseMutex(&EndpointLock, FALSE);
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
        ULONG first = min(bytes, s->RingBytes - at);
        RtlCopyMemory(d, s->Ring + at, first);
        if (bytes > first) RtlCopyMemory((PUCHAR)d + first, s->Ring, bytes - first);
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

    else if (!AmpPrepare()) err = 3;
    else if (!StreamOn(&st)) err = 4;
    if (err) {
        Say("[%6lu ms] ring: could not start (step %lu, DSP status %#lx)\n", Ms(), err, st);
        StreamOff(); AmpStop(); AfeOff();
        s->Error = (LONG)err; Put(L"RingErr", err);
        InterlockedExchange(&s->Streaming, 0);
        InterlockedExchange(&s->Accepted, 0); RingShared = NULL;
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
