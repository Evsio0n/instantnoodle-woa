/** @file
  VenusRoute.inc -- the video firmware's own APPS SMMU stream route at EL2 (QHEE_EL2_VENUS_FW).
  Included at the end of StreamRoutes.c (it uses that file's helpers: QheeRead32, QheeTmpMap,
  QheeTmpUnmapAll, QheeDeviceAttrIndex, QheeSmmuClean, from Gpu.c / Smmu.c).

  Written 2026-12-15; the Windows half is drivers/platform/op8pil/src/venus_el2.c.

  Why.  At EL2 qcdxkm8250 starts the video core at every boot (VED ETW trace):
  PIL load and TZ PAS auth_and_reset(9) both succeed, then 210 ms after HFI_CTRL_INIT qcdx logs
  "FATAL:Firmware getting out of reset failed in VedHfiReset" and gives the core up for the whole boot, so
  D3D11 exposes one decoder profile instead of 8-11 and Chromium falls back to FFmpeg (D3DStatus 8).
  TrustZone's PAS 9 descriptor has no bring-up hook (TZ only
  authenticates PAS 1, 9, 12, 13, 14, 18 ...).  Under the Qualcomm hypervisor (QHEE 5.8-00274, the phone's
  hyp_a) the trapped auth_and_reset then runs QHEE's PAS 9 object (0x80095D78): video_mem_assign 0x8004F848
  maps every loadable firmware segment into VMID 14's stage 2 at its ELF p_paddr (0-based) -> carveout
  address, and video_bring_up 0x8004FD40 writes the video wrapper's firmware / CPA / non-pixel windows
  starting at 0 and releases the core's reset (0x0AAC1000 = 0).  So the firmware runs at device address 0
  and reaches its carveout through the SMMU.  QHEE's recorded table (QheeEl2SmmuPrepare, SMMUE0) has two
  entries in the video SID block: SMR 113 0x84002102 (SID 0x2102 mask 0x400) on QHEE's bank 83 and SMR 112
  0x84002122 on bank 82.  The phone's device tree names every other video stream (qcom,vidc@aa00000:
  venus_ns 0x2100, venus_sec_bitstream 0x2101/0x404, venus_sec_pixel 0x2103, venus_sec_non_pixel 0x2104,
  all with mask 0x400) and the CVP block from 0x2120 (cvp_hlos 0x2120, 0x2123, 0x2124), so 0x2102 is the
  video firmware's own stream and 0x2122 the CVP firmware's.  QheeEl2SmmuHandoff drops both at EBS, and
  at EL2 an unmatched stream faults (sCR0.USFCFG set; read on the phone: sCR0 0x00200402).
  Linux at EL2 without a hypervisor does the same for the video firmware (drivers/media/platform/qcom/
  venus/firmware.c venus_boot_no_tz: iommu_map(VENUS_FW_START_ADDR 0 -> mem_phys, size, READ | WRITE |
  PRIV), then venus_reset_cpu writes the same windows and releases the reset).

  What this file does (EL2 only), the SMMU half of QHEE's video bring-up; the wrapper writes and the
  reset release stay in Windows (op8pil, after TZ's auth_and_reset returned 0; TZ
  authentication is never skipped or changed):
    QheeEl2VenusPrepare (driver entry): two 4 KB pages of EfiReservedMemoryType below 64 GB (TCR2.PASIZE
      36 bits), a level-2 table and a level-3 table of an AArch64 4 KB-granule stage-1 translation:
      device addresses [0, VIDEO size) -> [OP8_LAYOUT_VIDEO_BASE, OP8_LAYOUT_VIDEO_END) (the board DT's
      pil_video_mem, 0x8E800000..0x8ED00000, the carveout op8pil loads PAS 9 into), 2 MB
      blocks where possible, 4 KB pages for the rest.  Descriptor attributes as Linux io-pgtable-arm gives
      READ | WRITE | PRIV without IOMMU_CACHE: AttrIndx 0 (MAIR0 attr0 0x44, Normal non-cacheable), SH
      outer shareable, AP 00 (read/write, privileged), AF, nG, executable.  Everything else in the 1 GB
      input range is invalid (translation fault).  Tables cleaned to the point of coherency (the walk is
      non-cacheable: TCR IRGN0 / ORGN0 0).
    QheeEl2VenusRoute (EbsLast, right after QheeEl2StreamRoutes, before QHE2 is published):
      1. the candidate: QHEE's recorded entries whose whole match set, ignoring the TBU alias bit 0x400,
         lies in the video block 0x2100..0x211F, with S2CR TYPE translate.  Exactly one is expected
         (0x84002102); anything else refuses the step.
      2. it must not overlap any valid SMR (sCR0.SMCFCFG: two matches are a conflict fault).
      3. a bank from 61 down to 57 that is unused (GR1 CBAR 0x00020000 at EL2) and named by no valid S2CR
         (StreamRoutes.c's test; its DSP bank takes 61 first), below qcsmmu8250's 64.
      4. an SMR slot: the highest invalid one from min(NUMSMRG, 128) - 2 down to 64 (StreamRoutes.c's
         rule; qcsmmu8250 imports only SMRs below 128).
      5. the bank: SCTLR 0 while it is written; GR1 CBA2R VA64; GR1 CBAR 0x0001F000 (stage 1 translate /
         stage 2 bypass, VMID 0, as UEFI's bank 4 and StreamRoutes.c); ACTLR 0; TCR2 0x00038011 (PASIZE 36
         bits, 16-bit ASID, SEP 7); TTBR0 = level-2 table | ASID (0xF000 | bank) << 48; TTBR1 0; TCR
         T0SZ 34 (walk starts at level 2), EPD1, TG0 4 KB, TG1 4 KB; MAIR0 0x44, MAIR1 0; TLBIVMID 0 and
         sync (bounded); FSR / FAR / FSYNR cleared; SCTLR last = M | CFRE (context faults abort the
         master and are recorded; CFIE 0, so no interrupt nobody in Windows owns).
      6. S2CR = TYPE translate | PRIVCFG privileged (bits 25:24 = 3: the firmware's accesses are
         privileged, matching AP 00) | bank, then the SMR (QHEE's value) last; the slot joins the EBS
         record's kept bitmap and count, as StreamRoutes.c does, so QHE2 lists it.
         2026-12-16: the first version wrote 2 here, which is UNPRIVILEGED (SMMUv2 S2CR.PRIVCFG:
         0 default, 1 DIPAN, 2 unprivileged, 3 privileged; Linux arm-smmu.h enum arm_smmu_s2cr_privcfg), so with
         AP 00 every firmware access was a permission fault: op8pil t5 read bank 60 FSR 0x408 (PF), FAR 0x4,
         FSYNR0 0x2 (level 2, read) 5 s after the release, and the system hung.
    Record: the 'DSPS' record's last six words (StreamRoutes.c leaves 122..127 unwritten):
      [122] 'VEN1'  [123] decision [7:0] | candidates [15:8] | SCTLR readback [31:16]
      [124] slot [23:16] | bank [15:8] | TLB sync done [0]  [125] level-2 table PA low  [126] SMR readback  [127] S2CR readback
      decisions: 0 entered; 1 no tables (prepare failed or EL1); 2 no QHEE table; 3 SMMU ID registers
      refused; 4 not exactly one candidate; 5 the candidate overlaps a valid SMR; 6 no free bank; 7 GR1 or
      bank page not mapped; 8 no free slot; 9 routed; 10 SMR did not read back valid.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/UefiBootServicesTableLib.h>

#if QHEE_EL2_VENUS_FW

//
// The board DT's pil_video_mem (video firmware carveout). Keep it in step with
// the memory map of the platform and with op8pil's PAS 9 region.
//
 #ifndef OP8_LAYOUT_VIDEO_BASE
  #define OP8_LAYOUT_VIDEO_BASE  0x8E800000ULL
  #define OP8_LAYOUT_VIDEO_END   0x8ED00000ULL
 #endif

#define QHEE_VENUS_SID_LO     0x2100U                  // video SID block (phone DT qcom,vidc@aa00000 context banks)
#define QHEE_VENUS_SID_HI     0x211FU                  // CVP's block starts at 0x2120 (qcom,cvp context banks)
#define QHEE_VENUS_SID_ALIAS  0x0400U                  // every video entry carries mask 0x400 (TBU alias)
#define QHEE_VENUS_REC        122U                     // first 'DSPS' word used here (StreamRoutes.c leaves 122..127)
#define QHEE_VENUS_TAG        0x314E4556U              // 'VEN1'
#define QHEE_VENUS_FW_BYTES   (OP8_LAYOUT_VIDEO_END - OP8_LAYOUT_VIDEO_BASE)
#define QHEE_VENUS_BLOCK      0x200000ULL              // level-2 block, 4 KB granule
#define QHEE_VENUS_PAGE       0x1000ULL
#define QHEE_VENUS_T0SZ       34U                      // 1 GB input range: the walk starts at level 2
#define QHEE_VENUS_TCR        (QHEE_VENUS_T0SZ | (QHEE_VENUS_T0SZ << 16) | BIT23 | (2U << 30))   // EPD1, TG0 4 KB, TG1 4 KB
#define QHEE_VENUS_TCR2       0x00038011U              // PASIZE 1 (36 bits), AS (16-bit ASID), SEP 7
#define QHEE_VENUS_MAIR0      0x00000044U              // attr0: Normal, inner and outer non-cacheable
#define QHEE_VENUS_SCTLR      0x00000021U              // M | CFRE
#define QHEE_VENUS_CBAR       0x0001F000U              // stage 1 translate / stage 2 bypass, VMID 0
#define QHEE_VENUS_PTE_ATTR   (BIT11 | BIT10 | (2ULL << 8))   // nG, AF, SH outer; AP 00; AttrIndx 0; XN 0
#define QHEE_VENUS_S2CR_PRIV  (3U << 24)               // PRIVCFG 3: privileged (2 = unprivileged)
#define QHEE_VENUS_BANK_TOP   61U
#define QHEE_VENUS_BANK_LOW   57U
#define QHEE_VENUS_SLOT_FLOOR 64U
#define QHEE_VENUS_QC_SMRS    128U                     // qcsmmu8250 imports valid SMRs below 128 only
#define QHEE_VENUS_QC_CBS     64U                      // and banks below 64
#define QHEE_VENUS_FSR_FAULT  0xC00001FEU
#define QHEE_VENUS_POLLS      1000000U

 #if (OP8_LAYOUT_VIDEO_BASE & (QHEE_VENUS_BLOCK - 1)) || (QHEE_VENUS_FW_BYTES == 0) || \
  (QHEE_VENUS_FW_BYTES > 511ULL * QHEE_VENUS_BLOCK) || (QHEE_VENUS_FW_BYTES & (QHEE_VENUS_PAGE - 1))
  #error the VIDEO carveout must be 2 MB aligned, page sized and below 1 GB: one level-2 plus one level-3 table
 #endif

STATIC UINT64  mQheeVenusL2;                           // level-2 table; the level-3 table is the next page

VOID
QheeEl2VenusPrepare (
  VOID
  )
{
  EFI_PHYSICAL_ADDRESS  Pt;
  volatile UINT64       *L2;
  volatile UINT64       *L3;
  UINT64                Off;
  UINTN                 Index;

  mQheeVenusL2 = 0;
  if (!Op8IsEl2 ()) {                                  // under QHEE the hypervisor owns this
    return;
  }

  Pt = (1ULL << 36) - 1;                               // TCR2.PASIZE 36 bits: the walk must reach the tables
  if (EFI_ERROR (gBS->AllocatePages (AllocateMaxAddress, EfiReservedMemoryType, 2, &Pt))) {
    return;
  }

  L2 = (volatile UINT64 *)(UINTN)Pt;
  L3 = L2 + 512;
  for (Index = 0; Index < 1024; Index++) {
    L2[Index] = 0;                                     // invalid: translation fault
  }

  for (Off = 0; Off + QHEE_VENUS_BLOCK <= QHEE_VENUS_FW_BYTES; Off += QHEE_VENUS_BLOCK) {
    L2[Off / QHEE_VENUS_BLOCK] = (OP8_LAYOUT_VIDEO_BASE + Off) | QHEE_VENUS_PTE_ATTR | 1;   // 2 MB block
  }

  if (Off < QHEE_VENUS_FW_BYTES) {
    L2[Off / QHEE_VENUS_BLOCK] = (UINT64)(Pt + QHEE_VENUS_PAGE) | 3;                       // next-level table
    for (Index = 0; Off + Index * QHEE_VENUS_PAGE < QHEE_VENUS_FW_BYTES; Index++) {
      L3[Index] = (OP8_LAYOUT_VIDEO_BASE + Off + Index * QHEE_VENUS_PAGE) | QHEE_VENUS_PTE_ATTR | 3;   // 4 KB page
    }
  }

  QheeSmmuClean (Pt, Pt + 2 * QHEE_VENUS_PAGE);
  mQheeVenusL2 = Pt;
}

STATIC
VOID
QheeVenusFinish (
  IN volatile UINT32  *Out,
  IN UINT32           Decision,
  IN UINT32           Found
  )
{
  Out[QHEE_VENUS_REC + 1] = (Out[QHEE_VENUS_REC + 1] & 0xFFFF0000U) | ((Found & 0xFF) << 8) | Decision;
  QheeSmmuClean (OP8_REC_DSPS_BASE + 4 * QHEE_VENUS_REC, OP8_REC_DSPS_BASE + 4 * (QHEE_VENUS_REC + 6));
}

VOID
QheeEl2VenusRoute (
  VOID
  )
{
  volatile UINT32  *Gr0;
  volatile UINT32  *Gr1;
  volatile UINT32  *Reg;
  volatile UINT32  *Out;
  volatile UINT32  *Tab;
  volatile UINT64  *Rec;
  volatile UINT64  *Hdr;
  UINT32           Idr0;
  UINT32           Idr1;
  UINT32           Num;
  UINT32           Banks;
  UINT32           TabNum;
  UINT32           Index;
  UINT32           Other;
  UINT32           Smr;
  UINT32           Id;
  UINT32           Mask;
  UINT32           Found;
  UINT32           Cand;
  UINT32           Bank;
  UINT32           Slot;
  UINT32           Top;
  UINT32           Attr;
  UINT32           MapGr1;
  UINT32           MapCb;
  UINT32           Polls;
  UINT64           Page;
  UINT64           Cb0;
  UINT64           Cb;
  BOOLEAN          Routed;

  Out                     = (volatile UINT32 *)(UINTN)OP8_REC_DSPS_BASE;
  Out[QHEE_VENUS_REC + 0] = QHEE_VENUS_TAG;
  Out[QHEE_VENUS_REC + 1] = 0;
  for (Index = 2; Index < 6; Index++) {
    Out[QHEE_VENUS_REC + Index] = OP8_REC_UNWRITTEN;
  }

  if (!Op8IsEl2 () || (mQheeVenusL2 == 0)) {
    QheeVenusFinish (Out, 1, 0);
    return;
  }

  Out[QHEE_VENUS_REC + 3] = (UINT32)mQheeVenusL2;
  Gr0                     = (volatile UINT32 *)(UINTN)QHEE_SMMU_GR0;
  Rec                     = (volatile UINT64 *)(UINTN)OP8_REC_SMMUE0_BASE;
  Tab                     = (volatile UINT32 *)(UINTN)OP8_REC_SMMUE0_SMR;   // SMRs, then the S2CRs at + QHEE_SMMU_MAX_SMR
  Hdr                     = (volatile UINT64 *)(UINTN)OP8_REC_SMMUEBS_BASE;
  if (Rec[0] != OP8_REC_SMMUE0_MAGIC64) {
    QheeVenusFinish (Out, 2, 0);
    return;
  }

  TabNum = (UINT32)Rec[4];
  if (TabNum > QHEE_SMMU_MAX_SMR) {
    TabNum = QHEE_SMMU_MAX_SMR;
  }

  Idr0  = Gr0[0x20 / 4];
  Idr1  = Gr0[0x24 / 4];
  Num   = Idr0 & 0xFF;
  Banks = Idr1 & 0xFF;
  if (Num > QHEE_SMMU_MAX_SMR) {
    Num = QHEE_SMMU_MAX_SMR;
  }

  // stream matching (sIDR0.SMS), 15-bit SMRs (sCR0.EXIDENABLE clear), groups and banks present (StreamRoutes.c)
  if ((Idr0 == 0xFFFFFFFFU) || ((Idr0 & BIT27) == 0) || ((Gr0[0x00 / 4] & BIT3) != 0) || (Num == 0) ||
      (Banks <= QHEE_VENUS_BANK_TOP))
  {
    QheeVenusFinish (Out, 3, 0);
    return;
  }

  //
  // 1. The candidate from QHEE's table: valid, S2CR TYPE translate, match set inside the video block.
  //
  Found = 0;
  Cand  = 0;
  for (Index = 0; Index < TabNum; Index++) {
    Smr = Tab[Index];
    if (((Smr & 0x80000000U) == 0) || ((Tab[QHEE_SMMU_MAX_SMR + Index] & 0x30000U) != 0)) {
      continue;
    }

    Id   = Smr & 0x7FFFU;
    Mask = (Smr >> 16) & 0x7FFFU;
    if ((((Id & ~Mask) & ~QHEE_VENUS_SID_ALIAS) >= QHEE_VENUS_SID_LO) &&
        (((Id | Mask) & ~QHEE_VENUS_SID_ALIAS) <= QHEE_VENUS_SID_HI))
    {
      Found++;
      Cand = Smr;
    }
  }

  if (Found != 1) {
    QheeVenusFinish (Out, 4, Found);
    return;
  }

  //
  // 2. No valid SMR may match any stream the candidate matches.
  //
  for (Other = 0; Other < Num; Other++) {
    Smr = Gr0[(0x800 / 4) + Other];
    if (((Smr & 0x80000000U) != 0) &&
        ((((Smr ^ Cand) & 0x7FFFU) & ~(((Smr | Cand) >> 16) & 0x7FFFU)) == 0))
    {
      Out[QHEE_VENUS_REC + 4] = Other;
      QheeVenusFinish (Out, 5, Found);
      return;
    }
  }

  //
  // 3. The bank, 4. the slot.
  //
  Page   = ((Idr1 & BIT31) != 0) ? 0x10000ULL : 0x1000ULL;
  Cb0    = QHEE_SMMU_GR0 + Page * (2ULL << ((Idr1 >> 28) & 7));
  Attr   = QheeDeviceAttrIndex ();
  MapGr1 = QheeTmpMap (QHEE_SMMU_GR0 + Page, Attr);
  if (MapGr1 == 0) {
    QheeVenusFinish (Out, 7, Found);
    return;
  }

  Gr1  = Gr0 + (Page / 4);
  Bank = 0;
  for (Index = QHEE_VENUS_BANK_TOP; (Index >= QHEE_VENUS_BANK_LOW) && (Bank == 0); Index--) {
    if (Gr1[Index] != 0x00020000U) {                   // GR1 CBAR: 0x00020000 is an unused bank at EL2
      continue;
    }

    Routed = FALSE;
    for (Other = 0; (Other < Num) && !Routed; Other++) {
      Routed = (BOOLEAN)(((Gr0[(0x800 / 4) + Other] & 0x80000000U) != 0) &&
                         ((Gr0[(0xC00 / 4) + Other] & 0x300FFU) == Index));
    }

    if (!Routed) {
      Bank = Index;
    }
  }

  Top  = ((Num < QHEE_VENUS_QC_SMRS) ? Num : QHEE_VENUS_QC_SMRS) - 2;
  Slot = 0xFFFFFFFFU;
  for (Other = Top + 1U; Other-- > QHEE_VENUS_SLOT_FLOOR; ) {
    if ((Gr0[(0x800 / 4) + Other] & 0x80000000U) == 0) {
      Slot = Other;
      break;
    }
  }

  if ((Bank == 0) || (Bank >= QHEE_VENUS_QC_CBS) || (Slot == 0xFFFFFFFFU) || (Slot >= QHEE_VENUS_QC_SMRS)) {
    if (MapGr1 == 2) {
      QheeTmpUnmapAll ();
    }

    Out[QHEE_VENUS_REC + 2] = ((Slot & 0xFF) << 16) | (Bank << 8);
    QheeVenusFinish (Out, (Bank == 0 || Bank >= QHEE_VENUS_QC_CBS) ? 6 : 8, Found);
    return;
  }

  Cb    = Cb0 + Page * Bank;
  MapCb = QheeTmpMap (Cb, Attr);
  if (MapCb == 0) {
    if (MapGr1 == 2) {
      QheeTmpUnmapAll ();
    }

    QheeVenusFinish (Out, 7, Found);
    return;
  }

  //
  // 5. The bank (StreamRoutes.c QheeDspsFaultBank's order, with a real table).
  //
  Reg            = (volatile UINT32 *)(UINTN)Cb;
  Reg[0x000 / 4] = 0;                                  // SCTLR: M 0 while the bank is written
  __asm__ volatile ("dsb sy" ::: "memory");
  Gr1[(0x800 / 4) + Bank] = 0x00000001U;               // GR1 CBA2R: VA64
  Gr1[Bank]               = QHEE_VENUS_CBAR;           // GR1 CBAR
  Reg[0x004 / 4]          = 0;                         // ACTLR
  Reg[0x010 / 4]          = QHEE_VENUS_TCR2;           // TCR2
  Reg[0x020 / 4]          = (UINT32)mQheeVenusL2;      // TTBR0 low: level-2 table
  Reg[0x024 / 4]          = (UINT32)(mQheeVenusL2 >> 32) | ((0xF000U | Bank) << 16);   // TTBR0 high: ASID
  Reg[0x028 / 4]          = 0;                         // TTBR1
  Reg[0x02C / 4]          = 0;
  Reg[0x030 / 4]          = QHEE_VENUS_TCR;            // TCR
  Reg[0x034 / 4]          = 0;                         // CONTEXTIDR
  Reg[0x038 / 4]          = QHEE_VENUS_MAIR0;          // MAIR0
  Reg[0x03C / 4]          = 0;                         // MAIR1
  __asm__ volatile ("dsb sy" ::: "memory");

  Gr0[0x64 / 4] = 0;                                   // TLBIVMID: VMID 0 (the CBAR VMID)
  __asm__ volatile ("dsb sy" ::: "memory");
  Gr0[0x70 / 4] = 0;                                   // sTLBGSYNC
  __asm__ volatile ("dsb sy" ::: "memory");
  for (Polls = QHEE_VENUS_POLLS; Polls > 0; Polls--) {
    if ((QheeRead32 (QHEE_SMMU_GR0 + 0x74) & BIT0) == 0) {   // sTLBGSTATUS.GSACTIVE clear
      break;
    }
  }

  Reg[0x058 / 4]          = QHEE_VENUS_FSR_FAULT;      // FSR: write 1 to clear
  Reg[0x060 / 4]          = 0;                         // FAR
  Reg[0x064 / 4]          = 0;
  Reg[0x068 / 4]          = 0;                         // FSYNR0
  Reg[0x06C / 4]          = 0;                         // FSYNR1
  Gr1[(0x400 / 4) + Bank] = 0;                         // GR1 CBFRSYNRA
  Reg[0x000 / 4]          = QHEE_VENUS_SCTLR;          // SCTLR last: M | CFRE
  __asm__ volatile ("dsb sy\n isb" ::: "memory");

  //
  // 6. S2CR, then the SMR last.
  //
  Gr0[(0xC00 / 4) + Slot] = QHEE_VENUS_S2CR_PRIV | Bank;   // S2CR: TYPE translate, PRIVCFG privileged, CBNDX
  __asm__ volatile ("dsb sy" ::: "memory");
  Gr0[(0x800 / 4) + Slot] = Cand;                          // SMR: QHEE's value
  __asm__ volatile ("dsb sy\n isb" ::: "memory");

  Out[QHEE_VENUS_REC + 1] = (QheeRead32 (Cb) & 0xFFFFU) << 16;
  Out[QHEE_VENUS_REC + 2] = (Slot << 16) | (Bank << 8) | (Polls != 0 ? 1U : 0U);
  Out[QHEE_VENUS_REC + 4] = Gr0[(0x800 / 4) + Slot];
  Out[QHEE_VENUS_REC + 5] = Gr0[(0xC00 / 4) + Slot];
  if ((Gr0[(0x800 / 4) + Slot] & 0x80000000U) != 0) {
    Hdr[11 + Slot / 64] |= 1ULL << (Slot % 64);         // EBS record: an SMR Windows starts with
    Hdr[4]++;
    QheeSmmuClean (OP8_REC_SMMUEBS_BASE, OP8_REC_SMMUEBS_BASE + 0x80ULL);
  }

  if ((MapGr1 == 2) || (MapCb == 2)) {
    QheeTmpUnmapAll ();
  }

  QheeVenusFinish (Out, ((Out[QHEE_VENUS_REC + 4] & 0x80000000U) != 0) ? 9 : 10, Found);
}

#endif
