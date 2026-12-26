/* SPDX-License-Identifier: MIT */
/* volbus_internal.h -- constants and types of volbus.c */
#pragma once

#define SPMI_CORE  0x0c440000ULL /* 0x900 + 4n: which peripheral channel n serves, bits 19:8 */
#define SPMI_CNFG  0x0c40a000ULL /* 0x700 + 4n: whose channel n is, bits 2:0, 0 = this processor */
#define SPMI_CHNLS 0x0c600000ULL /* 0x10000 per channel */

enum { CMD = 0x00, STATUS = 0x08, WDATA = 0x10, RDATA = 0x18, GATE = 0x100, PENDING = 0x104, CLEAR = 0x108 };

enum {
    PIN_TYPE = 0x04,
    PIN_LEVEL = 0x10,
    SET_EDGE = 0x11,
    ON_HIGH = 0x12,
    ON_LOW = 0x13,
    LATCH_CLEAR = 0x14,
    IRQ_ON = 0x15,
    IRQ_OFF = 0x16,
    PIN_MODE = 0x40,
    PIN_ENABLE = 0x46
};

#define TRIES 8u
