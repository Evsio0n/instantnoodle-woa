/* SPDX-License-Identifier: APSL-2.0 */
/* Windows IN2010 port, derived from instantnoodle-xnu (hk_adsp.c, hk_sound.c). Modified 2026-12-02 to 2026-12-24;
 * see NOTICE.md and LICENSES/APSL-2.0.txt. */
/* aprlink_internal.h -- constants and types of aprlink.c */
#pragma once

#define SIG_GLINK 0u
#define GL_LCID   1u
#define GL_RXN    8u
#define GL_RXSZ   0x2000u

/* ---- APR ---- */
#define APR_DOMAIN_APPS                  5
#define APR_DOMAIN_ADSP                  4
#define APR_SVC_CORE                     3
#define AVCS_CMD_ADSP_EVENT_GET_STATE    0x0001290Cu
#define AVCS_CMDRSP_ADSP_EVENT_GET_STATE 0x0001290Du
#define AVCS_CMD_GET_FWK_VERSION         0x0001292Cu
#define AVCS_CMDRSP_GET_FWK_VERSION      0x0001292Du
#define ASM_DATA_EVENT_WRITE_DONE_V2     0x00010D99u
#define ASM_DATA_EVENT_READ_DONE_V2      0x00010D9Au
#define APR_BASIC_RSP_RESULT             0x000110E8u
