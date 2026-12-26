/* SPDX-License-Identifier: MIT */
/* see mdm_cycle.h */
#include "mdm_cycle.h"

#define ROOT_ID          0x010b17cbu
#define END_ID           0x030617cbu
#define ATTEMPTS         3u

/* PCI configuration space */
#define COMMAND          0x04u
#define BUS_MASTER       (1u << 2)
#define CAPS             0x34u
#define CAP_PM           0x01u
#define CAP_MSI          0x05u
#define CAP_EXPRESS      0x10u
#define CAP_MSIX         0x11u
#define EXT_AER          0x01u
#define EXT_LTR          0x18u
#define EXT_L1SS         0x1eu
#define LNKCTL           0x10u
#define LINK_ACTIVE      (1u << 29)

/* the port's own registers (Synopsys core, Qualcomm's ELBI at 0xf20) */
#define PORT_ACK         0x70cu
#define PORT_WIDTH       0x710u
#define PORT_GEN2        0x80cu
#define PORT_GEN3        0x890u
#define PORT_MISC        0x8bcu   /* bit 0: the read-only registers can be written */
#define PORT_AUX_FREQ    0xb40u
#define PORT_PRESETS     0x154u
#define ELBI_CTRL        0xf24u
#define PME_TURN_OFF     (1u << 4)
#define ELBI_STATUS      0xf28u
#define PHY_LINK_UP      (1u << 10)

/* PARF, the PHY, the resets, PERST (GPIO 85) */
#define PARF_PM_STATUS   0x024u
#define L23_READY        (1u << 5)
#define PARF_PHY_CTRL    0x040u
#define PARF_LTSSM       0x1b0u
#define LTSSM_ON         (1u << 8)
#define SID_WORDS        256u
#define PHY_STATUS       0xa14u
#define PHY_NOT_READY    (1u << 6)
#define PHY_POWER        0xa40u
#define PIN_OUT          0x004u
#define PIN_HIGH         2u
#define IATU_ENABLE_AT   0x04u

static const uint16_t phy[][2] = {
#include "mdm_phy.inc"
};
/* what our firmware sets in PARF, in its order (LTSSM and the PHY's switch are not here) */
static const uint16_t parf_words[] = {0x020, 0x350, 0x000, 0x174, 0x22c, 0x358, 0x1a8};
static const uint16_t port_words[] = {PORT_WIDTH, PORT_GEN3, PORT_ACK, PORT_AUX_FREQ};

struct ends { uint32_t w[0x400]; };        /* a configuration space as it was */
static struct { struct ends root, end; uint32_t iatu[2][9], parf[7], type, sid_off, sid[SID_WORDS]; } was;

static const struct mdm_cycle_ops *op;
static struct mdm_cycle *out;

static uint32_t rd(unsigned p, uint32_t at) { return op->rd(op->ctx, p, at); }
static void wr(unsigned p, uint32_t at, uint32_t v) { op->wr(op->ctx, p, at, v); }
static void change(unsigned p, uint32_t at, uint32_t clear, uint32_t set) { wr(p, at, (rd(p, at) & ~clear) | set); }
static void nap(uint32_t us) { op->sleep_us(op->ctx, us); }

static uint32_t capability(const struct ends *e, uint32_t id)
{
    uint32_t at = e->w[CAPS / 4] & 0xfc;
    for (unsigned i = 0; i < 48 && at >= 0x40; i++) {
        if ((e->w[at / 4] & 0xff) == id)
            return at;
        at = e->w[at / 4] >> 8 & 0xfc;
    }
    return 0;
}

static uint32_t extended(const struct ends *e, uint32_t id)
{
    uint32_t at = 0x100;
    for (unsigned i = 0; i < 48 && at >= 0x100; i++) {
        uint32_t head = e->w[at / 4];
        if (!head || head == 0xffffffffu)
            break;
        if ((head & 0xffff) == id)
            return at;
        at = head >> 20 & 0xffc;
    }
    return 0;
}

/* `mask`: the bits that are settings; status bits, cleared by writing ones, are written as zeros */
static void restore(unsigned page, const struct ends *e, uint32_t at, uint32_t mask)
{
    if ((rd(page, at) & mask) != (e->w[at / 4] & mask)) {
        wr(page, at, e->w[at / 4] & mask);
        out->put_back++;
    }
}

/* What an operating system sets in a function's configuration space. The command register is written last. */
static void restore_settings(unsigned page, const struct ends *e, uint32_t command_clear)
{
    uint32_t at, header = e->w[0x0c / 4] >> 16 & 0x7f;
    for (at = 0x10; at < 0x34; at += 4)
        restore(page, e, at, header == 1 && at == 0x1c ? 0xffffu : 0xffffffffu); /* (a bridge's secondary status) */
    restore(page, e, 0x0c, 0xffffu);
    restore(page, e, 0x3c, header == 1 ? 0xffff00ffu : 0xffu);
    if ((at = capability(e, CAP_EXPRESS)) != 0) {
        restore(page, e, at + 0x08, 0xffff);       /* Device Control */
        restore(page, e, at + LNKCTL, 0xffff);
        if (header == 1) {
            restore(page, e, at + 0x18, 0xffff);   /* Slot Control */
            restore(page, e, at + 0x1c, 0xffff);   /* Root Control */
        }
        restore(page, e, at + 0x28, 0xffff);
        restore(page, e, at + 0x30, 0xffff);
    }
    if ((at = extended(e, EXT_AER)) != 0) {
        restore(page, e, at + 0x08, 0xffffffffu);
        restore(page, e, at + 0x0c, 0xffffffffu);
        restore(page, e, at + 0x14, 0xffffffffu);
        if (header == 1)
            restore(page, e, at + 0x2c, 0xffffffffu);
    }
    if ((at = extended(e, EXT_LTR)) != 0)
        restore(page, e, at + 4, 0xffffffffu);
    if ((at = extended(e, EXT_L1SS)) != 0) {
        restore(page, e, at + 0x0c, 0xffffffffu);
        restore(page, e, at + 0x08, 0xffffffffu);
    }
    if ((at = capability(e, CAP_MSI)) != 0) {
        uint32_t flags = e->w[at / 4] >> 16, data = flags & 0x80 ? 0x0c : 0x08;
        restore(page, e, at + 4, 0xffffffffu);
        if (flags & 0x80)
            restore(page, e, at + 8, 0xffffffffu);
        restore(page, e, at + data, 0xffffu);
        if (flags & 0x100)
            restore(page, e, at + data + 4, 0xffffffffu);
        restore(page, e, at, 0xffff0000u);
    }
    if ((at = capability(e, CAP_MSIX)) != 0)
        restore(page, e, at, 0xffff0000u);
    {
        uint32_t want = e->w[COMMAND / 4] & 0xffff & ~command_clear;
        if ((rd(page, COMMAND) & 0xffff) != want) {
            wr(page, COMMAND, want);
            out->put_back++;
        }
    }
}

static void save(void)
{
    for (uint32_t i = 0; i < 0x400; i++) {
        was.root.w[i] = i < 0xf1c / 4 ? rd(MDM_CY_ROOT, 4 * i) : 0;
        was.end.w[i] = rd(MDM_CY_END, 4 * i);
    }
    for (uint32_t r = 0; r < 2; r++)
        for (uint32_t i = 0; i < 9; i++)
            was.iatu[r][i] = rd(MDM_CY_IATU, 0x200 * r + 4 * i);
    for (uint32_t i = 0; i < 7; i++)
        was.parf[i] = rd(MDM_CY_PARF, parf_words[i]);
    was.type = rd(MDM_CY_PARF_TYPE, 0);
    for (uint32_t i = 0; i < SID_WORDS; i++)
        was.sid[i] = rd(MDM_CY_PARF_SID, 4 * i);
    was.sid_off = rd(MDM_CY_PARF_SID, 0xc00);
}

static void link_off(bool first)
{
    if (first) {
        /* the modem quiet, in D3hot, told that its link goes */
        uint32_t pm = capability(&was.end, CAP_PM);
        wr(MDM_CY_END, COMMAND, was.end.w[COMMAND / 4] & 0xffff & ~BUS_MASTER);
        if (pm)
            wr(MDM_CY_END, pm + 4, (was.end.w[(pm + 4) / 4] & 0x7ffc) | 3); /* (bit 15 is cleared by writing it) */
        nap(10000);
        wr(MDM_CY_ROOT, ELBI_CTRL, PME_TURN_OFF);
        for (uint32_t ms = 0; ms < 100 && !((out->l23 = rd(MDM_CY_PARF, PARF_PM_STATUS)) & L23_READY); ms++)
            nap(1000);
    }
    wr(MDM_CY_PERST, PIN_OUT, 0);
    nap(1000);
    change(MDM_CY_PARF, PARF_LTSSM, LTSSM_ON, 0);
    wr(MDM_CY_PHY, PHY_POWER, 0);
    change(MDM_CY_PARF, PARF_PHY_CTRL, 0, 1);
    nap(15000);
}

static void pulse(unsigned page, uint32_t at)
{
    wr(page, at, 1);
    nap(1000);
    wr(page, at, 0);
    nap(1000);
}

static bool link_on(void)
{
    uint32_t left;
    /* the core and its PHY out of reset, set up as our firmware does it */
    pulse(MDM_CY_RESET, 0);
    pulse(MDM_CY_PHY_RESET, 0x01c);
    wr(MDM_CY_PARF_TYPE, 0, was.type);
    change(MDM_CY_PARF, PARF_PHY_CTRL, 1, 0);
    for (uint32_t i = 0; i < 7; i++)
        wr(MDM_CY_PARF, parf_words[i], was.parf[i]);
    for (uint32_t i = 0; i < sizeof(phy) / sizeof(phy[0]); i++) {
        wr(MDM_CY_PHY, phy[i][0], phy[i][1]);
        (void)rd(MDM_CY_PHY, phy[i][0]);
    }
    for (left = 12; left && rd(MDM_CY_PHY, PHY_STATUS) & PHY_NOT_READY; left--)
        nap(1000);
    if (!left) {
        out->state = MDM_CY_NO_PHY;
        return false;
    }
    nap(10000);
    wr(MDM_CY_PERST, PIN_OUT, PIN_HIGH);
    nap(1000);
    change(MDM_CY_ROOT, PORT_GEN2, 0x1f00, 1u << 8);
    change(MDM_CY_ROOT, PORT_GEN3, 1, 0);
    change(MDM_CY_ROOT, PORT_MISC, 0, 1);
    wr(MDM_CY_ROOT, PORT_PRESETS, was.root.w[PORT_PRESETS / 4]);
    wr(MDM_CY_ROOT, 0x08, was.root.w[0x08 / 4]);            /* its class code: a bridge */
    change(MDM_CY_ROOT, PORT_MISC, 1, 0);
    {
        uint32_t express = capability(&was.root, CAP_EXPRESS);
        change(MDM_CY_ROOT, express + 0x30, 0xffffu, was.root.w[(express + 0x30) / 4] & 0xffff);
    }
    wr(MDM_CY_PARF_SID, 0xc00, was.sid_off);
    for (uint32_t i = 0; i < SID_WORDS; i++)
        wr(MDM_CY_PARF_SID, 4 * i, was.sid[i]);
    change(MDM_CY_PARF, PARF_LTSSM, 0, LTSSM_ON);
    {
        uint32_t at = capability(&was.root, CAP_EXPRESS) + LNKCTL, status = 0, ms = 0;
        for (;; ms += 5) {
            nap(5000);
            status = rd(MDM_CY_ROOT, ELBI_STATUS);
            out->link_after = rd(MDM_CY_ROOT, at);
            if (status & PHY_LINK_UP && out->link_after & LINK_ACTIVE && out->link_after != 0xffffffffu)
                break;
            if (ms >= 1000) {
                out->ltssm = status >> 12 & 0x3f;
                out->state = MDM_CY_NO_LINK;
                return false;
            }
        }
        out->train_ms = ms + 5;
    }
    /* the window to the modem's configuration space and to its BAR, then what was set at both ends */
    for (uint32_t r = 0; r < 2; r++) {
        wr(MDM_CY_IATU, 0x200 * r + IATU_ENABLE_AT, 0);
        for (uint32_t i = 0; i < 9; i++)
            if (4 * i != IATU_ENABLE_AT)
                wr(MDM_CY_IATU, 0x200 * r + 4 * i, was.iatu[r][i]);
        wr(MDM_CY_IATU, 0x200 * r + IATU_ENABLE_AT, was.iatu[r][1]);
        (void)rd(MDM_CY_IATU, 0x200 * r + IATU_ENABLE_AT);
    }
    for (uint32_t i = 0; i < sizeof(port_words) / sizeof(port_words[0]); i++)
        restore(MDM_CY_ROOT, &was.root, port_words[i], 0xffffffffu);
    restore_settings(MDM_CY_ROOT, &was.root, 0);
    for (left = 1000; left && rd(MDM_CY_END, 0) != END_ID; left--)
        nap(1000);
    out->answer_ms = 1000 - left;
    if (!left) {
        out->state = MDM_CY_NO_MODEM;
        return false;
    }
    restore_settings(MDM_CY_END, &was.end, 0);
    if (rd(MDM_CY_END, 0x10) != was.end.w[0x10 / 4] || (rd(MDM_CY_END, COMMAND) & 0xffff) != (was.end.w[COMMAND / 4] & 0xffff)) {
        out->state = MDM_CY_NOT_RESTORED;
        return false;
    }
    return true;
}

/* what of the port is not as before: the words that move by themselves (statuses, counters) show up as well */
static void compare(void)
{
    for (uint32_t i = 0; i < 0xf1c / 4; i++)
        if (rd(MDM_CY_ROOT, 4 * i) != was.root.w[i] && out->differ++ < 6)
            out->differ_at[out->differ - 1] = 4 * i;
}

bool mdm_link_cycle(struct mdm_cycle *c, const struct mdm_cycle_ops *ops)
{
    *c = (struct mdm_cycle){0};
    op = ops;
    out = c;
    c->state = MDM_CY_NOT_OURS;
    if (rd(MDM_CY_ROOT, 0) != ROOT_ID || rd(MDM_CY_END, 0) != END_ID || rd(MDM_CY_PARF_TYPE, 0) != 4 ||
        (rd(MDM_CY_PERST, PIN_OUT) & PIN_HIGH) == 0)
        return false;
    save();
    if (!capability(&was.root, CAP_EXPRESS))
        return false;
    c->link_before = was.root.w[(capability(&was.root, CAP_EXPRESS) + LNKCTL) / 4];
    while (c->attempts < ATTEMPTS) {
        link_off(c->attempts == 0);
        c->attempts++;
        c->ltssm = 0;
        if (link_on()) {
            compare();
            c->state = MDM_CY_DONE;
            return true;
        }
    }
    /* the modem stays in reset, its link off */
    wr(MDM_CY_PERST, PIN_OUT, 0);
    change(MDM_CY_PARF, PARF_LTSSM, LTSSM_ON, 0);
    return false;
}
