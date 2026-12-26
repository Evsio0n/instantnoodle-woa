/* SPDX-License-Identifier: MIT */
/* PEP_DpClock.c: the DisplayPort link and pixel clocks. op8pep.h first. */
#pragma once

/* As qcdx asks: source 0 crystal, 1 the PHY's link clock, 2 its divided VCO; twice the divider, 0 = none; M of N. */
typedef struct _OP8_DP_CLOCK {
    ULONG Source, Div2x, M, N;
} OP8_DP_CLOCK;

/* FALSE: the clock was not set. */
BOOLEAN Op8DpClockSet(PVOID Page, ULONG Rcg, ULONG Branch, const OP8_DP_CLOCK *Ask);
