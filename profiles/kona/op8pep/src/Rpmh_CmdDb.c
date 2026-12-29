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

static ULONG Db16(const UCHAR *p)
{
    return (ULONG)p[0] | (ULONG)p[1] << 8;
}

static ULONG Db32(const UCHAR *p)
{
    return Db16(p) | Db16(p + 2) << 16;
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
    if (Bytes < DB_DATA || Db32(Db + 4) != 0x0c0330dbu)
        return FALSE;
    for (s = 0; s < DB_SLAVES; s++) {
        const UCHAR *h = Db + DB_HEADERS + 16 * s;
        ULONG entries = DB_DATA + Db16(h + 2), data = DB_DATA + Db16(h + 4), count = Db16(h + 6);
        if (Db16(h) != Slave)
            continue;
        if (entries > Bytes || count > (Bytes - entries) / DB_ENTRY)
            return FALSE;
        for (i = 0; i < count; i++) {
            const UCHAR *e = Db + entries + DB_ENTRY * i;
            ULONG addr = Db32(e + 16), len = Db16(e + 20), at = data + Db16(e + 22);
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
        ULONG level = Db16(e.Aux + 2 * i);
        if (i && !level) {
            for (; i < e.AuxBytes / 2; i++)
                if (Db16(e.Aux + 2 * i))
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

/* lmx.mol and lcx.mol are metadata
 * entries in the ARC slave with address zero, not sendable resources.
 * Never relax the address checks in the command lookup above. */
/* The DSP pair and the APSS triple
 * are independent. Reject ambiguous entries even if levels agree. */
static BOOLEAN DbMinimum(const UCHAR *db,ULONG bytes,const CHAR names[][8],ULONG n,ULONG *value)
{
    if (!db || !n || n>3 || !value || bytes<DB_DATA || Db32(db+4)!=0x0c0330dbu) return FALSE;
    ULONG seen=0;
    for (ULONG s=0;s<DB_SLAVES;s++) {
        const UCHAR *h=db+DB_HEADERS+16*s;
        if (Db16(h)!=OP8_RPMH_ARC) continue;
        ULONG base=DB_DATA+Db16(h+2),aux=DB_DATA+Db16(h+4),count=Db16(h+6);
        if (base>bytes || count>(bytes-base)/DB_ENTRY || aux>bytes) return FALSE;
        for (ULONG i=0;i<count;i++) {
            const UCHAR *row=db+base+i*DB_ENTRY;
            for (ULONG id=0;id<n;id++) {
                if (!RtlEqualMemory(row,names[id],8)) continue;
                ULONG at=aux+Db16(row+22);
                if ((seen&(1u<<id)) || Db32(row+16) || Db16(row+20)!=2 ||
                    at>bytes-2 || !Db16(db+at)) return FALSE;
                value[id]=Db16(db+at);seen|=1u<<id;
            }
        }
    }
    return seen==((1u<<n)-1u);
}
BOOLEAN Op8CmdDbDspMinimum(const UCHAR *db,ULONG bytes,ULONG *mx,ULONG *cx)
{
    static const CHAR names[2][8]={"lmx.mol","lcx.mol"};
    ULONG value[2]={0};
    if (!mx || !cx || !DbMinimum(db,bytes,names,2,value)) return FALSE;
    *mx=value[0];*cx=value[1];return TRUE;
}
BOOLEAN Op8CmdDbSharedMinimum(const UCHAR *db,ULONG bytes,ULONG *out)
{
    static const CHAR names[3][8]={"mx.mol","cx.mol","mmcx.mol"};
    ULONG value[3]={0};
    if (!out || !DbMinimum(db,bytes,names,3,value)) return FALSE;
    RtlCopyMemory(out,value,sizeof(value));return TRUE;
}
