/* SPDX-License-Identifier: APSL-2.0
 * From instantnoodle-xnu, xnu/files/bsd/dev/slpi_std_dir.h.
 * Modified 2026-12-18. See ../NOTICE.md and ../../adsp/LICENSES/APSL-2.0.txt. */
/* Directory methods shared by pack and scratch storage. Each session owns its cursors. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { SSC_OPENDIR = 0x1a020100, SSC_CLOSEDIR = 0x1b010000, SSC_READDIR = 0x1c010100 };

struct ssc_dir_cursor {
    uint64_t token;
    unsigned position;
    bool vendor;
};

struct ssc_dirs {
    uint32_t generation;
    struct ssc_dir_cursor cursors[4];
};
