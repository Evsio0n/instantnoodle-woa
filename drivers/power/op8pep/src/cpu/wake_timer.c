/* SPDX-License-Identifier: MIT */
/*
 * Lets the whole processor complex sleep in standby.
 *
 * Windows owns the _LPI tables and runs the idle call itself; a PEP is shown the tables and is asked before and told
 * after each platform sleep. That is enough here: before the sleep op8pep writes the wake time into the RSC (see
 * Lpi_Plan.c) or refuses, afterwards it counts. No vote is changed for the sleep, so the shared rails and the memory
 * stay up; only the processor complex goes off.
 *
 * The RSC only powers the complex up; what starts a processor is the always-on timer's interrupt. So a time earlier
 * than Windows' goes into that timer, too. Windows takes such an early interrupt like any other: it stops the timer when
 * it is back, reads the counter and arms the timer anew for the next sleep.
 *
 * While the complex sleeps the SoC watchdog runs, so a phone that does not come back resets by itself after 31 s. A
 * watchdog that is on already is only fed. The thread turns ours off once there was no sleep for 20 s.
 *
 * A thread reads the values below every 5 s, so they work without a restart. With firmware whose table has another
 * entry value it ends after 5 minutes and nothing here has any effect.
 *   LpiSleep      1 = as described; 0 (default) = the sleep is refused, because nobody would write a wake time
 *   LpiLongestMs  longest sleep, 10-20000; default 500
 *   LpiForSeconds a trial's limit: this long after LpiSleep became 1 every sleep is refused; 0 (default) = no limit.
 *                 If nothing runs any more by then, nobody feeds the watchdog either and the phone resets.
 *
 * Status_LpiV1 (ULONG):
 *     0 version 2       1 LpiSleep now    2 longest sleep, ms    3 mapped: timer, RSC, watchdog, PDC (bits 0-3)
 *     4 states shown    5 index of ours   6 its entry value      7 its smallest residency, us
 *     8 notifications before a sleep      9 of them for ours     10-15 answers by OP8_LPI_VERDICT
 *    17 ends of our sleeps                18 watchdog started    19 watchdog stopped
 *    20-29 sleeps by length (Op8LpiBucket)
 *    16 naps (Op8LpiNap)   61 longest nap, us
 *    30, 31 ms slept    32 longest, us    33 ended before the time asked for   34 at it or later
 *    35 latest after it, us              36 processor that wrote the last time   37 processor that woke last
 *    38 TCS idle | commands << 8 at the start                    39 wait: thread rounds
 *    40-55 the PDC's record of the complex's last power-down: down start, up end, down end, up start; each valid,
 *          low word, high word, and one word about the Wi-Fi card's PCIe port: 43 root status (bit 16: the card asked
 *          to be woken, bits 0-15 by whom)   47 root control | power state << 16   51 PARF's latched events
 *          55 1 = read, 2 = a clock was off
 *    56-59 PDC interrupt enable words 0-3   60 PDC configuration of pin 1 (power chip)
 *    62, 63 system counter when the record was saved
 *    64-127 the last eight sleeps: counter before (2), Windows' compare value (2), wake time (2), counter after (2);
 *           a nap has compare value 0
 */
#include "op8pep.h"
#include "wake_timer.h"
#ifdef OP8_KONA_INTEGRATED
#include "Op8Fabric.h"
#else
#include "driver.h"
#include "feature.h"
#endif

/* Allow for the measured wake-up delay.
 * Supersedes the equal deadlines described above. Diagnostics
 * distinguish an armed frame, RSC power-up, and the CPU return. */
static ULONG ReadWakeDword(WDFKEY key,PCWSTR name,ULONG fallback)
{
    UNICODE_STRING n;
    ULONG v=0;
    RtlInitUnicodeString(&n,name);
    return NT_SUCCESS(WdfRegistryQueryULong(key,&n,&v)) ? v : fallback;
}

#define LPI_FRAME_PHYS 0x17c21000ULL /* always-on timer frame 0, as in GTDT */
#define LPI_RSC_PHYS   0x18220000ULL /* apps_rsc, drv-2 */
#define LPI_WDT_PHYS   0x17c10000ULL
#define LPI_PDC_PHYS   0x0b220000ULL
#define LPI_PDC_BYTES  0x2000u

#define FRAME_COUNT_LO   0x00u
#define FRAME_COUNT_HI   0x04u
#define FRAME_COMPARE_LO 0x20u
#define FRAME_COMPARE_HI 0x24u
#define FRAME_CONTROL    0x2cu
#define RSC_WAKE_HI      0x38u
#define RSC_WAKE_LO      0x40u
#define RSC_TCS_STATUS   0xd18u
#define RSC_TCS_ENABLE   0xd1cu
#define RSC_TCS_STRIDE   0x2a0u
#define RSC_TCS_SETS     8u
#define WDT_RST          0x04u
#define WDT_EN           0x08u
#define WDT_BARK         0x10u
#define WDT_BITE         0x14u
#define WDT_31_S         0xf8000u /* of the 32768 Hz sleep clock */
#define PDC_ENABLE       0x10u
#define PDC_PIN_CONFIG   0x110u
#define PDC_RECORD       0x1200u /* rpmh_master_stat.c */
#define PDC_RECORD_STEP  0x14u

/* the Wi-Fi card's port (Linux sm8250.dtsi pcie0, gcc-sm8250.c, pcie-qcom.c) */
#define PORT_DBI_PHYS   0x60000000ULL
#define PORT_PARF_PHYS  0x01c00000ULL
#define PORT_GCC_PHYS   0x0016b000ULL
#define PORT_EVENTS     0x224u
#define PORT_CLOCK_OFF  0x80000000u
#define CONFIG_CAPS     0x34u
#define CAP_POWER       0x01u
#define CAP_EXPRESS     0x10u

#define LPI_NONE       0xffffffffu
#define LPI_THREAD_MS  5000u
#define LPI_LONGEST_MS 500u
#define LPI_QUIET_MS   20000u
#define LPI_GIVE_UP    60u /* rounds without a table of ours */
#define LPI_LAST       8u

static volatile UCHAR *g_Frame, *g_Rsc, *g_Wdt, *g_Pdc;
static volatile UCHAR *g_Port, *g_PortParf, *g_PortGcc;
static volatile LONG g_LpiRec[OP8_LPI_STATUS_WORDS];
static volatile LONG g_LpiIndex = (LONG)LPI_NONE; /* our state in Windows' table */
static volatile LONG g_LpiAsleep, g_LpiWatching;
/* written by the one processor that enters or leaves */
static ULONG64 g_LpiBefore, g_LpiWake, g_LpiDue, g_LpiSlept;
static volatile LONG g_Split[OP8_WAKE_WORDS];
enum { WVersion, WQuarantine, WArmed, WAborted, WLate, WRejected, WBusy, WRestores,
       WControl, WReadback, WAfter, WResult, WStart, WRsc=14, WIrq=16, WEnd=18,
       WUpStart=20, WUpEnd=22, WSlip=24, WGuardUs=26, WLost, WCounter, WIndex,
       WInactive, WConflict };
static struct {
    ULONG64 saved, rsc;
    ULONG ctl, oldLow, oldHigh;
    BOOLEAN changed, wrote;
} wake;
static VOID WakeStamp(ULONG index,ULONG64 value)
{
    g_Split[index]=(LONG)value;g_Split[index+1]=(LONG)(value>>32);
}
static ULONG64 g_LpiEnd = ~0ULL; /* system counter from which on nothing sleeps any more */
static volatile LONG g_LpiLastMs;

static ULONG Rd(volatile UCHAR *Base, ULONG Offset)
{
    return READ_REGISTER_ULONG((volatile ULONG *)(Base + Offset));
}

static VOID Wr(volatile UCHAR *Base, ULONG Offset, ULONG Value)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(Base + Offset), Value);
}

static VOID LpiCount(ULONG Word)
{
    InterlockedIncrement(&g_LpiRec[Word]);
}

static VOID LpiPut(ULONG Word, ULONG Value)
{
    InterlockedExchange(&g_LpiRec[Word], (LONG)Value);
}

static VOID LpiMost(ULONG Word, ULONG64 Ticks)
{
    ULONG64 us = Ticks * 10 / 192;
    if (us > (ULONG)g_LpiRec[Word])
        LpiPut(Word, us > MAXULONG ? MAXULONG : (ULONG)us);
}

/* upper/lower/upper reads are bounded in
 * PRE_EXECUTE. No unbounded loop with interrupts disabled. */
static ULONG64 Pair(volatile UCHAR *base,ULONG lo,ULONG hi)
{
    for (ULONG n=0;n<4;n++) {
        ULONG high=Rd(base,hi),low=Rd(base,lo);
        if (high==Rd(base,hi)) return ((ULONG64)high<<32)|low;
    }
    InterlockedIncrement(&g_Split[WCounter]);
    return MAXULONGLONG;
}
static ULONG64 FrameCounter(VOID) {return Pair(g_Frame,FRAME_COUNT_LO,FRAME_COUNT_HI);}
static ULONG64 FrameCompare(VOID) {return Pair(g_Frame,FRAME_COMPARE_LO,FRAME_COMPARE_HI);}

/* Masked while the two halves of the time are written, so that a mix of old and new is never due. */
static BOOLEAN FrameArm(ULONG64 value,ULONG control)
{
    Wr(g_Frame,FRAME_CONTROL,OP8_LPI_TIMER_ON|OP8_LPI_TIMER_MASKED);
    if ((Rd(g_Frame,FRAME_CONTROL)&3u)!=3u) return FALSE;
    Wr(g_Frame,FRAME_COMPARE_LO,(ULONG)value);
    Wr(g_Frame,FRAME_COMPARE_HI,(ULONG)(value>>32));
    KeMemoryBarrier();
    if (FrameCompare()!=value) return FALSE;
    Wr(g_Frame,FRAME_CONTROL,control&3u);
    KeMemoryBarrier();
    return (Rd(g_Frame,FRAME_CONTROL)&3u)==(control&3u);
}
static VOID RscSets(ULONG *Idle, ULONG *Commands)
{
    ULONG t;
    *Idle = *Commands = 0;
    for (t = 0; t < RSC_TCS_SETS; ++t) {
        ULONG state=Rd(g_Rsc,RSC_TCS_STATUS+t*RSC_TCS_STRIDE);
        if (state!=MAXULONG && (state&1u))
            *Idle |= 1u << t;
        if (Rd(g_Rsc, RSC_TCS_ENABLE + t * RSC_TCS_STRIDE))
            *Commands |= 1u << t;
    }
}

/* ---- the watchdog around a sleep ---- */

static VOID WatchFeed(VOID)
{
    if (!(Rd(g_Wdt, WDT_EN) & 1)) {
        Wr(g_Wdt, WDT_RST, 1);
        Wr(g_Wdt, WDT_BARK, WDT_31_S);
        Wr(g_Wdt, WDT_BITE, WDT_31_S);
        Wr(g_Wdt, WDT_EN, 1);
        InterlockedExchange(&g_LpiWatching, 1);
        LpiCount(18);
    }
    Wr(g_Wdt, WDT_RST, 1);
}

/* Thread. No processor can be on its way to sleep while a thread runs. */
static VOID WatchThread(VOID)
{
    if ((ULONG)(KeQueryInterruptTime() / 10000) - (ULONG)g_LpiLastMs < LPI_QUIET_MS) {
        Wr(g_Wdt, WDT_RST, 1);
        return;
    }
    Wr(g_Wdt, WDT_EN, 0);
    InterlockedExchange(&g_LpiWatching, 0);
    LpiCount(19);
}

/* ---- the notifications ---- */

static VOID LpiTable(const PEP_PPM_LPI_COORDINATED_STATES *Table)
{
    ULONG i;
    InterlockedExchange(&g_LpiIndex,(LONG)LPI_NONE);
    LpiPut(4, Table->Count);
    if (!Table->Count || Table->Count>8) return;
    for (i = 0; i < Table->Count; ++i) {
        const PEP_PPM_COORDINATED_LPI_STATE *s = &Table->LpiStates[i];
        if (!s->IntegerEntryMethod || !Op8LpiOurEntry(s->EntryMethod.AsInteger) || !s->Flags.Enabled)
            continue;
        LpiPut(5, i);
        LpiPut(6, (ULONG)s->EntryMethod.AsInteger);
        LpiPut(7, s->MinResidency);
        InterlockedExchange(&g_LpiIndex, (LONG)i);
        return;
    }
    LpiPut(5, LPI_NONE);
}

static BOOLEAN LpiListed(ULONG Count, const ULONG *States)
{
    ULONG i;
    if (Count>8 || (Count && !States)) return FALSE;
    for (i = 0; i < Count; ++i)
        if (States[i] == (ULONG)g_LpiIndex)
            return TRUE;
    return FALSE;
}

/* leave a newer OS compare or RSC deadline
 * untouched. Undo an owned deadline on early wake and cancellation. */
static VOID WakeUndo(BOOLEAN aborting,ULONG64 now)
{
    if (wake.changed) {
        ULONG ctl=Rd(g_Frame,FRAME_CONTROL);
        if (FrameCompare()==g_LpiWake && (ctl&3u)==1u) {
            if (aborting || now<g_LpiWake || !g_LpiDue) {
                if (FrameArm(wake.saved,wake.ctl)) InterlockedIncrement(&g_Split[WRestores]);
                else InterlockedExchange(&g_Split[WQuarantine],2);
            }
        } else InterlockedIncrement(&g_Split[WLost]);
        wake.changed=FALSE;
    }
    if (wake.wrote && Rd(g_Rsc,RSC_WAKE_HI)==Op8LpiWakeHigh(wake.rsc) &&
        Rd(g_Rsc,RSC_WAKE_LO)==(ULONG)wake.rsc) {
        Wr(g_Rsc,RSC_WAKE_HI,0);
        KeMemoryBarrier();
        if (Rd(g_Rsc,RSC_WAKE_HI)==0) {
            Wr(g_Rsc,RSC_WAKE_LO,wake.oldLow);
            Wr(g_Rsc,RSC_WAKE_HI,wake.oldHigh&0x00ffffffu);
        } else InterlockedExchange(&g_Split[WQuarantine],3);
    }
    wake.wrote=FALSE;
}
static BOOLEAN Deadline(ULONG64 irq,const OP8_LPI_NOW *before)
{
    ULONG64 start=FrameCounter();
    ULONG64 rsc=irq-OP8_WAKE_HEADROOM;
    if (start<before->Counter || start>=rsc || rsc-start<OP8_LPI_MIN_TICKS ||
        FrameCompare()!=before->Compare || Rd(g_Frame,FRAME_CONTROL)!=before->TimerControl)
        return FALSE;
    wake.ctl=before->TimerControl;wake.saved=before->Compare;
    wake.rsc=rsc;wake.wrote=FALSE;wake.changed=FALSE;
    wake.oldHigh=Rd(g_Rsc,RSC_WAKE_HI);
    wake.oldLow=Rd(g_Rsc,RSC_WAKE_LO);
    if (wake.oldHigh!=Rd(g_Rsc,RSC_WAKE_HI) ||
        wake.oldLow!=Rd(g_Rsc,RSC_WAKE_LO) || (wake.oldHigh&0xff000000u)) {
        InterlockedIncrement(&g_Split[WConflict]);return FALSE;
    }
    g_LpiWake=irq;
    if ((wake.ctl&3u)!=OP8_LPI_TIMER_ON || irq!=wake.saved) {
        if (!FrameArm(irq,OP8_LPI_TIMER_ON)) {
            if (!FrameArm(wake.saved,wake.ctl)) InterlockedExchange(&g_Split[WQuarantine],2);
            return FALSE;
        }
        wake.changed=TRUE;
    }
    if (Rd(g_Rsc,RSC_WAKE_HI)!=wake.oldHigh || Rd(g_Rsc,RSC_WAKE_LO)!=wake.oldLow)
        goto undo;
    Wr(g_Rsc,RSC_WAKE_LO,(ULONG)rsc);
    Wr(g_Rsc,RSC_WAKE_HI,Op8LpiWakeHigh(rsc));
    KeMemoryBarrier();wake.wrote=TRUE;
    if (Rd(g_Rsc,RSC_WAKE_LO)!=(ULONG)rsc || Rd(g_Rsc,RSC_WAKE_HI)!=Op8LpiWakeHigh(rsc)) {
        InterlockedExchange(&g_Split[WQuarantine],3);goto undo;
    }
    ULONG ctl=Rd(g_Frame,FRAME_CONTROL);
    g_Split[WReadback]=(LONG)ctl;
    ULONG64 now=FrameCounter();
    if (FrameCompare()!=irq || (ctl&7u)!=1u || now<start || now>=rsc ||
        rsc-now<OP8_LPI_MIN_TICKS) goto undo;
    WakeStamp(WStart,before->Counter);WakeStamp(WRsc,rsc);WakeStamp(WIrq,irq);
    g_Split[WGuardUs]=(LONG)((irq-rsc)*10/192);
    return TRUE;
undo:
    WakeUndo(TRUE,FrameCounter());return FALSE;
}
static OP8_LPI_VERDICT LpiEnter(VOID)
{
    OP8_LPI_NOW now;
    ULONG64 wake;
    OP8_LPI_VERDICT v;
    if (g_LpiIndex==(LONG)LPI_NONE || g_Split[WQuarantine] || !g_LpiRec[1] || g_LpiRec[3] != 0xf)
        return Op8LpiOff;
    now.Counter = FrameCounter();
    if (now.Counter >= g_LpiEnd)
        return Op8LpiOff;
    now.Compare = FrameCompare();
    now.TimerControl = Rd(g_Frame, FRAME_CONTROL);
    RscSets(&now.TcsIdle, &now.TcsCommands);
    g_Split[WControl]=(LONG)now.TimerControl;
    g_Split[WIndex]=g_LpiIndex;
    /* an off frame may have a parked
     * all-ones compare. It is never accepted as a live deadline. */
    if (now.Counter==MAXULONGLONG ||
        (now.Compare==MAXULONGLONG && (now.TimerControl&OP8_LPI_TIMER_ON)) ||
        (now.TimerControl&~7u) || (now.TimerControl&3u)==3u)
        return Op8LpiNoTimer;
#ifdef OP8_KONA_INTEGRATED
    /* owned, previously verified sets only. */
    if (g_Op8Features.RootSets) {
        if (!Op8WakeSlotsReady(now.TcsIdle,now.TcsCommands)) return Op8LpiLeftover;
        now.TcsCommands=0;
    }
#endif
    if (now.TcsIdle!=255u || (now.TcsCommands&3u)) return Op8LpiRscBusy;
    v = Op8LpiPlan(&now, (ULONG64)(ULONG)g_LpiRec[2] * OP8_LPI_TICKS_MS, OP8_LPI_NAP_TICKS, &wake);
    if (v != Op8LpiGo && v != Op8LpiNap)
        return v;
    if (wake > g_LpiEnd) return Op8LpiOff;
    g_LpiDue = v == Op8LpiNap ? 0 : now.Compare;
    if (!Deadline(wake,&now)) return Op8LpiRscBusy;
    /* confirm the frame is still unmasked
     * and RSC ownership unchanged immediately before sleeping. */
    if (FrameCompare()!=wake || (Rd(g_Frame,FRAME_CONTROL)&7u)!=1u ||
        Rd(g_Rsc,RSC_WAKE_HI)!=Op8LpiWakeHigh(wake-OP8_WAKE_HEADROOM) ||
        Rd(g_Rsc,RSC_WAKE_LO)!=(ULONG)(wake-OP8_WAKE_HEADROOM)) {
        WakeUndo(TRUE,FrameCounter());return Op8LpiRscBusy;
    }
    WatchFeed();
    ULONG64 final=FrameCounter();
    if (final<now.Counter || final>=wake-OP8_WAKE_HEADROOM ||
        wake-OP8_WAKE_HEADROOM-final<OP8_LPI_MIN_TICKS) {
        WakeUndo(TRUE,final);return Op8LpiTooSoon;
    }
    g_LpiBefore = now.Counter;
    g_LpiWake = wake;
    g_LpiDue = v == Op8LpiNap ? 0 : now.Compare;
    LpiPut(36, KeGetCurrentProcessorNumberEx(NULL));
    InterlockedExchange(&g_LpiAsleep, 1);
    return v;
}

static VOID LpiLeave(VOID)
{
    ULONG64 after, slept;
    ULONG slot, k;
    ULONG64 last[4];
    if (InterlockedCompareExchange(&g_LpiAsleep,-1,1)!=1)
        return;
    after = FrameCounter();
    g_Split[WAfter]=(LONG)Rd(g_Frame,FRAME_CONTROL);
    WakeStamp(WEnd,after);
    WakeStamp(WUpStart,Pair(g_Pdc,PDC_RECORD+3*PDC_RECORD_STEP+4,PDC_RECORD+3*PDC_RECORD_STEP+8));
    WakeStamp(WUpEnd,Pair(g_Pdc,PDC_RECORD+PDC_RECORD_STEP+4,PDC_RECORD+PDC_RECORD_STEP+8));
    WakeUndo(FALSE,after);
    if (after==MAXULONGLONG || after<g_LpiBefore) {
        InterlockedExchange(&g_Split[WQuarantine],4);InterlockedExchange(&g_LpiAsleep,0);return;
    }
    ULONG64 late=after>g_LpiWake?after-g_LpiWake:0;
    WakeStamp(WSlip,late);
    if (late>OP8_WAKE_LATE) {
        InterlockedIncrement(&g_Split[WLate]);
        InterlockedExchange(&g_Split[WQuarantine],1);
    }
    slept = after - g_LpiBefore;
    WatchFeed();
    if (!g_LpiDue) {
        /* Windows has this timer off: it goes back to that, unless it was armed meanwhile */
        /* handled by WakeUndo with the original control and compare. */
        LpiMost(61, slept);
    }
    InterlockedExchange(&g_LpiLastMs, (LONG)(KeQueryInterruptTime() / 10000));
    slot = ((ULONG)g_LpiRec[17] % LPI_LAST) * 8 + 64;
    last[0] = g_LpiBefore;
    last[1] = g_LpiDue;
    last[2] = g_LpiWake;
    last[3] = after;
    for (k = 0; k < 4; ++k) {
        LpiPut(slot + 2 * k, (ULONG)last[k]);
        LpiPut(slot + 2 * k + 1, (ULONG)(last[k] >> 32));
    }
    LpiCount(20 + Op8LpiBucket(slept));
    g_LpiSlept += slept;
    LpiMost(32, slept);
    if (after < g_LpiWake) {
        LpiCount(33);
    } else {
        LpiCount(34);
        LpiMost(35, after - g_LpiWake);
    }
    LpiPut(37, KeGetCurrentProcessorNumberEx(NULL));
    LpiCount(17);
    InterlockedExchange(&g_LpiAsleep,0);
}

/* Interrupts are off for the notifications before and after a sleep: register accesses and interlocked operations
 * only. FALSE = not handled, which Windows takes as "go on". */
BOOLEAN Op8LpiNotify(ULONG Notification, PVOID Data)
{
    if (!Data)
        return FALSE;
    if (Notification == PEP_NOTIFY_PPM_LPI_COORDINATED_STATES) {
        LpiTable(Data);
        return FALSE;
    }
    if (Notification == PEP_NOTIFY_PPM_LPI_PRE_EXECUTE) {
        PPEP_PPM_LPI_PRE_EXECUTE p = Data;
        if (p->CoordinatedStateCount>8 || (p->CoordinatedStateCount && !p->CoordinatedStates)) {
            p->Status=STATUS_INVALID_PARAMETER;
            return TRUE;
        }
        if (g_LpiIndex==(LONG)LPI_NONE || !LpiListed(p->CoordinatedStateCount,p->CoordinatedStates))
            return FALSE;
        /* A cluster-only PRE must not cancel the platform timer. */
        Op8WakeAbort();
        p->Status=Op8WakePrepare()?STATUS_SUCCESS:STATUS_DEVICE_BUSY;
        return TRUE;
    }
    if (Notification == PEP_NOTIFY_PPM_LPI_COMPLETE) {
        PPEP_PPM_LPI_COMPLETE p=Data;
        if (LpiListed(p->CoordinatedStateCount,p->CoordinatedStates)) LpiLeave();
    }
    return FALSE;
}

/* shared by the base and retained PEP.
 * Transition -1 is private to the single in-flight programmer. */
BOOLEAN Op8WakePrepare(VOID)
{
    LpiCount(8);LpiCount(9);
    if (InterlockedCompareExchange(&g_LpiAsleep,-1,0)) {
        InterlockedIncrement(&g_Split[WBusy]);return FALSE;
    }
    OP8_LPI_VERDICT result=LpiEnter();
    g_Split[WResult]=(LONG)result;
    LpiCount(10+result);
    if (result!=Op8LpiGo && result!=Op8LpiNap) {
        InterlockedIncrement(&g_Split[WRejected]);
        InterlockedExchange(&g_LpiAsleep,0);return FALSE;
    }
    InterlockedIncrement(&g_Split[WArmed]);
    return TRUE;
}
VOID Op8WakeAbort(VOID)
{
    if (InterlockedCompareExchange(&g_LpiAsleep,-1,1)!=1) return;
    WakeUndo(TRUE,FrameCounter());
    InterlockedIncrement(&g_Split[WAborted]);
    InterlockedExchange(&g_LpiAsleep,0);
}
VOID Op8WakeComplete(VOID) {LpiLeave();}

/* ---- start and record ---- */

static volatile UCHAR *LpiMap(ULONG64 Address, ULONG Bytes, ULONG Protect)
{
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)Address;
    return MmMapIoSpaceEx(pa, Bytes, Protect | PAGE_NOCACHE);
}

/* Did the Wi-Fi card ask to be woken? Reads only, and only while the port's clocks run. */
static VOID LpiPort(VOID)
{
    static const ULONG clock[] = { 0x14, 0x24, 0x28 }; /* slave AXI, configuration AHB, aux */
    ULONG i, at;
    if (!g_Port || !g_PortParf || !g_PortGcc)
        return;
    for (i = 0; i < RTL_NUMBER_OF(clock); ++i)
        if (Rd(g_PortGcc, clock[i]) & PORT_CLOCK_OFF) {
            LpiPut(55, 2);
            return;
        }
    at = Rd(g_Port, CONFIG_CAPS) & 0xfc;
    for (i = 0; i < 48 && at >= 0x40; ++i) {
        ULONG head = Rd(g_Port, at);
        if ((head & 0xff) == CAP_EXPRESS) {
            LpiPut(43, Rd(g_Port, at + 0x20));
            LpiPut(47, ((ULONG)g_LpiRec[47] & 0xffff0000u) | (Rd(g_Port, at + 0x1c) & 0xffff));
        } else if ((head & 0xff) == CAP_POWER) {
            LpiPut(47, ((ULONG)g_LpiRec[47] & 0xffffu) | Rd(g_Port, at + 4) << 16);
        }
        at = head >> 8 & 0xfc;
    }
    LpiPut(51, Rd(g_PortParf, PORT_EVENTS));
    LpiPut(55, 1);
}

static VOID LpiSave(VOID)
{
    WDFKEY key;
    ULONG rec[OP8_LPI_STATUS_WORDS], i, k;
    ULONG64 now;
    if (g_LpiRec[3] == 0xf) {
        for (i = 0; i < 4; ++i)
            for (k = 0; k < 3; ++k)
                LpiPut(40 + 4 * i + k, Rd(g_Pdc, PDC_RECORD + i * PDC_RECORD_STEP + 4 * k));
        LpiPort();
        now = FrameCounter();
        LpiPut(62, (ULONG)now);
        LpiPut(63, (ULONG)(now >> 32));
    }
    LpiPut(30, (ULONG)(g_LpiSlept / OP8_LPI_TICKS_MS));
    LpiPut(31, (ULONG)(g_LpiSlept / OP8_LPI_TICKS_MS >> 32));
    for (i = 0; i < OP8_LPI_STATUS_WORDS; ++i)
        rec[i] = (ULONG)InterlockedCompareExchange(&g_LpiRec[i], 0, 0);
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(g_Driver, KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    PutBinary(key, L"Status_LpiV1", rec, sizeof(rec));
    ULONG split[OP8_WAKE_WORDS];
    for (i=0;i<OP8_WAKE_WORDS;i++) split[i]=(ULONG)InterlockedCompareExchange(&g_Split[i],0,0);
    PutBinary(key,L"Status_WakeDeadlineV1",split,sizeof(split));
    WdfRegistryClose(key);
}

/* The first time LpiSleep is 1: a boot that never asks for it touches no register here. */
static VOID LpiMapAll(VOID)
{
    ULONG idle, commands, i;
    g_Frame = LpiMap(LPI_FRAME_PHYS, PAGE_SIZE, PAGE_READWRITE);
    g_Rsc = LpiMap(LPI_RSC_PHYS, 0x3000, PAGE_READWRITE);
    g_Wdt = LpiMap(LPI_WDT_PHYS, PAGE_SIZE, PAGE_READWRITE);
    g_Pdc = LpiMap(LPI_PDC_PHYS, LPI_PDC_BYTES, PAGE_READONLY);
    /* keep the old port diagnostic opt-in.
     * The deadline handler must never read a sleeping PCIe endpoint. */
#ifdef OP8_WAKE_PORT_SURVEY
    g_Port = LpiMap(PORT_DBI_PHYS, PAGE_SIZE, PAGE_READONLY);
    g_PortParf = LpiMap(PORT_PARF_PHYS, PAGE_SIZE, PAGE_READONLY);
    g_PortGcc = LpiMap(PORT_GCC_PHYS, PAGE_SIZE, PAGE_READONLY);
#endif
    /* use the observed SM8250 DRV2 and
     * physical counter rate. Do not arm on a mismatched platform. */
    if (!g_Frame || !g_Rsc || !g_Wdt || !g_Pdc ||
        __builtin_arm_rsr64("cntfrq_el0")!=19200000ULL ||
        Rd(g_Rsc,0)!=0x20000u || Rd(g_Rsc,0x0c)!=0x800c8104u) {
        InterlockedExchange(&g_Split[WQuarantine],5);
        if (g_Frame) MmUnmapIoSpace((PVOID)g_Frame,PAGE_SIZE);
        if (g_Rsc) MmUnmapIoSpace((PVOID)g_Rsc,0x3000);
        if (g_Wdt) MmUnmapIoSpace((PVOID)g_Wdt,PAGE_SIZE);
        if (g_Pdc) MmUnmapIoSpace((PVOID)g_Pdc,LPI_PDC_BYTES);
        g_Frame=g_Rsc=g_Wdt=g_Pdc=NULL;
        return;
    }
    if (g_Rsc) {
        RscSets(&idle, &commands);
        LpiPut(38, idle | commands << 8);
    }
    if (g_Pdc) {
        for (i = 0; i < 4; ++i)
            LpiPut(56 + i, Rd(g_Pdc, PDC_ENABLE + 4 * i));
        LpiPut(60, Rd(g_Pdc, PDC_PIN_CONFIG + 4));
    }
    /* Last: the notifications look at this word. */
    LpiPut(3, (g_Frame ? 1u : 0) | (g_Rsc ? 2u : 0) | (g_Wdt ? 4u : 0) | (g_Pdc ? 8u : 0));
}

static BOOLEAN LpiValues(VOID)
{
    WDFKEY key;
    ULONG on, longest, limit;
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(g_Driver, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return FALSE;
    on = ReadWakeDword(key, L"LpiSleep", 0) == 1;
    longest = ReadWakeDword(key, L"LpiLongestMs", LPI_LONGEST_MS);
    limit = ReadWakeDword(key, L"LpiForSeconds", 0);
    WdfRegistryClose(key);
    if (longest < 10 || longest > 20000)
        longest = LPI_LONGEST_MS;
    if (on == (ULONG)g_LpiRec[1] && longest == (ULONG)g_LpiRec[2])
        return FALSE;
    if (on && g_LpiIndex==(LONG)LPI_NONE) on=FALSE;
    if (on && !g_LpiRec[3] && !g_Split[WQuarantine])
        LpiMapAll();
    if (on && !g_LpiRec[1] && g_Frame) {
        ULONG64 start=FrameCounter(),span=(ULONG64)limit*1000*OP8_LPI_TICKS_MS;
        if (start==MAXULONGLONG || span>MAXULONGLONG-start) return FALSE;
        g_LpiEnd=limit?start+span:MAXULONGLONG;
    }
    LpiPut(2, longest);
    LpiPut(1, on);
    return TRUE;
}

static VOID LpiThread(PVOID Context)
{
    LARGE_INTEGER t;
    LONG seen = -1;
    BOOLEAN changed;
    UNREFERENCED_PARAMETER(Context);
    t.QuadPart = -(LONGLONG)LPI_THREAD_MS * 10000;
    while (g_LpiIndex != (LONG)LPI_NONE || g_LpiRec[39] < (LONG)LPI_GIVE_UP) {
        KeDelayExecutionThread(KernelMode, FALSE, &t);
        LpiCount(39);
        changed = LpiValues();
        if (g_LpiWatching)
            WatchThread();
        if (changed || seen != g_LpiRec[8] || (g_Split[WQuarantine] && !g_Split[WInactive])) {
            if (g_Split[WQuarantine]) g_Split[WInactive]=1;
            seen = g_LpiRec[8];
            LpiSave();
        }
    }
    LpiSave();
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* Once, from PrepareHardware (PASSIVE_LEVEL). */
VOID Op8LpiStart(VOID)
{
    HANDLE h;
    g_Split[WVersion]=1;
    if (InterlockedExchange(&g_LpiRec[0], 2))
        return;
    if (NT_SUCCESS(PsCreateSystemThread(&h, THREAD_ALL_ACCESS, NULL, NULL, NULL, LpiThread, NULL)))
        ZwClose(h);
}
