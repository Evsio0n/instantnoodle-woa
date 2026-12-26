/* SPDX-License-Identifier: APSL-2.0
 * From instantnoodle-xnu, xnu/files/bsd/dev/slpi_apps_std.h.
 * Modified 2026-12-18. See ../NOTICE.md and ../../adsp/LICENSE-APSL-2.0.txt. */
/* SPDX-License-Identifier: APSL-2.0
 * From instantnoodle-xnu, xnu/files/bsd/dev/slpi_std_dir.h.
 * Modified 2026-12-18. See ../NOTICE.md and ../../adsp/LICENSE-APSL-2.0.txt. */
/* Dispatch apps_std callbacks for the sensor registry build. */
#pragma once
#include "hk_fastrpc_wire.h"
#include "slpi_std_dir.h"
#include "slpi_std_scratch.h"

#define SSC_PACK_SIZE 315976u

struct ssc_entry {
    const char *path;
    unsigned offset, size;
};

enum {
    SSC_BADARG = 14,
    SSC_UNSUPPORTED = 20,
    SSC_SMALL = 38,
    SSC_BADHANDLE = 44,
    SSC_FULL = 45,
    SSC_NO_MODULE = 62,
    SSC_NO_FILE = 1,
    SSC_MODULE = 0x7310
};

struct ssc_file {
    const struct ssc_entry *entry;
    unsigned token, offset;
    const uint8_t *data;
};

struct ssc_buf {
    const uint8_t *p;
    unsigned n;
};

struct ssc_inv {
    struct ssc_buf in[5];
    unsigned out[3], ni, no;
};

struct ssc_output {
    uint8_t bytes[2048];
    unsigned used;
};

struct ssc_session {
    const uint8_t *pack;
    size_t size;
    unsigned module_refs, generation;
    struct ssc_file files[8];
    struct ssc_dirs dirs;
    struct ssc_scratch scratch;
    char path[192];
};

uint32_t ssc_word(const uint8_t *p);
void ssc_put(uint8_t *p, uint32_t n);
bool ssc_string(struct ssc_buf b, unsigned len);
uint8_t *ssc_output_buf(struct ssc_output *out, unsigned n);
unsigned ssc_dispatch(struct ssc_session *s, uint32_t handle, uint32_t sc, const uint8_t *blob, unsigned n,
                      struct ssc_output *out);
