/** @file
  Probe.c: per-driver DXE dispatch probe (marks, dispatch watchdog pet) and
  the forced-dump helper (QHEE_PROBE_MARKS, QHEE_DISPATCH_WATCHDOG).

  Moved verbatim from Mu_Basecore MdeModulePkg/Core/Dxe/Dispatcher/Dispatcher.c
  (開發記錄, 重構計畫, 2026-12-11) with its
  comments, which follow unchanged (they still say "Dispatcher.c",
  "CoreDispatcher", "DxeMain.c" and "stays 0 here; build-desktop.py ... sets
  it in its staged copy" where they did).  What the move changed:
    - DxeProbeDriver is called from Op8El2Dxe.c's DriverStart callback
      (DxeCore hook H1, right before CoreStartImage, the place CoreDispatcher
      called it) with the driver's FvFileDevicePath; it is no longer STATIC.
      The hook protocol exists only once Op8El2Dxe ran (APRIORI after
      PcdDxe), so PcdDxe and Op8El2Dxe are no longer counted: the ordinal at
      0xC0000700 and the boxes are 2 lower than before for every later
      driver (重構計畫, risks).
    - The dispatch watchdog arming (QHEE_DISPATCH_WATCHDOG, 0, compiled out)
      that sat in CoreDispatcher is QheeDispatchWatchdogArm, called once from
      Op8El2DxeEntryPoint (CoreDispatcher ran it on every call).
    - Addresses with an Op8Records.h name use it (same values):
      OP8_WORD_FORCE_DUMP_TAG, OP8_REC_DXEPROBE_BASE / _NAME, OP8_FB_BASE.
    - QHEE_PROBE_MARKS: the default below is a copy of the one Dispatcher.c
      keeps for CoreDispatcher's stage marks; tools/probe-marks.sh sets both.
    - QheeProbeForceDump has no caller (none in Dispatcher.c either); kept.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/Op8Lib.h>
#include <Op8Records.h>
#include "Op8El2Internal.h"
#include <Library/DevicePathLib.h>

//
// : copy of Dispatcher.c's switch (that one stays for CoreDispatcher's stage marks).
//
//
// Probe-only instrumentation (framebuffer marks, DRAM records).  A normal
// firmware must not paint over the boot display; enable with
// -DQHEE_PROBE_MARKS=1 for probe images and RAM test variants.
//
#ifndef QHEE_PROBE_MARKS
#define QHEE_PROBE_MARKS  1
#endif

//
// DXE dispatch progress probe.
//
// For every driver the dispatcher starts this records
//   0xC0000700  dispatch ordinal
//   0xC0000710  the driver's file name as ASCII bytes (UCS-2 low bytes)
// and paints one box per driver on a dedicated framebuffer row so progress is
// visible on a photo.  A hang then leaves the name of the offending driver in
// DRAM for a forced 900E dump.
//

//
// Forces a 900E dump from DXE.  HCR_EL2.TSC is clear, so the SMC goes straight
// to EL3.  If that returns, the APSS watchdog is armed as a fallback.
//
VOID
QheeProbeForceDump (
  IN UINT64  Tag
  )
{
#if QHEE_PROBE_MARKS
  register UINT64 X0 __asm__ ("x0") = 0x02000108ULL;
  register UINT64 X1 __asm__ ("x1") = 1;
  register UINT64 X2 __asm__ ("x2") = 0;
  register UINT64 X3 __asm__ ("x3") = 0;

  *(volatile UINT64 *)(UINTN)OP8_WORD_FORCE_DUMP_TAG = Tag;
  __asm__ volatile ("dc civac, %0" :: "r" ((UINT64)(UINTN)OP8_WORD_FORCE_DUMP_TAG) : "memory");
  __asm__ volatile ("dsb sy" ::: "memory");

  __asm__ volatile ("smc #0" : "+r" (X0), "+r" (X1), "+r" (X2), "+r" (X3) :: "memory");

  *(volatile UINT32 *)(UINTN)0x17C1000CULL = 0x80000;
  *(volatile UINT32 *)(UINTN)0x17C10010ULL = 0x40000;
  __asm__ volatile ("dsb sy" ::: "memory");
  *(volatile UINT32 *)(UINTN)0x17C10008ULL = 1;

  for ( ; ; ) {
    __asm__ volatile ("wfi" ::: "memory");
  }

#else
  (void)Tag;
#endif
}

//
// 1 = arm the APSS watchdog in CoreDispatcher (bite 10 s, petted per driver):
// a hung driver then resets into a 900E (v204/v206).  0 for any boot that has
// to get past BDS (the EL2 Windows boot).
//
#define QHEE_DISPATCH_WATCHDOG  0

#define DXE_PROBE_FB       OP8_FB_BASE
#define DXE_PROBE_FB_W     1080ULL
#define DXE_PROBE_ROW_Y    1240ULL
#define DXE_PROBE_BOX_W    24ULL

#if QHEE_PROBE_MARKS
STATIC UINT32  mDxeProbeCount = 0;
#endif

VOID
DxeProbeDriver (
  IN EFI_DEVICE_PATH_PROTOCOL  *FilePath
  )
{
#if QHEE_PROBE_MARKS
  CHAR16  *Name = NULL;
  UINT32  I;
  UINT32  Col;

  mDxeProbeCount++;

  *(volatile UINT64 *)(UINTN)OP8_REC_DXEPROBE_BASE = mDxeProbeCount;

  //
  // Pull the file name out of the driver's device path: the FILEPATH node is
  // type 4 / subtype 4 and carries the UCS-2 name.
  //
  if (FilePath != NULL) {
    EFI_DEVICE_PATH_PROTOCOL  *Node = FilePath;
    while (!IsDevicePathEnd (Node)) {
      if ((DevicePathType (Node) == MEDIA_DEVICE_PATH) &&
          (DevicePathSubType (Node) == MEDIA_FILEPATH_DP))
      {
        Name = (CHAR16 *)((UINT8 *)Node + sizeof (EFI_DEVICE_PATH_PROTOCOL));
        break;
      }
      Node = NextDevicePathNode (Node);
    }
  }

  for (I = 0; I < 48; I++) {
    UINT8  Ch = 0;
    if (Name != NULL) {
      Ch = (UINT8)(Name[I] & 0xFF);
    }
    *(volatile UINT8 *)(UINTN)(OP8_REC_DXEPROBE_NAME + I) = Ch;
    if (Ch == 0) {
      break;
    }
  }

  //
  // v204: the caches are on in DXE, so without a clean the ordinal and name
  // stay in a dirty line and a reset loses them (v202's dump read a name of
  // "\x01").  Clean both 64-byte lines (0xC0000700 and 0xC0000740) to DRAM.
  //
  __asm__ volatile ("dc civac, %0" :: "r" ((UINT64)(UINTN)0xC0000700ULL) : "memory");
  __asm__ volatile ("dc civac, %0" :: "r" ((UINT64)(UINTN)0xC0000740ULL) : "memory");
  __asm__ volatile ("dsb sy" ::: "memory");

  //
  // v204: pet the APSS watchdog (WDT_RST, +0x04) before every driver starts,
  // so a bite means one driver ran past the bite time (10 s).
  //
#if QHEE_DISPATCH_WATCHDOG
  *(volatile UINT32 *)(UINTN)0x17C10004ULL = 1;
  __asm__ volatile ("dsb sy" ::: "memory");
#endif

  // One box per driver, 40 per row, two rows at y=1240 and y=1290.
  Col = mDxeProbeCount - 1;
  {
    UINT64  BaseY = DXE_PROBE_ROW_Y + (Col / 40) * 50;
    UINT64  X0    = 10 + (Col % 40) * DXE_PROBE_BOX_W;
    UINT64  X;
    UINT64  Y;
    for (Y = BaseY; Y < BaseY + 24; Y++) {
      for (X = X0; X < X0 + DXE_PROBE_BOX_W - 4; X++) {
        *(volatile UINT32 *)(UINTN)(DXE_PROBE_FB + ((Y * DXE_PROBE_FB_W) + X) * 4) = 0x0010FF10;
      }
      __asm__ volatile (
        "dc civac, %0"
        :: "r" ((UINT64)(UINTN)(DXE_PROBE_FB + ((Y * DXE_PROBE_FB_W) + X0) * 4))
        : "memory"
        );
    }
    __asm__ volatile ("dsb sy" ::: "memory");
  }

#else
  (void)FilePath;
#endif
}

//
// : the arming CoreDispatcher did right after QheeEl2SmmuPrepare and
// QheeEl2ResetStubPrepare (Dispatcher.c), as a function; Op8El2DxeEntryPoint calls it
// in that place.
//
VOID
QheeDispatchWatchdogArm (
  VOID
  )
{
  //
  // Arm the APSS watchdog: if a driver hangs at EL2 the board resets itself and
  // the 900E dump then shows how many drivers ran and the last one's name.
  //
  // v204: kpss layout as in Linux drivers/watchdog/qcom-wdt.c (SM8250
  // "qcom,apss-wdt-sm8250", "qcom,kpss-wdt", 32768 Hz sleep clock):
  //   +0x04 WDT_RST  +0x08 WDT_EN  +0x0C WDT_STS (read-only count)
  //   +0x10 WDT_BARK_TIME  +0x14 WDT_BITE_TIME
  // v203 wrote 0x800000 to STS (ignored) and 0x400000 (128 s) to BARK, never
  // set BITE or reset the count, so its 70 s wait proved nothing.  Here:
  // disable, reset the count, bark 8 s, bite 10 s, enable; read back to DRAM
  // 0xC0000780 (EN, STS, BARK, BITE) so the dump shows the arming took.
  // Off since the EL2 Windows boot (QHEE_DISPATCH_WATCHDOG 0): nothing pets it
  // after the dispatcher, so it would reset the board 10 s into BDS/Windows.
#if QHEE_DISPATCH_WATCHDOG
  *(volatile UINT32 *)(UINTN)0x17C10008ULL = 0;
  __asm__ volatile ("dsb sy" ::: "memory");
  *(volatile UINT32 *)(UINTN)0x17C10004ULL = 1;
  *(volatile UINT32 *)(UINTN)0x17C10010ULL = 8 * 32768;
  *(volatile UINT32 *)(UINTN)0x17C10014ULL = 10 * 32768;
  __asm__ volatile ("dsb sy" ::: "memory");
  *(volatile UINT32 *)(UINTN)0x17C10008ULL = 1;
  __asm__ volatile ("dsb sy" ::: "memory");
  *(volatile UINT64 *)(UINTN)0xC0000780ULL = *(volatile UINT32 *)(UINTN)0x17C10008ULL;
  *(volatile UINT64 *)(UINTN)0xC0000788ULL = *(volatile UINT32 *)(UINTN)0x17C1000CULL;
  *(volatile UINT64 *)(UINTN)0xC0000790ULL = *(volatile UINT32 *)(UINTN)0x17C10010ULL;
  *(volatile UINT64 *)(UINTN)0xC0000798ULL = *(volatile UINT32 *)(UINTN)0x17C10014ULL;
  *(volatile UINT64 *)(UINTN)0xC00007A0ULL = 0x5D204ULL;
  __asm__ volatile ("dc civac, %0" :: "r" ((UINT64)(UINTN)0xC0000780ULL) : "memory");
  __asm__ volatile ("dsb sy" ::: "memory");
#endif
}
