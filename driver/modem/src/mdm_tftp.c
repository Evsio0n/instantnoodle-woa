/* SPDX-License-Identifier: APSL-2.0 */
/*
 * The host's TFTP server over QRTR (service 4096, port 0x4002), as Android's
 * tftp_server / Linux's tqftpserv and the XNU path's tftp_packet (instantnoodle_cell.c): the modem's remote file client
 * reads its files through it.
 *   /readonly/firmware/...  modem_a's FAT ("image/modem_pr/..."), read only
 *   /readwrite/...          kept in memory for this start only (at most 8 files of 64 KB): nothing of the phone's
 *   storage
 *                           is written. XNU dropped these writes; the modem then reads mcfg.tmp back and found nothing.
 * RFC 1350 with the options of RFC 2347/2348/2349 the modem sends (blksize, tsize, timeoutms, wsize, seek, rsize).
 * wsize is answered with 1: one block, then its acknowledgement (as XNU).
 */
#include "mdm.h"
#include "mdm_fat.h"
#include "mdm_qrtr.h"
#include "mdm_tftp.h"

enum { RRQ = 1, WRQ, DATA, ACK, ERROR, OACK };

static int to_lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static bool same_name(const char *a, const char *b)
{
    while (*a && to_lower(*a) == to_lower(*b))
        a++, b++;
    return *a == 0 && *b == 0;
}

static bool skip_prefix(const char *s, const char *start, const char **rest)
{
    size_t n = strlen(start);
    for (size_t i = 0; i < n; i++)
        if (s[i] != start[i])
            return false;
    *rest = s + n;
    return true;
}

static uint32_t parse_number(const char *s)
{
    uint32_t v = 0;
    while (*s >= '0' && *s <= '9' && v < 400000000u)
        v = v * 10 + (uint32_t)(*s++ - '0');
    return v;
}

/* the zero-ended string at `at` copied into out; the bytes it took with its zero, 0 if it has no zero before `end` */
static uint32_t copy_field(const char *at, const char *end, char *out, uint32_t size)
{
    uint32_t n = 0;
    while (at + n < end && at[n])
        n++;
    if (at + n >= end)
        return 0;
    if (size) {
        uint32_t k = n < size - 1 ? n : size - 1;
        memcpy(out, at, k);
        out[k] = 0;
    }
    return n + 1;
}

/* "name\0value\0" into an OACK */
static uint32_t add_option(uint8_t *o, uint32_t at, uint32_t size, const char *name, uint32_t value)
{
    char digits[12];
    uint32_t n = 0, d = 0, l = (uint32_t)strlen(name);
    do
        digits[d++] = (char)('0' + value % 10);
    while ((value /= 10) && d < sizeof(digits));
    if (at + l + 1 + d + 1 > size)
        return at;
    memcpy(o + at, name, l + 1);
    n = at + l + 1;
    while (d)
        o[n++] = (uint8_t)digits[--d];
    o[n++] = 0;
    return n;
}

void mdm_tftp_init(struct mdm_tftp *t, const struct mdm_platform *p, struct mdm_fat *fat, struct mdm_qrtr *q)
{
    memset(t, 0, sizeof(*t));
    t->p = p;
    t->fat = fat;
    t->q = q;
}

void mdm_tftp_free(struct mdm_tftp *t)
{
    for (unsigned i = 0; i < MDM_TFTP_FILES; i++) {
        if (t->store[i].data)
            t->p->free(t->p->ctx, t->store[i].data, MDM_TFTP_FILE_MAX);
        t->store[i].data = NULL;
        t->store[i].used = false;
    }
}

static void send_reply(struct mdm_tftp *t, uint32_t node, uint32_t port, const uint8_t *d, uint32_t n)
{
    int e = mdm_qrtr_send_data(t->q, MDM_TFTP_PORT, node, port, d, n);
    if (e) {
        t->send_errors++;
        if (t->logged < 60) {
            t->logged++;
            mdm_say(t->p, "tftp: reply (opcode %u) to node %u port %u not sent: %d", d[1], node, port, e);
        }
    }
}

static void send_error(struct mdm_tftp *t, uint32_t node, uint32_t port, uint16_t code, const char *text)
{
    uint8_t m[64];
    size_t n = strlen(text);
    m[0] = 0;
    m[1] = ERROR;
    m[2] = (uint8_t)(code >> 8);
    m[3] = (uint8_t)code;
    memcpy(m + 4, text, n + 1);
    send_reply(t, node, port, m, (uint32_t)(4 + n + 1));
}

static void close_session(struct mdm_tftp *t, unsigned i) { t->s[i].used = false; }

/* block s->block of a read */
static void send_block(struct mdm_tftp *t, unsigned i)
{
    static uint8_t m[4 + MDM_TFTP_BLOCK];
    struct mdm_tftp_session *s = &t->s[i];
    uint64_t offset = (uint64_t)(s->block - 1) * s->blksize;
    uint32_t n = 0;

    if (offset < s->size) {
        n = s->size - (uint32_t)offset;
        n = n > s->blksize ? s->blksize : n;
        if (s->store >= 0) {
            memcpy(m + 4, t->store[s->store].data + s->base + offset, n);
        } else if (mdm_fat_read(t->fat, &s->file, s->base + offset, m + 4, n)) {
            t->read_errors++;
            send_error(t, s->node, s->port, 0, "read failed");
            close_session(t, i);
            return;
        }
    }
    m[0] = 0;
    m[1] = DATA;
    m[2] = (uint8_t)(s->block >> 8);
    m[3] = (uint8_t)s->block;
    t->bytes_out += n;
    send_reply(t, s->node, s->port, m, 4 + n);
}

static int store_find(struct mdm_tftp *t, const char *name)
{
    for (int i = 0; i < MDM_TFTP_FILES; i++)
        if (t->store[i].used && same_name(t->store[i].name, name))
            return i;
    return -1;
}

static void handle_request(struct mdm_tftp *t, uint32_t node, uint32_t port, uint32_t opcode, const uint8_t *d,
                           uint32_t length)
{
    const char *at = (const char *)d + 2, *stop = (const char *)d + length, *rest;
    char name[sizeof(t->s[0].name)], options[160];
    uint32_t blksize = 512, seek = 0, rsize = 0xffffffffu, n, o_n = 0, oldest = 0, size = 0;
    bool oack = false, tsize = false, wsize = false;
    static uint8_t o[96];
    struct mdm_tftp_session *s;
    struct mdm_file file = {0};
    int f = -1;
    unsigned i;

    if (!(n = copy_field(at, stop, name, sizeof(name))) || !name[0]) {
        send_error(t, node, port, 4, "Illegal TFTP operation");
        return;
    }
    at += n;
    at += copy_field(at, stop, NULL, 0); /* the mode ("octet") */
    options[0] = 0;
    while (at < stop) {
        char key[16], value[16];
        uint32_t k = copy_field(at, stop, key, sizeof(key)), v = k ? copy_field(at + k, stop, value, sizeof(value)) : 0;
        size_t used = strlen(options);
        if (!k || !v)
            break;
        if (same_name(key, "blksize")) {
            blksize = parse_number(value);
            blksize = blksize < 8 ? 8 : blksize > MDM_TFTP_BLOCK ? MDM_TFTP_BLOCK : blksize;
            oack = true;
        } else if (same_name(key, "tsize")) {
            tsize = oack = true;
        } else if (same_name(key, "wsize")) {
            wsize = oack = true;
        } else if (same_name(key, "seek")) {
            seek = parse_number(value);
        } else if (same_name(key, "rsize")) {
            rsize = parse_number(value);
        } else if (same_name(key, "timeout") || same_name(key, "timeoutms")) {
            oack = true;
        }
        if (used + strlen(key) + strlen(value) + 3 < sizeof(options)) {
            memcpy(options + used, key, strlen(key));
            used += strlen(key);
            options[used++] = '=';
            memcpy(options + used, value, strlen(value));
            used += strlen(value);
            options[used++] = ' ';
            options[used] = 0;
        }
        at += k + v;
    }
    if (t->logged < 60) {
        t->logged++;
        mdm_say(t->p, "tftp: %s \"%s\" from node %u port %u, options: %s", opcode == RRQ ? "read" : "write", name, node,
                port, options);
    }

    if (opcode == RRQ) {
        bool found = false;
        t->reads++;
        if (skip_prefix(name, "/readwrite/", &rest)) {
            f = store_find(t, rest);
            found = f >= 0;
            size = found ? t->store[f].size : 0;
        } else if ((skip_prefix(name, "/readonly/firmware/", &rest) || skip_prefix(name, "/readonly/", &rest)) &&
                   mdm_fat_open(t->fat, rest, &file) == 0) {
            found = true;
            size = file.size;
        }
        if (!found) {
            t->missing++;
            send_error(t, node, port, 1, "File not found");
            return;
        }
        seek = seek > size ? size : seek;
        size -= seek;
        size = size > rsize ? rsize : size;
    } else {
        t->writes++;
        if (!skip_prefix(name, "/readwrite/", &rest) || !rest[0] || strlen(rest) >= sizeof(t->store[0].name)) {
            t->refused++;
            send_error(t, node, port, 2, "Access violation");
            return;
        }
        f = store_find(t, rest);
        for (int k = 0; f < 0 && k < MDM_TFTP_FILES; k++)
            if (!t->store[k].used)
                f = k;
        if (f < 0 || (!t->store[f].data && !(t->store[f].data = t->p->alloc(t->p->ctx, MDM_TFTP_FILE_MAX)))) {
            t->refused++;
            send_error(t, node, port, 3, "Disk full or allocation exceeded");
            return;
        }
    }

    /* a session: a free one, else the oldest */
    for (i = 0; i < MDM_TFTP_SESSIONS && t->s[i].used; i++)
        if (t->s[i].serial < t->s[oldest].serial)
            oldest = i;
    if (i == MDM_TFTP_SESSIONS) {
        i = oldest;
        t->dropped_sessions++;
    }
    s = &t->s[i];
    memset(s, 0, sizeof(*s));
    s->node = node;
    s->port = port;
    s->blksize = blksize;
    s->writing = opcode == WRQ;
    s->store = f;
    s->file = file;
    s->base = seek;
    s->size = size;
    s->serial = ++t->serial;
    memcpy(s->name, name, sizeof(s->name));
    if (opcode == WRQ) {
        /* a read of the file it replaces ends here */
        for (unsigned k = 0; k < MDM_TFTP_SESSIONS; k++)
            if (k != i && t->s[k].used && t->s[k].store == f)
                close_session(t, k);
        t->store[f].used = true;
        t->store[f].size = 0;
        memcpy(t->store[f].name, rest, strlen(rest) + 1);
    }
    s->used = true;

    if (oack) {
        o[0] = 0;
        o[1] = OACK;
        o_n = add_option(o, 2, sizeof(o), "blksize", blksize);
        if (wsize)
            o_n = add_option(o, o_n, sizeof(o), "wsize", 1);
        if (tsize && opcode == RRQ)
            o_n = add_option(o, o_n, sizeof(o), "tsize", s->size);
        send_reply(t, node, port, o, o_n); /* a read waits for ACK 0, a write for DATA 1 */
    } else if (opcode == RRQ) {
        s->block = 1;
        send_block(t, i);
    } else {
        uint8_t a[4] = {0, ACK, 0, 0};
        send_reply(t, node, port, a, 4);
    }
}

void mdm_tftp_packet(struct mdm_tftp *t, uint32_t node, uint32_t port, const uint8_t *d, uint32_t length)
{
    uint32_t opcode = length >= 2 ? (uint32_t)(d[0] << 8 | d[1]) : 0,
             block = length >= 4 ? (uint32_t)(d[2] << 8 | d[3]) : 0;
    unsigned i;

    t->packets++;
    if (opcode == RRQ || opcode == WRQ) {
        handle_request(t, node, port, opcode, d, length);
        return;
    }
    for (i = 0; i < MDM_TFTP_SESSIONS; i++)
        if (t->s[i].used && t->s[i].node == node && t->s[i].port == port)
            break;
    if (i == MDM_TFTP_SESSIONS) {
        if (opcode == DATA || opcode == ACK)
            send_error(t, node, port, 5, "Unknown transfer ID");
        return;
    }
    struct mdm_tftp_session *s = &t->s[i];

    if (opcode == ACK && !s->writing && length >= 4) {
        if (block == (s->block & 0xffff)) {
            if (s->block != 0 && (uint64_t)s->block * s->blksize > s->size) {
                t->done++; /* the last (short) block is acknowledged */
                close_session(t, i);
                return;
            }
            s->block++;
            send_block(t, i);
        } else if (s->block != 0 && block == ((s->block - 1) & 0xffff)) {
            t->resent++; /* the client has not had this block: again */
            send_block(t, i);
        }
    } else if (opcode == DATA && s->writing && length >= 4) {
        struct mdm_tftp_file *f = &t->store[s->store];
        uint32_t n = length - 4;
        uint8_t a[4] = {0, ACK, d[2], d[3]};
        if (block == ((s->block + 1) & 0xffff)) {
            if (n > s->blksize || f->size + n > MDM_TFTP_FILE_MAX) {
                t->refused++;
                f->used = false; /* not kept half written */
                send_error(t, node, port, 3, "Disk full or allocation exceeded");
                close_session(t, i);
                return;
            }
            memcpy(f->data + f->size, d + 4, n);
            f->size += n;
            t->bytes_in += n;
            s->block++;
            send_reply(t, node, port, a, 4);
            if (n < s->blksize) {
                t->done++;
                if (t->logged < 60) {
                    t->logged++;
                    mdm_say(t->p, "tftp: \"%s\": %u bytes, kept in memory", s->name, f->size);
                }
                close_session(t, i);
            }
        } else if (block == (s->block & 0xffff)) {
            send_reply(t, node, port, a, 4); /* its acknowledgement was lost: again */
        }
    } else if (opcode == ERROR) {
        uint32_t code = block;
        if (code != 9)
            t->client_errors++; /* 9: the client's "end of transfer" after a size-only request */
        if (t->logged < 60 && code != 9) {
            t->logged++;
            mdm_say(t->p, "tftp: \"%s\": the client ended it (error %u)", s->name, code);
        }
        close_session(t, i);
    }
}
