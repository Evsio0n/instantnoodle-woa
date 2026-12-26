/* SPDX-License-Identifier: APSL-2.0 */
/* Windows IN2010 port, derived from instantnoodle-xnu (hk_adsp.c). Modified 2026-12-02 to 2026-12-18; see NOTICE.md
 * and LICENSES/APSL-2.0.txt. */
/* adsp_internal.h -- constants and types of adsp.c */
#pragma once
#include <ntstrsafe.h>

#define ADSP_MEM   0x91B00000ULL
#define AOSS_PHYS  0x0c300000ULL
#define SMEM_PHYS  0x80900000ULL
#define CMDDB_PHYS 0x80860000ULL
#define CMDDB_SIZE 0x00020000u
#define RSC_PHYS   0x18220000ULL
#define IPCC_PHYS  0x00408000ULL
#define MUTEX_PHYS 0x01f43000ULL
#define PAS_ADSP   1

/* ---- SCM (op8pil's calling sequence, qcom_scm-smc.c) ---- */
typedef struct {
    UINT64 a0, a1, a2, a3;
} SCM_RES;

/* ---- firmware: C:\op8\adsp\adsp.mdt + adsp.bNN ---- */
#define MAXSEG 48

/* ---- cmd-db ---- */
/* RPMh votes use DRV2 TCS 2. Leave TCS 0 and 1 alone. */
#define TCS_FREE 2u

/* At EL1 QHEE lpass_bring_up (0x8004F200) releases the Q6 after PAS
   authentication. At EL2 El2Start performs the register sequence here.
   See also Linux drivers/remoteproc/qcom_q6v5_adsp.c, adsp_start(). */
#define QHE2_EL2 0x8u /* QHE2 +32 = CurrentEL as read by the firmware: 0x8 EL2, 0x4 EL1 (Qhe2.c) */

/* The common watchdog thread calls AdspWdBeat for C:\op8\op8adsp-wd.log. */
#define ADSP_SID 0x1800u
