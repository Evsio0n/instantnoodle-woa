/* SPDX-License-Identifier: MIT */
/*
 * Votes for MMCX, the rail of the display and video blocks.
 *
 * On a OnePlus 8 the boot firmware leaves the rail's regulator (PM8150L S4) at 560 mV and the display clock at 300 MHz.
 * Linux asks for level 128 at that clock (dispcc-kona.c), which measures 612-616 mV; 192 is 676 mV, 256 is 720 mV and
 * 384 is 836 mV. op8pep holds level 128. Nothing in Windows changes the display clock, so the level is fixed.
 *
 * Nothing is sent when RpmhVote is 0, when the command database lacks the rail, or when the RSC is not the known
 * version. The outcome is saved as Status_RpmhV1.
 */
#include "op8pep.h"
#include "PEP_Utilities.h"
#include "PEP_Feature.h"
#include "PEP_Rpmh.h"
#include "Op8Rpmh.h"

#define RPMH_DISPLAY_USER  0u
#define RPMH_DISPLAY_LEVEL 128u /* 300 MHz */

/* Record states (Status_RpmhV1 word 1). */
enum { RpmhOff, RpmhNoMap, RpmhNoRail, RpmhWrongRsc, RpmhNotSent, RpmhVoted };

static ULONG g_RpmhRec[OP8_RPMH_STATUS_WORDS]; /* written once, before the first status is saved */

static ULONG RpmhRead(VOID *Context, ULONG Offset)
{
    return READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Context + Offset));
}

static VOID RpmhWrite(VOID *Context, ULONG Offset, ULONG Value)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Context + Offset), Value);
}

static VOID RpmhWait(VOID *Context, ULONG Microseconds)
{
    UNREFERENCED_PARAMETER(Context);
    KeStallExecutionProcessor(Microseconds);
}

static PVOID RpmhMap(ULONG64 Address, ULONG Bytes, ULONG Protect)
{
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)Address;
    return MmMapIoSpaceEx(pa, Bytes, Protect | PAGE_NOCACHE);
}

static BOOLEAN RpmhFindRail(const char *Name, OP8_RAIL_TABLE *Table)
{
    PUCHAR db = RpmhMap(OP8_CMDDB_PHYS, OP8_CMDDB_BYTES, PAGE_READONLY);
    PUCHAR copy = ExAllocatePool2(POOL_FLAG_NON_PAGED, OP8_CMDDB_BYTES, OP8PEP_TAG);
    BOOLEAN found = FALSE;
    if (db && copy) {
        for (ULONG i = 0; i < OP8_CMDDB_BYTES; i += sizeof(ULONG))
            *(PULONG)(copy + i) = READ_REGISTER_ULONG((volatile ULONG *)(db + i));
        found = Op8CmdDbRail(copy, OP8_CMDDB_BYTES, Name, Table);
    }
    if (copy)
        ExFreePoolWithTag(copy, OP8PEP_TAG);
    if (db)
        MmUnmapIoSpace(db, OP8_CMDDB_BYTES);
    return found;
}

static ULONG RpmhHoldMmcx(OP8_RSC *Rsc, OP8_RAIL *Rail)
{
    OP8_RAIL_TABLE table;
    if (!RpmhFindRail("mmcx.lvl", &table) || !Op8RailInit(Rail, &table, RPMH_DISPLAY_LEVEL))
        return RpmhNoRail;
    g_RpmhRec[2] = Op8RscInit(Rsc);
    if (g_RpmhRec[2] != OP8_RSC_OK)
        return RpmhWrongRsc;
    g_RpmhRec[3] = Op8RailVote(Rail, Rsc, RPMH_DISPLAY_USER, RPMH_DISPLAY_LEVEL);
    return g_RpmhRec[3] == OP8_RSC_OK ? RpmhVoted : RpmhNotSent;
}

/* Once, from PrepareHardware (PASSIVE_LEVEL). */
VOID Op8RpmhStart(VOID)
{
    OP8_RAIL rail = { 0 };
    OP8_RSC rsc = { 0 };
    ULONG state = RpmhOff;
    if (g_Op8Features.RpmhVote) {
        state = RpmhNoMap;
        rsc.Context = RpmhMap(OP8_RSC_PHYS, OP8_RSC_BYTES, PAGE_READWRITE);
        rsc.Read = RpmhRead;
        rsc.Write = RpmhWrite;
        rsc.Wait = RpmhWait;
        rsc.AllowWrite = TRUE;
        if (rsc.Context) {
            state = RpmhHoldMmcx(&rsc, &rail);
            MmUnmapIoSpace(rsc.Context, OP8_RSC_BYTES);
        }
    }
    g_RpmhRec[0] = 1;
    g_RpmhRec[1] = state;
    g_RpmhRec[4] = rsc.Id;
    g_RpmhRec[5] = rsc.Config;
    g_RpmhRec[6] = rail.Table.Addr;
    g_RpmhRec[7] = rail.Table.Count;
    g_RpmhRec[8] = state == RpmhVoted ? rail.Sent : OP8_CORNER_NONE;
    g_RpmhRec[9] = rsc.LastUs;
    g_RpmhRec[10] = rsc.Broken;
    g_RpmhRec[11] = (ULONG)(KeQueryInterruptTime() / 10000);
    Op8Log(OP8EV_RPMH, (NTSTATUS)state, (ULONG64)g_RpmhRec[2] << 32 | g_RpmhRec[3], g_RpmhRec[8]);
}

VOID Op8RpmhStatus(ULONG *Out)
{
    RtlCopyMemory(Out, g_RpmhRec, sizeof(g_RpmhRec));
}
