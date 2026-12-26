/** @file
  Wdog.c: APSS watchdog bite N ms after ExitBootServices (QHEE_EL2_WDOG_BITE_MS,
  QHEE_EL2_WDOG_NO_DLOAD, 'WDG2').

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/Op8Lib.h>
#include <Op8Records.h>
#include "Op8El2Internal.h"

// For tests only: the way out of a hang after ExitBootServices.  Nothing in
// Windows pets the watchdog, so it bites N ms later whatever the system is doing.
// Unlike a PSCI reset the bite goes straight to 900E and keeps DRAM, so every
// record can still be read.
//
// It writes the download-mode cookie (TCSR_BOOT_MISC_DETECT 0x10 by SCM IO write)
// and arms the APSS watchdog (kpss layout, see Probe.c): disable, reset the
// count, bark = bite = N ms of the 32768 Hz sleep clock, enable without the bark
// interrupt.  Not together with QHEE_EL2_ARM_DLOAD, which uses the same record
// space.
//
// Record at 0xC0001BC0: u32 'WDG2', u32 milliseconds, u64 SCM write status, u64
// TCSR read back, u32 WDT_EN and u32 WDT_BITE_TIME read back.
 #if QHEE_EL2_ARM_DLOAD && QHEE_EL2_WDOG_BITE_MS
  #error QHEE_EL2_ARM_DLOAD and QHEE_EL2_WDOG_BITE_MS share 0xC0001BC0
 #endif

// QHEE_EL2_WDOG_NO_DLOAD skips the cookie write (the SCM status in the record is
// then ~0).  On this phone it makes no difference: TCSR_BOOT_MISC_DETECT already
// reads 0x10 at this point, so the bite still ends in 900E.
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
