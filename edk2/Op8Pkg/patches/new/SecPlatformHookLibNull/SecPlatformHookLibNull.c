/** @file
  SecPlatformHookLibNull: every SEC platform hook does nothing.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/SecPlatformHookLib.h>

VOID
EFIAPI
SecPlatformHookEntry (
  VOID
  )
{
}

VOID
EFIAPI
SecPlatformHookTrace (
  IN UINT64  Code
  )
{
}

VOID
EFIAPI
SecPlatformHookCacheMaintenance (
  VOID
  )
{
}

VOID
EFIAPI
SecPlatformHookExceptionVectors (
  VOID
  )
{
}

VOID
EFIAPI
SecPlatformHookMainEntry (
  VOID
  )
{
}

VOID
EFIAPI
SecPlatformHookCheckpoint (
  IN UINT32  Group,
  IN UINT32  Step
  )
{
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
}

VOID
EFIAPI
SecPlatformHookException (
  IN UINT32  Type,
  IN UINTN   LR
  )
{
}
