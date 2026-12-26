/** @file
  Op8SecHookLib, the part DXE users of ArmMmuLib link too: the progress word
  and the raw records (see Op8SecHookLib.inf for why this file stands alone).

  Moved here 2026-12-11 (開發記錄) from:
    SecPlatformHookTrace   Sec.c QheeTrace, MemoryInitPei.c QTRACE,
                           ArmMmuLibCore.c QMMUTRACE (the same three stores)
    SecPlatformHookRecord  the plain stores in MemoryInitPei.c
                           ValidateMemoryMap and in ArmMmuLibCore.c
                           ArmConfigureMmu / UpdateRegionMappingRecursive

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/SecPlatformHookLib.h>

#include "Op8SecHookInternal.h"

VOID
EFIAPI
SecPlatformHookTrace (
  IN UINT64  Code
  )
{
#if QHEE_PROBE_MARKS
  *(volatile UINT64 *)(UINTN)OP8_WORD_QTRACE = Code;
  __asm__ volatile ("dc civac, %0" :: "r" ((UINT64)(UINTN)OP8_WORD_QTRACE) : "memory");
  __asm__ volatile ("dsb sy" ::: "memory");
#else
  (void)Code;
#endif
}

VOID
EFIAPI
SecPlatformHookRecord (
  IN UINT32  Id,
  IN UINT64  Value0,
  IN UINT64  Value1,
  IN UINT64  Value2,
  IN UINT64  Value3
  )
{
  switch (Id) {
    case SEC_HOOK_RECORD_MEMMAP_SORTED:
      // MemoryInitPei.c ValidateMemoryMap, after the sort: count, pointer,
      // first address.
      *(volatile UINT64 *)(UINTN)(OP8_WORD_MEMINIT_DESC + 0x00) = Value0;
      *(volatile UINT64 *)(UINTN)(OP8_WORD_MEMINIT_DESC + 0x08) = Value1;
      *(volatile UINT64 *)(UINTN)(OP8_WORD_MEMINIT_DESC + 0x10) = Value2;
      break;

    case SEC_HOOK_RECORD_MEMMAP_PAIR:
      // MemoryInitPei.c ValidateMemoryMap, before the overlap check.
      *(volatile UINT64 *)(UINTN)(OP8_WORD_MEMINIT_REGION + 0x00) = Value0;
      *(volatile UINT64 *)(UINTN)(OP8_WORD_MEMINIT_REGION + 0x08) = Value1;
      *(volatile UINT64 *)(UINTN)(OP8_WORD_MEMINIT_REGION + 0x10) = Value2;
      *(volatile UINT64 *)(UINTN)(OP8_WORD_MEMINIT_REGION + 0x18) = Value3;
      break;

    case SEC_HOOK_RECORD_MEMMAP_INVALID:
      // MemoryInitPei.c ValidateMemoryMap, right before CpuDeadLoop.
      *(volatile UINT64 *)(UINTN)OP8_WORD_MEMINIT_FAIL = OP8_WORD_MEMINIT_FAIL_VALUE;
      break;

    case SEC_HOOK_RECORD_MMU_REGION:
      // ArmMmuLibCore.c ArmConfigureMmu, each MemoryTable entry.
      *(volatile UINT64 *)(UINTN)OP8_WORD_MMU_TABLE_BASE   = Value0;
      *(volatile UINT64 *)(UINTN)OP8_WORD_MMU_TABLE_LENGTH = Value1;
      break;

    case SEC_HOOK_RECORD_MMU_BLOCK:
      // ArmMmuLibCore.c UpdateRegionMappingRecursive, each block (SEC and DXE).
      *(volatile UINT64 *)(UINTN)(OP8_WORD_MMU_LEVEL + 0x00) = Value0;
      *(volatile UINT64 *)(UINTN)(OP8_WORD_MMU_LEVEL + 0x08) = Value1;
      *(volatile UINT64 *)(UINTN)(OP8_WORD_MMU_LEVEL + 0x10) = Value2;
      *(volatile UINT64 *)(UINTN)(OP8_WORD_MMU_LEVEL + 0x18) = Value3;
      break;

    default:
      break;
  }
}
