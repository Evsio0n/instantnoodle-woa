/* SPDX-License-Identifier: MIT */
/*
 * One voltage rail shared by several users. The RPMh keeps a single vote per rail for the whole operating system, so a
 * new vote replaces the old one; this file remembers what every user needs and sends the highest.
 *
 * A user raises its vote before it raises a clock and lowers it after it has lowered the clock. Op8RailVote returns
 * once the rail has answered, so the clock may be raised as soon as it returns OP8_RSC_OK.
 *
 * What the boot firmware voted is not readable. The floor has to be at least that, and until the first vote is sent the
 * rail simply stays where the firmware left it.
 */
#include "op8pep.h"
#include "Op8Rpmh.h"

BOOLEAN Op8RailInit(OP8_RAIL *Rail, const OP8_RAIL_TABLE *Table, ULONG FloorLevel)
{
    ULONG floor = Op8RailCorner(Table, FloorLevel);
    RtlZeroMemory(Rail, sizeof(*Rail));
    if (floor == OP8_CORNER_NONE || !floor)
        return FALSE;
    Rail->Table = *Table;
    Rail->Floor = floor;
    Rail->Sent = OP8_CORNER_NONE;
    return TRUE;
}

/* Level 0 withdraws the user's vote. On any error the user's previous vote stays in force. One caller at a time. */
ULONG Op8RailVote(OP8_RAIL *Rail, OP8_RSC *Rsc, ULONG User, ULONG Level)
{
    ULONG i, corner, highest, before, result;
    OP8_RPMH_CMD cmd;
    if (User >= OP8_RAIL_USERS || !Rail->Floor)
        return OP8_RSC_BAD_REQUEST;
    corner = Level ? Op8RailCorner(&Rail->Table, Level) : 0;
    if (corner == OP8_CORNER_NONE)
        return OP8_RSC_BAD_REQUEST;
    before = Rail->Want[User];
    Rail->Want[User] = corner;
    highest = Rail->Floor;
    for (i = 0; i < OP8_RAIL_USERS; i++)
        if (Rail->Want[i] > highest)
            highest = Rail->Want[i];
    if (highest == Rail->Sent)
        return OP8_RSC_OK;
    cmd.Addr = Rail->Table.Addr;
    cmd.Data = highest;
    result = Op8RscSend(Rsc, &cmd, 1);
    if (result == OP8_RSC_OK)
        Rail->Sent = highest;
    else
        Rail->Want[User] = before;
    return result;
}
