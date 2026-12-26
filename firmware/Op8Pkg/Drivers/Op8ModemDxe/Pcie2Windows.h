/* SPDX-License-Identifier: MIT */
// Pcie2Windows.h -- the modem's PCIe link and the tables that show it to Windows.
#pragma once
#include <Uefi.h>

extern UINT32 modemState[32]; // the record, ACPI table O2MD

VOID StopPcie2Link(VOID);
EFI_STATUS StartPcie2Link(EFI_BOOT_SERVICES *bs, UINT32 *r, BOOLEAN hold);
EFI_STATUS ProbePcie2(EFI_BOOT_SERVICES *bs, UINT32 *r);
EFI_STATUS InstallModemRoot(EFI_BOOT_SERVICES *bs, EFI_SYSTEM_TABLE *st);
VOID PublishModemHandoff(EFI_BOOT_SERVICES *bs);
