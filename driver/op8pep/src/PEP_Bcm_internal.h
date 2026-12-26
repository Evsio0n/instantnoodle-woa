/* SPDX-License-Identifier: MIT */
/* PEP_Bcm_internal.h -- constants and types of PEP_Bcm.c */
#pragma once
#include "Op8Bcm.h"

typedef struct {
    INTERFACE Header;
    NTSTATUS (*Fill)(const Op8Request *, Op8Response *);
    NTSTATUS (*Count)(const char *, const char *, ULONG *);
    NTSTATUS (*Transition)(ULONG);
} OP8_BCM_INTERFACE;

C_ASSERT(sizeof(OP8_BCM_INTERFACE) == 56 && FIELD_OFFSET(OP8_BCM_INTERFACE, Fill) == 32);

C_ASSERT(FIELD_OFFSET(OP8_BCM_INTERFACE, Count) == 40 && FIELD_OFFSET(OP8_BCM_INTERFACE, Transition) == 48);

C_ASSERT(sizeof(Op8Command) == 12 && sizeof(Op8Bw) == 16);

C_ASSERT(sizeof(Op8Request) == 32 && FIELD_OFFSET(Op8Request, bw) == 24);

C_ASSERT(sizeof(Op8Response) == 24 && FIELD_OFFSET(Op8Response, written) == 16);
