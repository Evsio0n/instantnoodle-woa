/* SPDX-License-Identifier: MIT */
/* test_diag: the reader of core/diag.c against frames built here: the checksum against its known value, a request's
   escapes, an allowed message kept with its numbers, one not on the list dropped, a damaged one, one in pieces, one
   behind the 0x98 wrapper, one too long, the three masks asked and taken back, the mask's answer said. */
#include "core/mdm.h"
#include "core/diag.h"
#include "core/sat.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>

static struct mdm_diag_record kept[32];
static uint32_t keeps, sends, said;
static uint8_t sent[16][64];
static uint32_t sent_n[16], full = 8;
static char last[256], line_before[256];

static void say(void *ctx, const char *line)
{
    (void)ctx;
    said++;
    memcpy(line_before, last, sizeof(last));
    snprintf(last, sizeof(last), "%s", line);
}

static void keep(void *ctx, const struct mdm_diag_record *r)
{
    (void)ctx;
    if (keeps < 32)
        kept[keeps] = *r;
    keeps++;
}

int hk_mhi_send(struct hk_mhi *h, unsigned ch, const void *data, size_t n)
{
    (void)h;
    const uint8_t *w = data;
    uint32_t o = 0;
    if (ch != MDM_DIAG_UL || sends >= full || n > 64 || n < 4 || w[n - 1] != 0x7e)
        return EIO;
    for (size_t i = 0; i + 1 < n; i++) /* kept as the request was before its escapes, its checksum at the end */
        sent[sends][o++] = w[i] == 0x7d ? (uint8_t)(w[++i] ^ 0x20) : w[i];
    if (o < 3 || (sent[sends][o - 2] | sent[sends][o - 1] << 8) != mdm_diag_crc(sent[sends], o - 2))
        return EIO;
    sent_n[sends++] = o - 2;
    return 0;
}

#define CHECK(x)                                               \
    do {                                                       \
        if (!(x)) {                                            \
            printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x); \
            exit(1);                                           \
        }                                                      \
    } while (0)

/* a terse message as the modem frames it; returns the wire length */
static uint32_t terse(uint8_t *wire, uint32_t hash, uint8_t size, uint8_t many, const uint32_t *a, bool wrap,
                      bool damage)
{
    uint8_t f[80];
    uint32_t n = 0;
    if (wrap) {
        f[n++] = 0x98;
        for (int i = 0; i < 7; i++)
            f[n++] = (uint8_t)(0x7d + i);
    } /* (a wrapper with bytes that need escapes) */
    uint32_t at = n;
    memset(f + at, 0, 18);
    f[at] = 0x99;
    f[at + 2] = (uint8_t)(size << 4 | many);
    f[at + 12] = (uint8_t)hash;
    f[at + 13] = (uint8_t)(hash >> 8);
    f[at + 14] = (uint8_t)(hash >> 16);
    f[at + 15] = (uint8_t)(hash >> 24);
    n = at + 18;
    for (uint32_t i = 0; i < many; i++)
        for (uint32_t b = 0; b < size; b++)
            f[n++] = (uint8_t)(a[i] >> (8 * b));
    n = mdm_diag_frame(wire, 200, f, n);
    if (damage)
        wire[1] ^= 1;
    return n;
}

int main(void)
{
    static struct mdm_platform p;
    static struct mdm_diag d;
    uint8_t wire[2 * 17000], out[16];
    uint32_t n, on_list, off_list = 0x12345678u, a[4] = {7, 0x7e7d, 0xfffffffeu, 3};
    p.say = say;
    p.diag_keep = keep;
    CHECK(mdm_diag_crc((const uint8_t *)"123456789", 9) == 0x906e); /* CRC-16/X-25's check value */
    n = mdm_diag_frame(out, sizeof(out), (const uint8_t *)"\x7e\x01\x7d", 3);
    CHECK(n == 8 && out[0] == 0x7d && out[1] == 0x5e && out[2] == 1 && out[3] == 0x7d && out[4] == 0x5d &&
          out[7] == 0x7e);
    CHECK(mdm_diag_frame(out, 4, (const uint8_t *)"\x7e\x01\x7d", 3) == 0);
    if (mdm_diag_allow_count() == 0) {
        printf("ok (no list on this computer: nothing can be kept; only framing was tested)\n");
        return 0;
    }
    on_list = mdm_diag_allow_at(mdm_diag_allow_count() / 2);
    CHECK(mdm_diag_allowed(on_list) && mdm_diag_allowed(mdm_diag_allow_at(0)) &&
          mdm_diag_allowed(mdm_diag_allow_at(mdm_diag_allow_count() - 1)));
    CHECK(!mdm_diag_allowed(off_list) && !mdm_diag_allowed(0xffffffffu) && !mdm_diag_allowed(0));
    for (uint32_t i = 1; i < mdm_diag_allow_count(); i++)
        CHECK(mdm_diag_allow_at(i - 1) < mdm_diag_allow_at(i));
    mdm_diag_init(&d, &p, NULL);

    n = terse(wire, on_list, 4, 4, a, false, false); /* kept, with an escape inside a number */
    mdm_diag_packet(&d, wire, n, 1000);
    CHECK(keeps == 1 && kept[0].hash == on_list && kept[0].ms == 1000 && kept[0].n == 4 && kept[0].size == 4);
    CHECK(kept[0].a[0] == 7 && kept[0].a[1] == 0x7e7d && kept[0].a[2] == 0xfffffffeu && kept[0].a[3] == 3);
    n = terse(wire, off_list, 4, 4, a, false, false); /* not on the list */
    mdm_diag_packet(&d, wire, n, 1001);
    CHECK(keeps == 2 && d.bare == 1 && kept[1].kind == 1 && kept[1].hash == off_list && kept[1].n == 0 &&
          kept[1].ms == 1001);
    for (uint32_t i = 0; i < MDM_DIAG_ARGS; i++)
        CHECK(kept[1].a[i] == 0);                   /* none of its numbers */
    keeps = 1;                                      /* (the checks below count the listed ones) */
    n = terse(wire, on_list, 4, 4, a, false, true); /* damaged on the way */
    mdm_diag_packet(&d, wire, n, 1002);
    CHECK(keeps == 1 && d.damaged == 1);
    n = terse(wire, on_list, 2, 2, a, true, false); /* behind the wrapper, 16-bit numbers, in three pieces */
    mdm_diag_packet(&d, wire, 3, 1003);
    mdm_diag_packet(&d, wire + 3, 9, 1003);
    mdm_diag_packet(&d, wire + 12, n - 12, 1004);
    CHECK(keeps == 2 && kept[1].n == 2 && kept[1].size == 2 && kept[1].a[0] == 7 && kept[1].a[1] == 0x7e7d &&
          kept[1].ms == 1004);
    n = terse(wire, on_list, 4, 15, (uint32_t[15]){1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}, false,
              false); /* more numbers than a record holds */
    mdm_diag_packet(&d, wire, n, 1005);
    CHECK(keeps == 3 && kept[2].n == MDM_DIAG_ARGS && kept[2].a[7] == 8);
    n = terse(wire, on_list, 4, 4, a, false, false); /* says four numbers, carries two: the two are kept */
    {
        uint8_t f[26];
        uint16_t c;
        uint32_t at = 0;
        memset(f, 0, sizeof(f));
        f[0] = 0x99;
        f[2] = 0x44;
        f[12] = (uint8_t)on_list;
        f[13] = (uint8_t)(on_list >> 8);
        f[14] = (uint8_t)(on_list >> 16);
        f[15] = (uint8_t)(on_list >> 24);
        f[18] = 5;
        f[22] = 6;
        (void)c;
        (void)at;
        n = mdm_diag_frame(wire, 200, f, sizeof(f));
        mdm_diag_packet(&d, wire, n, 1006);
        CHECK(keeps == 4 && kept[3].n == 2 && kept[3].a[0] == 5 && kept[3].a[1] == 6);
    }
    memset(wire, 0x55, 16999);
    wire[16999] = 0x7e; /* too long for the frame buffer */
    mdm_diag_packet(&d, wire, 17000, 1007);
    CHECK(d.too_long == 1 && keeps == 4);
    n = terse(wire, on_list, 1, 1, a, false, false); /* and the reader goes on after it */
    mdm_diag_packet(&d, wire, n, 1008);
    CHECK(keeps == 5 && kept[4].a[0] == 7);
    n = mdm_diag_frame(wire, 200, (const uint8_t *)"\x7d\x04\x88\x13\x88\x13\x01\x00\xff\xff\xff\xff",
                       12); /* a mask's answer */
    said = 0;
    mdm_diag_packet(&d, wire, n, 1009);
    CHECK(said == 1 && strstr(last, "5000 to 5000: status 1"));
    n = mdm_diag_frame(wire, 200, (const uint8_t *)"\x13\x7d\x04", 3); /* a refusal */
    said = 0;
    mdm_diag_packet(&d, wire, n, 1010);
    CHECK(said == 1 && strstr(last, "refuses"));
    { /* a message with its text: only where it came from is kept */
        uint8_t f[64];
        uint32_t at = 0, fnv = 2166136261u;
        const char *file = "a_file.c";
        memset(f, 0, sizeof(f));
        f[0] = 0x79;
        f[2] = 1;
        f[12] = 0x34;
        f[13] = 0x12;
        f[14] = 0x88;
        f[15] = 0x13;
        f[16] = 2; /* (line, subsystem, then its mask) */
        f[20] = 0xAA;
        f[21] = 0xBB;
        f[22] = 0xCC;
        f[23] = 0xDD; /* its one number */
        at = 24;
        memcpy(f + at, "secret %d", 10);
        at += 10;
        memcpy(f + at, file, 9);
        at += 9;
        for (const char *c = file; *c; c++)
            fnv = (fnv ^ (uint8_t)*c) * 16777619u;
        n = mdm_diag_frame(wire, 200, f, at);
        said = 0;
        mdm_diag_packet(&d, wire, n, 1011);
        CHECK(said == 0 && keeps == 6 && d.places == 1 && kept[5].kind == 2 && kept[5].hash == fnv &&
              kept[5].a[0] == 0x1234 && kept[5].a[1] == 5000 && kept[5].n == 2);
        for (uint32_t i = 2; i < MDM_DIAG_ARGS; i++)
            CHECK(kept[5].a[i] == 0);
        CHECK(!memmem(&kept[5], sizeof(kept[5]), "secret", 6) && kept[5].a[0] != 0xDDCCBBAAu &&
              kept[5].a[1] != 0xDDCCBBAAu);
        n = mdm_diag_frame(wire, 200, f, 26); /* cut short: no file name */
        mdm_diag_packet(&d, wire, n, 1012);
        CHECK(keeps == 6 && d.dropped == 1);
        keeps = 5;
    }

    CHECK(mdm_diag_switch(&d, true) == 0 && d.on && sends == 4 && sent[0][0] == 0x1c && sent_n[0] == 1);
    CHECK(sent[1][0] == 0x7d && sent[1][1] == 0x04 && sent[1][2] == 91 && sent[1][3] == 0 && sent[1][4] == 91 &&
          sent[1][8] == 0xff);
    CHECK(sent[2][2] == 0x88 && sent[2][3] == 0x13 && sent[3][2] == 0x8d && sent[3][3] == 0x13 && sent[3][11] == 0xff);
    for (uint32_t i = 0; i < sends; i++) { /* none of them is the request for every subsystem */
        CHECK(!(sent[i][0] == 0x7d && sent[i][1] == 0x05));
        CHECK(i == 0 || sent_n[i] == 12);
    }
    CHECK(mdm_diag_switch(&d, false) == 0 && !d.on && sends == 7 && sent[4][8] == 0 && sent[6][11] == 0);
    CHECK(mdm_diag_switch(&d, true) == EIO && !d.on); /* the link refuses: not "asking" */
    said = 0;
    mdm_diag_say(&d);
    CHECK(said == 1 && strstr(last, "5 on the list") && strstr(last, "1 by number only") &&
          strstr(last, "1 by place only") && strstr(last, "1 cut") && strstr(last, "1 damaged") &&
          strstr(last, "1 too long") && strstr(last, " 99:"));
    if (mdm_trace_allow_count()) { /* the trace stream */
        static const uint8_t on[] = {0x4b, 0x44, 0x01, 0x90, 5, 0, 0,  0, 1,    0, 0,  0, 0, 0,
                                     0,    0,    2,    0,    0, 0, 52, 0, 0x1e, 0, 89, 0, 3, 0},
                             send[] = {0x4b, 0x44, 0x01, 0x90, 5, 0, 0,  0, 2, 0, 0,  0, 0x0e, 0,
                                       0,    0,    2,    0,    0, 0, 52, 0, 2, 0, 89, 0, 2,    0},
                             flush4[] = {0x4b, 0x44, 0x01, 0x90, 2, 0, 0, 0, 5, 0, 0, 0, 89, 0, 1, 0},
                             off[] = {0x4b, 0x44, 0x01, 0x90, 3, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        uint32_t yes = mdm_trace_allow_at(mdm_trace_allow_count() / 2), only = mdm_trace_heard_at(0), w[64], k = 0,
                 before = keeps;
        uint8_t f[8 + sizeof(w)];
        sends = 0;
        full = 16;
        CHECK(mdm_diag_trace(&d, MDM_TRACE_ON) == 0 && d.tracing && sends == 1 && sent_n[0] == sizeof(on) &&
              !memcmp(sent[0], on, sizeof(on)));
        CHECK(mdm_diag_trace(&d, MDM_TRACE_SEND) == 0 && sends == 2 && sent_n[1] == sizeof(send) &&
              !memcmp(sent[1], send, sizeof(send)));
        CHECK(mdm_diag_trace(&d, MDM_TRACE_FLUSH) == 0 && sends == 5 && sent_n[4] == sizeof(flush4) &&
              !memcmp(sent[4], flush4, sizeof(flush4)) && d.tracing);
        CHECK(mdm_diag_trace(&d, MDM_TRACE_OFF) == 0 && !d.tracing && sends == 6 && sent_n[5] == sizeof(off) &&
              !memcmp(sent[5], off, sizeof(off)));
        CHECK(yes != 0xffffffffu && only != 0xffffffffu && yes >= 0xf92e4000u && only >= 0xf92e4000u);
        for (uint32_t i = 1; i < mdm_trace_allow_count(); i++)
            CHECK(mdm_trace_allow_at(i - 1) < mdm_trace_allow_at(i));
        /* five records and a word that begins none: allowed with two numbers; heard with one; of others; time only;
         * allowed with 12 */
        uint64_t t = 0x0001000002000ull * 19200u;
#define WORD0(n, kind) ((n) | (kind) << 4 | (uint32_t)(t >> 32) << 16)
        w[k++] = WORD0(5, 1);
        w[k++] = (uint32_t)t;
        w[k++] = yes;
        w[k++] = 0x7e7d;
        w[k++] = 9;
        t += 10 * 19200;
        w[k++] = WORD0(4, 1);
        w[k++] = (uint32_t)t;
        w[k++] = only;
        w[k++] = 0xDDCCBBAAu;
        w[k++] = 0;
        t += 10 * 19200;
        w[k++] = WORD0(4, 1);
        w[k++] = (uint32_t)t;
        w[k++] = 0xfa166760u;
        w[k++] = 0xDDCCBBAAu;
        t += 10 * 19200;
        w[k++] = WORD0(15, 1);
        w[k++] = (uint32_t)t;
        w[k++] = yes;
        for (uint32_t i = 0; i < 12; i++)
            w[k++] = 100 + i;
        w[k++] = WORD0(9, 1);
        w[k++] = (uint32_t)t;
        w[k++] = yes; /* cut: says nine words, three are here */
        memset(f, 0, 8);
        f[0] = 0x9d;
        f[4] = (uint8_t)(4 * k);
        for (uint32_t i = 0; i < k; i++)
            for (uint32_t b = 0; b < 4; b++)
                f[8 + 4 * i + b] = (uint8_t)(w[i] >> (8 * b));
        n = mdm_diag_frame(wire, sizeof(wire), f, 8 + 4 * k);
        mdm_diag_packet(&d, wire, n, 5000);
        CHECK(d.traces == 1 && d.traced == 2 && d.heard == 1 && d.unheard == 1 && keeps == before + 3);
        CHECK(kept[before].kind == 3 && kept[before].hash == yes && kept[before].n == 2 &&
              kept[before].a[0] == 0x7e7d && kept[before].a[1] == 9);
        CHECK(kept[before].ms == 4970 && kept[before + 1].ms == 4980 && kept[before + 2].ms == 5000);
        CHECK(kept[before + 1].kind == 4 && kept[before + 1].hash == only && kept[before + 1].n == 0);
        for (uint32_t i = 0; i < MDM_DIAG_ARGS; i++)
            CHECK(kept[before + 1].a[i] == 0);
        CHECK(kept[before + 2].n == MDM_DIAG_ARGS && kept[before + 2].a[7] == 107);
        /* one record right after four bytes, as the modem sends them by itself; and the two clocks */
        t += 10 * 19200;
        w[0] = WORD0(4, 1);
        w[1] = (uint32_t)t;
        w[2] = yes;
        w[3] = 77;
        memset(f, 0, 8);
        f[0] = 0x9d;
        f[1] = 0x25;
        f[2] = 0x80;
        f[3] = 0x12;
        for (uint32_t i = 0; i < 4; i++)
            for (uint32_t b = 0; b < 4; b++)
                f[4 + 4 * i + b] = (uint8_t)(w[i] >> (8 * b));
        n = mdm_diag_frame(wire, sizeof(wire), f, 20);
        mdm_diag_packet(&d, wire, n, 5010);
        CHECK(d.traces == 2 && d.traced == 3 && d.trace_kinds[5] == 1 && keeps == before + 4);
        CHECK(kept[before + 3].kind == 3 && kept[before + 3].hash == yes && kept[before + 3].n == 1 &&
              kept[before + 3].a[0] == 77 && kept[before + 3].ms == 5010);
        n = mdm_diag_frame(wire, sizeof(wire), f, 16); /* cut */
        mdm_diag_packet(&d, wire, n, 5011);
        CHECK(d.trace_kinds[5] == 2 && keeps == before + 4);
        f[1] = 13;
        n = mdm_diag_frame(wire, sizeof(wire), f, 20);
        mdm_diag_packet(&d, wire, n, 5012);
        CHECK(d.trace_kinds[13] == 1 && keeps == before + 4);
        n = mdm_diag_frame(wire, sizeof(wire), (const uint8_t *)"\x9d\0\0\0\xff\xff\0\0",
                           8); /* a header with nothing after it */
        mdm_diag_packet(&d, wire, n, 5001);
        CHECK(d.traces == 5 && keeps == before + 4);
        n = mdm_diag_frame(wire, sizeof(wire), (const uint8_t *)"\x4b\x44\x01\x90\x03\0\0\0", 8);
        said = 0;
        mdm_diag_packet(&d, wire, n, 5002);
        CHECK(said == 1 && strstr(last, "status 3"));
        said = 0;
        mdm_diag_say(&d);
        CHECK(said == 3 && strstr(last, "others, number and count: fa166760:1"));
        CHECK(strstr(line_before, "trace stream off; 5 packets, 3 messages on the list") &&
              strstr(line_before, "1 by number only, 1 of others; packet kinds: 0:2 5:2 13:1"));
        printf("ok trace: %s\n", line_before);
    }
    printf("ok: %s\n", last);
    printf(
        "PASS test_diag (list of %u; 5 with numbers, 1 by number only, 1 by place only, 1 cut, 1 damaged, 1 too long, 7 requests)\n",
        mdm_diag_allow_count());
    return 0;
}
