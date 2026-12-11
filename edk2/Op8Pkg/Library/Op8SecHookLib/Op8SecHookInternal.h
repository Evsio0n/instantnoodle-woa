/** @file
  Op8SecHookLib internals: the probe switch shared by Op8SecHookRecord.c and
  Op8SecHook.c.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef OP8_SEC_HOOK_INTERNAL_H_
#define OP8_SEC_HOOK_INTERNAL_H_

#include <Op8Records.h>

//
// Moved here from SiliciumPkg Sec.c and UefiCpuPkg ArmMmuLibCore.c
// (2026-12-11, ), where each file carried this switch:
//
// Probe-only instrumentation (DRAM trace words, framebuffer marks).  A normal
// firmware must not write reserved DRAM or paint over the boot display; enable
// with -DQHEE_PROBE_MARKS=1 for probe images and RAM test variants.
//
// QcomPkg PlatformPei.c and EmbeddedPkg PrePiLib.c carried it with this text:
//
// Probe-only instrumentation: these calls paint the framebuffer.  A normal
// firmware must not do that; enable with -DQHEE_PROBE_MARKS=1 for probe images.
//
// The default stays 1, as it was in all of those files (tools/probe-marks.sh
// status).  One difference: SiliciumPkg MemoryInitPei.c's QTRACE had no switch
// at all; it now goes through SecPlatformHookTrace and so follows this switch
// too (no change while it is 1).
//
#ifndef QHEE_PROBE_MARKS
#define QHEE_PROBE_MARKS  1
#endif

#endif // OP8_SEC_HOOK_INTERNAL_H_
