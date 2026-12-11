/** @file
  Qhe2.c: ACPI table 'QHE2' (installed at EL1 and at EL2 when the ACPI table
  protocol appears, filled at ExitBootServices at EL2).  The layout and its
  history are in the el2d/el2e comment in Gpu.c.

  Moved verbatim from Mu_Basecore MdeModulePkg/Core/Dxe/Dispatcher/Dispatcher.c
  (開發記錄, 重構計畫, 2026-12-11) with its
  comments, which follow unchanged (they still say "Dispatcher.c",
  "CoreDispatcher", "DxeMain.c" and "stays 0 here; build-desktop.py ... sets
  it in its staged copy" where they did).  What the move changed:
    - The QHE2 parts of Dispatcher.c's GPU block: the local ACPI table
      protocol and GUIDs, QheeQhe2Notify, QheeEl2PublishQhe2; plus
      QheeEl2Qhe2Register, the notify registration that was the tail of
      QheeEl2SmmuPrepare (see Smmu.c).
    - DxeCore internals became the UEFI services they stand for:
      CoreLocateProtocol / CoreCreateEvent / CoreRegisterProtocolNotify ->
      gBS, gDxeCoreST -> gST; AllocateZeroPool / FreePool now come from
      UefiMemoryAllocationLib (EfiBootServicesData, as DxeCore's).
    - QheeEl2PublishQhe2 is called last from Op8El2Dxe.c's EbsLast callback,
      as it was last in QheeEl2SmmuHandoff.  The copy source uses
      OP8_QHE2_APPS_BASE (same value).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/Op8Lib.h>
#include <Op8Records.h>
#include "Op8El2Internal.h"
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>

typedef struct {
  EFI_STATUS  (EFIAPI *InstallAcpiTable)(VOID *This, VOID *Table, UINTN Size, UINTN *Key);
  EFI_STATUS  (EFIAPI *UninstallAcpiTable)(VOID *This, UINTN Key);
} QHEE_ACPI_TABLE_PROTOCOL;

STATIC EFI_GUID  mQheeAcpiTableProtocolGuid = {
  0xffe06bdd, 0x6107, 0x46a6, { 0x7b, 0xb2, 0x5a, 0x9c, 0x7e, 0xc5, 0x27, 0x5c }
};
STATIC EFI_GUID  mQheeAcpi20TableGuid = {
  0x8868e871, 0xe4f1, 0x11d3, { 0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81 }
};
STATIC VOID     *mQheeAcpiRegistration = NULL;
STATIC BOOLEAN  mQheeQhe2Installed     = FALSE;

STATIC
VOID
EFIAPI
QheeQhe2Notify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  QHEE_ACPI_TABLE_PROTOCOL  *Acpi;
  UINT8                     *Table;
  UINT8                     Sum;
  UINTN                     Index;
  UINTN                     Key;

  if (mQheeQhe2Installed) {
    return;
  }

  Acpi = NULL;
  if (EFI_ERROR (gBS->LocateProtocol (&mQheeAcpiTableProtocolGuid, mQheeAcpiRegistration, (VOID **)&Acpi)) || (Acpi == NULL)) {
    return;
  }

  Table = AllocateZeroPool (QHEE_QHE2_LENGTH);
  if (Table == NULL) {
    return;
  }

  *(UINT32 *)(Table + 0)  = SIGNATURE_32 ('Q', 'H', 'E', '2');
  *(UINT32 *)(Table + 4)  = QHEE_QHE2_LENGTH;
  Table[8]                = 1;
  CopyMem (Table + 10, "OP8MU ", 6);
  CopyMem (Table + 16, "QHEEEL2D", 8);
  *(UINT32 *)(Table + 24) = 1;
  *(UINT32 *)(Table + 28) = SIGNATURE_32 ('Q', 'H', 'E', 'E');
  {
    UINT64  Cel;

    //
    // Classification build (RAM only): record the EL the firmware was running at
    // when it published QHE2.  0x8 = EL2 (takeover worked), 0x4 = EL1 (the
    // handoff was refused and the firmware stayed at EL1).  A boot that never
    // reaches ExitBootServices publishes nothing at all, which is what
    // distinguishes "SEC refused" from "the image died earlier and the phone
    // fell back to the installed system".
    //
    __asm__ volatile ("mrs %0, currentel" : "=r" (Cel));
    *(UINT32 *)(Table + 32) = (UINT32)Cel;
  }
  Sum                     = 0;
  for (Index = 0; Index < QHEE_QHE2_LENGTH; Index++) {
    Sum = (UINT8)(Sum + Table[Index]);
  }

  Table[9] = (UINT8)(0 - Sum);
  Key      = 0;
  if (!EFI_ERROR (Acpi->InstallAcpiTable (Acpi, Table, QHEE_QHE2_LENGTH, &Key))) {
    mQheeQhe2Installed = TRUE;
  }

  FreePool (Table);
}

//
// : the "PublishQhe2:" tail of QheeEl2SmmuPrepare (Smmu.c), which ran at EL1
// and at EL2 when CoreDispatcher started ("Classification build: still install QHE2 so
// the boot can be classified"); Op8El2DxeEntryPoint calls it right after
// QheeEl2SmmuPrepare.  CoreCreateEvent / CoreRegisterProtocolNotify are the gBS calls.
//
VOID
QheeEl2Qhe2Register (
  VOID
  )
{
  EFI_EVENT  Event;

  if (!EFI_ERROR (gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, QheeQhe2Notify, NULL, &Event))) {
    gBS->RegisterProtocolNotify (&mQheeAcpiTableProtocolGuid, Event, &mQheeAcpiRegistration);
  }
}

VOID
QheeEl2PublishQhe2 (
  VOID
  )
{
  UINT8            *Rsdp;
  UINT8            *Xsdt;
  UINT8            *Table;
  volatile UINT32  *Apps;
  UINT32           *Body;
  UINT32           Length;
  UINTN            Index;
  UINTN            Entry;
  UINT8            Sum;

  Table = NULL;
  for (Index = 0; (Index < gST->NumberOfTableEntries) && (Table == NULL); Index++) {
    if (!CompareGuid (&gST->ConfigurationTable[Index].VendorGuid, &mQheeAcpi20TableGuid)) {
      continue;
    }

    Rsdp = (UINT8 *)gST->ConfigurationTable[Index].VendorTable;
    if ((Rsdp == NULL) || (Rsdp[15] < 2)) {
      continue;
    }

    Xsdt = (UINT8 *)(UINTN)ReadUnaligned64 ((UINT64 *)(Rsdp + 24));
    if ((Xsdt == NULL) || (ReadUnaligned32 ((UINT32 *)Xsdt) != SIGNATURE_32 ('X', 'S', 'D', 'T'))) {
      continue;
    }

    Length = ReadUnaligned32 ((UINT32 *)(Xsdt + 4));
    for (Entry = 36; Entry + 8 <= Length; Entry += 8) {
      UINT8  *Candidate;

      Candidate = (UINT8 *)(UINTN)ReadUnaligned64 ((UINT64 *)(Xsdt + Entry));
      if ((Candidate != NULL) &&
          (ReadUnaligned32 ((UINT32 *)Candidate) == SIGNATURE_32 ('Q', 'H', 'E', '2')) &&
          (ReadUnaligned32 ((UINT32 *)(Candidate + 4)) == QHEE_QHE2_LENGTH))
      {
        Table = Candidate;
        break;
      }
    }
  }

  if (Table == NULL) {
    return;
  }

  Body = (UINT32 *)(Table + 36);
  for (Index = 0; Index < QHEE_GPU_REC_WORDS; Index++) {
    WriteUnaligned32 (Body + Index, mQheeGpuRec[Index]);
  }

  Apps = (volatile UINT32 *)(UINTN)OP8_QHE2_APPS_BASE;
  for (Index = 0; Index < QHEE_APPS_REC_WORDS; Index++) {
    WriteUnaligned32 (Body + QHEE_GPU_REC_WORDS + Index, Apps[Index]);
  }

  Table[9] = 0;
  Sum      = 0;
  for (Index = 0; Index < QHEE_QHE2_LENGTH; Index++) {
    Sum = (UINT8)(Sum + Table[Index]);
  }

  Table[9] = (UINT8)(0 - Sum);
  QheeSmmuClean ((UINT64)(UINTN)Table & ~63ULL, (UINT64)(UINTN)Table + QHEE_QHE2_LENGTH + 64);
}
