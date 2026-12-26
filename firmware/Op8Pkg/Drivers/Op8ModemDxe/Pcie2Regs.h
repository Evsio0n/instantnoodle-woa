/* SPDX-License-Identifier: MIT */
// Pcie2Regs.h -- register windows of the modem's link and the values it is checked against.
#pragma once

#define GCC(n)  (0x00100000UL + (n))
#define PARF(n) (0x01c10000UL + (n))
#define PHY(n)  (0x01c16000UL + (n))
#define DBI(n)  (0x64000000UL + (n))
#define ATU(n)  (0x64001000UL + (n))
#define CONF(n) (0x64100000UL + (n))
#define PIN(n)  (0x0f500000UL + 0x1000UL * (n))
#define SDX55   0x030617cbU
#define ENABLE  (1U << 31)
#define SHIFT   (1U << 28)
