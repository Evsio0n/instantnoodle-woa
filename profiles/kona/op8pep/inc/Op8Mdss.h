/* SPDX-License-Identifier: MIT
 *  */
#pragma once
NTSTATUS Op8MdssPublish(WDFDEVICE device);
VOID Op8MdssInitialize(VOID);
VOID Op8MdssPowerEdge(DEVICE_POWER_STATE target,BOOLEAN completed,BOOLEAN system);
VOID Op8MdssStop(WDFDEVICE device);
BOOLEAN Op8MdssBound(VOID);
BOOLEAN Op8MdssClaim(volatile LONG *slot);
#define OP8_MDSS_RECORD_WORDS 24u
VOID Op8MdssReport(ULONG *out);
VOID Op8MdssPerfInit(VOID);
VOID Op8MdssPerfStop(VOID);
BOOLEAN Op8MdssPending(VOID);
BOOLEAN Op8MdssWorker(PPEP_WORK work);
BOOLEAN Op8MdssQueue(OP8_OWNED *o,PPEP_REQUEST_COMPONENT_PERF_STATE request);
ULONG64 Op8MdssSession(VOID);
BOOLEAN Op8MdssPerfBusy(VOID);
BOOLEAN Op8MdssRotRate(OP8_OWNED *,ULONG,ULONG64);
typedef struct {
    ULONG index,hz;
    ULONG avgIndex,peakIndex;
    ULONG64 average,peak;
    BOOLEAN hasAvg,hasPeak;
    BOOLEAN resetZero,clock,override,release;
} OP8_MD_VOTE;
BOOLEAN Op8MdssTransition(OP8_OWNED *,ULONG,ULONG64,OP8_MD_VOTE *);
VOID Op8MdssApplied(OP8_OWNED *,ULONG,const OP8_MD_VOTE *);
VOID Op8MdssRateStatus(ULONG *out);
