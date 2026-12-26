/* SPDX-License-Identifier: MIT */
// PowerChip.h -- the SPMI arbiter and the firmware's PON protocol, as ModemReset.c uses them.
#pragma once
#include <Uefi.h>

#define SPMI_CORE     0x0c440000ULL /* which peripheral each channel is (0x900 + 4n, [19:8]) */
#define SPMI_CNFG     0x0c40a000ULL /* which system writes through channel n (0x700 + 4n, [2:0]) */
#define SPMI_OBSERVER 0x0e600000ULL /* reads: 0x80 per channel */
#define SPMI_CHNLS    0x0c600000ULL /* writes: 0x10000 per channel */

typedef struct {
  UINT64 Revision;
  EFI_STATUS(EFIAPI *Get)(UINT32, UINT32, UINT8 *);
  EFI_STATUS(EFIAPI *Set)(UINT32, UINT32, UINT8, UINT8);
} PON_PROTOCOL;
