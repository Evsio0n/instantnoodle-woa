/* SPDX-License-Identifier: MIT */
/* op8gov.h -- constants and types of op8gov.c */
#pragma once
#include <ntifs.h>

#define EPSS_SILVER  0x18591000ULL
#define EPSS_GOLD    0x18592000ULL
#define EPSS_PRIME   0x18593000ULL
#define TSENS0       0x0C263000ULL
#define TSENS1       0x0C265000ULL
#define R_ENABLE     0x000
#define R_DOMAIN     0x020
#define R_LUT        0x100
#define R_PERF       0x320
#define NSENS        16
#define NCPU         8
#define INVALID_TEMP 0x7FFFFFFF

typedef struct {
    LARGE_INTEGER IdleTime, KernelTime, UserTime, DpcTime, InterruptTime;
    ULONG InterruptCount;
} PROC_PERF;

typedef struct {
    ULONG Version, Stage;
    NTSTATUS Status;
    ULONG Mask, PeriodMs, MarginPct, DownHold;
    LONG HotDeciC, CoolDeciC, GuardDeciC;
    ULONG Enable[3], Orig[3], Rows[3], Top[3], Floor[3];
    ULONG Cur[3], Cap[3], CapMin[3], Changes[3];
    ULONG Ticks, Trips, Tripped, Errors;
    LONG CurDeciC, MaxDeciC;
    ULONG MaxSensor, SensorMask;
    ULONG DtMin, DtMax, DtSumLo, DtSumHi; /* 100 ns */
    ULONG Res[3][32];                     /* ticks spent at each row */
    ULONG UtilHist[3][11];                /* domain load in 10% buckets */
    ULONG Khz[3][32];
    ULONG ReadBack[3], DomainL[3], Mismatch[3];
    ULONG StatsWrites, CpuCount;
    ULONG StepMs, StepDeciC, TripTick, TripDeciC;
} GOV_STATS;

C_ASSERT(sizeof(GOV_STATS) == 4 * (3 + 4 + 3 + 15 + 12 + 4 + 2 + 2 + 4 + 96 + 33 + 96 + 9 + 2 + 4)); /* 1156 bytes */

/* Windows performance requests from op8pep. */
typedef struct {
    ULONG Version, Enabled;
    NTSTATUS CbStatus;
    ULONG Packets, BadPackets, LastLo, LastHi, AgeMs;
    ULONG DemandTicks[3], FallbackTicks[3], Clamped[3], Want[3];
} GOV_PPM;

C_ASSERT(sizeof(GOV_PPM) == 4 * (8 + 12));

/* Only Tick and Unload (after joining the thread) publish caps to op8pep. */
typedef struct {
    ULONG Version, Enabled;
    NTSTATUS CbStatus;
    ULONG Sent, Changes, Heartbeats, LastLo, LastHi;
} GOV_LIM;

C_ASSERT(sizeof(GOV_LIM) == 4 * 8);
