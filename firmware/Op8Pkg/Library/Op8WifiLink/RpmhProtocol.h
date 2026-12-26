/* SPDX-License-Identifier: MIT */
// RpmhProtocol.h -- the parts of the firmware's CmdDb and Rpmh protocols that RadioSupply.c calls.
#pragma once
#include <Uefi.h>

typedef struct CmdDb CmdDb;

struct CmdDb {
  UINT64 revision;
  VOID *query;
  EFI_STATUS(EFIAPI *address)(CmdDb *, CONST CHAR8 *, UINT32 *);
};

typedef struct {
  UINT64 revision;
  VOID *init;
  EFI_STATUS(EFIAPI *valid)(UINT32, BOOLEAN *);
  VOID *numCommands, *createInternal, *createExplicit;
  EFI_STATUS(EFIAPI *create)(UINT32, CONST CHAR8 *, VOID **);
  VOID *invalidate, *callback, *destroy, *find, *churnAll;
  EFI_STATUS(EFIAPI *churn)(VOID *, UINT32);
  VOID *finish, *finishSleep, *issueSet, *invalidateSleep, *invalidateWake, *read;
  EFI_STATUS(EFIAPI *issue)(VOID *, UINT32, BOOLEAN, UINT32, UINT32, UINT32 *);
} Rpmh;
