#pragma once
#include <ntddk.h>
/* 2026-12-13: Do not mix WDK PEP ABIs. */
#ifndef PEPFX
#include <pep_x.h>
#endif

#define IN2010_EPSS_DOMAINS 3
#define IN2010_EPSS_MAX_ROWS 40

/* Immutable after initialization. A future owner builds a fresh copy before publishing it. */
typedef struct {
    ULONG FrequencyKHz[IN2010_EPSS_MAX_ROWS]; /* EPSS order, slowest first */
    UCHAR Count;
    BOOLEAN FrequenciesKnown;
} IN2010_EPSS_DOMAIN;

typedef struct {
    BOOLEAN Valid;
    IN2010_EPSS_DOMAIN Domain[IN2010_EPSS_DOMAINS];
} IN2010_EPSS_TABLE;

typedef struct {
    ULONG NominalKHz;
    ULONG LowestNonlinearKHz;
} IN2010_EPSS_THRESHOLDS;

typedef struct {
    ULONG DomainId;
    ULONG DomainMembers;
    ULONG MemberMask;
} IN2010_EPSS_TOPOLOGY;

/* Input is the fixed vendor-specific ACPI OP8T captured by the board firmware.
 * AlternatePllHz is the parent clock, before Android's CLK_HW_DIV of two.
 * Zero leaves alternate rows unknown. This interface has no MMIO address arguments. */
NTSTATUS In2010ReadEpssTable(const UCHAR *Acpi, SIZE_T Bytes, ULONG AlternatePllHz,
                             IN2010_EPSS_TABLE *Result);
NTSTATUS In2010GetEpssTopology(ULONG CpuUid, IN2010_EPSS_TOPOLOGY *Topology);
NTSTATUS In2010QueryEpssStates(const IN2010_EPSS_TABLE *Table, ULONG CpuUid,
                               PEP_PPM_QUERY_DISCRETE_PERF_STATES *Query);
NTSTATUS In2010QueryEpssCapabilities(const IN2010_EPSS_TABLE *Table, ULONG CpuUid,
                                     const IN2010_EPSS_THRESHOLDS *Thresholds,
                                     PEP_PPM_QUERY_PERF_CAPABILITIES *Output);
NTSTATUS In2010ResolveEpssState(const IN2010_EPSS_TABLE *Table, ULONG CpuUid, UCHAR OsOrdinal,
                                ULONG *EpssIndex, ULONG *RequestedKHz);
