/* SPDX-License-Identifier: MIT */
#pragma once
#include <Uefi.h>

// Protocol prefixes match the Qualcomm UEFI headers used by WindowsTouch.c.
typedef struct CmdDb CmdDb;
struct CmdDb {
  UINT64 Revision;
  VOID *Query;
  EFI_STATUS (EFIAPI *QueryAddr)(CmdDb *, CONST CHAR8 *, UINT32 *);
  VOID *QueryPriority, *QueryPriorityResId, *QueryVersion, *QueryLen;
  EFI_STATUS (EFIAPI *QueryAuxData)(CmdDb *, CONST CHAR8 *, UINT8 *, UINT8 *, UINT32 *);
};
typedef struct {
  UINT64 Revision;
  VOID *Init;
  EFI_STATUS (EFIAPI *Valid)(UINT32, BOOLEAN *);
  VOID *NumCommands, *CreateInternal, *CreateExplicit;
  EFI_STATUS (EFIAPI *Create)(UINT32, CONST CHAR8 *, VOID **);
  VOID *Invalidate, *Callback, *Destroy, *Find, *ChurnAll;
  EFI_STATUS (EFIAPI *Churn)(VOID *, UINT32);
  VOID *Finish, *FinishSleep, *IssueSet, *InvalidateSleep, *InvalidateWake, *Read;
  EFI_STATUS (EFIAPI *Issue)(VOID *, UINT32, BOOLEAN, UINT32, UINT32, UINT32 *);
} Rpmh;
static EFI_GUID DbGuid = {0x1c34f691,0xd33d,0x4e14,{0xb8,0xf8,0x32,0xc6,0xc0,0x29,0xe9,0x5b}};
static EFI_GUID RpmGuid = {0xe1d0b573,0xf29f,0x495d,{0x93,0x52,0xca,0x0d,0xd4,0x2a,0x0a,0x74}};
