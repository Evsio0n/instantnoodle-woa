/* SPDX-License-Identifier: MIT */
// ModemReset.h -- warm reset of the modem.
#pragma once
#include <Uefi.h>

EFI_STATUS ResetBoardModem(EFI_BOOT_SERVICES *services);
