/* SPDX-License-Identifier: MIT */
// Pcie0Hold.h -- PCIe0 and the Wi-Fi chip for Windows; called by the board's boot manager.
#pragma once
#include <Uefi.h>

VOID Op8Pcie0Publish(UINT64 marker);
EFI_STATUS Op8HoldPcie0ForWindows(EFI_BOOT_SERVICES *services, EFI_SYSTEM_TABLE *st);
