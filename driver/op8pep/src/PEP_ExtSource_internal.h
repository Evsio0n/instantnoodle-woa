/* SPDX-License-Identifier: MIT */
/* PEP_ExtSource_internal.h -- constants and types of PEP_ExtSource.c */
#pragma once
#include "op8pep.h"
#include "PEP_ExtSource.h"

#define OP8_EXT_PAGE      0x0AF02000ULL           /* disp_cc RCG page; every domain below lies in it */
#define OP8_EXT_FAIL      ((NTSTATUS)0xC0000001L) /* qcpep's only failure answer for code 3 */
#define OP8_EXT_NAME      128
#define OP8_EXT_IN_MIN    (OP8_EXT_NAME + 6 * sizeof(ULONG))
#define OP8_EXT_LOG_FIRST 8 /* logged requests per domain before only changes are logged */

#ifndef OP8_EXT_MAP
#define OP8_EXT_MAP(pa, len)   MmMapIoSpaceEx((pa), (len), PAGE_READWRITE | PAGE_NOCACHE)
#define OP8_EXT_UNMAP(va, len) MmUnmapIoSpace((va), (len))
#define OP8_EXT_READ(va)       READ_REGISTER_ULONG((volatile ULONG *)(va))
#endif

typedef struct _OP8_EXT_ROW {
    ULONG Hz;
    USHORT Corner;
    USHORT Gated; /* 1 = qcpep keeps this row only for some chip family/version */
} OP8_EXT_ROW;

typedef struct _OP8_EXT_DOMAIN {
    const OP8_EXT_ROW *Plan;
    USHORT Rcg; /* CMD_RCGR offset in the page; CFG +4, M +8, N +0xC, D +0x10 */
    UCHAR Mnd;  /* M/N/D width, 0 = no counter */
    UCHAR Pad;
    USHORT Branch; /* the clock's own branch, for the clocks set here; 0 = kept on by the firmware */
    USHORT Set;    /* 1 = set as asked, 0 = only recorded */
} OP8_EXT_DOMAIN;

enum {
    ExtAhb,
    ExtByte0,
    ExtByte1,
    ExtPclk0,
    ExtPclk1,
    ExtEsc0,
    ExtEsc1,
    ExtDpLink,
    ExtDpLink1,
    ExtDpPixel,
    ExtDpPixel1,
    ExtDpPixel2,
    ExtDpAux,
    ExtDpAux1,
    ExtDpCrypto,
    ExtDpCrypto1,
    ExtEdpPixel,
    ExtEdpLink,
    ExtEdpAux,
    ExtEdpGtc,
    ExtMdp,
    ExtRot,
    ExtVsync,
    OP8_EXT_DOMAINS
};

typedef struct _OP8_EXT_CLOCK {
    const char *Name;
    UCHAR Domain;
} OP8_EXT_CLOCK;

/* Flags of a domain record. */
#define OP8_EXT_SNAPSHOT   0x01u  /* CMD/CFG were read for the last request */
#define OP8_EXT_MATCH      0x02u  /* the live registers equal what qcpep would program */
#define OP8_EXT_MND_READ   0x04u  /* M/N/D were read (counter domain with a counter mode set) */
#define OP8_EXT_ROOT_OFF   0x08u  /* CMD_RCGR bit 31 */
#define OP8_EXT_DUAL       0x10u  /* register snapshot taken and request asks for the M/N counter (M != 0 && M < N) */
#define OP8_EXT_NO_COUNTER 0x20u  /* ... on a domain without one */
#define OP8_EXT_GATED      0x40u  /* a gated plan row was passed over */
#define OP8_EXT_SET        0x80u  /* the clock was set as asked */
#define OP8_EXT_NOT_SET    0x100u /* ... or could not be */

typedef struct _OP8_EXT_RECORD {
    ULONG Requests, Hz, Source, Divider, M, N, TwoD, Corner, Answer, Clock, Cmd, Cfg, RegM, RegN, RegD, Flags;
} OP8_EXT_RECORD;

C_ASSERT(sizeof(OP8_EXT_RECORD) == 16 * sizeof(ULONG));

/* Head: version, requests, accepted, unknown name, no plan row, bad buffer, snapshots, no snapshot, match, differ,
 * domains, unterminated name. */
typedef struct _OP8_EXT_STATE {
    KSPIN_LOCK Lock; /* zero is the initialized state (KeInitializeSpinLock stores 0) */
    PVOID Page;
    ULONG Head[12];
    CHAR Unknown[32]; /* last name that is not a display clock, cut to 31 characters */
    OP8_EXT_RECORD Domain[OP8_EXT_DOMAINS];
} OP8_EXT_STATE;

C_ASSERT(OP8_EXT_STATUS_WORDS == 12 + 8 + OP8_EXT_DOMAINS * 16);
