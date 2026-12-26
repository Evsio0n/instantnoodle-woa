/* SPDX-License-Identifier: APSL-2.0 */
/* mdm_fat.h -- files of the modem_a partition (FAT, long names), read only */
#pragma once
#include "mdm.h"

/* FAT16 only: the modem_a volume of this phone (label FAT16, 4096-byte sectors, 16 KB clusters). */
struct mdm_fat {
    const struct mdm_platform *p;
    unsigned part;
    uint32_t cluster_bytes;
    uint32_t clusters;    /* data clusters; valid numbers are 2 .. clusters + 1 */
    uint64_t data_offset; /* of cluster 2 */
    uint64_t root_offset; /* the fixed root directory */
    uint32_t root_bytes;
    uint16_t *table; /* the first FAT, whole */
    uint32_t table_bytes;
    uint8_t *dir; /* one cluster or the root, whichever is larger */
    uint32_t dir_bytes;
};

struct mdm_file {
    uint32_t first, size;
    uint32_t at_cluster,
        at_index; /* a cluster of the file and its index in the chain: sequential reads go on from it */
};

int mdm_fat_mount(struct mdm_fat *f, const struct mdm_platform *p, unsigned part);
void mdm_fat_unmount(struct mdm_fat *f);
int mdm_fat_open(struct mdm_fat *f, const char *path, struct mdm_file *out);
int mdm_fat_read(struct mdm_fat *f, struct mdm_file *file, uint64_t offset, void *dst, uint32_t length);
