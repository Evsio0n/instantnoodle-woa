/* SPDX-License-Identifier: MIT */
/* mdm_cycle_internal.h -- constants and types of mdm_cycle.c */
#pragma once

#define ROOT_ID  0x010b17cbu
#define END_ID   0x030617cbu
#define ATTEMPTS 3u

/* PCI configuration space */
#define COMMAND     0x04u
#define BUS_MASTER  (1u << 2)
#define CAPS        0x34u
#define CAP_PM      0x01u
#define CAP_MSI     0x05u
#define CAP_EXPRESS 0x10u
#define CAP_MSIX    0x11u
#define EXT_AER     0x01u
#define EXT_LTR     0x18u
#define EXT_L1SS    0x1eu
#define LNKCTL      0x10u
#define LINK_ACTIVE (1u << 29)

/* the port's own registers (Synopsys core, Qualcomm's ELBI at 0xf20) */
#define PORT_ACK      0x70cu
#define PORT_WIDTH    0x710u
#define PORT_GEN2     0x80cu
#define PORT_GEN3     0x890u
#define PORT_MISC     0x8bcu /* bit 0: the read-only registers can be written */
#define PORT_AUX_FREQ 0xb40u
#define PORT_PRESETS  0x154u
#define ELBI_CTRL     0xf24u
#define PME_TURN_OFF  (1u << 4)
#define ELBI_STATUS   0xf28u
#define PHY_LINK_UP   (1u << 10)

/* PARF, the PHY, the resets, PERST (GPIO 85) */
#define PARF_PM_STATUS 0x024u
#define L23_READY      (1u << 5)
#define PARF_PHY_CTRL  0x040u
#define PARF_LTSSM     0x1b0u
#define LTSSM_ON       (1u << 8)
#define SID_WORDS      256u
#define PHY_STATUS     0xa14u
#define PHY_NOT_READY  (1u << 6)
#define PHY_POWER      0xa40u
#define PIN_OUT        0x004u
#define PIN_HIGH       2u
#define IATU_ENABLE_AT 0x04u

struct ends {
    uint32_t w[0x400];
}; /* a configuration space as it was */
