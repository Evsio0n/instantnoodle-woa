/* SPDX-License-Identifier: APSL-2.0 */
/*
 * The modem's diagnostic channel (MHI 4 to it, 5 from it), ported from the same phone's XNU path. Frames end in 0x7e,
 * 0x7d escapes the next byte (xor 0x20), and the last two bytes are a CRC-16 (0x8408 reflected, start 0xffff, inverted,
 * low byte first). Only used when a system program asks for it (IOCTL_OP8_WIFI_DIAG).
 *
 * Three lists say what may be kept: mdm_diag_allow.inc, mdm_trace_allow.inc and mdm_trace_heard.inc. They are made on a
 * computer from the message table of the modem's own firmware and are NOT part of this repository. Without them the
 * lists are empty: no message's numbers are kept, only how many of each kind came.
 *
 * Asked of the modem: its version (0x1c) and the message mask of three subsystems only (0x7d 0x04 first last 0 mask):
 * 91 configuration, 5000 and 5005 data services. Never "all masks".
 * Terse messages (0x99; behind an 8-byte 0x98 wrapper too): byte 2 = size of a number (high nibble) and how many (low
 * nibble), bytes 12..15 the message's number, numbers from byte 18. A list should hold only messages that print no
 * address, name, identity or key. Of a message not on the list only its number is kept, none of its numbers.
 * Messages with their own text (0x79: count of numbers in byte 2, line in 12..13, subsystem in 14..15, the numbers from
 * 20, then the text and the file's name): only the file's name as a hash, the line and the subsystem.
 * Everything else is counted by its first byte and dropped here.
 *
 * The trace stream, under the same rule: the modem's IMS, registration and data systems write short messages into trace
 * buffers. The request: 0x4b, subsystem 68, command 0x9001, then words: how many follow, the action, its own.
 * A packet is 0x9d, its kind in the low five bits of byte 1: 5 = one record right after the first 4 bytes (what the modem
 * sends by itself), 13 = the two clocks, else a whole block: 8 bytes before the data (its length in bytes 4..5).
 * Records of 32-bit words: word 0 has the length in words (bits 0..3), the kind (4..7, 1 = a message) and the high 16 bits
 * of a 19.2 MHz clock; word 1 its low 32; word 2 the message's number; then its numbers. The first list allows a message's
 * numbers, the second its number alone; the rest is counted.
 */
#include "mdm.h"

static const uint32_t allowed[] = {
#if __has_include("mdm_diag_allow.inc")
#include "mdm_diag_allow.inc"
#endif
    0xffffffffu /* (no message has this number: the list is never empty for the compiler) */
};
#define ALLOWED (sizeof(allowed) / sizeof(allowed[0]) - 1)

static const uint32_t traced[] = {
#if __has_include("mdm_trace_allow.inc")
#include "mdm_trace_allow.inc"
#endif
    0xffffffffu};
#define TRACED (sizeof(traced) / sizeof(traced[0]) - 1)
static const uint32_t heard[] = {
#if __has_include("mdm_trace_heard.inc")
#include "mdm_trace_heard.inc"
#endif
    0xffffffffu};
#define HEARD (sizeof(heard) / sizeof(heard[0]) - 1)

uint32_t mdm_trace_allow_count(void) { return (uint32_t)TRACED; }

uint32_t mdm_trace_allow_at(uint32_t i) { return i < TRACED ? traced[i] : 0xffffffffu; }

uint32_t mdm_trace_heard_at(uint32_t i) { return i < HEARD ? heard[i] : 0xffffffffu; }

uint32_t mdm_diag_allow_count(void) { return (uint32_t)ALLOWED; }

uint32_t mdm_diag_allow_at(uint32_t i) { return i < ALLOWED ? allowed[i] : 0xffffffffu; }

static bool is_listed(const uint32_t *list, uint32_t high, uint32_t hash)
{
    uint32_t low = 0;
    while (low < high) {
        uint32_t mid = low + (high - low) / 2;
        if (list[mid] == hash)
            return true;
        if (list[mid] < hash)
            low = mid + 1;
        else
            high = mid;
    }
    return false;
}

bool mdm_diag_allowed(uint32_t hash) { return is_listed(allowed, (uint32_t)ALLOWED, hash); }

uint16_t mdm_diag_crc(const uint8_t *d, uint32_t n)
{
    uint16_t crc = 0xffff;
    while (n-- > 0) {
        crc ^= *d++;
        for (unsigned b = 0; b < 8; b++)
            crc = (crc & 1) ? (uint16_t)((crc >> 1) ^ 0x8408) : (uint16_t)(crc >> 1);
    }
    return (uint16_t)~crc;
}

/* a request as it goes on the wire; 0 when `out` is too small */
uint32_t mdm_diag_frame(uint8_t *out, uint32_t size, const uint8_t *request, uint32_t n)
{
    uint16_t crc = mdm_diag_crc(request, n);
    uint8_t tail[2] = {(uint8_t)crc, (uint8_t)(crc >> 8)};
    uint32_t o = 0;
    for (uint32_t i = 0; i < n + 2; i++) {
        uint8_t b = i < n ? request[i] : tail[i - n];
        if (o + 3 > size)
            return 0;
        if (b == 0x7e || b == 0x7d) {
            out[o++] = 0x7d;
            out[o++] = b ^ 0x20;
        } else {
            out[o++] = b;
        }
    }
    out[o++] = 0x7e;
    return o;
}

void mdm_diag_init(struct mdm_diag *d, const struct mdm_platform *p, struct hk_mhi *mhi)
{
    memset(d, 0, sizeof(*d));
    d->p = p;
    d->mhi = mhi;
}

static int send_request(struct mdm_diag *d, const uint8_t *payload, uint32_t n)
{
    uint8_t out[2 * 24 + 5];
    uint32_t o = mdm_diag_frame(out, sizeof(out), payload, n);
    return o ? hk_mhi_send(d->mhi, MDM_DIAG_UL, out, o) : EINVAL;
}

/* on: ask for the three subsystems' messages; off: take the masks back. 0 or the first errno of the sends. */
int mdm_diag_switch(struct mdm_diag *d, bool on)
{
    static const uint16_t subsystems[] = {91, 5000, 5005};
    static const uint8_t version[1] = {0x1c};
    int error = on ? send_request(d, version, 1) : 0;
    for (unsigned i = 0; i < sizeof(subsystems) / sizeof(subsystems[0]); i++) {
        uint8_t mask = on ? 0xff : 0;
        uint8_t set[12] = {0x7d,
                           0x04,
                           (uint8_t)subsystems[i],
                           (uint8_t)(subsystems[i] >> 8),
                           (uint8_t)subsystems[i],
                           (uint8_t)(subsystems[i] >> 8),
                           0,
                           0,
                           mask,
                           mask,
                           mask,
                           mask};
        int e = send_request(d, set, sizeof(set));
        if (!error)
            error = e;
    }
    d->on = on && !error;
    return error;
}

static void put_le32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16);
    b[3] = (uint8_t)(v >> 24);
}

static uint32_t get_le32(const uint8_t *b)
{
    return b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}

/* the trace stream: its action's words after 0x4b 0x44 0x01 0x90 and their count */
static int trace_request(struct mdm_diag *d, const uint32_t *words, uint32_t n)
{
    uint8_t b[28] = {0x4b, 68, 0x01, 0x90};
    put_le32(b + 4, n);
    for (uint32_t i = 0; i < n && i < 5; i++)
        put_le32(b + 8 + 4 * i, words[i]);
    return send_request(d, b, 8 + 4 * n);
}

/* the clients are 52 (the data systems) and 89 (IMS), as the modem's own code makes the buffers (0xd9dba098);
   the text table's 74 is only what a message without a client of its own is filed under. Buffers of IMS: 0 sends each
   message by itself, 1 (the wordy one) keeps them; of the data systems: 1 (wordy) keeps them, 2 sends on a timer, 3 and 4
   by themselves.
   ON: those two clients and no other (action 1). SEND: the two wordy buffers are sent on a timer too (action 2, mode 0xe).
   FLUSH: what the keeping buffers hold now (action 5). OFF: no client at all (action 1 with an empty list). The modem
   keeps none of it over a restart. */
enum { TRACE_DATA = 52, TRACE_IMS = 89 };

int mdm_diag_trace(struct mdm_diag *d, enum mdm_trace_ask what)
{
    static const uint32_t on[5] = {1, 0, 2, TRACE_DATA | 0x1e << 16, TRACE_IMS | 0x03 << 16},
                          mode[5] = {2, 0xe, 2, TRACE_DATA | 0x02 << 16, TRACE_IMS | 0x02 << 16}, off[3] = {1, 0, 0},
                          keeping[3] = {TRACE_DATA | 1 << 16, TRACE_DATA | 2 << 16, TRACE_IMS | 1 << 16};
    int error = 0;
    if (what == MDM_TRACE_ON)
        error = trace_request(d, on, 5);
    else if (what == MDM_TRACE_SEND)
        error = trace_request(d, mode, 5);
    else if (what == MDM_TRACE_OFF)
        error = trace_request(d, off, 3);
    for (uint32_t b = 0; what == MDM_TRACE_FLUSH && b < 3; b++) {
        uint32_t flush[2] = {5, keeping[b]};
        int e = trace_request(d, flush, 2);
        if (!error)
            error = e;
    }
    if (!error && (what == MDM_TRACE_ON || what == MDM_TRACE_OFF))
        d->tracing = what == MDM_TRACE_ON;
    return error;
}

static void count_answer(struct mdm_diag *d, uint8_t command)
{
    unsigned i;
    for (i = 0; i < MDM_DIAG_KINDS && d->kinds[i].count && d->kinds[i].command != command; i++)
        ;
    if (i == MDM_DIAG_KINDS) {
        d->other_kinds++;
        return;
    }
    d->kinds[i].command = command;
    d->kinds[i].count++;
}

static void take_terse_message(struct mdm_diag *d, const uint8_t *f, uint32_t n, uint32_t ms)
{
    struct mdm_diag_record r;
    uint32_t size = f[2] >> 4, many = f[2] & 15, i;
    memset(&r, 0, sizeof(r));
    r.ms = ms;
    r.hash = f[12] | (uint32_t)f[13] << 8 | (uint32_t)f[14] << 16 | (uint32_t)f[15] << 24;
    if (!mdm_diag_allowed(r.hash)) {
        r.kind = 1;
        d->bare++;
        if (d->p->diag_keep)
            d->p->diag_keep(d->p->ctx, &r);
        return;
    }
    for (i = 0; size && i < many && i < MDM_DIAG_ARGS && 18 + (i + 1) * size <= n; i++)
        for (uint32_t b = 0; b < size && b < 4; b++)
            r.a[i] |= (uint32_t)f[18 + i * size + b] << (8 * b);
    r.n = (uint8_t)i;
    r.size = (uint8_t)size;
    d->kept++;
    if (d->p->diag_keep)
        d->p->diag_keep(d->p->ctx, &r);
}

/* a message with its text: where it came from, and nothing of what it says */
static void log_message_source(struct mdm_diag *d, const uint8_t *f, uint32_t n, uint32_t ms)
{
    struct mdm_diag_record r;
    uint32_t at = 20 + 4u * f[2], hash = 2166136261u;
    while (at < n && f[at]) /* the text */
        at++;
    if (at + 1 >= n) {
        d->dropped++;
        return;
    }
    for (at++; at < n && f[at]; at++) /* the file's name */
        hash = (hash ^ f[at]) * 16777619u;
    memset(&r, 0, sizeof(r));
    r.ms = ms;
    r.hash = hash;
    r.kind = 2;
    r.n = 2;
    r.size = 4;
    r.a[0] = f[12] | (uint32_t)f[13] << 8;
    r.a[1] = f[14] | (uint32_t)f[15] << 8;
    d->places++;
    if (d->p->diag_keep)
        d->p->diag_keep(d->p->ctx, &r);
}

/* the length in words of the record that begins at w, and whether it is a message; 0: no record begins there */
static uint32_t record_at(const uint8_t *w, uint32_t words, bool *message)
{
    uint32_t n = w[0] & 15;
    *message = n > 2 && n <= words && w[0] >> 4 == 1;
    return *message ? n : 0;
}

static uint32_t record_ms(const uint8_t *w)
{
    uint64_t ticks = (uint64_t)(w[2] | (uint32_t)w[3] << 8) << 32 | get_le32(w + 4);
    return (uint32_t)(ticks / 19200u);
}

enum { TRACE_ONE = 5, TRACE_CLOCKS = 13 }; /* a packet's kind */

/* a message of neither list: counted, and for the first few different ones the number and how often */
static void count_unlisted(struct mdm_diag *d, uint32_t number)
{
    unsigned i;
    d->unheard++;
    for (i = 0; i < MDM_TRACE_ODD && d->odd[i].count && d->odd[i].number != number; i++)
        ;
    if (i < MDM_TRACE_ODD) {
        d->odd[i].number = number;
        d->odd[i].count++;
    }
}

/* one packet of the trace stream */
static void take_trace_packet(struct mdm_diag *d, const uint8_t *f, uint32_t n, uint32_t ms)
{
    uint32_t kind = f[1] & 31, head = kind == TRACE_ONE ? 4 : 8, words = (n - head) / 4, newest = 0, skew;
    const uint8_t *w = f + head;
    bool message, any = false;
    d->traces++;
    d->trace_kinds[kind]++;
    if (kind == TRACE_CLOCKS)
        return;
    if (kind != TRACE_ONE && (f[4] | (uint32_t)f[5] << 8) / 4 < words)
        words = (f[4] | (uint32_t)f[5] << 8) / 4;
    /* the newest record was written before it came here: the least difference seen is the nearest to the clocks' own */
    for (uint32_t at = 0, k; at < words; at += k ? k : 1)
        if ((k = record_at(w + 4 * at, words - at, &message)) != 0) {
            uint32_t t = record_ms(w + 4 * at);
            if (!any || (int32_t)(t - newest) > 0)
                newest = t;
            any = true;
        }
    skew = ms - newest;
    if (any && (!d->clocked || (int32_t)(skew - d->skew) < 0)) {
        d->skew = skew;
        d->clocked = true;
    }
    for (uint32_t at = 0, k; at < words; at += k ? k : 1) {
        struct mdm_diag_record r;
        bool numbers;
        if ((k = record_at(w + 4 * at, words - at, &message)) == 0)
            continue;
        memset(&r, 0, sizeof(r));
        r.hash = get_le32(w + 4 * at + 8);
        numbers = is_listed(traced, (uint32_t)TRACED, r.hash);
        if (!numbers && !is_listed(heard, (uint32_t)HEARD, r.hash)) {
            count_unlisted(d, r.hash);
            continue;
        }
        r.ms = record_ms(w + 4 * at) + d->skew;
        r.kind = numbers ? 3 : 4;
        r.size = 4;
        for (uint32_t i = 0; numbers && i + 3 < k && i < MDM_DIAG_ARGS; i++, r.n++)
            r.a[i] = get_le32(w + 4 * (at + 3 + i));
        if (numbers)
            d->traced++;
        else
            d->heard++;
        if (d->p->diag_keep)
            d->p->diag_keep(d->p->ctx, &r);
    }
}

static void take_frame(struct mdm_diag *d, uint32_t ms)
{
    const uint8_t *f = d->frame;
    uint32_t n = d->used - 2;
    uint16_t crc = mdm_diag_crc(f, n);
    d->frames++;
    if (f[n] != (uint8_t)crc || f[n + 1] != (uint8_t)(crc >> 8)) {
        d->damaged++;
        return;
    }
    if (f[0] == 0x98 && n > 12) {
        f += 8;
        n -= 8;
    }
    count_answer(d, f[0]);
    if (f[0] == 0x99 && n >= 16)
        take_terse_message(d, f, n, ms);
    else if (f[0] == 0x79 && n >= 22)
        log_message_source(d, f, n, ms);
    else if (f[0] == 0x9d && n >= 8)
        take_trace_packet(d, f, n, ms);
    else if (f[0] == 0x4b && n >= 8 && f[1] == 68) /* the answer to a request for the trace stream */
        mdm_say(d->p, "diag: the trace stream's answer: status %u (0 done, 1 not accepted, 3 logging off)",
                get_le32(f + 4));
    else if (f[0] == 0x7d && n >= 8 && f[1] == 0x04) /* the answer to a mask: which subsystems, and 1 = taken */
        mdm_say(d->p, "diag: the mask of subsystems %u to %u: status %u", f[2] | f[3] << 8, f[4] | f[5] << 8, f[6]);
    else if (f[0] >= 0x13 && f[0] <= 0x15 && n >= 2) /* bad command, bad parameters, bad length: the request follows */
        mdm_say(d->p, "diag: the modem refuses a request that begins %#x (its answer %#x)", f[1], f[0]);
}

/* what came on channel 5, in any pieces */
void mdm_diag_packet(struct mdm_diag *d, const uint8_t *data, uint32_t n, uint32_t ms)
{
    for (uint32_t i = 0; i < n; i++) {
        uint8_t b = data[i];
        if (b == 0x7e) {
            if (d->over)
                d->too_long++;
            else if (d->used > 3)
                take_frame(d, ms);
            d->used = 0;
            d->escaped = d->over = false;
        } else if (b == 0x7d) {
            d->escaped = true;
        } else {
            if (d->escaped) {
                b ^= 0x20;
                d->escaped = false;
            }
            if (d->used < sizeof(d->frame))
                d->frame[d->used++] = b;
            else
                d->over = true;
        }
    }
}

/* the counts, in one line of the log */
void mdm_diag_say(const struct mdm_diag *d)
{
    char kinds[MDM_DIAG_KINDS * 16 + 1];
    uint32_t used = 0;
    kinds[0] = 0;
    for (unsigned i = 0; i < MDM_DIAG_KINDS && d->kinds[i].count; i++)
        used += (uint32_t)snprintf_mdm(kinds + used, sizeof(kinds) - used, " %x:%u", d->kinds[i].command,
                                       d->kinds[i].count);
    mdm_say(
        d->p,
        "diag: %s; %u frames, %u on the list of %u, %u by number only, %u by place only, %u cut, %u damaged, %u too long; first bytes:%s (+%u)",
        d->on ? "asking" : "not asking", d->frames, d->kept, mdm_diag_allow_count(), d->bare, d->places, d->dropped,
        d->damaged, d->too_long, kinds, d->other_kinds);
    if (d->traces || d->tracing) {
        kinds[used = 0] = 0;
        for (unsigned i = 0; i < 32 && used + 16 < sizeof(kinds); i++)
            if (d->trace_kinds[i])
                used += (uint32_t)snprintf_mdm(kinds + used, sizeof(kinds) - used, " %u:%u", i, d->trace_kinds[i]);
        mdm_say(
            d->p,
            "diag: trace stream %s; %u packets, %u messages on the list of %u, %u by number only, %u of others; packet kinds:%s",
            d->tracing ? "on" : "off", d->traces, d->traced, mdm_trace_allow_count(), d->heard, d->unheard, kinds);
        kinds[used = 0] = 0;
        for (unsigned i = 0; i < MDM_TRACE_ODD && d->odd[i].count && used + 16 < sizeof(kinds); i++)
            used +=
                (uint32_t)snprintf_mdm(kinds + used, sizeof(kinds) - used, " %x:%u", d->odd[i].number, d->odd[i].count);
        if (used)
            mdm_say(d->p, "diag: trace stream: others, number and count:%s", kinds);
    }
}
