/* SPDX-License-Identifier: APSL-2.0 */
/* Windows IN2010 port, derived from instantnoodle-xnu (hk_slpi_boot.c). Modified 2026-12-02 to 2026-12-18; see
 * NOTICE.md and ../adsp/LICENSES/APSL-2.0.txt. */
/* boot_regs.h -- registers and constants of boot.c */
#pragma once

#define AOSS_PHYS  0x0c300000ULL
#define SMEM_PHYS  0x80900000ULL
#define CMDDB_PHYS 0x80860000ULL
#define CMDDB_SIZE 0x00020000u
#define RSC_PHYS   0x18220000ULL
#define IPCC_PHYS  0x00408000ULL
#define MUTEX_PHYS 0x01f43000ULL
#define SIG_SMP2P  2u

/* ---- firmware ---- */
#define MAXSEG 48

/* ---- RPMh: one AMC request on DRV2 TCS 2 ---- */
#define TCS_FREE 2u
