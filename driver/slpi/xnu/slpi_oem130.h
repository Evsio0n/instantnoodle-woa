/* SPDX-License-Identifier: APSL-2.0
 * From instantnoodle-xnu, xnu/files/bsd/dev/slpi_oem130_trial.h.
 * Modified 2026-12-02 to 2026-12-18. See ../NOTICE.md and ../../adsp/LICENSE-APSL-2.0.txt. */
/* SPDX-License-Identifier: APSL-2.0
 * From instantnoodle-xnu, xnu/files/bsd/dev/slpi_oem130_ro.h.
 * Modified 2026-12-18. See ../NOTICE.md and ../../adsp/LICENSE-APSL-2.0.txt. */
/* Publish IN2010 board words in global SMEM item 130 before authentication. */
#pragma once
#include "slpi_smem_ro.h"

enum { SO130_BYTES = 6792, SO130_VECTOR_BYTES = 556, SO130_NWORDS = 35 };

struct so130_state {
    uint32_t offset;
    uint64_t owned;
};

typedef void (*so130_write_fn)(void *, uint32_t, uint32_t);

int so130_publish_locked(struct so130_state *t, const struct slpi_report *r, slpi_read_fn rd, so130_write_fn wr,
                         void *ctx);
