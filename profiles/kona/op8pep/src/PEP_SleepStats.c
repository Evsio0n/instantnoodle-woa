/* SPDX-License-Identifier: MIT */
/*
 * Sleep counters of the always-on subsystem (AOSS), read only: "aosd" (deep sleep), "cxsd" (CX collapse) and "ddr".
 * They are the hardware's own answer to whether the phone really slept in standby.
 *
 * Layout from Linux drivers/soc/qcom/qcom_stats.c and the phone's device tree: the word at 0xc3f0004 is the offset of
 * three 32-byte records from 0xc300000. A record is type (four characters), count, last entered, last exited and
 * accumulated time in 19.2 MHz ticks.
 *
 * Status_SleepV1 (ULONG):
 *    0 version 1          1 state (OP8_SLEEP_*)     2 offset word    3 DDR offset word
 *    4 reads              5 last read, ms           6-7 performance counter then    8 its frequency
 *    9 first read, ms    10 unsteady reads         11 offset in the page    12-15 zero
 *   16-39 the three records as the hardware holds them
 */
#include "op8pep.h"
#include "Op8Island.h"

enum {
    OP8_SLEEP_NOT_READ = 0,
    OP8_SLEEP_OK = 1,
    OP8_SLEEP_MAP_OFFSET = 2,
    OP8_SLEEP_OFFSET_RANGE = 3,
    OP8_SLEEP_MAP_RECORDS = 4,
    OP8_SLEEP_NOT_PASSIVE = 5
};
#define OP8_SLEEP_OFFSET_PAGE  0x0c3f0000ULL /* holds offset_addr 0xc3f0004 (rpm) and 0xc3f001c (ddr) */
#define OP8_SLEEP_BASE         0x0c300000ULL /* phys_addr_base */
#define OP8_SLEEP_REGION_END   0x0c400000ULL /* records must stay in AOSS message RAM */
#define OP8_SLEEP_RECORDS      3
#define OP8_SLEEP_RECORD_WORDS 8

static volatile LONG g_SleepInit;      /* 0 = not tried, 1 = mapping, 2 = done (state says how) */
static volatile ULONG *g_SleepRecords; /* first record, read-only mapping */
static volatile LONG g_SleepRec[OP8_SLEEP_STATUS_WORDS];

static ULONG SleepNowMs(VOID)
{
    return (ULONG)(KeQueryInterruptTime() / 10000);
}

/* PASSIVE. Map once. Returns the state. */
static ULONG SleepMap(VOID)
{
    PHYSICAL_ADDRESS pa;
    volatile ULONG *offsets;
    ULONG rpm, ddr, state;
    ULONG64 records;
    /* A torn sample does not invalidate a successful mapping. */
    if (InterlockedCompareExchange(&g_SleepInit,2,2)==2 && g_SleepRecords)
        return OP8_SLEEP_OK;
    if (InterlockedCompareExchange(&g_SleepInit, 1, 0) != 0)
        return (ULONG)InterlockedCompareExchange(&g_SleepRec[1], 0, 0);
    pa.QuadPart = (LONGLONG)OP8_SLEEP_OFFSET_PAGE;
    offsets = (volatile ULONG *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READONLY | PAGE_NOCACHE);
    if (!offsets) {
        state = OP8_SLEEP_MAP_OFFSET;
        goto done;
    }
    rpm = READ_REGISTER_ULONG(&offsets[0x4 >> 2]);
    ddr = READ_REGISTER_ULONG(&offsets[0x1c >> 2]);
    MmUnmapIoSpace((PVOID)offsets, PAGE_SIZE);
    InterlockedExchange(&g_SleepRec[2], (LONG)rpm);
    InterlockedExchange(&g_SleepRec[3], (LONG)ddr);
    records = OP8_SLEEP_BASE + rpm;
    /* The three records must lie in AOSS message RAM, be 4-byte aligned and not cross a page. */
    if ((rpm & 3) || records >= OP8_SLEEP_REGION_END ||
        (records & (PAGE_SIZE - 1)) + OP8_SLEEP_RECORDS * OP8_SLEEP_RECORD_WORDS * sizeof(ULONG) > PAGE_SIZE) {
        state = OP8_SLEEP_OFFSET_RANGE;
        goto done;
    }
    pa.QuadPart = (LONGLONG)(records & ~(ULONG64)(PAGE_SIZE - 1));
    offsets = (volatile ULONG *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READONLY | PAGE_NOCACHE);
    if (!offsets) {
        state = OP8_SLEEP_MAP_RECORDS;
        goto done;
    }
    InterlockedExchange(&g_SleepRec[11], (LONG)(records & (PAGE_SIZE - 1)));
    g_SleepRecords = (volatile ULONG *)((volatile UCHAR *)offsets + (records & (PAGE_SIZE - 1)));
    state = OP8_SLEEP_OK;
done:
    InterlockedExchange(&g_SleepRec[1], (LONG)state);
    InterlockedExchange(&g_SleepInit, 2);
    return state;
}

/* PASSIVE_LEVEL. Copies the three records. A record whose count moves during the copy is read again, three times at
 * most; then the last copy stays. */
static VOID SleepRead(VOID)
{
    ULONG r, w, tries;
    LARGE_INTEGER freq, pc;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        InterlockedCompareExchange(&g_SleepRec[1], OP8_SLEEP_NOT_PASSIVE, OP8_SLEEP_NOT_READ);
        return;
    }
    InterlockedExchange(&g_SleepRec[0], 1);
    if (SleepMap() != OP8_SLEEP_OK || InterlockedCompareExchange(&g_SleepInit, 2, 2) != 2 || !g_SleepRecords)
        return;
    for (r = 0; r < OP8_SLEEP_RECORDS; r++) {
        volatile ULONG *src = g_SleepRecords + r * OP8_SLEEP_RECORD_WORDS;
        ULONG copy[OP8_SLEEP_RECORD_WORDS];
        for (tries = 0; tries < 3; tries++) {
            ULONG before = READ_REGISTER_ULONG(&src[1]);
            for (w = 0; w < OP8_SLEEP_RECORD_WORDS; w++)
                copy[w] = READ_REGISTER_ULONG(&src[w]);
            BOOLEAN same=copy[1]==before;
            for (w=0; w<OP8_SLEEP_RECORD_WORDS; w++)
                if (READ_REGISTER_ULONG(&src[w])!=copy[w]) same=FALSE;
            if (same) break;
            InterlockedIncrement(&g_SleepRec[10]);
        }
        if (tries == 3) { InterlockedExchange(&g_SleepRec[1],6); return; }
        for (w = 0; w < OP8_SLEEP_RECORD_WORDS; w++)
            InterlockedExchange(&g_SleepRec[16 + r * OP8_SLEEP_RECORD_WORDS + w], (LONG)copy[w]);
    }
    InterlockedExchange(&g_SleepRec[1],OP8_SLEEP_OK);
    pc = KeQueryPerformanceCounter(&freq);
    InterlockedExchange(&g_SleepRec[6], (LONG)pc.LowPart);
    InterlockedExchange(&g_SleepRec[7], (LONG)pc.HighPart);
    InterlockedExchange(&g_SleepRec[8], (LONG)freq.LowPart);
    InterlockedExchange(&g_SleepRec[5], (LONG)SleepNowMs());
    InterlockedCompareExchange(&g_SleepRec[9], (LONG)SleepNowMs(), 0);
    InterlockedIncrement(&g_SleepRec[4]);
}

/* PASSIVE (Op8SaveStatus). */
/* Serialize screen transitions with periodic snapshots. */
static volatile LONG sleepBusy;
VOID Op8SleepStatus(ULONG *Out)
{
    if (InterlockedCompareExchange(&sleepBusy,1,0)) {
        RtlZeroMemory(Out,sizeof(ULONG)*OP8_SLEEP_STATUS_WORDS);
        return;
    }
    ULONG i;
    SleepRead();
    for (i = 0; i < OP8_SLEEP_STATUS_WORDS; i++)
        Out[i] = (ULONG)InterlockedCompareExchange(&g_SleepRec[i], 0, 0);
    InterlockedExchange(&sleepBusy,0);
}

/* PASSIVE_LEVEL. After the first 30 minutes the status thread saves only this record, once a minute. */
VOID Op8SleepSave(WDFDRIVER Driver)
{
    WDFKEY key;
    ULONG rec[OP8_SLEEP_STATUS_WORDS];
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    Op8SleepStatus(rec);
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(Driver, KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return;
    Op8ResidencySave(key,rec);
    PutBinary(key, L"Status_SleepV1", rec, sizeof(rec));
    WdfRegistryClose(key);
}
