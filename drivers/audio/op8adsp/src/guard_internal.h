/* SPDX-License-Identifier: APSL-2.0 */
/* Windows IN2010 port, derived from instantnoodle-xnu (hk_guard.c). Modified 2026-12-02 to 2026-12-18; see NOTICE.md
 * and LICENSES/APSL-2.0.txt. */
/* guard_internal.h -- constants and types of guard.c */
#pragma once

#define G_ONE         (1ll << 30)
#define G_FULL        32768
#define PEAK_LIMIT    (3 * 8)
#define RMS_LIMIT     (6 * 8)
#define FAST_LIMIT    (9 * 8)
#define SLOW_LIMIT    (12 * 8)
#define RMS_FRAMES    9600
#define FAST_FRAMES   144000
#define SLOW_FRAMES   2880000
#define RELEASE_SHIFT 11
#define G_MAX_FRAMES  1024
#define SIX_DB        538145694ull
