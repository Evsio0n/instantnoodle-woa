/** @file
  Op8El2Config.h: defaults for the QHEE_EL2_* build switches (重構計畫,
  2026-12-11).

  Every switch defaults to 0 here; a RAM test variant turns one on with a
  compiler -D (build-desktop.py el2_defines, e.g. -DQHEE_EL2_WDOG_BITE_MS=31000).
  The values, meanings and mutual exclusions are the ones Dispatcher.c has
  today (the comments there are the full history); this header is what the
  code moved into Op8Pkg will include instead.  Nothing includes it yet.

  Switch                     build-desktop.py flag        what it does
  QHEE_EL2_ARM_DLOAD         --el2-dload                  arm download mode + reset stub at EBS ('DLD3')
  QHEE_EL2_PON_BOOTLOADER    --el2-pon-bootloader         PON SOFT_RB_SPARE = bootloader at EBS ('PONB')
  QHEE_EL2_WDOG_BITE_MS      --el2-wdog=N / --el2-wdog-ms  APSS watchdog bite N ms after EBS ('WDG2')
  QHEE_EL2_DBG_UART          --hv-serial                  debug UART clocks for the hypervisor debugger ('UAR1')
  QHEE_EL2_PSCI_PROBE        --el2-psci-probe             PSCI VERSION/FEATURES/MEM_PROTECT answers ('PSC1')
  QHEE_EL2_USB_PROBE         --el2-usb-probe              USB state before/after the EBS handlers ('USB1'/'USB2'/'USBR')
  QHEE_EL2_USB_SID0_ROUTE    --el2-usb-sid0               SID-0 route for USB KD after the handoff ('USBE')
  QHEE_EL2_MEMPROTECT_SCM    --el2-memprotect-scm         SIP SCM 6/8 at EBS, enables TZ's MEM_PROTECT ('MPSC')
  QHEE_EL2_MEMWIPE           (planned) --el2-memwipe      RAM wipe when SCM 6/8 asks for it ('WIPE')
  QHEE_EL2_MEMWIPE_FORCE     (planned) --el2-memwipe-force one forced wipe, test only ('WIPE')

  2026-12-11 (step 6, 開發記錄): Op8El2Dxe includes this
  header (MemProtect.c, MemWipe.c, Op8El2Dxe.c) and build-desktop.py gives
  the switches to the staged Op8El2Dxe compile (build-op8el2.sh) as -D flags.
  QHEE_EL2_MEMPROTECT_SCM is SCM 6/8 plus the wipe it asks for: when SCM 6/8
  reports the PMIC bit set (x1 == 1) MemWipe.c clears free RAM, so the
  handshake is never on without the wipe; it runs when RamManagerDxe returns
  (early DXE), no longer at EBS.  QHEE_EL2_MEMWIPE_FORCE (build-desktop.py
  --el2-memwipe-force, RAM test only) wipes once whatever SCM 6/8 says and
  needs QHEE_EL2_MEMPROTECT_SCM.  QHEE_EL2_MEMWIPE stays defined but nothing
  uses it (the conditional wipe is part of QHEE_EL2_MEMPROTECT_SCM).

  2026-12-11 (開發記錄, plan step 6 completed): all the code
  behind these switches is in Op8El2Dxe now (Probe.c ... UsbSid0.c moved from
  Dispatcher.c); Dispatcher.c has no QHEE_EL2_* switch left, and
  build-desktop.py gives every switch to the staged Op8El2Dxe compile only
  (build-op8el2.sh).  One switch was missing above and is added below:
  QHEE_EL2_WDOG_NO_DLOAD     --el2-wdog-no-dload          watchdog bite without the download-mode cookie
                                                          ('WDG2' status ~0); has no effect (
                                                          TCSR already reads 0x10 before our code)
  The moved files keep their own #error checks too (full texts); the ones
  below stay as well.

  2026-12-11 (開發記錄): one more switch.
  QHEE_EL2_DSP_STREAMS       --el2-dsp-streams=N          QHEE's DSP stream-match entries re-created after the
                                                          handoff (DspStreams.c, 'DSPS'): bit 0 SLPI (0x540..0x57F),
                                                          bit 1 ADSP (0x1800..0x1BFF); 0 = off (default)
  It does not need QHEE_EL2_WDOG_BITE_MS: the test boot has to run on with
  the streams in place, and its effect is read live from Windows.

  2026-12-11 (開發記錄): QHEE_EL2_DSP_STREAMS bit 8 =
  fault-only bank (--el2-dsp-streams=0x101): the same entries on the same
  bank, but the bank is a stage-1 translating context with no valid
  translation (every access of those streams a terminated, recorded
  translation fault, no interrupt) instead of bypass; DspStreams.c header
  has the register values.  Bit 8 needs bit 0 or bit 1.

  2026-12-11 (開發記錄): DspStreams.c is StreamRoutes.c
  now, and QHEE_EL2_DSP_STREAMS has two more bits for the OS-side streams
  our Windows drivers need at EL2, generated from the phone's device tree
  (Drivers/Op8El2Dxe/Op8DtStreams.h by Tools/op8streams.py; no hand-typed
  SID):
                                                          bit 2: ADSP audio DMA (SID 0x1801, msm-audio-ion; op8adsp)
                                                          bit 3: SDSP FastRPC compute-cb (SIDs 0x541..0x543; op8slpi,
                                                          next iteration)
  Same bank, slots and record as bits 0 and 1; any overlap with a valid SMR
  or between candidates now refuses the whole step (decision 9).  Bit 8
  needs one of bits 0..3.  RAM image el2r11-audio: --el2-dsp-streams=6.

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

// 12-11 (owner: EL2 + Hyper-V as the daily system): build-desktop.py --el2-daily. The daily candidate turns
// MEM_PROTECT on without the test watchdog bite (the bite rule below exists because test records were read after
// the bite). Only lifts that one rule; no code reads it.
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
#define QHEE_EL2_DSP_STREAMS  0                 // bit 0 SLPI, bit 1 ADSP (DspStreams.c); bit 8 fault-only bank
                                                // bit 2 DT audio DMA, bit 3 DT SDSP FastRPC (StreamRoutes.c)
#endif

// 2026-12-15: the video firmware's SMMU route (VenusRoute.inc). Hardware video
// decoding at EL2 needs it; used together with QHEE_EL2_DSP_STREAMS, whose
// record it shares.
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
// The same exclusions Dispatcher.c checks (shared record space, or the
// watchdog bite is how the record is read).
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
// 12-11: "&& !QHEE_EL2_DAILY" added (the daily candidate has no bite); the condition was
// "QHEE_EL2_MEMPROTECT_SCM && !QHEE_EL2_WDOG_BITE_MS"
#if QHEE_EL2_MEMPROTECT_SCM && !QHEE_EL2_WDOG_BITE_MS && !QHEE_EL2_DAILY
  #error QHEE_EL2_MEMPROTECT_SCM needs QHEE_EL2_WDOG_BITE_MS
#endif
#if (QHEE_EL2_MEMWIPE || QHEE_EL2_MEMWIPE_FORCE) && !QHEE_EL2_WDOG_BITE_MS
  #error QHEE_EL2_MEMWIPE needs QHEE_EL2_WDOG_BITE_MS (RAM test only, 重構計畫)
#endif
#if QHEE_EL2_MEMWIPE_FORCE && !QHEE_EL2_MEMPROTECT_SCM
  #error QHEE_EL2_MEMWIPE_FORCE needs QHEE_EL2_MEMPROTECT_SCM (the wipe runs right after SCM 6/8, MemWipe.c)
#endif
#if QHEE_EL2_WDOG_NO_DLOAD && !(QHEE_EL2_WDOG_BITE_MS && QHEE_EL2_PON_BOOTLOADER)
  #error QHEE_EL2_WDOG_NO_DLOAD needs QHEE_EL2_WDOG_BITE_MS and QHEE_EL2_PON_BOOTLOADER (the plain reset must stop in fastboot)
#endif
// bit 8 (fault-only bank) added; this check was "& ~3" with the same message
// bits 2 and 3 added; the checks were "& ~0x103" (message "takes bit 0 (SLPI) and bit 1 (ADSP) only
// (and bit 8, fault-only bank)") and "!(QHEE_EL2_DSP_STREAMS & 3)" (message "bit 8 (fault-only bank)
// needs bit 0 (SLPI) or bit 1 (ADSP)"); StreamRoutes.c repeats them
#if (QHEE_EL2_DSP_STREAMS & ~0x10F)
  #error QHEE_EL2_DSP_STREAMS takes bit 0 (SLPI), bit 1 (ADSP), bit 2 (DT: ADSP audio DMA), bit 3 (DT: SDSP FastRPC) and bit 8 (fault-only bank)
#endif
#if (QHEE_EL2_DSP_STREAMS & 0x100) && !(QHEE_EL2_DSP_STREAMS & 0xF)
  #error QHEE_EL2_DSP_STREAMS bit 8 (fault-only bank) needs one of bits 0..3
#endif

#endif // OP8_EL2_CONFIG_H_
