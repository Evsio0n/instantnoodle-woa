/* SPDX-License-Identifier: MIT */
// Pcie0Regs.h -- registers and pins of the Wi-Fi link: GCC, PARF, DBI, iATU, PHY and the apps SMMU.
#pragma once

#define GCC_PHYS                 0x00100000ul
#define GCC_VOTE                 0x52008
#define GCC_PCIE_0_BCR           0x6b000
#define GCC_PCIE_0_GDSCR         0x6b004
#define GCC_PCIE_0_SLV_Q2A_CBCR  0x6b010
#define GCC_PCIE_0_SLV_AXI_CBCR  0x6b014
#define GCC_PCIE_0_MSTR_AXI_CBCR 0x6b01c
#define GCC_PCIE_0_CFG_AHB_CBCR  0x6b024
#define GCC_PCIE_0_AUX_CBCR      0x6b028
#define GCC_PCIE_0_AUX_RCG       0x6b038
#define GCC_PCIE_0_PHY_BCR       0x6c01c
#define GCC_PCIE_REFGEN_RCG      0x6f014
#define GCC_PCIE0_REFGEN_CBCR    0x6f02c
#define GCC_PCIE_WIFI_CLKREF     0x8c004
#define GCC_DDRSS_PCIE_SF_TBU    0x8d058
#define GCC_AGGRE_NOC_PCIE_TBU   0x9000c
#define CBCR_OFF                 (1u << 31)
#define GDSC_COLLAPSE            (1u << 0)
#define GDSC_ON                  (1u << 31)
#define RCG_UPDATE               (1u << 0)
#define VOTES_ALL                0x3fu

#define PARF_PHYS                  0x01c00000ul
#define PHY_PHYS                   0x01c06000ul
#define DBI_PHYS                   0x60000000ul
#define IATU_PHYS                  0x60001000ul /* unrolled iATU: outbound region i at + i * 0x200 */
#define CONF_PHYS                  0x60100000ul
#define MEM_PHYS                   0x60300000ul
#define MEM_LIMIT                  0x63fffffful
#define PARF_SYS_CTRL              0x000
#define PARF_PM_CTRL               0x020
#define PARF_PHY_CTRL              0x040
#define PARF_MHI_CLOCK_RESET_CTRL  0x174
#define PARF_AXI_MSTR_WR_ADDR_HALT 0x1a8
#define PARF_LTSSM                 0x1b0
#define PARF_INT_ALL_MASK          0x22c
#define PARF_DBI_BASE_ADDR         0x350
#define PARF_SLV_ADDR_SPACE_SIZE   0x358
#define PARF_DEVICE_TYPE           0x1000
#define ELBI_SYS_STTS              0xf28
#define XMLH_LINK_UP               0x400
#define DBI_LINK_STATUS            0x080
#define DBI_DEVICE_CONTROL         0x078
#define DBI_LINK_CONTROL2          0x0a0
#define DBI_SPCIE_CAP              0x154
#define DBI_GEN2_CTRL              0x80c
#define DBI_GEN3_RELATED           0x890
#define DBI_MISC_CONTROL           0x8bc
#define IATU_CTRL1                 0x00
#define IATU_CTRL2                 0x04
#define IATU_LBAR                  0x08
#define IATU_UBAR                  0x0c
#define IATU_LAR                   0x10
#define IATU_LTAR                  0x14
#define IATU_UTAR                  0x18
#define PHY_STATUS                 0x814
#define PHY_POWER_DOWN             0x840
#define PIN_WLAN_EN                20
#define PIN_PERST                  79
#define PIN_CLKREQ                 80
#define PIN_WAKE                   81

#define SMMU_PHYS           0x15000000ul
#define SMMU_SMR            0x800u
#define SMMU_S2CR           0xc00u
#define PARF_BDF_TO_SID     0x2000u
#define PARF_BDF_TO_SID_CFG 0x2c00u /* bit 0 bypasses the table (Linux sets it only in endpoint mode) */
#define PCIE0_SID           0x1c00u
#define PCIE0_SID_MASK      0x7fu
