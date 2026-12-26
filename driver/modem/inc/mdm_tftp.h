/* SPDX-License-Identifier: APSL-2.0 */
/* mdm_tftp.h -- the TFTP server the modem reads its files through (modem_a read only; /readwrite in memory) */
#pragma once
#include "mdm.h"
#include "mdm_fat.h"
#include "mdm_qrtr.h"

#define MDM_TFTP_SERVICE  4096u
#define MDM_TFTP_PORT     0x4002u
#define MDM_TFTP_BLOCK    1024u /* the largest block offered (XNU's modem_blk; the modem asks for 7680) */
#define MDM_TFTP_SESSIONS 8
#define MDM_TFTP_FILES    8
#define MDM_TFTP_FILE_MAX 0x10000u

struct mdm_tftp_session {
    bool used, writing;
    uint32_t node, port, serial;
    uint32_t block; /* read: the block last sent (0: OACK sent); write: the block last acknowledged */
    uint32_t blksize, base, size;
    int store; /* a /readwrite file: index in store[]; -1: a file of modem_a */
    struct mdm_file file;
    char name[96];
};

struct mdm_tftp_file {
    bool used;
    uint32_t size;
    uint8_t *data; /* MDM_TFTP_FILE_MAX bytes, allocated at its first write */
    char name[64];
};

struct mdm_tftp {
    const struct mdm_platform *p;
    struct mdm_fat *fat;
    struct mdm_qrtr *q;
    struct mdm_tftp_session s[MDM_TFTP_SESSIONS];
    struct mdm_tftp_file store[MDM_TFTP_FILES];
    uint32_t serial, packets, reads, writes, missing, refused, done, resent, read_errors, send_errors, client_errors;
    uint32_t dropped_sessions, logged;
    uint64_t bytes_out, bytes_in;
};

void mdm_tftp_init(struct mdm_tftp *t, const struct mdm_platform *p, struct mdm_fat *fat, struct mdm_qrtr *q);
void mdm_tftp_free(struct mdm_tftp *t);
void mdm_tftp_packet(struct mdm_tftp *t, uint32_t node, uint32_t port, const uint8_t *data, uint32_t length);
