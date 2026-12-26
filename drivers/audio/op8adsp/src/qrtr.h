/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_adsp.c). Modified 2026-12-02 to 2026-12-18; see NOTICE.md and LICENSES/APSL-2.0.txt. */
/* ADSP edge state and service-key snapshot. */
#pragma once

#include <ntddk.h>

#include "core/qrtr_channel.h"

extern struct aq_channel Qr;
VOID QrPublish(BOOLEAN force);
VOID QrEnd(VOID);
