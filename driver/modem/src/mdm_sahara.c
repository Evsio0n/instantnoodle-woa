/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Sahara, Qualcomm's image transfer: the SDX55's SBL asks for its images by id on MHI channel 3 and gets them on channel 2.
 * An unknown id is not guessed. The EFS the modem hands over to be saved is dropped.
 */
#include "mdm.h"

enum {
    SAHARA_HELLO = 1,
    SAHARA_HELLO_RESP,
    SAHARA_READ_DATA,
    SAHARA_END_IMAGE_TX,
    SAHARA_DONE,
    SAHARA_DONE_RESP,
    SAHARA_RESET,
    SAHARA_RESET_RESP,
    SAHARA_MEM_DEBUG,
    SAHARA_MEM_READ,
    SAHARA_CMD_READY,
    SAHARA_CMD_SWITCH_MODE,
    SAHARA_CMD_EXEC,
    SAHARA_CMD_EXEC_RESP,
    SAHARA_CMD_EXEC_DATA,
    SAHARA_64BIT_MEM_DEBUG,
    SAHARA_64BIT_MEM_READ,
    SAHARA_READ_DATA64
};

#define SBL_UL 2
#define EFS_UL 10

/* image ids -> files of image/sdx55m/ */
static const struct {
    uint32_t id;
    const char *file;
} images[] = {
    {21, "sbl1.mbn"},        {25, "tz.mbn"},      {23, "aop.mbn"},
    {8, "qdsp6sw.mbn"},      {34, "mdmddr.mbn"},  {36, "multi_image_qti.mbn"},
    {37, "multi_image.mbn"}, {38, "xbl_cfg.elf"}, {41, "devcfg.mbn"},
    {33, "hyp.mbn"},         {40, "apdp.mbn"},    {42, "sec.elf"},
    {29, "acdb.mbn"},        {6, "apps.mbn"},
};

/* the EFS images are the phone's own mdm1m9kefs partitions (image/sdx55m/efs*.bin are 512-byte stubs) */
static int efs_part(uint32_t id)
{
    return id == 16 ? MDM_PART_EFS1 : id == 17 ? MDM_PART_EFS2 : id == 20 ? MDM_PART_EFS3 : -1;
}

static uint32_t get_word(const uint8_t *p, uint32_t i)
{
    uint32_t v;
    memcpy(&v, p + 4 * i, 4);
    return v;
}

void mdm_sahara_init(struct mdm_sahara *s, const struct mdm_platform *p, struct mdm_fat *fat, struct hk_mhi *mhi)
{
    memset(s, 0, sizeof(*s));
    s->p = p;
    s->fat = fat;
    s->mhi = mhi;
}

static void send_words(struct mdm_sahara *s, unsigned ul, uint32_t cmd, const uint32_t *words, uint32_t count)
{
    uint32_t packet[16] = {0};
    packet[0] = cmd;
    packet[1] = 8 + 4 * count;
    for (uint32_t i = 0; i < count && i < 14; i++)
        packet[2 + i] = words[i];
    if (hk_mhi_send(s->mhi, ul, packet, 8 + 4 * count) != 0) {
        s->send_errors++;
        mdm_say(s->p, "sahara: command %u not sent on channel %u", cmd, ul);
    }
}

/* Bytes [offset, offset + length) of image `id`, in pieces of 0x2000; past a file's end, zeros (as the XNU path). */
static void read_data(struct mdm_sahara *s, uint32_t id, uint64_t offset, uint64_t length)
{
    int part = efs_part(id);
    uint64_t size;
    const char *name = NULL;

    if (part >= 0) {
        size = s->p->part_bytes[part];
        if (size == 0) {
            mdm_say(s->p, "sahara: image %u: its EFS partition was not found", id);
            s->done = true;
            return;
        }
    } else {
        if (s->file_id != id) {
            char path[64];
            for (unsigned i = 0; i < sizeof(images) / sizeof(images[0]); i++)
                if (images[i].id == id)
                    name = images[i].file;
            if (!name) {
                mdm_say(s->p, "sahara: the modem asks for image %u (%llu bytes from %llu), which this does not know",
                        id, (unsigned long long)length, (unsigned long long)offset);
                s->unknown_id = id;
                s->done = true;
                return;
            }
            snprintf_mdm(path, sizeof(path), "image/sdx55m/%s", name);
            if (mdm_fat_open(s->fat, path, &s->file) != 0) {
                s->read_errors++;
                s->done = true;
                return;
            }
            s->file_id = id;
        }
        size = s->file.size;
    }
    /* SBL asks for qdsp6sw's 84 MB segment in one request, so the bound is the file, not a fixed size;
       up to 1 MB past the end is sent as zeros. */
    if (offset > size || length > size - offset + (1u << 20)) {
        mdm_say(s->p, "sahara: image %u (%llu bytes): %llu from %llu is past its end, refused", id,
                (unsigned long long)size, (unsigned long long)length, (unsigned long long)offset);
        s->done = true;
        return;
    }
    if (length >= 0x100000 || offset == 0)
        mdm_say(s->p, "sahara: image %u (%llu bytes): %llu from %llu", id, (unsigned long long)size,
                (unsigned long long)length, (unsigned long long)offset);
    while (length) {
        uint32_t take = length < sizeof(s->chunk) ? (uint32_t)length : (uint32_t)sizeof(s->chunk);
        uint32_t have = offset >= size ? 0 : (size - offset < take ? (uint32_t)(size - offset) : take);
        int e = 0;
        memset(s->chunk, 0, take);
        if (have)
            e = part >= 0 ? s->p->part_read(s->p->ctx, (unsigned)part, offset, s->chunk, have)
                          : mdm_fat_read(s->fat, &s->file, offset, s->chunk, have);
        if (e) {
            mdm_say(s->p, "sahara: image %u not read at %llu: %d", id, (unsigned long long)offset, e);
            s->read_errors++;
            s->done = true;
            return;
        }
        if (hk_mhi_send(s->mhi, SBL_UL, s->chunk, take) != 0) {
            mdm_say(s->p, "sahara: %u bytes of image %u not sent", take, id);
            s->send_errors++;
            s->done = true;
            return;
        }
        offset += take;
        length -= take;
        s->bytes_lo += take;
        if (s->bytes_lo < take)
            s->bytes_hi++;
    }
}

void mdm_sahara_packet(struct mdm_sahara *s, const uint8_t *p, uint32_t length)
{
    uint32_t cmd;

    if (length < 8)
        return;
    cmd = get_word(p, 0);
    switch (cmd) {
    case SAHARA_HELLO: {
        /* version 2, compatible 1, status 0, the mode it asked for, six reserved words: 0x30 bytes */
        uint32_t reply[10] = {2, 1, 0, length >= 24 ? get_word(p, 5) : 0, 0, 0, 0, 0, 0, 0};
        mdm_say(s->p, "sahara: HELLO: version %u, mode %u", length >= 12 ? get_word(p, 2) : 0, reply[3]);
        send_words(s, SBL_UL, SAHARA_HELLO_RESP, reply, 10);
        break;
    }
    case SAHARA_READ_DATA:
        if (length >= 20)
            read_data(s, get_word(p, 2), get_word(p, 3), get_word(p, 4));
        break;
    case SAHARA_READ_DATA64:
        if (length >= 32)
            read_data(s, get_word(p, 2), (uint64_t)get_word(p, 5) << 32 | get_word(p, 4),
                      (uint64_t)get_word(p, 7) << 32 | get_word(p, 6));
        break;
    case SAHARA_END_IMAGE_TX:
        if (length < 16)
            break;
        mdm_say(s->p, "sahara: image %u ends with status %u", get_word(p, 2), get_word(p, 3));
        if (get_word(p, 3) == 0) {
            s->images++;
            send_words(s, SBL_UL, SAHARA_DONE, NULL, 0);
        } else {
            s->done = true;
        }
        break;
    case SAHARA_DONE_RESP:
        if (length < 12)
            break;
        mdm_say(s->p, "sahara: DONE answered: %u (0 more images, 1 complete)", get_word(p, 2));
        if (get_word(p, 2) != 0)
            s->finished = true;
        break;
    case SAHARA_CMD_READY: {
        uint32_t mode = 0; /* back to image transfer */
        send_words(s, SBL_UL, SAHARA_CMD_SWITCH_MODE, &mode, 1);
        break;
    }
    case SAHARA_MEM_DEBUG:
    case SAHARA_64BIT_MEM_DEBUG:
        /* a crash dump offered by the SBL: not taken, the modem is told to reset */
        mdm_say(s->p, "sahara: the modem offers a crash dump: not taken, reset asked");
        send_words(s, SBL_UL, SAHARA_RESET, NULL, 0);
        s->done = true;
        break;
    case SAHARA_RESET_RESP:
        mdm_say(s->p, "sahara: reset answered");
        break;
    default:
        mdm_say(s->p, "sahara: unexpected command %u, %u bytes", cmd, length);
        break;
    }
}

/* ---- EFS saves on channel 11 ---- */

enum { EFS_IDLE, EFS_TABLE, EFS_REGION };

static void efs_read(struct mdm_sahara *s, uint64_t address, uint32_t length)
{
    uint32_t w[6];
    if (s->efs.is64) {
        w[0] = (uint32_t)address;
        w[1] = (uint32_t)(address >> 32);
        w[2] = length;
        w[3] = 0;
        send_words(s, EFS_UL, SAHARA_64BIT_MEM_READ, w, 4);
    } else {
        w[0] = (uint32_t)address;
        w[1] = length;
        send_words(s, EFS_UL, SAHARA_MEM_READ, w, 2);
    }
}

static void efs_next(struct mdm_sahara *s)
{
    while (s->efs.entry < s->efs.entries) {
        uint64_t left = s->efs.length[s->efs.entry] - s->efs.done;
        if (left == 0) {
            s->efs.entry++;
            s->efs.done = 0;
            continue;
        }
        s->efs.chunk = left > 0x1000 ? 0x1000 : (uint32_t)left;
        s->efs.want = s->efs.chunk;
        s->efs.got = 0;
        s->efs.state = EFS_REGION;
        efs_read(s, s->efs.base[s->efs.entry] + s->efs.done, s->efs.chunk);
        return;
    }
    s->efs.syncs++;
    mdm_say(s->p, "efs: save %u: %u regions, %llu bytes read and dropped (no partition is written)", s->efs.syncs,
            s->efs.entries, (unsigned long long)s->efs.bytes);
    s->efs.state = EFS_IDLE;
    send_words(s, EFS_UL, SAHARA_RESET, NULL, 0);
}

void mdm_efs_packet(struct mdm_sahara *s, const uint8_t *p, uint32_t length)
{
    if (s->efs.state == EFS_TABLE || s->efs.state == EFS_REGION) {
        uint32_t take = length < s->efs.want - s->efs.got ? length : s->efs.want - s->efs.got;
        if (s->efs.state == EFS_TABLE)
            memcpy(s->efs.table + s->efs.got, p, take);
        else
            s->efs.bytes += take;
        s->efs.got += take;
        if (s->efs.got < s->efs.want)
            return;
        if (s->efs.state == EFS_TABLE) {
            uint32_t size = s->efs.is64 ? 64 : 52;
            s->efs.entries = s->efs.table_length / size;
            if (s->efs.entries > 16)
                s->efs.entries = 16;
            for (uint32_t i = 0; i < s->efs.entries; i++) {
                const uint8_t *e = s->efs.table + i * size;
                if (s->efs.is64) {
                    memcpy(&s->efs.base[i], e + 8, 8);
                    memcpy(&s->efs.length[i], e + 16, 8);
                } else {
                    s->efs.base[i] = get_word(e, 1);
                    s->efs.length[i] = get_word(e, 2);
                }
                if (s->efs.length[i] > (16u << 20))
                    s->efs.length[i] = 0; /* (not one of the EFS images: not read) */
                mdm_say(s->p, "efs: region %u at %#llx, %llu bytes", i, (unsigned long long)s->efs.base[i],
                        (unsigned long long)s->efs.length[i]);
            }
            s->efs.entry = 0;
            s->efs.done = 0;
            s->efs.bytes = 0;
        } else {
            s->efs.done += s->efs.chunk;
        }
        efs_next(s);
        return;
    }
    if (length < 8)
        return;
    if (s->efs.logged < 20) {
        s->efs.logged++;
        mdm_say(s->p, "efs: command %u, %u bytes", get_word(p, 0), length);
    }
    switch (get_word(p, 0)) {
    case SAHARA_HELLO: {
        uint32_t reply[10] = {2, 1, 0, length >= 24 ? get_word(p, 5) : 0, 0, 0, 0, 0, 0, 0};
        send_words(s, EFS_UL, SAHARA_HELLO_RESP, reply, 10);
        break;
    }
    case SAHARA_MEM_DEBUG:
    case SAHARA_64BIT_MEM_DEBUG: {
        uint64_t address, table;
        s->efs.is64 = get_word(p, 0) == SAHARA_64BIT_MEM_DEBUG;
        if (length < (s->efs.is64 ? 24u : 16u))
            break;
        address = s->efs.is64 ? ((uint64_t)get_word(p, 3) << 32 | get_word(p, 2)) : get_word(p, 2);
        table = s->efs.is64 ? ((uint64_t)get_word(p, 5) << 32 | get_word(p, 4)) : get_word(p, 3);
        s->efs.table_length = table > sizeof(s->efs.table) ? (uint32_t)sizeof(s->efs.table) : (uint32_t)table;
        s->efs.want = s->efs.table_length;
        s->efs.got = 0;
        s->efs.state = EFS_TABLE;
        efs_read(s, address, s->efs.table_length);
        break;
    }
    case SAHARA_RESET_RESP:
        mdm_say(s->p, "efs: reset answered");
        break;
    default:
        break;
    }
}
