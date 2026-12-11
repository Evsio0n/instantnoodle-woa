/** @file
  MemWipe.c: the RAM wipe that goes with SIP SCM 6/8 (重構計畫,
  step 6; 開發記錄, 2026-12-11).

  Why.  SCM 6/8 (MemProtect.c) turns on TZ's PSCI MEM_PROTECT, which stock
  Hyper-V (hvaa64) needs (開發記錄).  MEM_PROTECT is a
  promise to the OS: once it called MEM_PROTECT(1), TZ keeps PMIC 0x6009
  bit 7 set until a clean PSCI SYSTEM_RESET / SYSTEM_OFF, and if a boot finds
  the bit still set, the last OS did not end cleanly and its memory may
  still be in DRAM; the firmware must clear that memory before anything else
  can read it.  SCM 6/8 reports the bit in x1 (TZ analysis, 12-11).  This is
  the edk2 TCG MOR pattern (SecurityPkg Tcg/MemoryOverwriteControl/TcgMor.c:
  DXE only reads and confirms the request, the platform does the clearing):
  the request is x1 == 1, the clearing is this file.  So the handshake
  (QHEE_EL2_MEMPROTECT_SCM) always includes this check; enabling
  MEM_PROTECT without honouring it would break the promise.
  QHEE_EL2_MEMWIPE_FORCE (test only) wipes whatever x1 says, to measure the
  wipe itself.

  When.  Op8El2Dxe.c calls it from its DriverDone callback when
  RamManagerDxe returns, right after SCM 6/8, at EL2 only, once.
  RamManagerDxe adds the rest of DRAM (outside the DXE heap region of
  MemoryMapLib.c) to the memory map, so this is the first moment all free
  RAM is EfiConventionalMemory.  Not covered: pages DXE allocated before this
  point (APRIORI drivers' data, from the DXE heap region); the plan's phase 2
  (an Op8SecLib wipe of the PHIT free range before DxeCore loads) is for that.

  What.  Every EfiConventionalMemory descriptor of GetMemoryMap, zeroed with
  Op8ZeroRange (DC ZVA when the MMU and caches are on, STP otherwise).  Free
  memory has no owner, and DxeCore gives a page out zeroed or not as it
  likes, so zeroing it changes nothing for a correct driver.  Never anything
  else: BS/RT code and data, ACPI, reserved, MMIO stay as they are.  The whole
  walk runs at TPL_NOTIFY: no event notification can allocate or free pages
  while the map is in use (timer interrupts still run; their handlers do not
  allocate).  Before zeroing a 2 MiB chunk its first page is translated with
  AT S1E2W: if that does not give Normal memory (unmapped, or Device, where
  DC ZVA faults) the chunk is left and counted ([27..28]) instead of taking
  an abort with no watchdog armed yet.

  Safety exclusions (Op8Records.h, sorted by base): parts of a free
  descriptor that overlap one are skipped and counted ([15..17]).  None of
  them is EfiConventionalMemory today, so the count should be 0; the list is
  there for the day the memory map or RamManagerDxe changes:
    OP8_HYP             QHEE's own memory
    OP8_TZ_PIL          TZ apps and PIL carve-outs (with the EL2 PIL NVS tail)
    OP8_FB              "Display Reserved": the boot framebuffer the display
                        engine is still scanning out
    OP8_FW_REGION       FV, ABOOT FV, the UEFI FD (running code), SEC heap,
                        MMU page tables, UEFI stack, log buffer, info block
    OP8_RAMBOOT_KERNEL  where ABL put the RAM boot image's kernel
    OP8_QHEE_HANDOFF    the QHEE MP blob, DTB and payload progress page: the
                        SEC handoff result words read after the fact
    OP8_TRACE           the EL2 trace area: every after-the-fact record,
                        'MPSC' and this 'WIPE' included
    OP8_RAMESP          the compressed RAM ESP (EspCodec.c expands it in BDS;
                        zeroing it would stop the RAM boot)

  Cache clean (, 2026-12-11).  DC ZVA and STP write the zeros
  into the data cache, not into DRAM.  While the 7 GiB stream through a few
  MiB of cache most lines are evicted (written back) on the way, but the
  last ones zeroed can still be dirty in L1/L2/L3 when the wipe returns.
  The point of the wipe is that the old contents are gone from DRAM even if
  the system resets right after it (watchdog bite, PMIC reset, 900E read):
  a reset drops dirty lines, and DRAM would still hold the old data there.
  So after the last Op8ZeroRange every zeroed chunk is cleaned to the point
  of coherency with CacheMaintenanceLib WriteBackDataCacheRange (DC CVAC
  per line, DSB per chunk).  Not WriteBackDataCache(): in this tree's
  ArmCacheMaintenanceLib the whole-cache (set/way) operations are
  ASSERT (FALSE) stubs (edk2 dropped set/way maintenance on ARM; it is not
  guaranteed to reach system caches), so it would compile to nothing in
  RELEASE.  The clean walks exactly the chunks the zeroing pass zeroed
  (same exclusions, same Normal-memory check); its ticks and bytes go to
  'WIPE' [32..35].

  Observability.  'WIPE' record at OP8_REC_WIPE_BASE (layout in
  Op8Records.h): decision, SCM x0/x1, descriptors, bytes zeroed / skipped /
  left, CNTPCT ticks and CNTFRQ, and one 4 KiB page per 64 MiB of zeroed
  memory sampled before and after (non-zero pages counted), the cache
  clean's ticks and bytes.  Written and cleaned like the other records, so
  a watchdog bite / 900E read finds it.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/Op8Lib.h>
#include <Op8Records.h>
#include "Op8El2Internal.h"

#if QHEE_EL2_MEMPROTECT_SCM

#define WIPE_REC            OP8_REC_WIPE_BASE
#define WIPE_WORDS          (OP8_REC_WIPE_SIZE / 4)
#define WIPE_SAMPLE_STRIDE  SIZE_64MB
#define WIPE_SAMPLE_MAX     256U              // 16 GiB of free RAM at one page per 64 MiB
#define WIPE_CHUNK          SIZE_2MB

//
// The three walks over the free memory (Op8WipeWalk / Op8WipePiece).
//
#define WIPE_PASS_SAMPLE  0U                  // count, pick the sample pages
#define WIPE_PASS_ZERO    1U                  // Op8ZeroRange
#define WIPE_PASS_CLEAN   2U                  // : WriteBackDataCacheRange of what pass ZERO zeroed

typedef struct {
  UINT64    Base;
  UINT64    End;
} OP8_WIPE_RANGE;

//
// Sorted by Base (checked at run time: an unsorted list stops the wipe).
//
STATIC CONST OP8_WIPE_RANGE  mOp8WipeKeep[] = {
  { OP8_HYP_BASE,            OP8_HYP_BASE            + OP8_HYP_SIZE            },
  { OP8_TZ_PIL_BASE,         OP8_TZ_PIL_BASE         + OP8_TZ_PIL_SIZE         },
  { OP8_FB_BASE,             OP8_FB_BASE             + OP8_FB_SIZE             },
  { OP8_FW_REGION_BASE,      OP8_FW_REGION_BASE      + OP8_FW_REGION_SIZE      },
  { OP8_RAMBOOT_KERNEL_BASE, OP8_RAMBOOT_KERNEL_BASE + OP8_RAMBOOT_KERNEL_SIZE },
  { OP8_QHEE_HANDOFF_BASE,   OP8_QHEE_HANDOFF_BASE   + OP8_QHEE_HANDOFF_SIZE   },
  { OP8_TRACE_BASE,          OP8_TRACE_BASE          + OP8_TRACE_SIZE          },
  { OP8_RAMESP_BASE,         OP8_RAMESP_BASE         + OP8_RAMESP_SIZE         },
};

typedef struct {
  UINT64    Conventional;     // bytes in EfiConventionalMemory descriptors
  UINT32    ConvDescs;
  UINT64    Zeroed;
  UINT64    Skipped;          // inside mOp8WipeKeep
  UINT32    SkippedPieces;
  UINT64    Unmapped;         // 2 MiB chunks whose first page is not Normal memory
  UINT64    Offset;           // bytes of wipe pieces walked so far (sample spacing)
  UINT32    Samples;
  UINT64    ZvaBlock;
  UINT64    Cleaned;          // bytes written back by pass CLEAN (should equal Zeroed)
} OP8_WIPE_STATS;

STATIC UINT64  mOp8WipeSample[WIPE_SAMPLE_MAX];

STATIC
UINT64
Op8WipeCntpct (
  VOID
  )
{
  UINT64  Value;

  __asm__ volatile ("isb\n mrs %0, cntpct_el0" : "=r" (Value) :: "memory");
  return Value;
}

STATIC
UINT64
Op8WipeCntfrq (
  VOID
  )
{
  UINT64  Value;

  __asm__ volatile ("mrs %0, cntfrq_el0" : "=r" (Value));
  return Value;
}

/**
  TRUE when the EL2 stage-1 translation of Address is writable Normal memory
  (AT S1E2W: PAR_EL1.F clear, PAR_EL1.ATTR not a Device type).
**/
STATIC
BOOLEAN
Op8WipeIsNormal (
  IN UINT64  Address
  )
{
  UINT64  Par;

  __asm__ volatile ("at s1e2w, %1\n isb\n mrs %0, par_el1" : "=r" (Par) : "r" (Address) : "memory");
  if ((Par & BIT0) != 0) {
    return FALSE;                                     // translation fault
  }

  return (BOOLEAN)(((Par >> 60) & 0xF) != 0);         // ATTR[7:4] == 0: Device memory
}

STATIC
BOOLEAN
Op8WipePageNonZero (
  IN UINT64  Address
  )
{
  volatile UINT64  *Word;
  UINTN            Index;

  Word = (volatile UINT64 *)(UINTN)Address;
  for (Index = 0; Index < SIZE_4KB / sizeof (UINT64); Index++) {
    if (Word[Index] != 0) {
      return TRUE;
    }
  }

  return FALSE;
}

/**
  One piece of free memory outside the exclusions: pass SAMPLE collects
  the sample pages (one per WIPE_SAMPLE_STRIDE of all pieces together),
  pass ZERO zeroes it one 2 MiB chunk at a time, pass CLEAN writes the same
  chunks back from the data cache to DRAM (the chunks pass ZERO zeroed: the
  same Normal-memory check decides).
**/
STATIC
VOID
Op8WipePiece (
  IN     UINT64          Base,
  IN     UINT64          End,
  IN     UINT32          Pass,
  IN OUT OP8_WIPE_STATS  *Stats
  )
{
  UINT64  Next;
  UINT64  Chunk;
  UINT64  Block;

  if (Pass == WIPE_PASS_SAMPLE) {
    Next = Base + ((WIPE_SAMPLE_STRIDE - (Stats->Offset % WIPE_SAMPLE_STRIDE)) % WIPE_SAMPLE_STRIDE);
    while ((Next + SIZE_4KB <= End) && (Stats->Samples < WIPE_SAMPLE_MAX)) {
      if (Op8WipeIsNormal (Next)) {
        mOp8WipeSample[Stats->Samples++] = Next;
      }

      Next += WIPE_SAMPLE_STRIDE;
    }

    Stats->Offset += End - Base;
    return;
  }

  while (Base < End) {
    Chunk = (Base + WIPE_CHUNK) & ~((UINT64)WIPE_CHUNK - 1);
    if (Chunk > End) {
      Chunk = End;
    }

    if (!Op8WipeIsNormal (Base)) {
      if (Pass == WIPE_PASS_ZERO) {
        Stats->Unmapped += Chunk - Base;
      }
    } else if (Pass == WIPE_PASS_ZERO) {
      Block = Op8ZeroRange (Base, Chunk - Base);
      if (Block > Stats->ZvaBlock) {
        Stats->ZvaBlock = Block;
      }

      Stats->Zeroed += Chunk - Base;
    } else {
      WriteBackDataCacheRange ((VOID *)(UINTN)Base, (UINTN)(Chunk - Base));
      Stats->Cleaned += Chunk - Base;
    }

    Base = Chunk;
  }
}

/**
  Walks every EfiConventionalMemory descriptor minus mOp8WipeKeep.
**/
STATIC
VOID
Op8WipeWalk (
  IN     UINT8           *Map,
  IN     UINTN           MapSize,
  IN     UINTN           DescSize,
  IN     UINT32          Pass,
  IN OUT OP8_WIPE_STATS  *Stats
  )
{
  EFI_MEMORY_DESCRIPTOR  *Desc;
  UINTN                  Pos;
  UINTN                  Keep;
  UINT64                 Base;
  UINT64                 End;
  UINT64                 Lo;
  UINT64                 Hi;

  for (Pos = 0; Pos + DescSize <= MapSize; Pos += DescSize) {
    Desc = (EFI_MEMORY_DESCRIPTOR *)(Map + Pos);
    if ((Desc->Type != EfiConventionalMemory) || (Desc->NumberOfPages == 0)) {
      continue;
    }

    Base = Desc->PhysicalStart;
    End  = Base + EFI_PAGES_TO_SIZE (Desc->NumberOfPages);
    if (Pass == WIPE_PASS_SAMPLE) {
      Stats->ConvDescs++;
      Stats->Conventional += End - Base;
    }

    for (Keep = 0; (Keep < ARRAY_SIZE (mOp8WipeKeep)) && (Base < End); Keep++) {
      if (mOp8WipeKeep[Keep].End <= Base) {
        continue;
      }

      if (mOp8WipeKeep[Keep].Base >= End) {
        break;
      }

      if (Base < mOp8WipeKeep[Keep].Base) {
        Op8WipePiece (Base, mOp8WipeKeep[Keep].Base, Pass, Stats);
      }

      Lo = (Base > mOp8WipeKeep[Keep].Base) ? Base : mOp8WipeKeep[Keep].Base;
      Hi = (End < mOp8WipeKeep[Keep].End) ? End : mOp8WipeKeep[Keep].End;
      if (Pass == WIPE_PASS_SAMPLE) {
        Stats->Skipped += Hi - Lo;
        Stats->SkippedPieces++;
      }

      Base = Hi;
    }

    if (Base < End) {
      Op8WipePiece (Base, End, Pass, Stats);
    }
  }
}

STATIC
VOID
Op8WipePut64 (
  IN UINT32  Index,
  IN UINT64  Value
  )
{
  volatile UINT32  *Rec;

  Rec            = (volatile UINT32 *)(UINTN)WIPE_REC;
  Rec[Index]     = (UINT32)Value;
  Rec[Index + 1] = (UINT32)(Value >> 32);
  Op8RecordClean (WIPE_REC + 4ULL * Index, 8);
}

VOID
Op8El2MemWipe (
  IN UINT64  ScmX0,
  IN UINT64  ScmX1,
  IN UINT32  ScmResumes
  )
{
  EFI_TPL         OldTpl;
  EFI_STATUS      Status;
  UINT8           *Map;
  UINTN           MapSize;
  UINTN           MapKey;
  UINTN           DescSize;
  UINT32          DescVersion;
  UINTN           Attempt;
  UINTN           Index;
  UINT32          Decision;
  UINT32          Before;
  UINT32          After;
  UINT32          FirstLeft;
  UINT64          Entry;
  UINT64          Start;
  UINT64          Stop;
  OP8_WIPE_STATS  Stats;

  Entry = Op8WipeCntpct ();
  Op8RecordStart (WIPE_REC, WIPE_WORDS, OP8_REC_WIPE_TAG);

  if (ScmX1 == 1) {
    Decision = 1;                       // SCM 6/8: PMIC bit already set, the last OS did not end cleanly
  } else if (QHEE_EL2_MEMWIPE_FORCE) {
    Decision = 2;                       // test: wipe anyway
  } else {
    Decision = 0;
  }

  Op8RecordPut (WIPE_REC, 1, Decision);
  Op8WipePut64 (3, ScmX0);
  Op8WipePut64 (5, ScmX1);
  Op8RecordPut (WIPE_REC, 7, ScmResumes);
  Op8RecordPut (WIPE_REC, 30, (UINT32)Entry);
  if (Decision == 0) {
    Op8RecordPut (WIPE_REC, 2, 0);
    Op8RecordDone (WIPE_REC, WIPE_WORDS, 31);
    return;
  }

  Op8RecordPut (WIPE_REC, 2, 1);
  Op8RecordPut (WIPE_REC, 20, (UINT32)Op8WipeCntfrq ());

  for (Index = 1; Index < ARRAY_SIZE (mOp8WipeKeep); Index++) {
    if (mOp8WipeKeep[Index].Base < mOp8WipeKeep[Index - 1].End) {
      Op8RecordPut (WIPE_REC, 2, 0xE0000002U);
      Op8RecordDone (WIPE_REC, WIPE_WORDS, 31);
      return;
    }
  }

  //
  // TPL_NOTIFY from here to the end: the map stays true while it is walked.
  // AllocatePool / GetMemoryMap / FreePool are allowed at TPL_NOTIFY.
  //
  OldTpl      = gBS->RaiseTPL (TPL_NOTIFY);
  Map         = NULL;
  MapSize     = 0;
  DescSize    = 0;
  DescVersion = 0;
  Status      = gBS->GetMemoryMap (&MapSize, NULL, &MapKey, &DescSize, &DescVersion);
  for (Attempt = 0; (Attempt < 4) && (Status == EFI_BUFFER_TOO_SMALL); Attempt++) {
    if (DescSize < sizeof (EFI_MEMORY_DESCRIPTOR)) {
      break;
    }

    if (Map != NULL) {
      gBS->FreePool (Map);
      Map = NULL;
    }

    MapSize += 16 * DescSize;           // room for the pool page the buffer itself may take
    Status   = gBS->AllocatePool (EfiBootServicesData, MapSize, (VOID **)&Map);
    if (EFI_ERROR (Status)) {
      Map = NULL;
      break;
    }

    Status = gBS->GetMemoryMap (&MapSize, (EFI_MEMORY_DESCRIPTOR *)Map, &MapKey, &DescSize, &DescVersion);
  }

  Op8RecordPut (WIPE_REC, 8, (UINT32)(Status & 0x7FFFFFFFU) | (EFI_ERROR (Status) ? 0x80000000U : 0));
  if (EFI_ERROR (Status) || (Map == NULL) || (DescSize < sizeof (EFI_MEMORY_DESCRIPTOR))) {
    Op8RecordPut (WIPE_REC, 2, ((Map != NULL) && (DescSize < sizeof (EFI_MEMORY_DESCRIPTOR))) ? 0xE0000003U : 0xE0000001U);
    if (Map != NULL) {
      gBS->FreePool (Map);
    }

    gBS->RestoreTPL (OldTpl);
    Op8RecordDone (WIPE_REC, WIPE_WORDS, 31);
    return;
  }

  Op8RecordPut (WIPE_REC, 9, (UINT32)(MapSize / DescSize));
  Op8RecordPut (WIPE_REC, 2, 2);

  //
  // Pass 1: count, and pick the sample pages; read them before the wipe.
  //
  Stats.Conventional  = 0;
  Stats.ConvDescs     = 0;
  Stats.Zeroed        = 0;
  Stats.Skipped       = 0;
  Stats.SkippedPieces = 0;
  Stats.Unmapped      = 0;
  Stats.Offset        = 0;
  Stats.Samples       = 0;
  Stats.ZvaBlock      = 0;
  Stats.Cleaned       = 0;
  Op8WipeWalk (Map, MapSize, DescSize, WIPE_PASS_SAMPLE, &Stats);
  Before = 0;
  for (Index = 0; Index < Stats.Samples; Index++) {
    Before += Op8WipePageNonZero (mOp8WipeSample[Index]) ? 1 : 0;
  }

  Op8RecordPut (WIPE_REC, 10, Stats.ConvDescs);
  Op8WipePut64 (11, Stats.Conventional);
  Op8WipePut64 (15, Stats.Skipped);
  Op8RecordPut (WIPE_REC, 17, Stats.SkippedPieces);
  Op8RecordPut (WIPE_REC, 21, Stats.Samples);
  Op8RecordPut (WIPE_REC, 22, Before);
  Op8RecordPut (WIPE_REC, 2, 3);

  //
  // Pass 2: zero.
  //
  Op8RecordPut (WIPE_REC, 2, 4);
  Start = Op8WipeCntpct ();
  Op8WipeWalk (Map, MapSize, DescSize, WIPE_PASS_ZERO, &Stats);
  Stop = Op8WipeCntpct ();
  Op8WipePut64 (13, Stats.Zeroed);
  Op8WipePut64 (18, Stop - Start);
  Op8RecordPut (WIPE_REC, 24, (UINT32)Stats.ZvaBlock);
  Op8WipePut64 (27, Stats.Unmapped);
  Op8RecordPut (WIPE_REC, 2, 5);

  //
  // Pass 3 (): write the zeros back to DRAM.  The last lines
  // zeroed can still be dirty in the data cache; a reset right after this
  // (bite, PMIC reset) would drop them and leave the old contents in DRAM.
  // CacheMaintenanceLib by VA (DC CVAC to the point of coherency) over the
  // same chunks; WriteBackDataCache() is an ASSERT (FALSE) stub on ARM in
  // this tree (no set/way), see the file header.  Progress stays 5 until it
  // is done; [32..33] ticks, [34..35] bytes (should equal [13..14]).
  //
  Start = Op8WipeCntpct ();
  Op8WipeWalk (Map, MapSize, DescSize, WIPE_PASS_CLEAN, &Stats);
  Stop = Op8WipeCntpct ();
  Op8WipePut64 (32, Stop - Start);
  Op8WipePut64 (34, Stats.Cleaned);

  //
  // The same sample pages after the wipe.
  //
  After     = 0;
  FirstLeft = OP8_REC_UNWRITTEN;
  for (Index = 0; Index < Stats.Samples; Index++) {
    if (Op8WipePageNonZero (mOp8WipeSample[Index])) {
      if (After == 0) {
        FirstLeft = (UINT32)(mOp8WipeSample[Index] >> 12);
      }

      After++;
    }
  }

  gBS->FreePool (Map);
  gBS->RestoreTPL (OldTpl);

  Op8RecordPut (WIPE_REC, 23, After);
  Op8RecordPut (WIPE_REC, 29, FirstLeft);
  Op8WipePut64 (25, Op8WipeCntpct () - Entry);
  Op8RecordPut (WIPE_REC, 2, 6);
  Op8RecordDone (WIPE_REC, WIPE_WORDS, 31);
}

#endif
