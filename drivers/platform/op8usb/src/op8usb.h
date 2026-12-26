/* SPDX-License-Identifier: MIT */
/* op8usb.h -- constants and types of op8usb.c */
#pragma once

#define GCC_USB   0x0010f000ULL
#define SMMU_PHYS 0x15000000ULL
#define USB_SID   0x0u
#define MARK_OFF  0xf000u
#define MARK_SIZE 0x1000u

/* ---- PM8150B over the SPMI arbiter v5 (as the firmware's ReturnFastboot.c): Type-C 0x215, DCDC/OTG 0x211 ---- */
#define SPMI_CORE  0x0c440000ULL /* channel n's peripheral: 0x900 + 4n, [19:8] */
#define SPMI_CNFG  0x0c40a000ULL /* channel n's owner: 0x700 + 4n, [2:0] (0 = apps) */
#define SPMI_OBS   0x0e600000ULL /* reads: 0x80 per channel */
#define SPMI_CHNLS 0x0c600000ULL /* writes: 0x10000 per channel */
