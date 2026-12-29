/* SPDX-License-Identifier: MIT */
/*
 * Votes to the RPMh, the always-on hardware that owns the shared voltage rails and bus clocks of the SoC.
 *
 *   Rpmh_CmdDb.c  finds a resource by name in the command database the boot firmware leaves in memory
 *   Rpmh_Rsc.c    sends address/value pairs through the application processor's RSC (resource state coordinator)
 *   Rpmh_Vote.c   keeps one vote per user of a rail and sends the highest
 *
 * These three files reach the hardware only through OP8_RSC, so tests/rpmh_test.c runs them on a development machine.
 * Register offsets, command format and order follow Linux rpmh-rsc.c, cmd-db.c and rpmhpd.c; addresses and TCS numbers
 * follow sm8250.dtsi.
 */
#pragma once

/* ---- Rpmh_CmdDb.c ---- */

#define OP8_CMDDB_PHYS  0x80860000ULL
#define OP8_CMDDB_BYTES 0x20000u

enum { OP8_RPMH_ARC = 3, OP8_RPMH_VRM = 4, OP8_RPMH_BCM = 5 }; /* bits 19:16 of a resource address */

#define OP8_RPMH_AUX_MAX 32
typedef struct _OP8_RPMH_ENTRY {
    ULONG Addr;
    ULONG AuxBytes;
    UCHAR Aux[OP8_RPMH_AUX_MAX];
} OP8_RPMH_ENTRY;

#define OP8_RAIL_LEVELS 16
typedef struct _OP8_RAIL_TABLE {
    ULONG Addr;
    ULONG Count;                    /* corners, including corner 0 = off */
    USHORT Level[OP8_RAIL_LEVELS]; /* voltage level of each corner, rising */
} OP8_RAIL_TABLE;

#define OP8_CORNER_NONE 0xFFFFFFFFu
BOOLEAN Op8CmdDbFind(const UCHAR *Db, ULONG Bytes, const char *Name, ULONG Slave, OP8_RPMH_ENTRY *Out);
BOOLEAN Op8CmdDbDspMinimum(const UCHAR *,ULONG,ULONG *,ULONG *);
BOOLEAN Op8CmdDbSharedMinimum(const UCHAR *,ULONG,ULONG *);
BOOLEAN Op8CmdDbRail(const UCHAR *Db, ULONG Bytes, const char *Name, OP8_RAIL_TABLE *Out);
ULONG Op8RailCorner(const OP8_RAIL_TABLE *Rail, ULONG Level);

/* ---- Rpmh_Rsc.c ---- */

#define OP8_RSC_DRV        2u            /* the operating system's DRV */
#define OP8_RSC_PHYS       0x18220000ULL /* apps_rsc, drv-2 */
#define OP8_RSC_BYTES      0x3000u       /* DRV registers and the eight TCSs in front of 0x2200 */
#define OP8_RSC_TCS_ACTIVE 0u            /* TCS 0-1 active, 2-4 sleep, 5-7 wake */
#define OP8_RSC_TCS_COUNT  8u            /* the hardware does not count the control set */
#define OP8_RSC_CMDS       16u

/* Results. From OP8_RSC_TIMEOUT on the state of the hardware is unknown and the RSC must not be used again. */
enum {
    OP8_RSC_OK,
    OP8_RSC_BAD_REQUEST,
    OP8_RSC_WRONG_HW, /* not the version 2 layout, or fewer TCSs or commands than the SM8250 has */
    OP8_RSC_BUSY,     /* the TCS is in use or still holds commands */
    OP8_RSC_READ_ONLY,
    OP8_RSC_TIMEOUT,
    OP8_RSC_INCOMPLETE, /* the transfer ended but a command did not report completion */
    OP8_RSC_STUCK       /* a control register did not take a value */
};

typedef struct _OP8_RSC {
    VOID *Context;
    ULONG (*Read)(VOID *Context, ULONG Offset);
    VOID (*Write)(VOID *Context, ULONG Offset, ULONG Value);
    VOID (*Wait)(VOID *Context, ULONG Microseconds);
    ULONG Id, Config;
    ULONG Tcs, Commands; /* from Config */
    BOOLEAN AllowWrite;
    BOOLEAN Broken;
    ULONG LastUs; /* how long the last transfer took, in wait steps */
#if defined(OP8_VCM_BW) && OP8_VCM_BW == 2
    /* Retain the existing five status reads only. */
    ULONG videoWait,videoStatus[5];
#endif
} OP8_RSC;

typedef struct _OP8_RPMH_CMD {
    ULONG Addr, Data;
} OP8_RPMH_CMD;

/* ACTIVE and retention use different slots. */
/* The optional TCU pair follows ARC on
 * wake and precedes ARC on sleep. The two sets always have equal size. */
typedef struct { OP8_RPMH_CMD sleep[5],wake[5]; ULONG count; } OP8_RSC_PAIR;
/* Native root is a separate, retained
 * platform protocol. Never mix these sets with the external TCU loan. */
typedef struct {
    OP8_RPMH_CMD arc[5],arcSleep[5],sleep[14],wake[14];
    /* Wake-only source, never add
     * a synthetic SLEEP=0 for an inherited oscillator. */
    OP8_RPMH_CMD xo;
    ULONG rails,paths;
    /* Admission only, never a command word. */
    ULONG64 arcLoan;
} OP8_ROOT_PROGRAM;
enum { RootInstall=1,RootVerify,RootRemove };
ULONG Op8RscRoot(OP8_RSC *,const OP8_ROOT_PROGRAM *,ULONG);
BOOLEAN Op8ExitRailEnter(VOID);
ULONG Op8RscRetention(OP8_RSC *,const OP8_RSC_PAIR *,BOOLEAN);
ULONG Op8RscInit(OP8_RSC *Rsc);
BOOLEAN Op8ExitWriter(OP8_RSC *);
BOOLEAN Op8ExitSlot(ULONG,ULONG);
BOOLEAN Op8ExitSecondSlot(ULONG);
ULONG Op8RscRadio(OP8_RSC *,ULONG);
ULONG Op8RscStorage(OP8_RSC *,const OP8_RPMH_CMD *,ULONG);
ULONG Op8RscWakeSet(OP8_RSC *,const OP8_RPMH_CMD *,ULONG);
ULONG Op8RscScan(OP8_RSC *,const OP8_RPMH_CMD *,ULONG);
ULONG Op8RscSend(OP8_RSC *Rsc, const OP8_RPMH_CMD *Cmd, ULONG Count);

/* Read only. One TCS: wait mask, control, status, enable mask, then address, data and status of each command. */
#define OP8_RSC_SNAP_WORDS (4u + 3u * OP8_RSC_CMDS)
VOID Op8RscSnapshot(OP8_RSC *Rsc, ULONG Tcs, ULONG *Out);

/* ---- Rpmh_Vote.c ---- */

#define OP8_RAIL_USERS 8u
typedef struct _OP8_RAIL {
    OP8_RAIL_TABLE Table;
    ULONG Floor;                /* lowest corner ever sent; at least 1, so the rail is never voted off */
    ULONG Sent;                 /* corner of the last completed vote; OP8_CORNER_NONE before the first */
    ULONG Want[OP8_RAIL_USERS]; /* corner each user needs, 0 = none */
} OP8_RAIL;

BOOLEAN Op8RailInit(OP8_RAIL *Rail, const OP8_RAIL_TABLE *Table, ULONG FloorLevel);
ULONG Op8RailVote(OP8_RAIL *Rail, OP8_RSC *Rsc, ULONG User, ULONG Level);
