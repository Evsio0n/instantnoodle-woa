/* SPDX-License-Identifier: APSL-2.0
 * From instantnoodle-xnu, xnu/files/bsd/dev/slpi_std_scratch.h.
 * Modified 2026-12-18. See ../NOTICE.md and ../../adsp/LICENSES/APSL-2.0.txt. */
/* Volatile registry files and directories for one SensorsPD session. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

struct ssc_inv;
struct ssc_output;

enum {
    SCR_NODES = 1024,
    SCR_BLOCKS = 4096,
    SCR_UNIT = 512,
    SCR_DEPTH = 16,
    SCR_NAME = 96,
    SCR_FDS = 16,
    SCR_DIRS = 4,
    SCR_NOENT = 2,
    SCR_EXIST = 17,
    SCR_NOTDIR = 20,
    SCR_ISDIR = 21,
    SCR_NOSPACE = 28,
    SCR_NOTEMPTY = 39
};

struct scr_node {
    bool used, linked, dir;
    uint16_t parent, head, refs;
    uint32_t size, ino;
    char name[SCR_NAME];
};

struct scr_fd {
    unsigned token, node, pos;
    bool read, write, append, eof;
};

struct scr_dir {
    uint64_t token;
    unsigned node, pos;
};

struct ssc_scratch {
    struct scr_node nodes[SCR_NODES];
    struct scr_fd fds[SCR_FDS];
    struct scr_dir dirs[SCR_DIRS];
    uint8_t data[SCR_BLOCKS][SCR_UNIT];
    uint16_t next[SCR_BLOCKS + 1]; /* block zero is the end of a chain */
    uint16_t free_head, free_count;
    uint32_t next_ino, generation;
};

bool ssc_scratch_try(struct ssc_scratch *fs, uint32_t sc, const struct ssc_inv *a, struct ssc_output *out,
                     unsigned *result);
