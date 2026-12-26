/* SPDX-License-Identifier: APSL-2.0 */
/*
 * The audio DSP's own road to the modem, ported from the same phone's XNU path, which follows the interface of
 * Android's drivers/bus/mhi/devices/mhi_satellite.c. A call's sound never passes
 * this processor: the DSP and the modem talk over MHI channels of the DSP's own (ADSP_0 50, ADSP_1 51, event ring 4,
 * "offload"). This side only lets them. On the DSP's GLINK channel "mhi_sat" (op8adsp.sys carries it) it says where
 * the modem is, and does what the DSP asks:
 *   0x65  memory of the DSP's made reachable for the modem. The answer is the address the modem uses. On this phone
 *         under Windows the modem's PCIe streams pass the SMMU untranslated (op8mdm.c, RouteCheck), so that is the
 *         physical address itself, as long as it lies in the window MHI was started with.
 *   0x64  a context entry of the modem's tables that says where the DSP keeps its ring (hk_mhi_sat_context)
 *   0x12  a channel started, 0x10 a channel reset (hk_mhi_sat_command)
 * A message: a header of 24 bytes (version 1.0, id 0xc command or 0xe event, our sequence number, the one answered or
 * 0xffff, the payload's bytes, the device 0306 in domain 2 bus 1 slot 0), then elements of 16 bytes (a pointer and two
 * words). An answer is the DSP's message sent back as an event, each element made a completion (code 1 done, 0x11 not).
 */
#include "mdm.h"
#include "mdm_sat.h"

#define SAT_DEVICE     (0x0306u << 16 | 2u << 12 | 1u << 4 | 0u)
#define SAT_EVENT_RING 4u
#define SAT_COMMAND    0xcu
#define SAT_EVENT      0xeu
#define SAT_DONE       1u
#define SAT_BAD        0x11u

static uint16_t get_le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t get_le64(const uint8_t *p) { return (uint64_t)get_le32(p) | (uint64_t)get_le32(p + 4) << 32; }

static void put_le16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put_le32(uint8_t *p, uint32_t v)
{
    put_le16(p, v);
    put_le16(p + 2, v >> 16);
}

static void put_le64(uint8_t *p, uint64_t v)
{
    put_le32(p, (uint32_t)v);
    put_le32(p + 4, (uint32_t)(v >> 32));
}

void mdm_sat_init(struct mdm_sat *s, const struct mdm_platform *p, struct hk_mhi *mhi)
{
    memset(s, 0, sizeof(*s));
    s->p = p;
    s->mhi = mhi;
}

/* the header of a message of `length` bytes in all */
static void put_header(struct mdm_sat *s, uint8_t *m, uint32_t id, uint32_t reply, uint32_t length)
{
    s->seq = (uint16_t)(s->seq + 1 == 0xffff ? 0 : s->seq + 1);
    put_le16(m, 1);
    put_le16(m + 2, 0);
    put_le16(m + 4, id);
    put_le16(m + 6, s->seq);
    put_le16(m + 8, reply);
    put_le16(m + 10, length - MDM_SAT_HEADER);
    put_le32(m + 12, SAT_DEVICE);
    memset(m + 16, 0, 8);
}

uint32_t mdm_sat_hello(struct mdm_sat *s, uint8_t *out, uint32_t size)
{
    uint32_t n = MDM_SAT_HEADER + 3 * 16;
    uint8_t *e = out + MDM_SAT_HEADER;
    if (size < n)
        return 0;
    memset(out, 0, n);
    /* where the modem's registers are and which event ring is the DSP's; MHI is in M0 (2); the modem runs its
       mission firmware (execution environment 2) */
    put_le64(e, s->p->bar_address);
    put_le32(e + 8, SAT_EVENT_RING << 16 | 1u);
    put_le32(e + 12, 0x6eu << 16);
    put_le32(e + 16 + 8, 2u << 24);
    put_le32(e + 16 + 12, 0x20u << 16);
    put_le32(e + 32 + 8, 2u << 24);
    put_le32(e + 32 + 12, 0x40u << 16);
    put_header(s, out, SAT_EVENT, 0xffff, n);
    s->hello = true;
    s->hellos++;
    mdm_say(s->p, "sat: hello to the DSP: where the modem is, event ring %u, M0, mission mode", SAT_EVENT_RING);
    return n;
}

uint32_t mdm_sat_gone(struct mdm_sat *s, uint8_t *out, uint32_t size)
{
    uint32_t n = MDM_SAT_HEADER + 16;
    if (!s->hello || size < n)
        return 0;
    s->hello = false;
    memset(out, 0, n);
    put_le32(out + MDM_SAT_HEADER + 12, 0xffu << 16);
    put_header(s, out, SAT_COMMAND, 0xffff, n);
    mdm_say(s->p, "sat: the DSP told that the modem has gone");
    return n;
}

uint32_t mdm_sat_message(struct mdm_sat *s, const uint8_t *m, uint32_t n, uint8_t *out, uint32_t size)
{
    uint32_t payload, id;
    if (n < MDM_SAT_HEADER || n != MDM_SAT_HEADER + (payload = get_le16(m + 10)) || get_le16(m) != 1 || payload % 16 ||
        n > size) {
        s->bad++;
        mdm_say(s->p, "sat: a message that is none (%u bytes)", n);
        return 0;
    }
    id = get_le16(m + 4);
    if (id != SAT_COMMAND) {
        if (s->said++ < 40)
            mdm_say(s->p, "sat: from the DSP: id %#x, sequence %u, %u bytes", id, get_le16(m + 6), payload);
        return 0;
    }
    memcpy(out, m, n);
    for (uint32_t i = 0; i < payload / 16; i++) {
        uint8_t *e = out + MDM_SAT_HEADER + 16 * i;
        uint64_t pointer = get_le64(e), answer = 0;
        uint32_t bytes = get_le32(e + 8), word = get_le32(e + 12), type = word >> 16 & 0xff, number = word >> 24;
        uint32_t code = SAT_BAD;
        bool event = (word & 1) != 0;
        switch (type) {
        case 0x65: /* memory for the modem to reach: inside the window, the address is its own */
            if (bytes && pointer >= s->p->dma_start && pointer + bytes - 1 <= s->p->dma_stop &&
                pointer + bytes > pointer) {
                answer = pointer;
                code = SAT_DONE;
                s->maps++;
            }
            break;
        case 0x64:
            if (hk_mhi_sat_context(s->mhi, event, number, pointer, bytes) == 0) {
                code = SAT_DONE;
                s->contexts++;
            }
            break;
        case 0x12:
            if (hk_mhi_sat_command(s->mhi, number, true) == 0) {
                code = SAT_DONE;
                s->starts++;
            }
            break;
        case 0x10:
            hk_mhi_sat_command(s->mhi, number, false);
            code = SAT_DONE;
            s->resets++;
            break;
        default:
            break;
        }
        if (code != SAT_DONE)
            s->refused++;
        /* (addresses of the DSP's own memory: sizes and outcomes are said, the addresses' top halves only) */
        if (s->said++ < 40)
            mdm_say(s->p, "sat: the DSP asks %#x: %u bytes at %#x......, id %u%s: %s", type, bytes,
                    (uint32_t)(pointer >> 24), number, event ? " (event)" : "", code == SAT_DONE ? "done" : "REFUSED");
        put_le64(e, answer);
        put_le32(e + 8, code << 24);
        put_le32(e + 12, 0x21u << 16);
    }
    put_header(s, out, SAT_EVENT, get_le16(m + 6), n);
    s->answers++;
    return n;
}
