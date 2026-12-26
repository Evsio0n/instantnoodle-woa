/* SPDX-License-Identifier: APSL-2.0 */
/* Windows IN2010 port, derived from instantnoodle-xnu (hk_mic.c). Modified 2026-12-23 to 2026-12-24; see NOTICE.md
 * and LICENSES/APSL-2.0.txt. */
/* voice_internal.h -- constants and types of voice.c */
#pragma once

#define APR_SVC_MVM            9
#define APR_SVC_CVS            10
#define APR_SVC_CVP            11
#define VSS_IVERSION_CMD_GET   0x00011378u
#define VSS_IVERSION_RSP_GET   0x00011379u
#define VSS_SET_MAILBOX_MEMORY 0x0001333Bu
#define VOICE_MAILBOX_BYTES    0x20000u
#define VOICE_TX_PORT          0xb037u
#define VOICE_RX_PORT          0x1004u
