/* SPDX-License-Identifier: MIT */
/* mdm_link_regs.h -- registers and constants of mdm_link.c */
#pragma once

#define ROOT_ID     0x010b17cbu
#define END_ID      0x030617cbu
#define CAP_EXPRESS 0x10u
#define CAP_L1SS    0x1eu
#define LNKCAP      0x0cu
#define LNKCTL      0x10u
#define DEVCTL2     0x28u
#define ASPM_L1     2u
#define LTR_ENABLE  (1u << 10)
#define L1SS_CAP    0x04u
#define L1SS_CTL1   0x08u
#define L1SS_ALL    0xfu
#define PARF_SYS    0x000u /* bit 3: the auxiliary and the core clock not in step; cleared for the substates */
#define IN_L1       0xc0cu /* in the counters' own page (it was looked for in the wrong one) */
#define IN_L11      0xc84u
#define IN_L12      0xc88u
