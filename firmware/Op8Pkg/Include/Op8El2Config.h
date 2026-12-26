/** @file
  Op8El2Config.h: defaults of the QHEE_EL2_* build switches.

  Every switch is 0 here; a build turns one on with a compiler -D, for example
  -DQHEE_EL2_WDOG_BITE_MS=31000.  The file that does the work explains each one.

  Used by the EL2 Windows build:
    QHEE_EL2_MEMPROTECT_SCM   SIP SCM 6/8 when RamManagerDxe returns, which turns on TZ's MEM_PROTECT,
                              and the RAM wipe it can ask for ('MPSC', 'WIPE')
    QHEE_EL2_DAILY            allows MEMPROTECT_SCM without the test watchdog bite
    QHEE_EL2_DSP_STREAMS      SMMU routes of the DSPs and their Windows drivers ('DSPS'): bit 0 SLPI,
                              bit 1 ADSP, bit 2 ADSP audio DMA, bit 3 SLPI FastRPC, bit 8 fault-only
                              bank (test)
    QHEE_EL2_VENUS_FW         SMMU route of the video firmware ('VEN1')
    QHEE_EL2_HOST_STREAMS     SMMU routes of the USB-C controller (16) and the modem's PCIe (32)
                              ('HRT1')

  For tests:
    QHEE_EL2_ARM_DLOAD        download mode and the reset stub at ExitBootServices ('DLD3')
    QHEE_EL2_PON_BOOTLOADER   the next reset stops in fastboot ('PONB')
    QHEE_EL2_WDOG_BITE_MS     APSS watchdog bite N ms after ExitBootServices ('WDG2')
    QHEE_EL2_WDOG_NO_DLOAD    the bite without the download-mode cookie; no effect on this phone
    QHEE_EL2_DBG_UART         debug UART clocks for the hypervisor's debugger ('UAR1')
    QHEE_EL2_PSCI_PROBE       TZ's answers to PSCI calls ('PSC1')
    QHEE_EL2_USB_PROBE        USB state before and after the ExitBootServices handlers ('USB1', 'USB2',
                              'USBR')
    QHEE_EL2_USB_SID0_ROUTE   SID 0 route for kernel debugging over USB ('USBE')
    QHEE_EL2_MEMWIPE_FORCE    one wipe whatever SCM 6/8 says ('WIPE')
    QHEE_EL2_MEMWIPE          not used: the wipe is part of QHEE_EL2_MEMPROTECT_SCM

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef OP8_EL2_CONFIG_H_
#define OP8_EL2_CONFIG_H_

#ifndef QHEE_EL2_ARM_DLOAD
#define QHEE_EL2_ARM_DLOAD  0
#endif

#ifndef QHEE_EL2_PON_BOOTLOADER
#define QHEE_EL2_PON_BOOTLOADER  0
#endif

#ifndef QHEE_EL2_WDOG_BITE_MS
#define QHEE_EL2_WDOG_BITE_MS  0
#endif

#ifndef QHEE_EL2_DBG_UART
#define QHEE_EL2_DBG_UART  0
#endif

#ifndef QHEE_EL2_PSCI_PROBE
#define QHEE_EL2_PSCI_PROBE  0
#endif

#ifndef QHEE_EL2_USB_PROBE
#define QHEE_EL2_USB_PROBE  0
#endif

#ifndef QHEE_EL2_USB_SID0_ROUTE
#define QHEE_EL2_USB_SID0_ROUTE  0
#endif

#ifndef QHEE_EL2_MEMPROTECT_SCM
#define QHEE_EL2_MEMPROTECT_SCM  0
#endif

// The daily build turns MEM_PROTECT on without the test watchdog bite.  This only lifts the rule
// below that asks for the bite, which exists because the test records are read after it; no code
// reads the switch.
#ifndef QHEE_EL2_DAILY
#define QHEE_EL2_DAILY  0
#endif

#ifndef QHEE_EL2_MEMWIPE
#define QHEE_EL2_MEMWIPE  0
#endif

#ifndef QHEE_EL2_MEMWIPE_FORCE
#define QHEE_EL2_MEMWIPE_FORCE  0
#endif

#ifndef QHEE_EL2_WDOG_NO_DLOAD
#define QHEE_EL2_WDOG_NO_DLOAD  0
#endif

#ifndef QHEE_EL2_DSP_STREAMS
#define QHEE_EL2_DSP_STREAMS  0                 // StreamRoutes.c has the bits; 0 = off
#endif

// The video firmware's SMMU route (VenusRoute.inc). Hardware video decoding at EL2 needs it; used
// together with QHEE_EL2_DSP_STREAMS, whose record it shares.
#ifndef QHEE_EL2_VENUS_FW
#define QHEE_EL2_VENUS_FW  0
#endif

#if QHEE_EL2_VENUS_FW && !QHEE_EL2_DSP_STREAMS
  #error QHEE_EL2_VENUS_FW uses StreamRoutes.c and its record: set QHEE_EL2_DSP_STREAMS too
#endif

// Two host controllers that Windows drives directly (HostRoutes.inc): bit 4
// the USB-C port's controller, bit 5 PCIe2 with the modem. 48 = both. It uses
// StreamRoutes.c's helpers, so it needs QHEE_EL2_DSP_STREAMS.
#ifndef QHEE_EL2_HOST_STREAMS
#define QHEE_EL2_HOST_STREAMS  0
#endif

#if QHEE_EL2_HOST_STREAMS && !QHEE_EL2_DSP_STREAMS
  #error QHEE_EL2_HOST_STREAMS uses the helpers of StreamRoutes.c: set QHEE_EL2_DSP_STREAMS too
#endif

//
// Switches that exclude each other: they share record space, or the watchdog bite is how the record
// is read.
//
#if QHEE_EL2_ARM_DLOAD && QHEE_EL2_WDOG_BITE_MS
  #error QHEE_EL2_ARM_DLOAD and QHEE_EL2_WDOG_BITE_MS share 0xC0001BC0
#endif
#if QHEE_EL2_DBG_UART && !QHEE_EL2_WDOG_BITE_MS
  #error QHEE_EL2_DBG_UART needs QHEE_EL2_WDOG_BITE_MS (the way out if the SE stalls)
#endif
#if QHEE_EL2_PSCI_PROBE && QHEE_EL2_DBG_UART
  #error QHEE_EL2_PSCI_PROBE and QHEE_EL2_DBG_UART share 0xC0001BE0
#endif
#if QHEE_EL2_USB_PROBE && !QHEE_EL2_WDOG_BITE_MS
  #error QHEE_EL2_USB_PROBE needs QHEE_EL2_WDOG_BITE_MS
#endif
#if QHEE_EL2_USB_SID0_ROUTE && !QHEE_EL2_WDOG_BITE_MS
  #error QHEE_EL2_USB_SID0_ROUTE needs QHEE_EL2_WDOG_BITE_MS
#endif
#if QHEE_EL2_MEMPROTECT_SCM && !QHEE_EL2_WDOG_BITE_MS && !QHEE_EL2_DAILY
  #error QHEE_EL2_MEMPROTECT_SCM needs QHEE_EL2_WDOG_BITE_MS
#endif
#if (QHEE_EL2_MEMWIPE || QHEE_EL2_MEMWIPE_FORCE) && !QHEE_EL2_WDOG_BITE_MS
  #error QHEE_EL2_MEMWIPE needs QHEE_EL2_WDOG_BITE_MS (test builds only)
#endif
#if QHEE_EL2_MEMWIPE_FORCE && !QHEE_EL2_MEMPROTECT_SCM
  #error QHEE_EL2_MEMWIPE_FORCE needs QHEE_EL2_MEMPROTECT_SCM (the wipe runs right after SCM 6/8, MemWipe.c)
#endif
#if QHEE_EL2_WDOG_NO_DLOAD && !(QHEE_EL2_WDOG_BITE_MS && QHEE_EL2_PON_BOOTLOADER)
  #error QHEE_EL2_WDOG_NO_DLOAD needs QHEE_EL2_WDOG_BITE_MS and QHEE_EL2_PON_BOOTLOADER (the plain reset must stop in fastboot)
#endif
// StreamRoutes.c repeats these two checks.
#if (QHEE_EL2_DSP_STREAMS & ~0x10F)
  #error QHEE_EL2_DSP_STREAMS takes bit 0 (SLPI), bit 1 (ADSP), bit 2 (DT: ADSP audio DMA), bit 3 (DT: SDSP FastRPC) and bit 8 (fault-only bank)
#endif
#if (QHEE_EL2_DSP_STREAMS & 0x100) && !(QHEE_EL2_DSP_STREAMS & 0xF)
  #error QHEE_EL2_DSP_STREAMS bit 8 (fault-only bank) needs one of bits 0..3
#endif

#endif // OP8_EL2_CONFIG_H_
