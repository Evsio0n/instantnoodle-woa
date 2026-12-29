/* SPDX-License-Identifier: MIT
 *  Native storufs retains the link and PHY.
 */
#pragma once
VOID Op8UfsDpmInit(VOID);
BOOLEAN Op8UfsIdleReady(VOID);
BOOLEAN Op8UfsDpm(ULONG notification,PVOID data,BOOLEAN *result);
BOOLEAN Op8UfsNativeHold(ULONG64 generation,BOOLEAN take);
BOOLEAN Op8UfsNativeHeld(ULONG64 generation);
VOID Op8UfsDpmReport(ULONG *words);
#define OP8_UFS_DPM_WORDS 16u

/* UFS host clock handoff, separate from the PHY. */
#include "Op8Exit.h"
BOOLEAN Op8UfsExitRead(WDFDEVICE device,OP8_UFS_EXIT *r);
BOOLEAN Op8UfsBandwidthHeld(VOID);
ULONG64 Op8UfsIdleEpoch(VOID);
VOID Op8UfsBranchStart(WDFDEVICE device,WDFCMRESLIST raw,WDFCMRESLIST translated);
VOID Op8UfsBranchReport(ULONG *words);
VOID Op8UfsDumpReclaim(VOID);
