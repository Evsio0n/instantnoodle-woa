/* SPDX-License-Identifier: MIT */
// RadioSupply.h -- supply votes of the two PCIe links; OpenRadioVotes comes first.
#pragma once
#include <Uefi.h>

EFI_STATUS OpenRadioVotes(EFI_BOOT_SERVICES *bs);
EFI_STATUS RadioVote(CONST CHAR8 *name, UINT32 millivolts, BOOLEAN on);
EFI_STATUS RadioBcm(BOOLEAN on);
