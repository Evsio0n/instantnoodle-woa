/** @file
  Probe.c: marks for each DXE driver that starts, the dispatch watchdog, and the
  forced-dump helper (QHEE_PROBE_MARKS, QHEE_DISPATCH_WATCHDOG).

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
// Marks on the screen and in DRAM.  Off by default: normal firmware must not
// paint over the boot display.  Set it with -DQHEE_PROBE_MARKS=1 for test builds,
// here and for the stage marks in DxeCore's Dispatcher.c.
//
#ifndef QHEE_PROBE_MARKS
#define QHEE_PROBE_MARKS  1
#endif

//
// DXE dispatch progress.  For every driver that starts, record
//   0xC0000700  its ordinal
//   0xC0000710  its file name as ASCII bytes (UCS-2 low bytes)
// and paint one box on a row of its own, so that progress is visible on a photo.
// After a hang the record names the driver that did not return.  PcdDxe and
// Op8El2Dxe are not counted: they start before the hook protocol exists.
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
// 1 = arm the APSS watchdog (bite 10 s, petted per driver): a hung driver then
// resets into a 900E.  Keep 0 for any boot that has to get past BDS, because
// nothing pets it after the dispatcher.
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
  // The caches are on in DXE: without a clean the ordinal and the name stay in a
  // dirty line and a reset loses them.  Clean both 64-byte lines (0xC0000700 and
  // 0xC0000740) to DRAM.
  //
  __asm__ volatile ("dc civac, %0" :: "r" ((UINT64)(UINTN)0xC0000700ULL) : "memory");
  __asm__ volatile ("dc civac, %0" :: "r" ((UINT64)(UINTN)0xC0000740ULL) : "memory");
  __asm__ volatile ("dsb sy" ::: "memory");

  //
  // Pet the APSS watchdog (WDT_RST, +0x04) before every driver starts, so a bite
  // means that one driver ran longer than the bite time (10 s).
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
// Called once from Op8El2DxeEntryPoint, after the SMMU and the reset stub are
// prepared.
//
VOID
QheeDispatchWatchdogArm (
  VOID
  )
{
  // Arm the APSS watchdog: if a driver hangs at EL2 the board resets itself, and
  // the 900E dump then shows how many drivers ran and the last one's name.
  //
  // kpss layout as in Linux drivers/watchdog/qcom-wdt.c (SM8250
  // "qcom,apss-wdt-sm8250", "qcom,kpss-wdt", 32768 Hz sleep clock):
  //   +0x04 WDT_RST  +0x08 WDT_EN  +0x0C WDT_STS (read-only count)
  //   +0x10 WDT_BARK_TIME  +0x14 WDT_BITE_TIME
  // Disable, reset the count, bark 8 s, bite 10 s, enable; EN, STS, BARK and BITE
  // are read back to DRAM 0xC0000780, so a dump shows whether the arming took.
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
