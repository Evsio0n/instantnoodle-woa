/* SPDX-License-Identifier: MIT */
/*
 * Sleep of the whole processor complex ("platform.DRIPS" in \_SB.SYSM._LPI).
 *
 *   Lpi_Plan.c  decides whether the complex may sleep now and when it has to wake; no hardware access, so
 *               tests/lpi_test.c runs it on a development machine
 *   PEP_Lpi.c   answers Windows' LPI notifications, reads and writes the registers, keeps the record
 */
#pragma once

/* What _LPI adds for the platform level. With the cluster's 0x40 below it the firmware gets mode 0x224 or 0xc24. Any
 * other value is not ours: the firmware refuses 0xc300 and stops the phone on a mode it does not know. */
#define OP8_LPI_ENTRY_CX   0x2200u
#define OP8_LPI_ENTRY_LLCC 0xc200u

#define OP8_LPI_TICKS_MS  19200u /* the system counter runs at 19.2 MHz */
#define OP8_LPI_MIN_TICKS (2u * OP8_LPI_TICKS_MS)
#define OP8_LPI_NAP_TICKS (16u * OP8_LPI_TICKS_MS)

/* CNTP_CTL of the always-on timer frame */
#define OP8_LPI_TIMER_ON     1u
#define OP8_LPI_TIMER_MASKED 2u

typedef enum _OP8_LPI_VERDICT {
    Op8LpiGo,
    Op8LpiOff,      /* LpiSleep is not 1, or the registers are not mapped */
    Op8LpiNoTimer,  /* the always-on timer is off or masked, and no nap is wanted */
    Op8LpiTooSoon,  /* it is due already, or in less than 2 ms */
    Op8LpiRscBusy,  /* a vote is under way */
    Op8LpiLeftover, /* a sleep or wake set holds commands nobody here wrote */
    Op8LpiNap,      /* go, for NapTicks: the timer is off, so it has to be started here */
    Op8LpiVerdicts
} OP8_LPI_VERDICT;

typedef struct _OP8_LPI_NOW {
    ULONG64 Counter;   /* system counter */
    ULONG64 Compare;   /* compare value of the timer Windows armed */
    ULONG TimerControl;
    ULONG TcsIdle;     /* bit t: TCS t is idle */
    ULONG TcsCommands; /* bit t: TCS t has commands enabled */
} OP8_LPI_NOW;

BOOLEAN Op8LpiOurEntry(ULONG64 Entry);
OP8_LPI_VERDICT Op8LpiPlan(const OP8_LPI_NOW *Now, ULONG64 LongestTicks, ULONG64 NapTicks, ULONG64 *Wake);
ULONG Op8LpiWakeHigh(ULONG64 Wake);
ULONG Op8LpiBucket(ULONG64 Ticks);

#define OP8_LPI_BUCKETS 10u /* upper limits 0.3, 1, 5, 10, 20, 50, 100, 500, 1000 ms, longer */

/* Allow for the measured wake-up delay.
 * kona-pm.dtsi LLCC-off exit 6562 us; round UP in the 19.2 MHz domain.
 * Keep the Windows deadline unchanged; bring the complex up first. */
#define OP8_WAKE_HEADROOM ((6562ULL*192u+9u)/10u)
#define OP8_WAKE_MINIMUM ((9987ULL*192u+9u)/10u)
#define OP8_WAKE_LATE (2ULL*OP8_LPI_NAP_TICKS)
#define OP8_LPI_STATUS_WORDS 128
#define OP8_WAKE_WORDS 32
VOID Op8LpiStart(VOID);
BOOLEAN Op8LpiNotify(ULONG Notification,PVOID Data);
BOOLEAN Op8WakePrepare(VOID);
VOID Op8WakeAbort(VOID);
VOID Op8WakeComplete(VOID);
