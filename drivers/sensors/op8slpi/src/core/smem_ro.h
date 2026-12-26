/* SPDX-License-Identifier: APSL-2.0
 * From instantnoodle-xnu, xnu/files/bsd/dev/slpi_smem_ro.h.
 * Modified 2026-12-18. See ../NOTICE.md and ../../adsp/LICENSES/APSL-2.0.txt. */
/* Read SMEM metadata through the caller's bounded read callback. */
#pragma once
#include <stdint.h>

#define SLPI_SMEM_BYTES 0x200000u
#define SLPI_SMEM_TOC   (SLPI_SMEM_BYTES - 0x1000u)

struct slpi_item {
    uint32_t id, offset, bytes;
    uint16_t host0, host1;
};

struct slpi_report {
    uint32_t global_partitions, global130_count;
    struct slpi_item global130;
};

typedef int (*slpi_read_fn)(void *, uint32_t, void *, uint32_t);

uint16_t slpi_u16(const uint8_t *p);
uint32_t slpi_u32(const uint8_t *p);
int slpi_read(slpi_read_fn rd, void *ctx, uint32_t off, void *p, uint32_t n);
const char *slpi_observe(slpi_read_fn rd, void *ctx, struct slpi_report *r);
