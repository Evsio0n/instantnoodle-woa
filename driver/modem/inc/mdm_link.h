/* SPDX-License-Identifier: MIT */
/*
 * The PCIe link's own power saving, switched while the modem runs, to measure what it is worth. Windows leaves it off:
 * the port's ACPI table gives it no control of the link. Steps and values as in Android's pci-msm.c for this port.
 */
#ifndef MDM_LINK_H
#define MDM_LINK_H
#include <stdbool.h>
#include <stdint.h>

enum {
    MDM_LINK_ROOT,
    MDM_LINK_END,
    MDM_LINK_PARF,
    MDM_LINK_COUNTS,
    MDM_LINK_PAGES
}; /* the port, the modem, the port's Qualcomm block, its counters */

enum { MDM_LINK_OFF, MDM_LINK_L1, MDM_LINK_L1SS };

enum { MDM_LINK_NOT_ASKED, MDM_LINK_DONE, MDM_LINK_NOT_OURS, MDM_LINK_NO_CAP, MDM_LINK_NOT_TAKEN };

struct mdm_link {
    uint32_t mode, state;               /* what was asked for last, and MDM_LINK_* of it */
    uint32_t root_control, end_control; /* Link Control as read back */
    uint32_t root_l1ss, end_l1ss;       /* L1 PM Substates Control 1 as read back */
    uint32_t caps;                  /* ASPM support: the port's in bits 1:0, the modem's in 5:4; L1SS: 11:8 and 15:12 */
    uint32_t in_l1, in_l11, in_l12; /* the port's counters */
};

struct mdm_link_ops {
    void *ctx;
    uint32_t (*rd)(void *ctx, unsigned space, uint32_t offset);
    void (*wr)(void *ctx, unsigned space, uint32_t offset, uint32_t value);
};

/* Sets the link to `mode`. Nothing is written unless both ends are the expected ones and can do it. */
void mdm_link_set(struct mdm_link *link, const struct mdm_link_ops *ops, uint32_t mode);
/* Reads the port's counters. */
void mdm_link_count(struct mdm_link *link, const struct mdm_link_ops *ops);
#endif
