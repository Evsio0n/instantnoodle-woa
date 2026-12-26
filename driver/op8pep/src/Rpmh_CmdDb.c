/* SPDX-License-Identifier: MIT */
/*
 * The command database: names, addresses and auxiliary data of the RPMh resources, written by the boot firmware.
 *
 * Layout (Linux cmd-db.c, little endian): version, magic, eight 16-byte slave headers {id, entries offset, data
 * offset, count, version, 3 reserved}, checksum, reserved, then the data both offsets count from. An entry is
 * {name[8], priority[2], address, data length, data offset}. Every offset is checked against the size of the copy.
 */
#include "op8pep.h"
#include "Op8Rpmh.h"

#define DB_SLAVES  8u
#define DB_HEADERS 8u
#define DB_DATA    144u
#define DB_ENTRY   24u

static ULONG ReadLe16(const UCHAR *p)
{
    return (ULONG)p[0] | (ULONG)p[1] << 8;
}

static ULONG ReadLe32(const UCHAR *p)
{
    return ReadLe16(p) | ReadLe16(p + 2) << 16;
}

static BOOLEAN DbSameName(const UCHAR *id, const char *name)
{
    ULONG i;
    for (i = 0; i < 8; i++) {
        if (id[i] != (UCHAR)name[i])
            return FALSE;
        if (!name[i])
            return TRUE;
    }
    return name[8] == 0;
}

/* FALSE when the name is missing, the database is damaged, or the name stands for two addresses. */
BOOLEAN Op8CmdDbFind(const UCHAR *Db, ULONG Bytes, const char *Name, ULONG Slave, OP8_RPMH_ENTRY *Out)
{
    ULONG s, i, b;
    BOOLEAN found = FALSE;
    RtlZeroMemory(Out, sizeof(*Out));
    if (Bytes < DB_DATA || ReadLe32(Db + 4) != 0x0c0330dbu)
        return FALSE;
    for (s = 0; s < DB_SLAVES; s++) {
        const UCHAR *h = Db + DB_HEADERS + 16 * s;
        ULONG entries = DB_DATA + ReadLe16(h + 2), data = DB_DATA + ReadLe16(h + 4), count = ReadLe16(h + 6);
        if (ReadLe16(h) != Slave)
            continue;
        if (entries > Bytes || count > (Bytes - entries) / DB_ENTRY)
            return FALSE;
        for (i = 0; i < count; i++) {
            const UCHAR *e = Db + entries + DB_ENTRY * i;
            ULONG addr = ReadLe32(e + 16), len = ReadLe16(e + 20), at = data + ReadLe16(e + 22);
            if (!DbSameName(e, Name))
                continue;
            if ((addr >> 16 & 0xfu) != Slave || len > OP8_RPMH_AUX_MAX || at > Bytes || len > Bytes - at)
                return FALSE;
            if (found) {
                if (addr != Out->Addr)
                    return FALSE;
                continue; /* the firmware lists some regulators once per board variant */
            }
            Out->Addr = addr;
            Out->AuxBytes = len;
            for (b = 0; b < len; b++)
                Out->Aux[b] = Db[at + b];
            found = TRUE;
        }
    }
    return found;
}

/* The corner table of a voltage rail ("mmcx.lvl"): 16-bit levels, rising, padded with zeros. */
BOOLEAN Op8CmdDbRail(const UCHAR *Db, ULONG Bytes, const char *Name, OP8_RAIL_TABLE *Out)
{
    OP8_RPMH_ENTRY e;
    ULONG i;
    RtlZeroMemory(Out, sizeof(*Out));
    if (!Op8CmdDbFind(Db, Bytes, Name, OP8_RPMH_ARC, &e) || (e.AuxBytes & 1))
        return FALSE;
    for (i = 0; i < e.AuxBytes / 2; i++) {
        ULONG level = ReadLe16(e.Aux + 2 * i);
        if (i && !level) {
            for (; i < e.AuxBytes / 2; i++)
                if (ReadLe16(e.Aux + 2 * i))
                    return FALSE;
            break;
        }
        if (i ? level <= Out->Level[i - 1] : level != 0)
            return FALSE;
        Out->Level[i] = (USHORT)level;
        Out->Count = i + 1;
    }
    Out->Addr = e.Addr;
    return Out->Count >= 2;
}

/* The lowest corner that gives at least Level; OP8_CORNER_NONE when the rail cannot. */
ULONG Op8RailCorner(const OP8_RAIL_TABLE *Rail, ULONG Level)
{
    ULONG i;
    for (i = 0; i < Rail->Count; i++)
        if (Rail->Level[i] >= Level)
            return i;
    return OP8_CORNER_NONE;
}
