/** @file
  Wdog.c: APSS watchdog bite N ms after ExitBootServices (QHEE_EL2_WDOG_BITE_MS,
  QHEE_EL2_WDOG_NO_DLOAD, 'WDG2').

  Moved verbatim from Mu_Basecore MdeModulePkg/Core/Dxe/Dispatcher/Dispatcher.c
  (開發記錄, 重構計畫, 2026-12-11) with its
  comments, which follow unchanged (they still say "Dispatcher.c",
  "CoreDispatcher", "DxeMain.c" and "stays 0 here; build-desktop.py ... sets
  it in its staged copy" where they did).  What the move changed:
    - The QHEE_EL2_* default that stood here ("#ifndef ... #define ... 0")
      is in Op8El2Config.h; build-desktop.py gives the switch to the
      staged Op8El2Dxe compile (build-op8el2.sh -D), no longer to
      Dispatcher.c.  The #error checks kept their place and text.
    - QheeEl2WdogBite is called from Op8El2Dxe.c's EbsLast callback in its
      old place (last before the readers that need the bite), and from
      QheeEl2UsbProbe stage 0 (UsbProbe.c) as before; no longer STATIC.
    - QHEE_EL2_WDOG_NO_DLOAD has no effect (); kept, default 0.
    - Record and watchdog addresses use OP8_REC_WDG_BASE and
      OP8_APSS_WDT_BASE (same values).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/Op8Lib.h>
#include <Op8Records.h>
#include "Op8El2Internal.h"

//
// el2k7 (2026-12-10, RAM test only, 開發記錄): a watchdog bite as the way
// out of a hang after ExitBootServices.  hvaa64 with its debugger enabled
// stops in a breakpoint loop on KeRaiseSystemError instead of calling PSCI
// (4n), so the board would sit there for good; and a reset that does not go
// through TZ's PSCI call may keep DRAM, which the PSCI one does not.
// At ExitBootServices: write the download-mode cookie (TCSR_BOOT_MISC_DETECT
// 0x10 by SCM IO write, as el2k2, which read it back) and arm the APSS
// watchdog (kpss layout, see the v204 note in CoreDispatcher: disable, reset
// the count, bark = bite = N s of the 32768 Hz sleep clock, enable without
// the bark interrupt).  Nothing in this Windows build pets it, so it bites N
// seconds after ExitBootServices whatever the system is doing.
// QHEE_EL2_WDOG_BITE_SECONDS stays 0 here; build-desktop.py --el2-wdog=N (RAM
// variants only) sets it in its staged copy.  Not together with
// QHEE_EL2_ARM_DLOAD (same record space).  Record at 0xC0001BC0: u32 'WDG1',
// u32 seconds, u64 SCM write status, u64 TCSR read back, u32 WDT_EN and u32
// WDT_BITE_TIME read back.
//
// Results (開發記錄).  啟動工具 #2117, Hyper-V off, 5 s: the bite lands
// straight in 900E and DRAM is kept (929 intact DOS-stub strings in 8 GiB,
// this record and 'PONB' read back whole; record: status 0, TCSR 0x10, EN 1,
// BITE 0x28000).  啟動工具 #2118, Hyper-V on with its debugger on in the RAM
// BCD, 60 s: no reset at 43 s any more, the bite came instead, and hvaa64 was
// read whole at physical 0xB0600000 - stuck in its debugger transport start
// (state 0x97A24 = 1, 0x746E0 still 0), init phase 0, error record empty.
// Since then the time is in milliseconds (the define below, --el2-wdog-ms=N;
// --el2-wdog=N still takes seconds): the record's second u32 is milliseconds
// and its tag is 'WDG2'.
//
// (the QHEE_EL2_WDOG_BITE_MS default is in Op8El2Config.h)
 #if QHEE_EL2_ARM_DLOAD && QHEE_EL2_WDOG_BITE_MS
  #error QHEE_EL2_ARM_DLOAD and QHEE_EL2_WDOG_BITE_MS share 0xC0001BC0
 #endif

//
// 2026-12-11 (RAM test only): QHEE_EL2_WDOG_NO_DLOAD
// turns the bite above into a plain hardware reset.  QheeEl2WdogBite then
// skips the download-mode cookie (the TCSR_BOOT_MISC_DETECT 0x10 IO write);
// it still reads TCSR back and arms the watchdog exactly as before.  Without
// the cookie the bite does not stop in 900E: XBL runs again (DRAM is not read
// for that boot), and with QHEE_EL2_PON_BOOTLOADER the boot stops in stock
// fastboot.  Purpose: end an EL2 boot that has MEM_PROTECT on with a realistic
// unclean reset (no PSCI SYSTEM_RESET/OFF), so that the next boot's SCM 6/8
// can be checked for x1 = 1 and the wipe it asks for (Op8El2Dxe MemWipe.c).
// Record 'WDG2' as above, except that the SCM status u64 (0xC0001BC8) is ~0
// (no write was made).  QHEE_EL2_WDOG_NO_DLOAD stays 0 here; build-desktop.py
// --el2-wdog-no-dload (RAM variants only, needs --el2-wdog and
// --el2-pon-bootloader) sets it.
// Result (開發記錄, 啟動工具 #2164): the switch has no effect, because
// TCSR_BOOT_MISC_DETECT already reads 0x10 (download mode) before this code runs, so
// the bite still lands in 900E.
//
// (the QHEE_EL2_WDOG_NO_DLOAD default is in Op8El2Config.h)
 #if QHEE_EL2_WDOG_NO_DLOAD && !(QHEE_EL2_WDOG_BITE_MS && QHEE_EL2_PON_BOOTLOADER)
  #error QHEE_EL2_WDOG_NO_DLOAD needs QHEE_EL2_WDOG_BITE_MS and QHEE_EL2_PON_BOOTLOADER (the plain reset must stop in fastboot)
 #endif

VOID
QheeEl2WdogBite (
  VOID
  )
{
 #if QHEE_EL2_WDOG_BITE_MS
  volatile UINT32  *Rec;
  volatile UINT64  *Raw;
  volatile UINT32  *Wdt;
  UINT64           Res;
  UINT64           Tcsr;
  UINT32           Ticks;

  Rec    = (volatile UINT32 *)(UINTN)OP8_REC_WDG_BASE;
  Raw    = (volatile UINT64 *)(UINTN)0xC0001BC8ULL;
  Wdt    = (volatile UINT32 *)(UINTN)OP8_APSS_WDT_BASE;
  Ticks  = (UINT32)(((UINT64)QHEE_EL2_WDOG_BITE_MS * 32768ULL) / 1000ULL);   // 32768 Hz sleep clock
  Rec[0] = SIGNATURE_32 ('W', 'D', 'G', '2');
  Rec[1] = QHEE_EL2_WDOG_BITE_MS;
  Res    = 0;
  Tcsr   = 0;
  #if QHEE_EL2_WDOG_NO_DLOAD
  (VOID)Res;
  Raw[0] = ~0ULL;                                                              // no cookie, the bite is a plain hardware reset
  #else
  Raw[0] = QheeScmFast (0xC2000502ULL, 2, QHEE_TCSR_BOOT_MISC, 0x10, &Res);   // IO write TCSR_BOOT_MISC_DETECT
  #endif
  (VOID)QheeScmFast (0xC2000501ULL, 1, QHEE_TCSR_BOOT_MISC, 0, &Tcsr);        // IO read back
  Raw[1] = Tcsr;

  Wdt[0x08 / 4] = 0;                                                           // WDT_EN off
  __asm__ volatile ("dsb sy" ::: "memory");
  Wdt[0x04 / 4] = 1;                                                           // WDT_RST: count from 0
  Wdt[0x10 / 4] = Ticks;                                                       // WDT_BARK_TIME
  Wdt[0x14 / 4] = Ticks;                                                       // WDT_BITE_TIME
  __asm__ volatile ("dsb sy" ::: "memory");
  Wdt[0x08 / 4] = 1;                                                           // enable, bark interrupt masked
  __asm__ volatile ("dsb sy" ::: "memory");
  Rec[6] = Wdt[0x08 / 4];
  Rec[7] = Wdt[0x14 / 4];
  QheeSmmuClean (0xC0001BC0ULL, 0xC0001C00ULL);
 #endif
}
