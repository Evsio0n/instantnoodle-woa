/* SPDX-License-Identifier: APSL-2.0 */
/* mdm_sahara.h -- the SBL's image requests (Sahara) and the mission's EFS saves (read and dropped, never written) */
#pragma once
#include "mdm.h"
#include "mdm_fat.h"
#include "mdm_sat.h"

struct mdm_sahara {
    const struct mdm_platform *p;
    struct mdm_fat *fat;
    struct hk_mhi *mhi;
    /* the SBL's image transfer (channels 2/3) */
    uint32_t images, bytes_lo, bytes_hi, unknown_id, read_errors, send_errors;
    bool done, finished; /* done: stopped (an error or an unknown image); finished: the modem has all its images */
    uint32_t file_id;    /* the image `file` is open for, 0 none */
    struct mdm_file file;
    uint8_t chunk[0x2000];

    /*
     * The mission's EFS channel (10/11): the modem hands its EFS over to be saved (Sahara memory debug). The table
     * and the regions are read, the bytes dropped, then RESET. No partition is ever written.
     */
    struct {
        uint32_t state, is64;
        uint32_t want, got;
        uint8_t table[16 * 64];
        uint32_t table_length, entries, entry, chunk;
        uint64_t base[16], length[16], done;
        uint32_t syncs, regions, logged;
        uint64_t bytes;
    } efs;
};

void mdm_sahara_init(struct mdm_sahara *s, const struct mdm_platform *p, struct mdm_fat *fat, struct hk_mhi *mhi);
void mdm_sahara_packet(struct mdm_sahara *s, const uint8_t *data, uint32_t length);
void mdm_efs_packet(struct mdm_sahara *s, const uint8_t *data, uint32_t length);
