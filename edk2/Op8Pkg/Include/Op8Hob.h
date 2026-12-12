/** @file
  Op8Hob.h: GUID HOB for SEC -> DXE data (重構計畫, 2026-12-11).

  Defined only: nothing builds or reads this HOB yet.  The plan's Op8SecLib
  constructor (step 7, RAM wipe phase 2) will build it before DxeCore loads;
  Op8El2Dxe will read it with GetFirstGuidHob (&gOp8HobGuid).  The HOB only
  carries data between SEC and DXE; after-the-fact records stay at the fixed
  addresses in Op8Records.h (a 900E read has no HOB list to look in).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef OP8_HOB_H_
#define OP8_HOB_H_

#define OP8_HOB_GUID \
  { 0xb1ad78b6, 0x6154, 0x47b2, { 0xb9, 0x93, 0x48, 0x21, 0x0b, 0x5d, 0x00, 0xf6 } }

#define OP8_HOB_SIGNATURE  0x4838504FU      // SIGNATURE_32 ('O', 'P', '8', 'H')
#define OP8_HOB_REVISION   1U

//
// Flags.
//
#define OP8_HOB_FLAG_EL2_TAKEN       0x00000001U   // SEC handed off to EL2 (second pass ran at EL2)
#define OP8_HOB_FLAG_SCM68_CALLED    0x00000002U   // SIP SCM 6/8 was called in SEC
#define OP8_HOB_FLAG_EARLY_WIPE      0x00000004U   // SEC wiped the PHIT free range
#define OP8_HOB_FLAG_EARLY_WIPE_FAIL 0x00000008U   // SEC wipe was asked for and did not complete

typedef struct {
  UINT32    Signature;            // OP8_HOB_SIGNATURE
  UINT32    Revision;             // OP8_HOB_REVISION
  UINT32    Size;                 // sizeof (OP8_HOB_DATA)
  UINT32    Flags;                // OP8_HOB_FLAG_*
  UINT64    SecEntryEl;           // CurrentEL at the first SEC entry
  UINT64    HandoffResult;        // QheeEl2Handoff result (x0 of the trigger, or the stage)
  UINT64    Scm68[4];             // SIP SCM 6/8 x0..x3 as returned in SEC
  UINT64    WipeBase;             // early wipe range (PHIT free memory)
  UINT64    WipeBytes;            // bytes zeroed in SEC
  UINT64    WipeTicks;            // CNTPCT ticks the SEC wipe took
  UINT64    Reserved[4];
} OP8_HOB_DATA;

extern EFI_GUID  gOp8HobGuid;

#endif // OP8_HOB_H_
