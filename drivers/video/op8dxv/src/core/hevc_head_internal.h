/* SPDX-License-Identifier: MIT */
/* hevc_head_internal.h -- constants and types of hevc_head.c */
#pragma once

enum { HEVC_LAYERS = 7 };

/* Reads a NAL behind its two header bytes, without the emulation prevention bytes. */
typedef struct {
    const uint8_t *p;
    uint32_t n, at, zeros, bits, acc, pos, bad;
} HEVC_READ;

typedef struct {
    uint32_t Pps, Output, Rps, RpsEnd, End, Dependent, First;
} HEVC_SLICE; /* Pps: the id; the others: bit positions, 0 = not there */

/* The reference picture set of this picture, spelled out: the bits between slice_pic_order_cnt_lsb and
 * slice_temporal_mvp_enabled_flag. */
typedef struct {
    uint32_t Before, After, Long, Curr;

    struct {
        int32_t Poc, Turns;
        uint32_t Used;
    } Pic[3][16];
} HEVC_RPS; /* [0] before in falling, [1] after in rising order, [2] long-term; Turns: delta_poc_msb_cycle_lt, -1 = not given */
