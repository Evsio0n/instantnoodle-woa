/** @file
  Op8SecHookLib internals: the probe switch shared by Op8SecHookRecord.c and
  Op8SecHook.c.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef OP8_SEC_HOOK_INTERNAL_H_
#define OP8_SEC_HOOK_INTERNAL_H_

#include <Op8Records.h>

//
// Probe-only instrumentation (DRAM trace words, framebuffer marks) for SEC, PlatformPei.c,
// PrePiLib.c, MemoryInitPei.c and ArmMmuLibCore.c.  Note that the default is 1.  Firmware for
// normal use must not write reserved DRAM or paint over the boot display: build it with
// -DQHEE_PROBE_MARKS=0.
//
#ifndef QHEE_PROBE_MARKS
#define QHEE_PROBE_MARKS  1
#endif

#endif // OP8_SEC_HOOK_INTERNAL_H_
