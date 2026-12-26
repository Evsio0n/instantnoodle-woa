/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_adsp.c). Modified 2026-12-02 to 2026-12-18; see NOTICE.md
 * and LICENSES/APSL-2.0.txt. */
/* ADSP boot and shared watchdog lifetime. */
#pragma once

#include <ntddk.h>

#include "common/watchdog.h"

extern PDRIVER_OBJECT DrvObj;
extern OP8_WD Wd;
extern ULONG El2Path;
VOID BootDsp(VOID);
