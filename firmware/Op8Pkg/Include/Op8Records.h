/** @file
  Op8Records.h: every fixed DRAM record, address, magic and size the OnePlus 8 EL2 code writes or
  reads, in one place.

  Why fixed addresses and not a HOB: the records are read after a crash, from a 900E (Sahara)
  memory read, when no firmware is running any more and nothing can be looked up.

  Writers: Library/Op8SecHookLib and Library/Op8SecLib in SEC, Drivers/Op8El2Dxe in DXE.  A file
  name in the comments below is a file of one of these, unless it says otherwise.

  Conventions (Tools/op8records.py relies on them):
    - one value per #define, a plain hex literal (U / ULL suffix allowed), no expressions;
    - a record is OP8_REC_<NAME>_BASE + OP8_REC_<NAME>_SIZE (bytes), with an optional
      OP8_REC_<NAME>_TAG (u32 at +0 unless the comment says otherwise) or OP8_REC_<NAME>_MAGIC64 (u64);
    - other fixed areas (not records) are OP8_<AREA>_BASE / OP8_<AREA>_SIZE.
  The values that Op8SecHookLib/AArch64/Op8SecEl2Vectors.S uses carry no suffix (comment "asm"), so
  the assembler can read them; a C user of one of them casts it.

  Words a writer did not write are 0xDEADDEAD (OP8_REC_UNWRITTEN) where it pre-fills; 0x600D0000
  (OP8_REC_DONE) marks completion.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef OP8_RECORDS_H_
#define OP8_RECORDS_H_

//
// Record word conventions.
//
#define OP8_REC_UNWRITTEN                 0xDEADDEADU
#define OP8_REC_DONE                      0x600D0000U
#define OP8_REC_CACHE_LINE                0x40U          // DC CIVAC stride used by every writer

//
// The trace area.  MemoryMapLib.c reserves 0xC0000000..0xC000FFFF ("EL2 Trace", MEM_RES, uncached).
// Every OP8_REC_* below lies in its first 0x2000 bytes, so one short 900E read gets them all.
//
#define OP8_TRACE_BASE                    0xC0000000ULL
#define OP8_TRACE_SIZE                    0x00010000ULL
#define OP8_TRACE_DUMP_SIZE               0x00002000ULL

//
// Reserved for a directory of the records.  Nothing writes 0xC0000000..0xC00000FF.
//
#define OP8_REC_DIR_BASE                  0xC0000000ULL
#define OP8_REC_DIR_SIZE                  0x00000100U
#define OP8_REC_DIR_MAGIC64               0x315249445238504FULL  // bytes 'O','P','8','R','D','I','R','1' (SIGNATURE_64)

//
// SEC early area.  Op8SecHook.c zeroes OP8_SEC_CLEAR_BASE..+OP8_SEC_CLEAR_SIZE on every pass (cache
// clean over 0x4000 bytes from the same base) before anything else writes it.  Single u64 words;
// the names behind them are the callers in SiliciumPkg and ArmMmuLib.
//
#define OP8_SEC_CLEAR_BASE                0xC0000100ULL
#define OP8_SEC_CLEAR_SIZE                0x00000800U
#define OP8_SEC_CLEAN_SIZE                0x00004000U
#define OP8_WORD_QTRACE                   0xC0000108ULL  // Sec.c QheeTrace, MemoryInitPei.c QTRACE, ArmMmuLibCore.c: progress code
#define OP8_WORD_MMU_TABLE_BASE           0xC0000130ULL  // ArmMmuLibCore.c: MemoryTable->PhysicalBase
#define OP8_WORD_MMU_TABLE_LENGTH         0xC0000138ULL  // ArmMmuLibCore.c: MemoryTable->Length
#define OP8_WORD_MMU_LEVEL                0xC0000160ULL  // ArmMmuLibCore.c: Level, RegionStart, RegionEnd, BlockEnd (4 x u64)
#define OP8_WORD_MEMINIT_REGION           0xC0000180ULL  // MemoryInitPei.c: current/next region address, length (4 x u64)
#define OP8_WORD_MEMINIT_FAIL             0xC00001A0ULL  // MemoryInitPei.c: 0xDEADBEEF
#define OP8_WORD_MEMINIT_FAIL_VALUE       0xDEADBEEFULL
#define OP8_WORD_MEMINIT_DESC             0xC00001A8ULL  // MemoryInitPei.c: descriptor count, pointer, [0].Address (3 x u64)
#define OP8_WORD_EPOCH                    0xC00001C0ULL  // Sec.c: 0x600D600D, this boot's records are fresh
#define OP8_WORD_EPOCH_VALUE              0x600D600DULL
#define OP8_WORD_PASS                     0xC00001C8ULL  // Sec.c SecMain: 0x600D EL1 pass, 0x600E EL2 pass
#define OP8_WORD_PASS_EL1                 0x600DULL
#define OP8_WORD_PASS_EL2                 0x600EULL

//
// PlatformSec.c DisableWatchDogTimer: lookup result, then base, WDT_RST,
// WDT_EN before, BARK, BITE, STS, WDT_EN after, verdict (0x600D / 0xBAD2).
//
#define OP8_REC_SECWDT_BASE               0xC0000260ULL
#define OP8_REC_SECWDT_SIZE               0x00000048U

//
// Forced 900E dump tag (QheeEl2.c QheeForceDump, Probe.c QheeProbeForceDump), u64.
//
#define OP8_WORD_FORCE_DUMP_TAG           0xC00002B0ULL

//
// Marker rows: u64 1 at 0xC0000300 + (Row * 32 + Stage) * 8.  Rows 0 and 3 SEC (EL1 / EL2 pass), 1
// QheeEl2Handoff, 2 InitializeMemory, 4 PlatformPei.c, 5 PrePiLib.c, 6 DxeMain.c DxeMark.  Known
// overlaps: row 4 shares 0xC0000700..0xC00007FF with OP8_REC_DXEPROBE and OP8_REC_DISPWDT; row 6 is
// not cleared by SEC (the clear stops at 0xC00008FF).
//
#define OP8_REC_MARKS_BASE                0xC0000300ULL
#define OP8_REC_MARKS_SIZE                0x00000700U
#define OP8_REC_MARKS_ROWS                7U
#define OP8_REC_MARKS_STAGES              32U

//
// Probe.c DxeProbeDriver: ordinal of the driver (u64) and its file name (UCS-2 low bytes, up to 48,
// NUL-terminated) at +0x10.
//
#define OP8_REC_DXEPROBE_BASE             0xC0000700ULL
#define OP8_REC_DXEPROBE_SIZE             0x00000040U
#define OP8_REC_DXEPROBE_NAME             0xC0000710ULL
#define OP8_REC_DXEPROBE_NAME_SIZE        0x00000030U

//
// Probe.c QheeDispatchWatchdogArm (QHEE_DISPATCH_WATCHDOG): WDT EN, STS, BARK, BITE read back, then
// 0x5D204 (5 x u64).
//
#define OP8_REC_DISPWDT_BASE              0xC0000780ULL
#define OP8_REC_DISPWDT_SIZE              0x00000028U
#define OP8_REC_DISPWDT_MAGIC64           0x5D204ULL     // word [4]

//
// 'WIPE', MemWipe.c (QHEE_EL2_MEMPROTECT_SCM, QHEE_EL2_MEMWIPE_FORCE): written in early DXE right
// after SIP SCM 6/8, when RamManagerDxe returns.  SEC does not clear it, so a record from an
// earlier EL2 boot stays until the next one.  36 x u32, pre-filled 0xDEADDEAD, cleaned to DRAM:
//   [0] 'WIPE'  [1] decision: 0 no wipe, 1 SCM 6/8 x1 == 1 (PMIC bit set), 2 forced
//   [2] progress: 0 no wipe, 1 entered, 2 map read, 3 sampled before, 4 zeroing, 5 zeroed, 6 sampled
//       after (complete); 0xE0000001 memory map not read, 0xE0000002 exclusion list not sorted,
//       0xE0000003 bad descriptor size
//   [3..4] SCM x0 (lo, hi)  [5..6] SCM x1  [7] QCOM_SCM_INTERRUPTED resumes of the SCM
//   [8] GetMemoryMap status (low bits, bit 31 = error)  [9] descriptors
//   [10] EfiConventionalMemory descriptors  [11..12] conventional bytes  [13..14] bytes zeroed
//   [15..16] bytes skipped (exclusions)  [17] pieces skipped  [18..19] CNTPCT ticks of the zeroing
//   [20] CNTFRQ_EL0  [21] sampled pages (one 4 KiB page per 64 MiB zeroed)  [22] of them non-zero
//   before  [23] non-zero after  [24] DC ZVA block bytes (0 = STP only)
//   [25..26] CNTPCT ticks of the whole wipe  [27..28] bytes left because a 2 MiB chunk's first page did
//   not translate to Normal memory  [29] page number (address >> 12) of the first sample still non-zero
//   after  [30] CNTPCT at entry (low 32 bits)  [31] 0x600D0000 done, written last
//   [32..33] CNTPCT ticks of the cache clean  [34..35] bytes cleaned (should equal [13..14])
//
#define OP8_REC_WIPE_BASE                 0xC0000A00ULL
#define OP8_REC_WIPE_SIZE                 0x00000090U
#define OP8_REC_WIPE_TAG                  0x45504957U    // 'WIPE'

//
// 'DSPS', StreamRoutes.c QheeEl2StreamRoutes (QHEE_EL2_DSP_STREAMS, EbsLast at EL2): the SMMU
// routes of the DSPs and of their Windows drivers.  128 x u32, pre-filled 0xDEADDEAD, cleaned to
// DRAM; SEC does not clear it.  The layout is in the header of StreamRoutes.c.
//
#define OP8_REC_DSPS_BASE                 0xC0000B00ULL
#define OP8_REC_DSPS_SIZE                 0x00000200U
#define OP8_REC_DSPS_TAG                  0x53505344U    // 'DSPS'

//
// 'HRT1', HostRoutes.inc QheeEl2HostRoutes (QHEE_EL2_HOST_STREAMS, EbsLast at EL2): the stream
// entries of the USB host controller and PCIe2.  32 x u32, layout in HostRoutes.inc.
//
#define OP8_REC_HRT1_BASE                 0xC0000D00ULL
#define OP8_REC_HRT1_SIZE                 0x00000080U
#define OP8_REC_HRT1_TAG                  0x31545248U    // 'HRT1'

//
// Op8SecEl2Vectors.S SecEl2SyncException: vector index, ESR_EL2, ELR_EL2, FAR_EL2, SPSR_EL2,
// CurrentEL, magic (7 x u64; the magic is word [6]).
//
#define OP8_REC_EL2VEC_BASE               0xC0001300     // asm
#define OP8_REC_EL2VEC_SIZE               0x00000038U
#define OP8_REC_EL2VEC_MAGIC64            0xE3E4E1E2     // asm; word [6]

//
// MemProtect.c QheeEl2MemProtectScm (QHEE_EL2_MEMPROTECT_SCM): 'MPSC', 16 x u32: [1] 0 issued / 1
// returned, [2..9] x0..x3 (lo, hi), [10] function ID, [15] OP8_REC_DONE.
//
#define OP8_REC_MPSC_BASE                 0xC0001380ULL
#define OP8_REC_MPSC_SIZE                 0x00000040U
#define OP8_REC_MPSC_TAG                  0x4353504DU    // 'MPSC'

//
// Op8SecHook.c SecPlatformHookException: magic, type, LR, ESR, FAR, SPSR, CurrentEL (7 x u64; ends
// at 0xC0001437).
//
#define OP8_REC_ARCHEXC_BASE              0xC0001400ULL
#define OP8_REC_ARCHEXC_SIZE              0x00000038U
#define OP8_REC_ARCHEXC_MAGIC64           0xE1E1E1E1ULL

//
// UsbSid0.c QheeEl2UsbSid0Route (QHEE_EL2_USB_SID0_ROUTE): 'USBE', 16 x u32.
//
#define OP8_REC_USBE_BASE                 0xC0001440ULL
#define OP8_REC_USBE_SIZE                 0x00000040U
#define OP8_REC_USBE_TAG                  0x45425355U    // 'USBE'

//
// UsbProbe.c QheeEl2UsbProbe (QHEE_EL2_USB_PROBE): stage 0 'USB1' (before the ExitBootServices
// handlers), stage 1 'USB2' (after them), 32 x u32 each; 'USBR' (soft reset test, CFG0), 16 x u32.
//
#define OP8_REC_USB1_BASE                 0xC0001480ULL
#define OP8_REC_USB1_SIZE                 0x00000080U
#define OP8_REC_USB1_TAG                  0x31425355U    // 'USB1'
#define OP8_REC_USB2_BASE                 0xC0001500ULL
#define OP8_REC_USB2_SIZE                 0x00000080U
#define OP8_REC_USB2_TAG                  0x32425355U    // 'USB2'

//
// Op8SecEl2Vectors.S SecEl2IrqException (EL2 timer PC sampler, not started by anything): vector
// index, ELR, SPSR, CurrentEL, sample count, magic (6 x u64).  Known overlap with OP8_REC_USB2.
//
#define OP8_REC_PCSAMPLE_BASE             0xC0001500     // asm
#define OP8_REC_PCSAMPLE_SIZE             0x00000030U
#define OP8_REC_PCSAMPLE_MAGIC64          0xE7E8E5E6     // asm; word [5]

#define OP8_REC_USBR_BASE                 0xC0001580ULL
#define OP8_REC_USBR_SIZE                 0x00000040U
#define OP8_REC_USBR_TAG                  0x52425355U    // 'USBR'

//
// 'USBS', 16 x u32.  Nothing in this repository writes it.
//
#define OP8_REC_USBS_BASE                 0xC00015C0ULL
#define OP8_REC_USBS_SIZE                 0x00000040U
#define OP8_REC_USBS_TAG                  0x53425355U    // 'USBS'

//
// Smmu.c QheeEl2SmmuPrepare (EL2, before the first driver): APPS SMMU header (8 x u64, magic
// 0x534D4D5545304531), SMR[0..159] at +0x40, S2CR[0..159] at +0x2C0 (u32 each).  QHE2 carries
// 0xC0001600..0xC0001BBF.
//
#define OP8_REC_SMMUE0_BASE               0xC0001600ULL
#define OP8_REC_SMMUE0_SIZE               0x00000540U
#define OP8_REC_SMMUE0_MAGIC64            0x534D4D5545304531ULL
#define OP8_REC_SMMUE0_SMR                0xC0001640ULL
#define OP8_REC_SMMUE0_S2CR               0xC00018C0ULL
#define OP8_SMMU_MAX_SMR                  160U

//
// Smmu.c QheeEl2SmmuHandoff (ExitBootServices): header (8 x u64, magic 0x534D4D5545425331), dropped
// bitmap (3 x u64) at +0x40, kept bitmap (3 x u64) at +0x58.
//
#define OP8_REC_SMMUEBS_BASE              0xC0001B40ULL
#define OP8_REC_SMMUEBS_SIZE              0x00000070U
#define OP8_REC_SMMUEBS_MAGIC64           0x534D4D5545425331ULL
#define OP8_REC_SMMUEBS_DROPPED           0xC0001B80ULL
#define OP8_REC_SMMUEBS_KEPT              0xC0001B98ULL

//
// Dload.c QheeEl2ArmDload (QHEE_EL2_ARM_DLOAD): 'DLD3', 4 x u32 (inside the QHE2 copy), then raw
// x0/x1 of INFO, arming and IO read (6 x u64, not in QHE2).  The raw part shares 0xC0001BC0.. with
// OP8_REC_WDG and OP8_REC_UAR1; both need QHEE_EL2_WDOG_BITE_MS, which excludes QHEE_EL2_ARM_DLOAD.
//
#define OP8_REC_DLD3_BASE                 0xC0001BB0ULL
#define OP8_REC_DLD3_SIZE                 0x00000010U
#define OP8_REC_DLD3_TAG                  0x33444C44U    // 'DLD3'
#define OP8_REC_DLD3RAW_BASE              0xC0001BC0ULL
#define OP8_REC_DLD3RAW_SIZE              0x00000030U

//
// Wdog.c QheeEl2WdogBite (QHEE_EL2_WDOG_BITE_MS): 'WDG2', u32 milliseconds, u64 SCM write status,
// u64 TCSR read back, u32 WDT_EN, u32 WDT_BITE_TIME read back.  'WDG1' is an older format, with the
// time in seconds.
//
#define OP8_REC_WDG_BASE                  0xC0001BC0ULL
#define OP8_REC_WDG_SIZE                  0x00000020U
#define OP8_REC_WDG_TAG                   0x32474457U    // 'WDG2'
#define OP8_REC_WDG_TAG_V1                0x31474457U    // 'WDG1'

//
// DbgUart.c QheeEl2DbgUart (QHEE_EL2_DBG_UART) 'UAR1' or PsciProbe.c QheeEl2PsciProbe
// (QHEE_EL2_PSCI_PROBE) 'PSC1', 6 x u32, same place (the two exclude each other).  QheeEl2.c
// QheeEl1PsciProbe (QHEE_EL1_PSCI_PROBE, EL1 test only) writes 'PSC1' with 12 x u32 here, over
// OP8_REC_PONB and into OP8_REC_GPUWIN.
//
#define OP8_REC_UAR1_BASE                 0xC0001BE0ULL
#define OP8_REC_UAR1_SIZE                 0x00000018U
#define OP8_REC_UAR1_TAG                  0x31524155U    // 'UAR1'
#define OP8_REC_PSC1_TAG                  0x31435350U    // 'PSC1'
#define OP8_REC_PSC1EL1_SIZE              0x00000030U

//
// Pon.c QheeEl2PonBootloader (QHEE_EL2_PON_BOOTLOADER): 'PONB', u8 before, u8 written, u8 result.
//
#define OP8_REC_PONB_BASE                 0xC0001BF8ULL
#define OP8_REC_PONB_SIZE                 0x00000008U
#define OP8_REC_PONB_TAG                  0x424E4F50U    // 'PONB'

//
// Gpu.c: QHE2 words 0..111 ('GPU1' first), written at ExitBootServices, so a 900E has them even if
// QHE2 never reaches Windows.
//
#define OP8_REC_GPUWIN_BASE               0xC0001C00ULL
#define OP8_REC_GPUWIN_SIZE               0x000001C0U
#define OP8_REC_GPUWIN_TAG                0x31555047U    // 'GPU1'

//
// Op8SecHook.c SecPlatformHookEntry, EL1 pass only: the previous boot's epoch word, the 0xC0B1E5
// marker, and copies of the previous boot's 0xC0000700 and 0xC0000900 rows (0x100 bytes each).
// Cleaned from 0xC0001DC0 (0x240 bytes).
//
#define OP8_REC_PREVBOOT_BASE             0xC0001DC0ULL
#define OP8_REC_PREVBOOT_SIZE             0x00000240U
#define OP8_REC_PREVBOOT_EPOCH            0xC0001DF0ULL
#define OP8_REC_PREVBOOT_MARK             0xC0001DF8ULL
#define OP8_REC_PREVBOOT_MARK_VALUE       0xC0B1E5ULL
#define OP8_REC_PREVBOOT_ROW4             0xC0001E00ULL
#define OP8_REC_PREVBOOT_ROW6             0xC0001F00ULL
#define OP8_REC_PREVBOOT_COPY_SIZE        0x00000100U    // bytes copied per row
#define OP8_REC_PREVBOOT_ROW4_SRC         0xC0000700ULL  // marker row 4 = OP8_REC_DXEPROBE + OP8_REC_DISPWDT
#define OP8_REC_PREVBOOT_ROW6_SRC         0xC0000900ULL  // marker row 6 (DxeMain.c DxeMark)

//
// ACPI table 'QHE2' (Qhe2.c QheeEl2PublishQhe2): 36-byte header, then 256 GPU words and 368 words
// copied from 0xC0001600..0xC0001BBF.
//
#define OP8_QHE2_SIGNATURE                0x32454851U    // 'QHE2'
#define OP8_QHE2_GPU_WORDS                256U
#define OP8_QHE2_APPS_WORDS               368U
#define OP8_QHE2_APPS_BASE                0xC0001600ULL
#define OP8_QHE2_LENGTH                   2532U          // 36 + 4 * (256 + 368)

//
// Outside the trace area.
//
// SEC MP blob and DTB for the QHEE handoff (QheeEl2.c), ordinary HLOS RAM; the stage-1 result word
// at DTB + 0x40 and the payload's progress word on the page after the DTB.  Op8SecHook.c writes
// 0xFEED at 0xB2C01100 on every entry (taken-over-boot marker; known to lie inside the later DXE
// heap).
//
#define OP8_QHEE_MP_BLOB_BASE             0xB2C00000ULL
#define OP8_QHEE_MP_DTB_BASE              0xB2C01000ULL
#define OP8_QHEE_BLOCK_SIZE               0x00001000U
#define OP8_WORD_QHEE_RESULT              0xB2C01040ULL
#define OP8_WORD_SEC_ENTRY                0xB2C01100ULL
#define OP8_WORD_SEC_ENTRY_VALUE          0xFEEDULL
#define OP8_WORD_PAYLOAD_MARK             0xB2C02000ULL

//
// Framebuffer ("Display Reserved" in MemoryMapLib.c), 1080 x 2400 x 32 bpp.
//
#define OP8_FB_BASE                       0x9C000000ULL
#define OP8_FB_WIDTH                      1080U
#define OP8_FB_HEIGHT                     2400U
#define OP8_FB_SIZE                       0x02400000U    // the whole "Display Reserved" region (MemWipe.c)
//
// Start of the red bar Op8SecEl2Vectors.S SecEl2SyncException paints on an EL2 fault (60 rows of
// 800 px, 1080 px stride).
//
#define OP8_FB_EL2_FAULT_BAR              0x9C2A7E00     // asm

//
// "DXE Heap" in MemoryMapLib.c: SEC builds the HOB list here, and Op8SecHook.c
// SecPlatformHookCacheMaintenance invalidates the whole range before the MMU and caches come on,
// because XBL/QHEE leave stale lines for it.  Holds OP8_QHEE_HANDOFF.
//
#define OP8_DXE_HEAP_BASE                 0xB0000000ULL
#define OP8_DXE_HEAP_SIZE                 0x04500000U

//
// Firmware image and SEC stack (QheeEl2.c flush ranges).
//
#define OP8_FD_BASE                       0x9FC00000ULL
#define OP8_FD_SIZE                       0x00300000U
#define OP8_STACK_BASE                    0x9FF90000ULL
#define OP8_STACK_SIZE                    0x00040000U

//
// MemoryMapLib.c regions the RAM wipe (MemWipe.c) never touches, even if a descriptor of free
// memory overlapped them (none is EfiConventionalMemory in the present map; they are the safety
// list):
//   OP8_FW_REGION       "FV Region" .. "Info Blk": FV, ABOOT FV, the UEFI FD (OP8_FD), SEC heap, MMU
//                       page tables, UEFI stack (OP8_STACK), log buffer, info block
//   OP8_RAMBOOT_KERNEL  "Kernel": where ABL put the RAM boot image's kernel
//   OP8_RAMESP          "XNU Payload": the compressed RAM ESP, which BDS expands
//   OP8_QHEE_HANDOFF    the QHEE MP blob, its DTB (OP8_WORD_QHEE_RESULT) and the payload progress page
//                       (OP8_WORD_PAYLOAD_MARK), read after a crash; inside the DXE heap region
//   OP8_HYP             "HYP" (QHEE's own memory)
//   OP8_TZ_PIL          "TZApps Reserved" .. "PIL Reserved" (with the EL2 "PIL NVS" tail),
//                       0x82400000..0x923FFFFF
//
#define OP8_FW_REGION_BASE                0x9F800000ULL
#define OP8_FW_REGION_SIZE                0x00800000U
#define OP8_RAMBOOT_KERNEL_BASE           0xA0000000ULL
#define OP8_RAMBOOT_KERNEL_SIZE           0x10000000U
#define OP8_RAMESP_BASE                   0xF0000000ULL
#define OP8_RAMESP_SIZE                   0x04000000U
#define OP8_QHEE_HANDOFF_BASE             0xB2C00000ULL
#define OP8_QHEE_HANDOFF_SIZE             0x00003000U
#define OP8_HYP_BASE                      0x80000000ULL
#define OP8_HYP_SIZE                      0x00600000U
//
// QHEE's own EL2 vector table (TZ.XF.5.8-00274 hyp image).  The SEC EL2
// recorders (Op8SecEl2Vectors.S) put VBAR_EL2 back to it so QHEE's handler
// produces the 900E dump.
//
#define OP8_QHEE_VECTORS                  0x80093000     // asm
#define OP8_TZ_PIL_BASE                   0x82400000ULL
#define OP8_TZ_PIL_SIZE                   0x10000000U

//
// Written by XBL, not by this firmware; found through the 900E region table.
//
#define OP8_XBL_PMIC_PON_BASE             0x80791000ULL
#define OP8_XBL_PMIC_PON_SIZE             0x00000008U
#define OP8_XBL_PMON_HIS_BASE             0x80791008ULL
#define OP8_XBL_PMON_HIS_SIZE             0x000000CCU
#define OP8_XBL_RST_STAT_BASE             0x807910D4ULL
#define OP8_XBL_RST_STAT_SIZE             0x00000004U

//
// IMEM, for a 900E read.
//
#define OP8_IMEM_BASE                     0x14680000ULL
#define OP8_IMEM_SIZE                     0x00040000U

//
// APSS watchdog (kpss layout, 32768 Hz): +0x04 RST, +0x08 EN, +0x0C STS,
// +0x10 BARK, +0x14 BITE.  WDT_BITE_TIME holds 20 bits (31 s at most).
//
#define OP8_APSS_WDT_BASE                 0x17C10000ULL
#define OP8_APSS_WDT_RST                  0x04U
#define OP8_APSS_WDT_EN                   0x08U
#define OP8_APSS_WDT_STS                  0x0CU
#define OP8_APSS_WDT_BARK                 0x10U
#define OP8_APSS_WDT_BITE                 0x14U
#define OP8_APSS_WDT_HZ                   32768U

#endif // OP8_RECORDS_H_
