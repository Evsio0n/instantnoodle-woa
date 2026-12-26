/* SPDX-License-Identifier: MIT */
/* pdphy_regs.h -- registers and constants of pdphy.c */
#pragma once

#define PD_MSG_CONFIG   0x40 /* bit3 data role DFP, bit2 power role source, [1:0] spec rev (1 = 2.0, 2 = 3.0) */
#define PD_TX_SIZE      0x42
#define PD_TX_CONTROL   0x44 /* [6:5] retries, [4:2] frame type, bit1 send signal, bit0 send message */
#define PD_EN_CONTROL   0x46
#define PD_RX_SIZE      0x48 /* bytes - 1 */
#define PD_RX_STATUS    0x4a /* [2:0] frame type */
#define PD_RX_ACK       0x4b /* write 0: buffer back to hardware */
#define PD_FILTER       0x4c /* bit0 SOP, bit5 hard reset */
#define PD_TX_HDR       0x60
#define PD_TX_DATA      0x62
#define PD_RX_BUF       0x80
#define INT_LATCHED_CLR 0x14
#define INT_EN_SET      0x15
#define INT_EN_CLR      0x16

#define INT_LATCHED \
    0x18 /* 0 sig tx, 1 sig rx (hard reset), 2 msg tx ok, 3 msg rx, 4 tx fail, 5 tx discard, 6 rx discard */
#define PD_SOURCE_DFP           0x0c
#define PD_REV20                1u
#define VDM_HDR(svid, cmd, pos) ((ULONG)(svid) << 16 | 1u << 15 | ((pos) & 7) << 8 | ((cmd) & 0x1f))
