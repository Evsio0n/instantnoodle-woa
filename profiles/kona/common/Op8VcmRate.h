/* SPDX-License-Identifier: MIT
 *  dynamic video clocks with the live
 * R23 decoder. No handles or memory addresses travel on this channel.
 * A V2 client holds the active VCM association on the calling thread.
 */
#pragma once
#define OP8_VCM_CHANNEL L"\\Callback\\Op8In2010VcmRateV2"
#define OP8_VCM_TAG 0x56434d32u
enum { Op8VcOpen=1, Op8VcPlan, Op8VcApplied, Op8VcDrop, Op8VcLost, Op8VcCheck };
typedef struct {
    ULONG64 lease;
    ULONG size,operation,width,height,actual,requested;
    NTSTATUS status;
    ULONG temperatureVeto;
    LONG deciC;
} OP8_VCM_RATE;
