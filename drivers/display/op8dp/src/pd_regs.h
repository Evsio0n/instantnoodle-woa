/* SPDX-License-Identifier: MIT */
/* pd_regs.h -- registers and constants of pd.c */
#pragma once

#define MSG_CONFIG  0x40u /* bit 3 data host, bit 2 source, bits 1:0 revision (1 = 2.0) */
#define TX_SIZE     0x42u
#define TX_CONTROL  0x44u /* bits 6:5 retries, 4:2 frame type, 0 send */
#define EN_CONTROL  0x46u
#define RX_SIZE     0x48u
#define RX_ACK      0x4bu
#define FILTER      0x4cu /* bit 0 SOP, bit 5 hard reset */
#define TX_HEADER   0x60u
#define TX_DATA     0x62u
#define RX_BUFFER   0x80u
#define INT_TYPE    0x11u
#define INT_HIGH    0x12u
#define INT_LOW     0x13u
#define INT_CLEAR   0x14u
#define INT_SET     0x15u
#define INT_OFF     0x16u
#define INT_LATCHED 0x18u /* 1 hard reset seen, 2 sent, 3 received, 4 failed, 5 and 6 thrown away */
#define ROLES       0x0cu
