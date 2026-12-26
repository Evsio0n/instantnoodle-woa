/* SPDX-License-Identifier: MIT */
/* see mdm_link.h */
#include "mdm_link.h"

#define ROOT_ID     0x010b17cbu
#define END_ID      0x030617cbu
#define CAP_EXPRESS 0x10u
#define CAP_L1SS    0x1eu
#define LNKCAP      0x0cu
#define LNKCTL      0x10u
#define DEVCTL2     0x28u
#define ASPM_L1     2u
#define LTR_ENABLE  (1u << 10)
#define L1SS_CAP    0x04u
#define L1SS_CTL1   0x08u
#define L1SS_ALL    0xfu
#define PARF_SYS    0x000u /* bit 3: the auxiliary and the core clock not in step; cleared for the substates */
#define IN_L1       0xc0cu /* in the counters' own page (it was looked for in the wrong one) */
#define IN_L11      0xc84u
#define IN_L12      0xc88u

static uint32_t read_reg(const struct mdm_link_ops *o, unsigned s, uint32_t at) { return o->rd(o->ctx, s, at); }

static uint32_t find_express_capability(const struct mdm_link_ops *o, unsigned s)
{
    uint32_t at = read_reg(o, s, 0x34) & 0xfc;
    for (unsigned i = 0; i < 48 && at >= 0x40; i++) {
        uint32_t head = read_reg(o, s, at);
        if ((head & 0xff) == CAP_EXPRESS)
            return at;
        at = head >> 8 & 0xfc;
    }
    return 0;
}

static uint32_t find_l1ss_capability(const struct mdm_link_ops *o, unsigned s)
{
    uint32_t at = 0x100;
    for (unsigned i = 0; i < 48 && at >= 0x100; i++) {
        uint32_t head = read_reg(o, s, at);
        if (!head || head == 0xffffffffu)
            break;
        if ((head & 0xffff) == CAP_L1SS)
            return at;
        at = head >> 20 & 0xffc;
    }
    return 0;
}

/* the lower half of a register whose upper half is status, cleared by writing ones: zeros go there */
static void change_control(const struct mdm_link_ops *o, unsigned s, uint32_t at, uint32_t clear, uint32_t set)
{
    o->wr(o->ctx, s, at, ((read_reg(o, s, at) & ~clear) | set) & 0xffff);
}

static void change_bits(const struct mdm_link_ops *o, unsigned s, uint32_t at, uint32_t clear, uint32_t set)
{
    o->wr(o->ctx, s, at, (read_reg(o, s, at) & ~clear) | set);
}

void mdm_link_set(struct mdm_link *l, const struct mdm_link_ops *o, uint32_t mode)
{
    uint32_t re, ee, rs, es, both = 0;
    l->mode = mode;
    l->state = MDM_LINK_NOT_OURS;
    if (mode > MDM_LINK_L1SS || read_reg(o, MDM_LINK_ROOT, 0) != ROOT_ID || read_reg(o, MDM_LINK_END, 0) != END_ID)
        return;
    l->state = MDM_LINK_NO_CAP;
    if (!(re = find_express_capability(o, MDM_LINK_ROOT)) || !(ee = find_express_capability(o, MDM_LINK_END)))
        return;
    rs = find_l1ss_capability(o, MDM_LINK_ROOT);
    es = find_l1ss_capability(o, MDM_LINK_END);
    l->caps = (read_reg(o, MDM_LINK_ROOT, re + LNKCAP) >> 10 & 3) | (read_reg(o, MDM_LINK_END, ee + LNKCAP) >> 10 & 3)
                                                                        << 4;
    if (rs && es) {
        uint32_t a = read_reg(o, MDM_LINK_ROOT, rs + L1SS_CAP), b = read_reg(o, MDM_LINK_END, es + L1SS_CAP);
        l->caps |= (a & L1SS_ALL) << 8 | (b & L1SS_ALL) << 12;
        both = a & b & 1u << 4 ? a & b & L1SS_ALL : 0;
    }
    if (mode != MDM_LINK_OFF && (l->caps & l->caps >> 4 & ASPM_L1) == 0)
        return;
    if (mode == MDM_LINK_L1SS && !both)
        return;
    /* off first, the modem's end before the port's; the substates change only while L1 is off */
    change_control(o, MDM_LINK_END, ee + LNKCTL, 3, 0);
    change_control(o, MDM_LINK_ROOT, re + LNKCTL, 3, 0);
    if (rs && es) {
        change_bits(o, MDM_LINK_END, es + L1SS_CTL1, L1SS_ALL, 0);
        change_bits(o, MDM_LINK_ROOT, rs + L1SS_CTL1, L1SS_ALL, 0);
    }
    if (mode == MDM_LINK_L1SS) {
        change_bits(o, MDM_LINK_PARF, PARF_SYS, 1u << 3, 0);
        change_control(o, MDM_LINK_ROOT, re + DEVCTL2, 0, LTR_ENABLE);
        change_control(o, MDM_LINK_END, ee + DEVCTL2, 0, LTR_ENABLE);
        change_bits(o, MDM_LINK_ROOT, rs + L1SS_CTL1, 0, both);
        change_bits(o, MDM_LINK_END, es + L1SS_CTL1, 0, both);
    }
    if (mode != MDM_LINK_OFF) {
        change_control(o, MDM_LINK_ROOT, re + LNKCTL, 3, ASPM_L1);
        change_control(o, MDM_LINK_END, ee + LNKCTL, 3, ASPM_L1);
    }
    l->root_control = read_reg(o, MDM_LINK_ROOT, re + LNKCTL) & 0xffff;
    l->end_control = read_reg(o, MDM_LINK_END, ee + LNKCTL) & 0xffff;
    l->root_l1ss = rs ? read_reg(o, MDM_LINK_ROOT, rs + L1SS_CTL1) : 0xffffffffu;
    l->end_l1ss = es ? read_reg(o, MDM_LINK_END, es + L1SS_CTL1) : 0xffffffffu;
    {
        uint32_t want = mode != MDM_LINK_OFF ? ASPM_L1 : 0, sub = mode == MDM_LINK_L1SS ? both : 0;
        bool taken = (l->root_control & 3) == want && (l->end_control & 3) == want &&
                     (!(rs && es) || ((l->root_l1ss & L1SS_ALL) == sub && (l->end_l1ss & L1SS_ALL) == sub));
        l->state = taken ? MDM_LINK_DONE : MDM_LINK_NOT_TAKEN;
    }
}

void mdm_link_count(struct mdm_link *l, const struct mdm_link_ops *o)
{
    l->in_l1 = read_reg(o, MDM_LINK_COUNTS, IN_L1);
    l->in_l11 = read_reg(o, MDM_LINK_COUNTS, IN_L11);
    l->in_l12 = read_reg(o, MDM_LINK_COUNTS, IN_L12);
}
