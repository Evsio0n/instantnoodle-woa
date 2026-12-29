/* SPDX-License-Identifier: MIT */
/*
 * May the processor complex sleep now, and until when?
 *
 * No processor timer runs in that sleep. The RSC powers the complex up at a time written beforehand, but a processor
 * only starts on an interrupt. Android takes the time from the memory-mapped always-on timer (drivers/soc/qcom/
 * system_pm.c), so that this timer's interrupt is due at the same moment. Windows arms it before it goes to sleep, too.
 * The sleep is cut to LongestTicks, so that an interrupt that cannot wake the complex is seen at most that late; the
 * timer then has to be set to the same time.
 *
 * After a few sleeps shorter than 1 ms Windows leaves the timer off for one tick (15.6 ms) and asks for the sleep all
 * the same, over and over. NapTicks answers that with one short sleep; 0 refuses it.
 */
#include "op8pep.h"
#include "wake_timer.h"

#define TCS_ACTIVE 0x03u /* TCS 0-1 */
#define TCS_STORED 0xfcu /* 2-4 are sent when the complex sleeps, 5-7 when it wakes */
#define HIGH_MASK  0x00ffffffu
#define HIGH_VALID 0x80000000u

BOOLEAN Op8LpiOurEntry(ULONG64 Entry)
{
    /* only the W91 LLCC entry carries the
     * budget used for the split. Do not opt other firmware into it. */
    return Entry == OP8_LPI_ENTRY_LLCC;
}

OP8_LPI_VERDICT Op8LpiPlan(const OP8_LPI_NOW *Now, ULONG64 LongestTicks, ULONG64 NapTicks, ULONG64 *Wake)
{
    BOOLEAN armed = (Now->TimerControl & (OP8_LPI_TIMER_ON | OP8_LPI_TIMER_MASKED)) == OP8_LPI_TIMER_ON;
    ULONG64 latest = Now->Counter + (armed || NapTicks > LongestTicks ? LongestTicks : NapTicks);
    *Wake = 0;
    if (!armed && !NapTicks)
        return Op8LpiNoTimer;
    /* 5.86 s wake delay. The original shared
     * deadline could expire before the processor complex powered on.
     * Avoid a 56-bit RSC wrap and honour Kona's minimum residency. */
    if (latest < Now->Counter || latest >= (1ULL<<56) ||
        latest-Now->Counter < OP8_WAKE_MINIMUM ||
        (armed && Now->Compare < Now->Counter + OP8_WAKE_MINIMUM))
        return Op8LpiTooSoon;
    if ((Now->TcsIdle & TCS_ACTIVE) != TCS_ACTIVE)
        return Op8LpiRscBusy;
    if (Now->TcsCommands & TCS_STORED)
        return Op8LpiLeftover;
    *Wake = armed && Now->Compare < latest ? Now->Compare : latest;
    return armed ? Op8LpiGo : Op8LpiNap;
}

/* Upper word of the RSC's wake time: 24 bits and a valid flag (Linux rpmh-rsc.c, RSC_DRV_CTL_TCS_DATA_HI). */
ULONG Op8LpiWakeHigh(ULONG64 Wake)
{
    return ((ULONG)(Wake >> 32) & HIGH_MASK) | HIGH_VALID;
}

ULONG Op8LpiBucket(ULONG64 Ticks)
{
    static const ULONG limit[OP8_LPI_BUCKETS - 1] = { 5760, 19200, 96000, 192000, 384000, 960000, 1920000, 9600000,
                                                      19200000 };
    ULONG i = 0;
    while (i < OP8_LPI_BUCKETS - 1 && Ticks >= limit[i])
        ++i;
    return i;
}
