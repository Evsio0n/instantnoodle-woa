/* SPDX-License-Identifier: MIT */
/* The parts for calls and messages that need no modem, against made-up values: which
 * numbers the driver dials (none an emergency number can pass as), the dial's refusal at the request itself, what the
 * services say by themselves kept and handed over, and the audio DSP's road (core/sat.c): its hello, its requests done
 * and answered, the modem's going. hk_mhi's functions are recorders here. */
#include "core/mdm.h"
#include "core/qrtr.h"
#include "core/sat.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c)                                                \
    do {                                                        \
        if (!(c)) {                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            exit(1);                                            \
        }                                                       \
    } while (0)

static unsigned nsent;

int hk_mhi_send(struct hk_mhi *h, unsigned ch, const void *d, size_t n)
{
    nsent++;
    return 0;
}

static struct {
    bool event;
    uint32_t id;
    uint64_t base, size;
} context[8];

static struct {
    uint32_t number;
    bool start;
} command[8];

static unsigned contexts, commands;
static int context_result, command_result;

int hk_mhi_sat_context(struct hk_mhi *h, bool event, uint32_t id, uint64_t base, uint64_t size)
{
    context[contexts % 8].event = event;
    context[contexts % 8].id = id;
    context[contexts % 8].base = base;
    context[contexts % 8].size = size;
    contexts++;
    return context_result;
}

int hk_mhi_sat_command(struct hk_mhi *h, uint32_t number, bool start)
{
    command[commands % 8].number = number;
    command[commands % 8].start = start;
    commands++;
    return command_result;
}

static unsigned lines;

static void say(void *c, const char *line) { lines++; }
static struct mdm_platform plat = {.say = say, .bar_address = 0x40100000ull, .dma_start = 0, .dma_stop = 0xffffffffull};

static uint32_t g16(const uint8_t *c) { return (uint32_t)(c[0] | c[1] << 8); }

static uint32_t g32(const uint8_t *c) { return g16(c) | g16(c + 2) << 16; }

static uint64_t g64(const uint8_t *c) { return (uint64_t)g32(c) | (uint64_t)g32(c + 4) << 32; }

static void p16(uint8_t *c, uint32_t v)
{
    c[0] = (uint8_t)v;
    c[1] = (uint8_t)(v >> 8);
}

static void p32(uint8_t *c, uint32_t v)
{
    p16(c, v);
    p16(c + 2, v >> 16);
}

static void p64(uint8_t *c, uint64_t v)
{
    p32(c, (uint32_t)v);
    p32(c + 4, (uint32_t)(v >> 32));
}

/* an element of a DSP's command: the pointer, the size, the type, the number, the event flag */
static void element(uint8_t *e, uint64_t pointer, uint32_t size, uint32_t type, uint32_t number, uint32_t event)
{
    p64(e, pointer);
    p32(e + 8, size);
    p32(e + 12, number << 24 | type << 16 | event);
}

int main(void)
{
    static struct mdm_qrtr q;
    static struct mdm_sat s;
    static struct mdm_qmi_event e;
    static uint8_t m[MDM_SAT_MESSAGE], out[MDM_SAT_MESSAGE];
    uint32_t k;

    /* numbers: any but the emergency ones (also behind a prefix), codes for the network and what is no number */
    {
        static const char *const no[] = {"",
                                         "08",
                                         "000",
                                         "110",
                                         "112",
                                         "118",
                                         "119",
                                         "120",
                                         "122",
                                         "911",
                                         "992",
                                         "995",
                                         "999",
                                         "+112",
                                         "#31#112",
                                         "*31#999",
                                         "*112",
                                         "*100#",
                                         "*#06#",
                                         "#",
                                         "*",
                                         "1234567a",
                                         "12 345 678",
                                         "++12345678",
                                         "12345+678",
                                         "123456789012345678901",
                                         "112;",
                                         "+",
                                         "tel:12345678",
                                         "#+112"};
        static const char *const yes[] = {"0",        "100",      "1000",         "10086",
                                          "1122",     "1129",     "9112",         "123456",
                                          "+123456",  "*98",      "#31#12345678", "1234567",
                                          "+1234567", "12345678", "+12345678901", "12345678901234567890"};
        for (unsigned i = 0; i < sizeof(no) / sizeof(no[0]); i++)
            CHECK(!mdm_dial_allowed(no[i], (uint32_t)strlen(no[i])));
        for (unsigned i = 0; i < sizeof(yes) / sizeof(yes[0]); i++)
            CHECK(mdm_dial_allowed(yes[i], (uint32_t)strlen(yes[i])));
        CHECK(mdm_ussd_allowed("*100#", 5) && mdm_ussd_allowed("*#100*1#", 8) && mdm_ussd_allowed("1#", 2) &&
              !mdm_ussd_allowed("#", 1) && !mdm_ussd_allowed("*100", 4) && !mdm_ussd_allowed("*1a#", 4) &&
              !mdm_ussd_allowed("+1#", 3) && !mdm_ussd_allowed("", 0));
        CHECK(mdm_ussd_answer_allowed("1", 1) && mdm_ussd_answer_allowed("yes 2", 5) &&
              !mdm_ussd_answer_allowed("", 0) && !mdm_ussd_answer_allowed("a\nb", 3));
    }
    printf("ok numbers\n");

    /* the request itself: a dial that is not let through never leaves; one that is finds no service here */
    mdm_qrtr_init(&q, &plat, NULL, 20);
    {
        uint8_t t[32] = {0x01, 3, 0, '1', '1', '2'};
        CHECK(mdm_qmi_request(&q, 9, 0x0020, t, 6) == EINVAL && nsent == 0);
        memcpy(t,
               "\x01\x05\x00"
               "10086",
               8);
        CHECK(mdm_qmi_request(&q, 9, 0x0020, t, 8) == ENOENT_MDM); /* (short numbers are let through) */
        memcpy(t,
               "\x01\x05\x00"
               "*100#",
               8);
        CHECK(mdm_qmi_request(&q, 9, 0x0020, t, 8) == EINVAL);
        memcpy(t, "\x01\x07\x00\x01\x05*100#", 10);
        CHECK(mdm_qmi_request(&q, 9, 0x0043, t, 10) == ENOENT_MDM && mdm_qmi_request(&q, 9, 0x003a, t, 10) == EINVAL &&
              mdm_qmi_request(&q, 9, 0x0043, t, 9) == EINVAL);
        t[3] = 3;
        CHECK(mdm_qmi_request(&q, 9, 0x0043, t, 10) == EINVAL);
        memcpy(t,
               "\x01\x08\x00"
               "12345678",
               11);
        CHECK(mdm_qmi_request(&q, 9, 0x0020, t, 11) == ENOENT_MDM);
        t[1] = 7;
        CHECK(mdm_qmi_request(&q, 9, 0x0020, t, 11) == EINVAL); /* (the length does not cover the request) */
        t[1] = 8;
        t[11] = 0x10;
        t[12] = 1;
        t[13] = 0;
        t[14] = 9;
        CHECK(mdm_qmi_request(&q, 9, 0x0020, t, 15) == EINVAL); /* (another TLV, such as a call type: not sent) */
        t[0] = 0x10;
        CHECK(mdm_qmi_request(&q, 9, 0x0020, t, 11) == EINVAL);
        CHECK(mdm_qmi_request(&q, 9, 0x0020, NULL, 0) == EINVAL && nsent == 0);
        /* call events and the message service's four requests are let through; its others are not */
        CHECK(mdm_qmi_request(&q, 9, 0x0003, NULL, 0) == ENOENT_MDM &&
              mdm_qmi_request(&q, 5, 0x0001, NULL, 0) == ENOENT_MDM);
        CHECK(mdm_qmi_request(&q, 5, 0x0020, NULL, 0) == ENOENT_MDM &&
              mdm_qmi_request(&q, 5, 0x0022, NULL, 0) == ENOENT_MDM);
        CHECK(mdm_qmi_request(&q, 5, 0x0037, NULL, 0) == ENOENT_MDM);
        CHECK(mdm_qmi_request(&q, 5, 0x0024, NULL, 0) == EINVAL && mdm_qmi_request(&q, 5, 0x0032, NULL, 0) == EINVAL);
        CHECK(mdm_qmi_request(&q, 5, 0x0035, NULL, 0) == EINVAL && mdm_qmi_request(&q, 9, 0x0028, NULL, 0) == EINVAL);
    }
    printf("ok requests\n");

    /* indications: the router's hello, the voice service announced at node 3 port 0x30, then what it says by itself */
    {
        uint8_t hello[16 + 20] = {3, 2, 0, 0, 20, 0, 0, 0, 2, 0, 0xfe, 0xff, 1, 0, 0xfe, 0xff};
        uint8_t server[16 + 20] = {3, 4, 0, 0, 20, 0, 0, 0, 2, 0, 0xfe, 0xff, 1, 0, 0x00, 0x40};
        uint8_t pk[16 + 7 + 700] = {3, 1, 0, 0, 0, 0, 0, 0, 3, 0, 0x30, 0, 1, 0, 0x00, 0x40};
        uint32_t w[5] = {2, 0, 0, 0, 0};
        memcpy(hello + 16, w, 20);
        mdm_qrtr_packet(&q, hello, sizeof(hello));
        w[0] = 4;
        w[1] = 9;
        w[2] = 1;
        w[3] = 3;
        w[4] = 0x30;
        memcpy(server + 16, w, 20);
        mdm_qrtr_packet(&q, server, sizeof(server));
        CHECK(q.servers == 1 && !mdm_qmi_event(&q, &e));
        /* an indication (type 4) of 0x2e with 10 bytes */
        pk[16] = 4;
        pk[17] = 1;
        pk[18] = 0;
        pk[19] = 0x2e;
        pk[20] = 0;
        pk[21] = 10;
        pk[22] = 0;
        memcpy(pk + 23, "\x01\x07\x00\x01\x01\x02\x02\x02\x04\x00", 10);
        p32(pk + 4, 17);
        mdm_qrtr_packet(&q, pk, 16 + 17);
        CHECK(q.event_in == 1 && mdm_qmi_event(&q, &e) && e.service == 9 && e.message == 0x2e && e.length == 10 &&
              e.tlvs[3] == 1 && e.tlvs[9] == 0);
        CHECK(!mdm_qmi_event(&q, &e) && q.event[0].length == 0 &&
              q.event[0].tlvs[3] == 0); /* (wiped where it was kept) */
        /* from a port no service was announced at: not kept, not counted */
        pk[10] = 0x31;
        mdm_qrtr_packet(&q, pk, 16 + 17);
        CHECK(q.event_in == 1 && q.event_dropped == 0);
        pk[10] = 0x30;
        /* cut short: not kept */
        mdm_qrtr_packet(&q, pk, 16 + 12);
        CHECK(q.event_in == 1);
        /* too long to keep: dropped and counted */
        pk[21] = (uint8_t)(MDM_QMI_EVENT + 1);
        pk[22] = (uint8_t)((MDM_QMI_EVENT + 1) >> 8);
        p32(pk + 4, 7 + MDM_QMI_EVENT + 1);
        mdm_qrtr_packet(&q, pk, 16 + 7 + MDM_QMI_EVENT + 1);
        CHECK(q.event_in == 1 && q.event_dropped == 1);
        /* more than the slots: the first eight kept in order, the rest dropped */
        pk[21] = 10;
        pk[22] = 0;
        p32(pk + 4, 17);
        for (unsigned i = 0; i < MDM_QMI_EVENTS + 3; i++) {
            pk[26] = (uint8_t)(i + 1);
            mdm_qrtr_packet(&q, pk, 16 + 17);
        }
        CHECK(q.event_in - q.event_out == MDM_QMI_EVENTS && q.event_dropped == 4);
        for (unsigned i = 0; i < MDM_QMI_EVENTS; i++)
            CHECK(mdm_qmi_event(&q, &e) && e.tlvs[3] == i + 1);
        CHECK(!mdm_qmi_event(&q, &e));
        /* a response (type 2) nobody waits for is not an indication */
        pk[16] = 2;
        mdm_qrtr_packet(&q, pk, 16 + 17);
        CHECK(!mdm_qmi_event(&q, &e));
    }
    printf("ok indications\n");

    /* the DSP's road */
    mdm_sat_init(&s, &plat, NULL);
    CHECK(mdm_sat_gone(&s, out, sizeof(out)) == 0); /* (no hello yet: nothing to take back) */
    CHECK(mdm_sat_hello(&s, out, 71) == 0 && !s.hello);
    k = mdm_sat_hello(&s, out, sizeof(out));
    CHECK(k == 24 + 48 && s.hello && g16(out) == 1 && g16(out + 2) == 0 && g16(out + 4) == 0xe && g16(out + 6) == 1 &&
          g16(out + 8) == 0xffff && g16(out + 10) == 48);
    CHECK(g32(out + 12) == (0x0306u << 16 | 2u << 12 | 1u << 4) && g64(out + 16) == 0);
    CHECK(g64(out + 24) == 0x40100000ull && g32(out + 32) == (4u << 16 | 1) && g32(out + 36) == 0x6eu << 16);
    CHECK(g64(out + 40) == 0 && g32(out + 48) == 2u << 24 && g32(out + 52) == 0x20u << 16);
    CHECK(g64(out + 56) == 0 && g32(out + 64) == 2u << 24 && g32(out + 68) == 0x40u << 16);
    /* a command of six elements: memory inside the window, memory past it, a channel's context, an event ring's,
       a channel started, one reset */
    memset(m, 0, sizeof(m));
    p16(m, 1);
    p16(m + 4, 0xc);
    p16(m + 6, 0x1234);
    p16(m + 8, 0xffff);
    p16(m + 10, 7 * 16);
    p32(m + 12, 0x0306u << 16 | 2u << 12 | 1u << 4);
    element(m + 24, 0x8a001000ull, 0x4000, 0x65, 0, 0);
    element(m + 40, 0xfffff000ull, 0x2000, 0x65, 0, 0);
    element(m + 56, 0x8a002000ull, 0x400, 0x64, 50, 0);
    element(m + 72, 0x8a003000ull, 0x800, 0x64, 4, 1);
    element(m + 88, 0, 0, 0x12, 51, 0);
    element(m + 104, 0, 0, 0x10, 50, 0);
    element(m + 120, 0x1000, 0x1000, 0x77, 0, 0);
    k = mdm_sat_message(&s, m, 24 + 7 * 16, out, sizeof(out));
    CHECK(k == 24 + 7 * 16 && g16(out + 4) == 0xe && g16(out + 6) == 2 && g16(out + 8) == 0x1234 &&
          g16(out + 10) == 7 * 16);
    CHECK(g64(out + 24) == 0x8a001000ull && g32(out + 32) == 1u << 24 && g32(out + 36) == 0x21u << 16);
    CHECK(g64(out + 40) == 0 && g32(out + 48) == 0x11u << 24 && g32(out + 52) == 0x21u << 16);
    CHECK(g64(out + 56) == 0 && g32(out + 64) == 1u << 24 && g32(out + 80) == 1u << 24 && g32(out + 96) == 1u << 24 &&
          g32(out + 112) == 1u << 24);
    CHECK(g32(out + 128) == 0x11u << 24 && g32(out + 132) == 0x21u << 16);
    CHECK(contexts == 2 && !context[0].event && context[0].id == 50 && context[0].base == 0x8a002000ull &&
          context[0].size == 0x400);
    CHECK(context[1].event && context[1].id == 4 && context[1].base == 0x8a003000ull && context[1].size == 0x800);
    CHECK(commands == 2 && command[0].number == 51 && command[0].start && command[1].number == 50 && !command[1].start);
    CHECK(s.maps == 1 && s.contexts == 2 && s.starts == 1 && s.resets == 1 && s.refused == 2 && s.answers == 1);
    /* what the modem's side refuses is answered as refused; a reset is always "done" */
    context_result = command_result = EINVAL;
    p16(m + 10, 3 * 16);
    element(m + 24, 0x8a002000ull, 0x400, 0x64, 400, 0);
    element(m + 40, 0, 0, 0x12, 51, 0);
    element(m + 56, 0, 0, 0x10, 51, 0);
    k = mdm_sat_message(&s, m, 24 + 3 * 16, out, sizeof(out));
    CHECK(k == 24 + 48 && g32(out + 32) == 0x11u << 24 && g32(out + 48) == 0x11u << 24 && g32(out + 64) == 1u << 24 &&
          g16(out + 6) == 3);
    /* memory: a size of nothing, one that wraps, one past a smaller window */
    plat.dma_start = 0x80000000ull;
    plat.dma_stop = 0x8fffffffull;
    element(m + 24, 0x8a001000ull, 0, 0x65, 0, 0);
    element(m + 40, 0xffffffffffff0000ull, 0x20000, 0x65, 0, 0);
    element(m + 56, 0x7ffff000ull, 0x2000, 0x65, 0, 0);
    k = mdm_sat_message(&s, m, 24 + 3 * 16, out, sizeof(out));
    CHECK(k && g32(out + 32) == 0x11u << 24 && g32(out + 48) == 0x11u << 24 && g32(out + 64) == 0x11u << 24 &&
          s.maps == 1);
    element(m + 24, 0x8ffff000ull, 0x1000, 0x65, 0, 0);
    p16(m + 10, 16);
    k = mdm_sat_message(&s, m, 24 + 16, out, sizeof(out));
    CHECK(k == 40 && g64(out + 24) == 0x8ffff000ull && g32(out + 32) == 1u << 24 && s.maps == 2);
    /* not messages: too short, a length that disagrees, another version, half an element, no room for the answer;
       an event of the DSP's is taken and not answered */
    CHECK(mdm_sat_message(&s, m, 20, out, sizeof(out)) == 0 && mdm_sat_message(&s, m, 24 + 32, out, sizeof(out)) == 0);
    p16(m, 2);
    CHECK(mdm_sat_message(&s, m, 24 + 16, out, sizeof(out)) == 0);
    p16(m, 1);
    p16(m + 10, 8);
    CHECK(mdm_sat_message(&s, m, 24 + 8, out, sizeof(out)) == 0);
    p16(m + 10, 16);
    CHECK(mdm_sat_message(&s, m, 24 + 16, out, 39) == 0 && s.bad == 5);
    p16(m + 4, 0xe);
    CHECK(mdm_sat_message(&s, m, 24 + 16, out, sizeof(out)) == 0 && s.bad == 5);
    /* the modem goes: one command of type 0xff, once */
    k = mdm_sat_gone(&s, out, sizeof(out));
    CHECK(k == 40 && !s.hello && g16(out + 4) == 0xc && g16(out + 8) == 0xffff && g16(out + 10) == 16 &&
          g64(out + 24) == 0 && g32(out + 32) == 0 && g32(out + 36) == 0xffu << 16);
    CHECK(mdm_sat_gone(&s, out, sizeof(out)) == 0);
    /* the sequence number passes 0xffff by: after 0xfffe comes 0 */
    s.seq = 0xfffd;
    CHECK(mdm_sat_hello(&s, out, sizeof(out)) && g16(out + 6) == 0xfffe);
    s.hello = false;
    CHECK(mdm_sat_hello(&s, out, sizeof(out)) && g16(out + 6) == 0);
    printf("PASS test_phone (%u lines said)\n", lines);
    return 0;
}
