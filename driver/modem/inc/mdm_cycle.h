/* SPDX-License-Identifier: MIT */
/*
 * The PCIe link to the modem switched off and on again. Android does this once as soon as the modem says that it is in
 * mission mode ("we need to force a suspend so device can switch to mission mode pcie phy settings", mhi_qcom.c; this
 * phone's device tree does not have mhi,skip-forced-suspend). Order and values as in Android's pci-msm.c and in our
 * firmware, which brings the same link up; whatever Windows had set at both ends is put back.
 * The caller has MHI in M3 before and takes it out of it afterwards, and touches nothing of the modem in between.
 */
#ifndef MDM_CYCLE_H
#define MDM_CYCLE_H
#include <stdbool.h>
#include <stdint.h>

/* register pages of 4 KB; the addresses are in the driver (op8mdm.c) */
enum {
    MDM_CY_ROOT,
    MDM_CY_END,
    MDM_CY_IATU,
    MDM_CY_PARF,
    MDM_CY_PARF_TYPE,
    MDM_CY_PARF_SID,
    MDM_CY_PHY,
    MDM_CY_RESET,
    MDM_CY_PHY_RESET,
    MDM_CY_PERST,
    MDM_CY_PAGES
};

enum {
    MDM_CY_NOT_RUN,
    MDM_CY_DONE,
    MDM_CY_NOT_OURS,
    MDM_CY_NO_PHY,
    MDM_CY_NO_LINK,
    MDM_CY_NO_MODEM,
    MDM_CY_NOT_RESTORED
};

struct mdm_cycle {
    uint32_t state, attempts;         /* MDM_CY_* of the last attempt */
    uint32_t l23;                     /* the port's PM status after PME_Turn_Off (bit 5: the modem was ready) */
    uint32_t link_before, link_after; /* Link Control and Status of the port (speed 19:16, width 25:20) */
    uint32_t train_ms, answer_ms;     /* until the link was up, until the modem's config space answered */
    uint32_t ltssm;                   /* the port's state at the end of an attempt that failed */
    uint32_t put_back;                /* words of both ends that were not as before and were written */
    uint32_t differ, differ_at[6];    /* words of the port that still differ afterwards, the first few */
};

struct mdm_cycle_ops {
    void *ctx;
    uint32_t (*rd)(void *ctx, unsigned page, uint32_t offset);
    void (*wr)(void *ctx, unsigned page, uint32_t offset, uint32_t value);
    void (*sleep_us)(void *ctx, uint32_t us);
};

/* False: the link is not up as before (state says where it ended); the modem must not be touched then. When state is
   MDM_CY_NOT_OURS nothing was written at all. */
bool mdm_link_cycle(struct mdm_cycle *c, const struct mdm_cycle_ops *ops);
#endif
