/** @file
  StreamRoutes.c: the APPS SMMU routes that Windows' DSP drivers need at EL2, built at the end of
  ExitBootServices (QHEE_EL2_DSP_STREAMS, 'DSPS').

  Why.  At EL1 QHEE keeps stream-match entries for the DSPs in the APPS SMMU.  At EL2
  QheeEl2SmmuHandoff drops them, and once qcsmmu8250 sets sCR0.USFCFG again (about 20 s later) a
  stream without an SMR faults: a DSP that starts after that cannot reach its own memory.  Linux
  does the same work when it runs at EL2 without a hypervisor: its PAS remoteproc driver sets up
  the remote processor's stream before auth_and_reset
  (https://lkml.iu.edu/hypermail/linux/kernel/2510.0/04426.html). The routes are built here only;
  the Windows drivers check that a route exists.

  Switch bits:
    bit 0  SLPI's own streams, 0x0540..0x057F, from QHEE's table
    bit 1  ADSP's own streams, 0x1800..0x1BFF, from QHEE's table
    bit 2  what the ADSP reads and writes for op8adsp: SID 0x1801, audio DMA
    bit 3  what the SLPI reads and writes for op8slpi: SIDs 0x541..0x543, FastRPC
    bit 8  fault-only bank, for tests (see below); needs one of bits 0..3

  Where the entries come from.  No stream ID is typed by hand:
    bits 0, 1  QHEE's own table, as QheeEl2SmmuPrepare recorded it before the first driver (SMR at
               0xC0001640, S2CR at 0xC00018C0): every valid entry whose whole match set
               (ID & ~MASK .. ID | MASK) lies in the selected range and whose S2CR is not TYPE fault.
               The ranges are from the phone's device tree.  ADSP: adsp_tbu@1519d000
               "qcom,stream-id-range = <0x1800 0x400>".  SLPI: its streams come in through
               anoc_2_tbu@15189000, which other masters share; every SLPI stream lies in the
               64-stream block 0x540..0x57F, and no other stream in the device tree does.
    bits 2, 3  Op8DtStreams.h, generated from the phone's device tree by Tools/op8streams.py.

  Steps, at EL2 only, after UsbSid0.c:
    1. Collect the candidates: QHEE's entries in table order, then the device tree's.
    2. Check them before anything is written.  sCR0.SMCFCFG is set, so a stream that matches two SMRs
       is a conflict fault: a candidate that overlaps a valid SMR or another candidate refuses the
       whole step (decision 9).
    3. Choose one context bank for all of them, from 61 down to 57: GR1 CBAR reads 0x00020000
       ("unused" at EL2) and no valid S2CR names it.  62 is UsbSid0.c's first choice and 63 the Wi-Fi
       bank of Pcie0Hold.c; qcsmmu8250 takes its banks from the bottom.  The bank bypasses
       translation: SCTLR 0x000000E0 (M 0; CFRE, CFIE, CFCFG), GR1 CBAR 0x0001F000 (S1 translate / S2
       bypass).  So the DSP reaches all of memory, without the limits QHEE's stage 2 had.
    4. Per entry, take the highest invalid SMR from min(NUMSMRG, 128) - 2 down to 64, write S2CR
       first and the SMR last, and add the slot to the ExitBootServices record's kept bitmap and count
       (0xC0001B98, 0xC0001B60), so that record and ACPI 'QHE2' list every SMR Windows starts with.
    If no entry was written, the bank's SCTLR and CBAR are put back as found.

  Why the slots end at 126.  When qcsmmu8250 starts, it imports the valid SMRs into a table of 128
  slots and a table of 64 banks without checking either bound, while this SMMU has 150 SMRs at EL2.
  A valid SMR at index 128 or above, or one that names bank 64 or above, makes the driver write
  outside the table and Windows stops with 0x50 or 0x7E.  127 is kept free, and below 64 the driver
  allocates its own.  If the candidates do not all fit, nothing is written (decision 8).

  Bit 8, the fault-only bank.  A test for masters that already use one of these streams: the bank
  is a stage-1 translating context without a valid translation.  Every access is then terminated
  with a translation fault and never reaches memory; the fault is recorded in the bank's FSR / FAR
  / FSYNR0 and in GR1 CBFRSYNRA (stream ID), without an interrupt.  Register values (ARM SMMUv2 /
  MMU-500, names as in Linux drivers/iommu/arm/arm-smmu/arm-smmu.h; sIDR2 is 0x00005111 at EL2:
  IAS, OAS and UBS 36 bits, 4 KB and 64 KB granules; sCR0.VMID16EN is clear):
    SCTLR (CB +0x000)    0 while the bank is written, then 0x00000021 last: M (bit 0), CFRE (bit 5)
                         returns an abort to the master, CFIE (bit 6) 0: no interrupt, CFCFG (bit 7)
                         0: terminate, not stall (nobody would write RESUME)
    GR1 CBA2R (+0x800)   0x00000001: VA64
    GR1 CBAR (+0x000)    0x0001F000: stage 1 translate / stage 2 bypass, VMID 0
    ACTLR (CB +0x004)    0: the registers of an unused bank hold random values at EL2
    TCR2 (CB +0x010)     0x00038011: PASIZE 36 bits, 16-bit ASID, SEP 7, as Linux sets it
    TTBR0, TTBR1         0
    TCR (CB +0x030)      0x809C009C: T0SZ 28 and T1SZ 28 (36 bits), EPD0 and EPD1: no table walk
    CONTEXTIDR, MAIR0/1  0
    TLB                  TLBIVMID 0, then sTLBGSYNC with at most QHEE_DSPS_SYNC_POLLS reads of
                         sTLBGSTATUS.GSACTIVE, so no older VMID 0 entry translates for this bank
    FSR                  0xC00001FE clears every fault bit; then FAR, FSYNR0, FSYNR1, CBFRSYNRA = 0.
                         A set FSR bit is then a fault since ExitBootServices.

  This does not need QHEE_EL2_WDOG_BITE_MS: the routes must still be there when Windows starts the
  DSP.

  Record 'DSPS', 128 x u32 at DRAM 0xC0000B00 (OP8_REC_DSPS_*, inside the 900E window, not cleared
  by SEC), filled with 0xDEADDEAD first and cleaned to DRAM:
    [0]  'DSPS' 0x53505344
    [1]  decision: 0 entered, no exit recorded; 1 QheeEl2SmmuPrepare did not run; 2 ID registers
         refused; 3 no candidate; 4 no free bank in 61..57; 5 GR1 or bank page not mapped; 6 restored
         (at least one entry); 7 every candidate skipped; 8 the candidates do not fit in the slots, or
         bank >= 64 (nothing written); 9 a candidate overlaps a valid SMR or another candidate (nothing
         written)
    [2]  switch bits   [3] candidates   [4] restored   [5] overlaps
    [6]  entries without a free slot   [7] bank   [8] its SCTLR   [9] its GR1 CBAR
    [10] its FSR (bank +0x58)   [11] sCR0 at the end   [12] NUMSMRG (sIDR0 [7:0])
    [13] valid SMRs at the end   [14] sGFSR at the end   [15] 0x600D0000 when done
    [16 + 6 * k], k = 0..15 (0..13 with bit 8), one per candidate in order:
         +0 status [31:24] (1 restored, 2 overlap, 3 no free slot, 4 written but the SMR does not read
            back valid, 5 not reached) | 0x80 | device tree index [23:16], 0 for a QHEE entry | switch
            bit [15:8] (1, 2, 4, 8) | QHEE's SMR index [7:0], 0xFF for a device tree entry
         +1 SMR   +2 QHEE's S2CR, or the device tree entry's owner tag ('ADSP' / 'SLPI')
         +3 the slot, or 0x80000000 | the overlapping SMR's index, or 0x40000000 | the number of the
            earlier candidate it overlaps, or 0xFFFFFFFF
         +4 SMR read back   +5 S2CR read back
    With bit 8, words 100..111 hold the bank setup:
    [100] 'FLTB' 0x42544C46   [101] SCTLR   [102] TCR   [103] TCR2   [104] GR1 CBA2R   [105] TTBR0 low
    [106] FSR as found   [107] FSR after the clear   [108] FAR low   [109] FSYNR0
    [110] GR1 CBFRSYNRA   [111] TLB sync polls left (0 = GSACTIVE still set)
    [112] 'DTS1' 0x31535444   [113] OP8_DT_STREAMS_SOURCE_SHA32   [114] OP8_DT_STREAMS_COUNT
    [115] device tree candidates   [116] QHEE candidates   [117] overlaps with a valid SMR
    [118] overlaps between candidates   [119] free slots in Top..64   [120] Top   [121] slots needed
    [122..127] VenusRoute.inc

  With QHEE_EL2_DSP_STREAMS 0 this file compiles to nothing.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/Op8Lib.h>
#include <Op8Records.h>
#include "Op8El2Internal.h"

 #if QHEE_EL2_DSP_STREAMS

  #if (QHEE_EL2_DSP_STREAMS & ~0x10F)
   #error QHEE_EL2_DSP_STREAMS takes bit 0 (SLPI), bit 1 (ADSP), bit 2 (DT: ADSP audio DMA), bit 3 (DT: SDSP FastRPC) and bit 8 (fault-only bank)
  #endif
  #if (QHEE_EL2_DSP_STREAMS & 0x100) && !(QHEE_EL2_DSP_STREAMS & 0xF)
   #error QHEE_EL2_DSP_STREAMS bit 8 (fault-only bank) needs one of bits 0..3
  #endif

//
// The streams of the Windows drivers, generated from the phone's device tree by
// Tools/op8streams.py.
//
#include "Op8DtStreams.h"

#define QHEE_DSPS_DT_BITS      0x0CU                          // switch bits of Op8DtStreams.h entries
#define QHEE_DSPS_DT_REC       112U                           // first record word of the 'DTS1' part
#define QHEE_DSPS_DT_TAG       0x31535444U                    // 'DTS1'
#define QHEE_DSPS_DT_INDEX     0x80U                          // entry word +0 [23:16]: 0x80 | DT table index
#define QHEE_DSPS_OVL_CAND     0x40000000U                    // entry word +3: overlap with an earlier candidate

STATIC_ASSERT (OP8_DT_STREAMS_COUNT < QHEE_DSPS_DT_INDEX, "DT table index fits [22:16]");

#define QHEE_DSPS_REC          OP8_REC_DSPS_BASE
#define QHEE_DSPS_WORDS        (OP8_REC_DSPS_SIZE / 4U)       // 128
#define QHEE_DSPS_ENTRIES      16U                            // entries listed in the record
#define QHEE_DSPS_ENTRY_WORDS  6U
#define QHEE_DSPS_BANK_TOP     61U                            // 62: UsbSid0.c, 63: Pcie0Hold.c
#define QHEE_DSPS_BANK_LOW     57U
#define QHEE_DSPS_SLOT_LOW     128U                           // past qcsmmu8250's SMRs and the 128-group route code
                                                              // (not used; the slots end at
                                                              // QHEE_DSPS_SLOT_FLOOR)

//
// qcsmmu8250 imports a valid SMR safely only below index 128 and with a bank below 64 (file
// header).
//
#define QHEE_DSPS_QCSMMU_SMRS  128U                           // valid SMR index < 128
#define QHEE_DSPS_QCSMMU_CBS   64U                            // S2CR CBNDX < 64
#define QHEE_DSPS_SLOT_KEEP    1U                             // slots kept free at the top: 127
#define QHEE_DSPS_SLOT_FLOOR   64U                            // lowest slot taken; qcsmmu8250 allocates 0..57 at EL2

STATIC_ASSERT (QHEE_DSPS_BANK_TOP < QHEE_DSPS_QCSMMU_CBS, "DSPS bank below qcsmmu8250's 64");
STATIC_ASSERT (QHEE_DSPS_SLOT_FLOOR + 1U + QHEE_DSPS_SLOT_KEEP < QHEE_DSPS_QCSMMU_SMRS, "DSPS slot range below qcsmmu8250's 128");

STATIC_ASSERT (16U + QHEE_DSPS_ENTRIES * QHEE_DSPS_ENTRY_WORDS == QHEE_DSPS_DT_REC, "DSPS entries end where 'DTS1' starts");
STATIC_ASSERT (OP8_REC_DSPS_SIZE == 4U * (QHEE_DSPS_DT_REC + 16U), "DSPS record size");

//
// Bit 8: a translating, fault-only bank (file header).  Its setup takes words 100..111 of the
// record, so only 14 candidates are listed.
//
#define QHEE_DSPS_FAULT_BANK   0x100U
 #if (QHEE_EL2_DSP_STREAMS & QHEE_DSPS_FAULT_BANK)
#define QHEE_DSPS_LISTED       14U
#define QHEE_DSPS_FLT_REC      100U                           // first record word of the setup readbacks
#define QHEE_DSPS_FLT_SCTLR    0x00000021U                    // M | CFRE; CFIE 0, CFCFG 0 (terminate)
#define QHEE_DSPS_FLT_TCR      0x809C009CU                    // T0SZ/T1SZ 28, EPD0, EPD1, TG0 4 KB, TG1 4 KB
#define QHEE_DSPS_FLT_TCR2     0x00038011U                    // PASIZE 1 (36 bits), AS, SEP 7
#define QHEE_DSPS_FLT_CBA2R    0x00000001U                    // VA64
#define QHEE_DSPS_FSR_FAULT    0xC00001FEU                    // Linux ARM_SMMU_CB_FSR_FAULT (write 1 to clear)
#define QHEE_DSPS_SYNC_POLLS   1000000U                       // sTLBGSTATUS reads before giving up (Linux: 1 s)
STATIC_ASSERT (QHEE_DSPS_FLT_REC + 12U == QHEE_DSPS_DT_REC, "DSPS fault-bank words");
STATIC_ASSERT (16U + QHEE_DSPS_LISTED * QHEE_DSPS_ENTRY_WORDS == QHEE_DSPS_FLT_REC, "DSPS listed entries end where the setup words start");
 #else
#define QHEE_DSPS_LISTED       QHEE_DSPS_ENTRIES
 #endif

//
// The stream ranges, one per switch bit (sources in the file header).
//
typedef struct {
  UINT32    Bit;
  UINT32    Lo;
  UINT32    Hi;
} QHEE_DSP_RANGE;

STATIC CONST QHEE_DSP_RANGE  mQheeDspRanges[] = {
  { BIT0, 0x0540U, 0x057FU },              // SLPI (SSC): anoc_2_tbu streams of the SLPI, see header
  { BIT1, 0x1800U, 0x1BFFU },              // ADSP (LPASS): adsp_tbu qcom,stream-id-range <0x1800 0x400>
};

//
// The range bit that holds every stream the SMR matches, or 0.  An SMR matches its ID with any of
// the MASK bits changed, so its match set runs from ID & ~MASK to ID | MASK.
//
STATIC
UINT32
QheeDspRangeOf (
  IN UINT32  Smr
  )
{
  UINT32  Id;
  UINT32  Mask;
  UINT32  Index;

  Id   = Smr & 0x7FFFU;
  Mask = (Smr >> 16) & 0x7FFFU;
  for (Index = 0; Index < ARRAY_SIZE (mQheeDspRanges); Index++) {
    if (((QHEE_EL2_DSP_STREAMS & mQheeDspRanges[Index].Bit) != 0) &&
        ((Id & ~Mask) >= mQheeDspRanges[Index].Lo) &&
        ((Id | Mask) <= mQheeDspRanges[Index].Hi))
    {
      return mQheeDspRanges[Index].Bit;
    }
  }

  return 0;
}

//
// TRUE when two SMR values match a common stream: their IDs agree on every bit neither of them
// masks.
//
STATIC
BOOLEAN
QheeSmrCommon (
  IN UINT32  A,
  IN UINT32  B
  )
{
  return (BOOLEAN)((((A ^ B) & 0x7FFFU) & ~(((A >> 16) | (B >> 16)) & 0x7FFFU)) == 0);
}

//
// Candidate number Pos.  Pos < TabNum: QHEE's table entry Pos, a candidate when it is valid, not
// TYPE fault and in the range of a selected bit (0, 1).  Pos >= TabNum: entry Pos - TabNum of
// Op8DtStreams.h, a candidate when its bit (2, 3) is selected.  Gives the SMR to write (valid |
// MASK << 16 | ID), Info (QHEE's S2CR, or the owner tag) and word +0 of the record entry without
// the status.  FALSE when Pos is not a candidate.
//
STATIC
BOOLEAN
QheeRouteCand (
  IN  volatile UINT32  *Tab,
  IN  UINT32           TabNum,
  IN  UINT32           Pos,
  OUT UINT32           *Smr,
  OUT UINT32           *Info,
  OUT UINT32           *Word0
  )
{
  CONST OP8_DT_STREAM  *Dt;
  UINT32               Bit;

  if (Pos < TabNum) {
    *Smr  = Tab[Pos];
    *Info = Tab[QHEE_SMMU_MAX_SMR + Pos];
    Bit   = QheeDspRangeOf (*Smr);
    if (((*Smr & 0x80000000U) == 0) || (((*Info >> 16) & 3) == 2) || (Bit == 0)) {
      return FALSE;                         // not valid, TYPE fault, or not in a selected range
    }

    *Word0 = (Bit << 8) | Pos;
    return TRUE;
  }

  Pos -= TabNum;
  if (Pos >= OP8_DT_STREAMS_COUNT) {
    return FALSE;
  }

  Dt = &mOp8DtStreams[Pos];
  if ((Dt->Bit & QHEE_DSPS_DT_BITS & QHEE_EL2_DSP_STREAMS) == 0) {
    return FALSE;                           // its bit is not selected
  }

  *Smr   = 0x80000000U | ((UINT32)(Dt->Mask & 0x7FFFU) << 16) | (UINT32)(Dt->Sid & 0x7FFFU);
  *Info  = Dt->Owner;
  *Word0 = ((QHEE_DSPS_DT_INDEX | Pos) << 16) | (Dt->Bit << 8) | 0xFFU;
  return TRUE;
}

//
// Index of a valid SMR (< Num) whose match set overlaps that of Smr, or
// 0xFFFFFFFF.  Two SMRs match a common stream when their IDs agree on every
// bit neither of them masks.
//
STATIC
UINT32
QheeDspOverlap (
  IN volatile UINT32  *Gr0,
  IN UINT32           Num,
  IN UINT32           Smr
  )
{
  UINT32  Index;
  UINT32  Other;

  for (Index = 0; Index < Num; Index++) {
    Other = Gr0[(0x800 / 4) + Index];
    if ((Other & 0x80000000U) == 0) {
      continue;
    }

    if ((((Smr ^ Other) & 0x7FFFU) & ~(((Smr >> 16) | (Other >> 16)) & 0x7FFFU)) == 0) {
      return Index;
    }
  }

  return 0xFFFFFFFFU;
}

STATIC
VOID
QheeDspsFinish (
  IN volatile UINT32  *Gr0,
  IN UINT32           Num,
  IN UINT32           Decision
  )
{
  volatile UINT32  *Out;
  UINT32           Index;
  UINT32           Valid;

  Out   = (volatile UINT32 *)(UINTN)QHEE_DSPS_REC;
  Valid = 0;
  for (Index = 0; Index < Num; Index++) {
    if ((Gr0[(0x800 / 4) + Index] & 0x80000000U) != 0) {
      Valid++;
    }
  }

  Out[1]  = Decision;
  Out[11] = Gr0[0x00 / 4];                  // sCR0
  Out[13] = Valid;
  Out[14] = Gr0[0x48 / 4];                  // sGFSR
  Out[15] = OP8_REC_DONE;
  QheeSmmuClean (QHEE_DSPS_REC, QHEE_DSPS_REC + 4 * QHEE_DSPS_WORDS);
}

 #if (QHEE_EL2_DSP_STREAMS & QHEE_DSPS_FAULT_BANK)

//
// Set the chosen bank up as a stage-1 translating context without a valid translation; values and
// reasons are in the file header.  The caller has mapped the Gr1 and Cb pages, and no SMR names the
// bank yet.  Returns the TLB sync polls left (0: the sync did not finish).
//
STATIC
UINT32
QheeDspsFaultBank (
  IN volatile UINT32  *Gr0,
  IN UINT64           Page,
  IN UINT64           Cb,
  IN UINT32           Bank,
  IN volatile UINT32  *Out
  )
{
  volatile UINT32  *Gr1;
  volatile UINT32  *Reg;
  UINT32           Polls;

  Gr1 = Gr0 + (Page / 4);
  Reg = (volatile UINT32 *)(UINTN)Cb;

  Reg[0x000 / 4] = 0;                                   // SCTLR: M 0 while the bank is written
  __asm__ volatile ("dsb sy" ::: "memory");
  Gr1[(0x800 / 4) + Bank] = QHEE_DSPS_FLT_CBA2R;       // GR1 CBA2R: VA64 (AArch64 TCR / TTBR format), VMID16 0
  Gr1[Bank]               = 0x0001F000U;               // GR1 CBAR: S1 translate / S2 bypass, VMID 0
  Reg[0x004 / 4]          = 0;                         // ACTLR: implementation controls off (random at EL2)
  Reg[0x010 / 4]          = QHEE_DSPS_FLT_TCR2;        // TCR2: PASIZE 36 bits, AS, SEP upstream
  Reg[0x020 / 4]          = 0;                         // TTBR0 low
  Reg[0x024 / 4]          = 0;                         // TTBR0 high (ASID 0)
  Reg[0x028 / 4]          = 0;                         // TTBR1 low
  Reg[0x02C / 4]          = 0;                         // TTBR1 high
  Reg[0x030 / 4]          = QHEE_DSPS_FLT_TCR;         // TCR: EPD0 | EPD1, no table walk at all
  Reg[0x034 / 4]          = 0;                         // CONTEXTIDR
  Reg[0x038 / 4]          = 0;                         // MAIR0
  Reg[0x03C / 4]          = 0;                         // MAIR1
  __asm__ volatile ("dsb sy" ::: "memory");

  Gr0[0x64 / 4] = 0;                                   // TLBIVMID: VMID 0 (the CBAR VMID)
  __asm__ volatile ("dsb sy" ::: "memory");
  Gr0[0x70 / 4] = 0;                                   // sTLBGSYNC
  __asm__ volatile ("dsb sy" ::: "memory");
  for (Polls = QHEE_DSPS_SYNC_POLLS; Polls > 0; Polls--) {
    if ((QheeRead32 (QHEE_SMMU_GR0 + 0x74) & BIT0) == 0) {   // sTLBGSTATUS.GSACTIVE clear: done
      break;
    }
  }

  Reg[0x000 / 4] = QHEE_DSPS_FLT_SCTLR;                // SCTLR last: M | CFRE (CFIE 0, CFCFG 0 = terminate)
  __asm__ volatile ("dsb sy\n isb" ::: "memory");

  Out[QHEE_DSPS_FLT_REC + 6] = QheeRead32 (Cb + 0x058);   // FSR as found
  Reg[0x058 / 4]             = QHEE_DSPS_FSR_FAULT;       // FSR: write 1 to clear every fault bit
  Reg[0x060 / 4]             = 0;                         // FAR low
  Reg[0x064 / 4]             = 0;                         // FAR high
  Reg[0x068 / 4]             = 0;                         // FSYNR0
  Reg[0x06C / 4]             = 0;                         // FSYNR1
  Gr1[(0x400 / 4) + Bank]    = 0;                         // GR1 CBFRSYNRA (stream ID of the last fault)
  __asm__ volatile ("dsb sy\n isb" ::: "memory");

  Out[QHEE_DSPS_FLT_REC + 0]  = 0x42544C46U;              // 'FLTB'
  Out[QHEE_DSPS_FLT_REC + 1]  = QheeRead32 (Cb + 0x000);  // SCTLR
  Out[QHEE_DSPS_FLT_REC + 2]  = QheeRead32 (Cb + 0x030);  // TCR
  Out[QHEE_DSPS_FLT_REC + 3]  = QheeRead32 (Cb + 0x010);  // TCR2
  Out[QHEE_DSPS_FLT_REC + 4]  = Gr1[(0x800 / 4) + Bank];  // CBA2R
  Out[QHEE_DSPS_FLT_REC + 5]  = QheeRead32 (Cb + 0x020);  // TTBR0 low
  Out[QHEE_DSPS_FLT_REC + 7]  = QheeRead32 (Cb + 0x058);  // FSR after the clear
  Out[QHEE_DSPS_FLT_REC + 8]  = QheeRead32 (Cb + 0x060);  // FAR low after the clear
  Out[QHEE_DSPS_FLT_REC + 9]  = QheeRead32 (Cb + 0x068);  // FSYNR0 after the clear
  Out[QHEE_DSPS_FLT_REC + 10] = Gr1[(0x400 / 4) + Bank];  // CBFRSYNRA after the clear
  Out[QHEE_DSPS_FLT_REC + 11] = Polls;                    // TLB sync polls left
  QheeSmmuClean (QHEE_DSPS_REC, QHEE_DSPS_REC + 4 * QHEE_DSPS_WORDS);
  return Polls;
}

 #endif

//
// Called from EbsLast in Op8El2Dxe.c, right after UsbSid0.c's step.
//
VOID
QheeEl2StreamRoutes (
  VOID
  )
{
  volatile UINT32  *Gr0;
  volatile UINT32  *Out;
  volatile UINT32  *Ent;
  volatile UINT64  *Rec;
  volatile UINT64  *Hdr;
  volatile UINT32  *Tab;
  UINT32           Idr0;
  UINT32           Idr1;
  UINT32           Num;
  UINT32           TabNum;
  UINT32           Banks;
  UINT32           Index;
  UINT32           Other;
  UINT32           Smr;
  UINT32           S2cr;
  UINT32           Slot;
  UINT32           Bank;
  UINT32           Attr;
  UINT32           MapGr1;
  UINT32           MapCb;
  UINT32           Found;
  UINT32           Listed;
  UINT32           Restored;
  UINT32           Overlap;
  UINT32           NoSlot;
  UINT32           OldSctlr;
  UINT32           Top;                     // highest slot taken (min(Num, 128) - 2)
  UINT32           Need;                    // entries that need a slot
  UINT32           Free;                    // free slots in Top..QHEE_DSPS_SLOT_FLOOR
  UINT32           Word0;                   // record entry word +0 from QheeRouteCand
  UINT32           Earlier;                 // candidate-candidate overlap test
  UINT32           EarlierNo;
  UINT32           EarlierSmr;
  UINT32           EarlierInfo;
  UINT32           EarlierWord0;
  UINT32           Pairs;                   // candidates overlapping an earlier candidate
  UINT32           TabFound;                // candidates from QHEE's table
  UINT32           DtFound;                 // candidates from Op8DtStreams.h
  UINT32           Total;                   // TabNum + OP8_DT_STREAMS_COUNT
  UINT64           Page;
  UINT64           Cb0;
  BOOLEAN          Routed;

  if (!Op8IsEl2 ()) {                       // Op8El2Dxe.c calls this from EbsLast at EL2 only; checked again
    return;
  }

  Gr0 = (volatile UINT32 *)(UINTN)QHEE_SMMU_GR0;
  Out = (volatile UINT32 *)(UINTN)QHEE_DSPS_REC;
  Rec = (volatile UINT64 *)(UINTN)OP8_REC_SMMUE0_BASE;
  Tab = (volatile UINT32 *)(UINTN)OP8_REC_SMMUE0_SMR;
  Hdr = (volatile UINT64 *)(UINTN)OP8_REC_SMMUEBS_BASE;
  for (Index = 0; Index < QHEE_DSPS_WORDS; Index++) {
    Out[Index] = OP8_REC_UNWRITTEN;
  }

  Out[0] = OP8_REC_DSPS_TAG;                // 'DSPS'
  Out[1] = 0;                               // entered, no exit recorded
  Out[2] = QHEE_EL2_DSP_STREAMS;
  Out[QHEE_DSPS_DT_REC + 0] = QHEE_DSPS_DT_TAG;               // 'DTS1'
  Out[QHEE_DSPS_DT_REC + 1] = OP8_DT_STREAMS_SOURCE_SHA32;    // which device tree the table came from
  Out[QHEE_DSPS_DT_REC + 2] = OP8_DT_STREAMS_COUNT;
  QheeSmmuClean (QHEE_DSPS_REC, QHEE_DSPS_REC + 4 * QHEE_DSPS_WORDS);

  Idr0  = Gr0[0x20 / 4];
  Idr1  = Gr0[0x24 / 4];
  Num   = Idr0 & 0xFF;
  Banks = Idr1 & 0xFF;
  if (Num > QHEE_SMMU_MAX_SMR) {
    Num = QHEE_SMMU_MAX_SMR;
  }

  Out[12] = Idr0 & 0xFF;

  // QHEE's table is needed only for bits 0 and 1; with the device tree bits alone TabNum stays 0.
  TabNum = 0;
  if ((QHEE_EL2_DSP_STREAMS & 3) != 0) {
    if (Rec[0] != OP8_REC_SMMUE0_MAGIC64) {
      QheeDspsFinish (Gr0, Num, 1);
      return;
    }

    TabNum = (UINT32)Rec[4];                // NUMSMRG as QheeEl2SmmuPrepare clamped it
    if (TabNum > QHEE_SMMU_MAX_SMR) {
      TabNum = QHEE_SMMU_MAX_SMR;
    }
  }

  Total = TabNum + OP8_DT_STREAMS_COUNT;    // candidate positions (QheeRouteCand)

  // stream matching (sIDR0.SMS), 15-bit SMRs (sCR0.EXIDENABLE clear), groups and banks present (as UsbSid0.c)
  if ((Idr0 == 0xFFFFFFFFU) || ((Idr0 & BIT27) == 0) || ((Gr0[0x00 / 4] & BIT3) != 0) || (Num == 0) ||
      (Banks <= QHEE_DSPS_BANK_TOP))
  {
    QheeDspsFinish (Gr0, Num, 2);
    return;
  }

  //
  // 1. Candidates: QHEE's entries, then the selected entries of Op8DtStreams.h.
  //
  Found    = 0;
  TabFound = 0;
  DtFound  = 0;
  for (Index = 0; Index < Total; Index++) {
    if (!QheeRouteCand (Tab, TabNum, Index, &Smr, &S2cr, &Word0)) {
      continue;                             // not a candidate
    }

    if (Found < QHEE_DSPS_LISTED) {
      Ent    = Out + 16 + QHEE_DSPS_ENTRY_WORDS * Found;
      Ent[0] = (5U << 24) | Word0;          // status 5: not reached yet
      Ent[1] = Smr;
      Ent[2] = S2cr;                        // the owner tag for a DT entry
    }

    if (Index < TabNum) {
      TabFound++;
    } else {
      DtFound++;
    }

    Found++;
  }

  Out[3]                    = Found;
  Out[QHEE_DSPS_DT_REC + 3] = DtFound;
  Out[QHEE_DSPS_DT_REC + 4] = TabFound;
  QheeSmmuClean (QHEE_DSPS_REC, QHEE_DSPS_REC + 4 * QHEE_DSPS_WORDS);
  if (Found == 0) {
    QheeDspsFinish (Gr0, Num, 3);
    return;
  }

  //
  // Slots only from Top = min(Num, 128) - 2 down to QHEE_DSPS_SLOT_FLOOR, for qcsmmu8250 (file
  // header).
  //
  Top  = 0;
  Free = 0;
  if (Num > QHEE_DSPS_SLOT_FLOOR + QHEE_DSPS_SLOT_KEEP) {
    Top = ((Num < QHEE_DSPS_QCSMMU_SMRS) ? Num : QHEE_DSPS_QCSMMU_SMRS) - 1U - QHEE_DSPS_SLOT_KEEP;   // 126 at EL2 (NUMSMRG 150)
    for (Other = QHEE_DSPS_SLOT_FLOOR; Other <= Top; Other++) {
      if ((Gr0[(0x800 / 4) + Other] & 0x80000000U) == 0) {
        Free++;
      }
    }
  }

  //
  // 2. Check every candidate against the valid SMRs and against the candidates before it.  Any
  // overlap
  //    refuses the whole step (decision 9), and so do too few slots (decision 8).
  //
  Need    = 0;
  Overlap = 0;
  Pairs   = 0;
  Listed  = 0;
  for (Index = 0; Index < Total; Index++) {
    if (!QheeRouteCand (Tab, TabNum, Index, &Smr, &S2cr, &Word0)) {
      continue;                             // not a candidate
    }

    Ent = (Listed < QHEE_DSPS_LISTED) ? (Out + 16 + QHEE_DSPS_ENTRY_WORDS * Listed) : NULL;
    Listed++;

    Other = QheeDspOverlap (Gr0, Num, Smr);
    if (Other != 0xFFFFFFFFU) {
      Overlap++;
      if (Ent != NULL) {
        Ent[0] = (Ent[0] & 0x00FFFFFFU) | (2U << 24);
        Ent[3] = 0x80000000U | Other;
      }

      continue;
    }

    EarlierNo = 0;
    for (Earlier = 0; Earlier < Index; Earlier++) {
      if (!QheeRouteCand (Tab, TabNum, Earlier, &EarlierSmr, &EarlierInfo, &EarlierWord0)) {
        continue;
      }

      if (QheeSmrCommon (Smr, EarlierSmr)) {
        Pairs++;
        if (Ent != NULL) {
          Ent[0] = (Ent[0] & 0x00FFFFFFU) | (2U << 24);
          Ent[3] = QHEE_DSPS_OVL_CAND | EarlierNo;
        }

        break;
      }

      EarlierNo++;
    }

    Need++;                                 // every candidate that overlaps no valid SMR needs a slot
  }

  Out[QHEE_DSPS_DT_REC + 5] = Overlap;
  Out[QHEE_DSPS_DT_REC + 6] = Pairs;
  Out[QHEE_DSPS_DT_REC + 7] = Free;
  Out[QHEE_DSPS_DT_REC + 8] = Top;
  Out[QHEE_DSPS_DT_REC + 9] = Need;
  if ((Overlap != 0) || (Pairs != 0)) {
    Out[4] = 0;
    Out[5] = Overlap + Pairs;
    Out[6] = 0;
    QheeDspsFinish (Gr0, Num, 9);           // refused, an overlap (nothing written)
    return;
  }

  if ((Need > Free) || (Top >= QHEE_DSPS_QCSMMU_SMRS)) {
    Out[4] = 0;
    Out[5] = Overlap;
    Out[6] = (Need > Free) ? (Need - Free) : 0;
    QheeDspsFinish (Gr0, Num, 8);           // refused: they do not fit in the slots (nothing written)
    return;
  }

  //
  // 3. The bank: 61 down to 57, unused (GR1 CBAR 0x00020000 at EL2) and named by no valid S2CR.
  //
  Page   = ((Idr1 & BIT31) != 0) ? 0x10000ULL : 0x1000ULL;
  Cb0    = QHEE_SMMU_GR0 + Page * (2ULL << ((Idr1 >> 28) & 7));
  Attr   = QheeDeviceAttrIndex ();
  MapGr1 = QheeTmpMap (QHEE_SMMU_GR0 + Page, Attr);
  if (MapGr1 == 0) {
    QheeDspsFinish (Gr0, Num, 5);
    return;
  }

  Bank = 0;
  for (Index = QHEE_DSPS_BANK_TOP; (Index >= QHEE_DSPS_BANK_LOW) && (Bank == 0); Index--) {
    if (Gr0[(Page / 4) + Index] != 0x00020000U) {   // GR1 CBAR: 0x00020000 is an unused bank at EL2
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

  if (Bank == 0) {
    if (MapGr1 == 2) {
      QheeTmpUnmapAll ();
    }

    QheeDspsFinish (Gr0, Num, 4);
    return;
  }

  if (Bank >= QHEE_DSPS_QCSMMU_CBS) {       // qcsmmu8250 limit (cannot happen with 61..57; checked anyway)
    if (MapGr1 == 2) {
      QheeTmpUnmapAll ();
    }

    Out[7] = Bank;
    QheeDspsFinish (Gr0, Num, 8);           // refused: bank >= 64 (nothing written)
    return;
  }

  Out[7] = Bank;
  MapCb  = QheeTmpMap (Cb0 + Page * Bank, Attr);
  if (MapCb == 0) {
    if (MapGr1 == 2) {
      QheeTmpUnmapAll ();
    }

    QheeDspsFinish (Gr0, Num, 5);
    return;
  }

  OldSctlr                                       = QheeRead32 (Cb0 + Page * Bank);   // put back if nothing ends up routed here
 #if (QHEE_EL2_DSP_STREAMS & QHEE_DSPS_FAULT_BANK)
  QheeDspsFaultBank (Gr0, Page, Cb0 + Page * Bank, Bank, Out);   // translating, fault-only bank (header)
 #else
  *(volatile UINT32 *)(UINTN)(Cb0 + Page * Bank) = 0x000000E0U;   // SCTLR: M 0, as UsbSid0.c's bank (UEFI's bank 4)
  Gr0[(Page / 4) + Bank]                         = 0x0001F000U;   // GR1 CBAR: S1 translate / S2 bypass, as UsbSid0.c's bank
  __asm__ volatile ("dsb sy" ::: "memory");
 #endif

  //
  // 4. The entries, in the same order, each into the highest invalid SMR slot from Top down to
  //    QHEE_DSPS_SLOT_FLOOR.
  //
  Listed   = 0;
  Restored = 0;
  Overlap  = 0;
  NoSlot   = 0;
  for (Index = 0; Index < Total; Index++) {
    if (!QheeRouteCand (Tab, TabNum, Index, &Smr, &S2cr, &Word0)) {
      continue;
    }

    Ent = (Listed < QHEE_DSPS_LISTED) ? (Out + 16 + QHEE_DSPS_ENTRY_WORDS * Listed) : NULL;
    Listed++;

    Other = QheeDspOverlap (Gr0, Num, Smr);
    if (Other != 0xFFFFFFFFU) {             // a second match would be a stream-match conflict (SMCFCFG)
      Overlap++;
      if (Ent != NULL) {
        Ent[0] = (Ent[0] & 0x00FFFFFFU) | (2U << 24);
        Ent[3] = 0x80000000U | Other;
      }

      continue;
    }

    Slot = 0xFFFFFFFFU;
    for (Other = Top + 1U; Other-- > QHEE_DSPS_SLOT_FLOOR; ) {
      if ((Gr0[(0x800 / 4) + Other] & 0x80000000U) == 0) {
        Slot = Other;
        break;
      }
    }

    if (Slot == 0xFFFFFFFFU) {
      NoSlot++;
      if (Ent != NULL) {
        Ent[0] = (Ent[0] & 0x00FFFFFFU) | (3U << 24);
        Ent[3] = 0xFFFFFFFFU;
      }

      continue;
    }

    Gr0[(0xC00 / 4) + Slot] = Bank;                                  // S2CR: TYPE translate, CBNDX bank
    __asm__ volatile ("dsb sy" ::: "memory");
    Gr0[(0x800 / 4) + Slot] = Smr;                                   // SMR last: QHEE's valid, ID, MASK
                                                                     // (or the DT entry's SID, mask)
    __asm__ volatile ("dsb sy\n isb" ::: "memory");

    if ((Gr0[(0x800 / 4) + Slot] & 0x80000000U) != 0) {
      Restored++;
      Hdr[11 + Slot / 64] |= 1ULL << (Slot % 64);                    // EBS record: an SMR Windows starts with
      Hdr[4]++;
    }

    if (Ent != NULL) {
      Ent[0] = (Ent[0] & 0x00FFFFFFU) | ((((Gr0[(0x800 / 4) + Slot] & 0x80000000U) != 0) ? 1U : 4U) << 24);
      Ent[3] = Slot;
      Ent[4] = Gr0[(0x800 / 4) + Slot];
      Ent[5] = Gr0[(0xC00 / 4) + Slot];
    }
  }

  QheeSmmuClean (OP8_REC_SMMUEBS_BASE, OP8_REC_SMMUEBS_BASE + 0x80ULL);   // 0xC0001B40..0xC0001BBF, as UsbSid0.c

  if (Restored == 0) {                      // nothing routed to the bank: leave it as found (unused, CBAR 0x00020000)
    Gr0[(Page / 4) + Bank]                         = 0x00020000U;
    *(volatile UINT32 *)(UINTN)(Cb0 + Page * Bank) = OldSctlr;
    __asm__ volatile ("dsb sy\n isb" ::: "memory");
  }

  Out[4]  = Restored;
  Out[5]  = Overlap;
  Out[6]  = NoSlot;
  Out[8]  = QheeRead32 (Cb0 + Page * Bank);                      // SCTLR
  Out[9]  = Gr0[(Page / 4) + Bank];                              // GR1 CBAR
  Out[10] = QheeRead32 (Cb0 + Page * Bank + 0x58);               // FSR
  if ((MapGr1 == 2) || (MapCb == 2)) {
    QheeTmpUnmapAll ();
  }

  QheeDspsFinish (Gr0, Num, (Restored != 0) ? 6 : 7);
}

 #endif

//
// The video firmware's route uses this file's SMMU helpers and the last six words of the 'DSPS'
// record. Compiled only with QHEE_EL2_VENUS_FW.
//
#include "VenusRoute.inc"

//
// The USB-C controller's and PCIe2's stream routes, in their own file; it uses
// this file's SMMU helpers. Compiled only with QHEE_EL2_HOST_STREAMS.
//
#include "HostRoutes.inc"
