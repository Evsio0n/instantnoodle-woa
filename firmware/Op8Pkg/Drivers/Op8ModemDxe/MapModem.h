/* SPDX-License-Identifier: MIT */
// MapModem.h -- PCIe2's register ranges in DXE's memory map.
#pragma once
#include <Uefi.h>

VOID FindModemDxe(EFI_SYSTEM_TABLE *st);
EFI_STATUS MapModemApertures(UINT64 out[12]);
BOOLEAN ModemPageMapped(UINTN page);
