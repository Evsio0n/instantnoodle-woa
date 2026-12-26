/* SPDX-License-Identifier: MIT */
/*
 * Tests of src/Rpmh_*.c against a model of the RSC and the RPMh.
 *
 *   cc -std=c11 -Wall -Wextra -Itests/host -Isrc tests/test_rpmh.c src/rpmh/cmd_db.c src/rpmh/rsc.c src/rpmh/vote.c -o rpmh_test && ./rpmh_test [cmd-db]
 *
 * The optional argument is a copy of a phone's command database (128 KB at 0x80860000).
 */
#include <stdio.h>
#include <stdlib.h>
#include "op8pep.h"
#include "rpmh/rpmh.h"

static int bad, checks;
#define CHECK(x) (checks++, (x) ? (void)0 : (bad++, (void)printf("FAILED line %d: %s\n", __LINE__, #x)))

/* ---- the model ---- */

#define TCS0 0xd00u
typedef struct {
    ULONG reg[OP8_RSC_BYTES / 4];
    ULONG irqLatch; /* raw completion, visible in IRQ_STATUS only while enabled */
    int running, delay, left;
    ULONG rail[0x100]; /* last value each ARC/VRM address received, by (addr >> 4) & 0xff */
    ULONG sent[64], sentAddr[64];
    int sends, writes, reads, triggers, waited;
    int never, drop, irqStuck, controlStuck, enableStuck;
    int foreign; /* writes outside TCS 0 and the interrupt registers */
} SIM;

static void simFinish(SIM *s)
{
    ULONG i, en = s->reg[(TCS0 + 0x1c) / 4];
    for (i = 0; i < 16; i++)
        if (en >> i & 1) {
            ULONG c = TCS0 + 0x30 + 20 * i, addr = s->reg[(c + 4) / 4], data = s->reg[(c + 8) / 4];
            if (s->drop == (int)i + 1) {
                s->reg[(c + 12) / 4] = 0x101;
                continue;
            }
            s->reg[(c + 12) / 4] = 0x10101;
            s->rail[addr >> 4 & 0xff] = data;
            s->sentAddr[s->sends] = addr;
            s->sent[s->sends++] = data;
        }
    s->running = 0;
    s->irqLatch = s->reg[0xd00 / 4] & 1;
}

static ULONG simRead(void *c, ULONG off)
{
    SIM *s = c;
    s->reads++;
    if (off >= OP8_RSC_BYTES || (off & 3)) {
        printf("read outside: %#x\n", off);
        bad++;
        return 0;
    }
    if (off == 0xd04)
        return s->irqStuck ? 1 : s->irqLatch;
    if (off == TCS0 + 0x18)
        return !s->running;
    return s->reg[off / 4];
}

static void simWrite(void *c, ULONG off, ULONG v)
{
    SIM *s = c;
    s->writes++;
    if (off != 0xd00 && off != 0xd08 && (off < TCS0 + 0x10 || off >= TCS0 + 0x30 + 20 * 16))
        s->foreign++;
    if (s->running)
        CHECK(!"write while the set is running");
    if (off == 0xd08) {
        s->irqLatch &= ~v;
        return;
    }
    if ((off == TCS0 + 0x14 && s->controlStuck) || (off == TCS0 + 0x1c && s->enableStuck))
        return;
    if (off == TCS0 + 0x14 && (v & 0x01010000) == 0x01010000) {
        CHECK(s->reg[off / 4] == 0x00010000); /* the mode was enabled before, without the trigger */
        CHECK(!s->irqLatch);
        s->triggers++;
        s->running = 1;
        s->left = s->delay;
    }
    s->reg[off / 4] = v;
}

static void simWait(void *c, ULONG us)
{
    SIM *s = c;
    s->waited += (int)us;
    if (s->running && !s->never && (s->left -= (int)us) <= 0)
        simFinish(s);
}

static void simNew(SIM *s, OP8_RSC *r)
{
    memset(s, 0, sizeof(*s));
    s->reg[0] = 0x00020000; /* these three values were read from a OnePlus 8 */
    s->reg[0xc / 4] = 0x800c8104;
    s->reg[0xd00 / 4] = 1;
    s->delay = 130;
    memset(r, 0, sizeof(*r));
    r->Context = s;
    r->Read = simRead;
    r->Write = simWrite;
    r->Wait = simWait;
    r->AllowWrite = TRUE;
}

/* ---- a small command database ---- */

static void p16(UCHAR *p, ULONG v)
{
    p[0] = (UCHAR)v;
    p[1] = (UCHAR)(v >> 8);
}
static void p32(UCHAR *p, ULONG v)
{
    p16(p, v);
    p16(p + 2, v >> 16);
}

#define DB_BYTES 1024u
static ULONG dbEntries, dbAux;
static void dbSlave(UCHAR *db, int h, ULONG id, ULONG entries, ULONG data, ULONG count)
{
    p16(db + 8 + 16 * h, id);
    p16(db + 10 + 16 * h, entries);
    p16(db + 12 + 16 * h, data);
    p16(db + 14 + 16 * h, count);
}
static void dbAdd(UCHAR *db, const char *name, ULONG addr, const USHORT *aux, ULONG n, ULONG dataBase)
{
    UCHAR *e = db + 144 + dbEntries;
    ULONG i;
    for (i = 0; i < 8 && name[i]; i++)
        e[i] = (UCHAR)name[i];
    p32(e + 16, addr);
    p16(e + 20, 2 * n);
    p16(e + 22, dbAux - dataBase);
    for (i = 0; i < n; i++)
        p16(db + 144 + dbAux + 2 * i, aux[i]);
    dbEntries += 24;
    dbAux += 2 * n;
}
static void dbNew(UCHAR *db)
{
    static const USHORT mm[16] = { 0, 64, 128, 192, 256, 384 }, one[2] = { 1, 0 }, two[2] = { 2, 0 };
    static const USHORT falls[4] = { 0, 64, 48, 128 }, gap[6] = { 0, 64, 0, 128, 0, 0 }, start[4] = { 16, 64, 0, 0 };
    memset(db, 0, DB_BYTES);
    p32(db, 1);
    p32(db + 4, 0x0c0330db);
    dbEntries = 0;
    dbAux = 400;
    dbSlave(db, 0, 3, 0, 400, 5);
    dbAdd(db, "mmcx.lvl", 0x30080, mm, 16, 400);
    dbAdd(db, "falls", 0x30090, falls, 4, 400);
    dbAdd(db, "gap", 0x300a0, gap, 6, 400);
    dbAdd(db, "start", 0x300b0, start, 4, 400);
    dbAdd(db, "wrong", 0x40000, mm, 16, 400);
    dbSlave(db, 1, 4, 120, 400, 5);
    dbAdd(db, "ldoa18", 0x41c00, one, 2, 400);
    dbAdd(db, "smpa4", 0x40000, one, 2, 400);
    dbAdd(db, "smpa4", 0x40000, one, 2, 400);
    dbAdd(db, "twice", 0x40100, one, 2, 400);
    dbAdd(db, "twice", 0x40200, two, 2, 400);
}

static void testDb(void)
{
    UCHAR db[DB_BYTES], cut[DB_BYTES];
    OP8_RPMH_ENTRY e;
    OP8_RAIL_TABLE t;
    ULONG n;
    dbNew(db);
    CHECK(Op8CmdDbRail(db, DB_BYTES, "mmcx.lvl", &t) && t.Addr == 0x30080 && t.Count == 6 && t.Level[5] == 384);
    CHECK(Op8RailCorner(&t, 64) == 1 && Op8RailCorner(&t, 65) == 2 && Op8RailCorner(&t, 384) == 5);
    CHECK(Op8RailCorner(&t, 385) == OP8_CORNER_NONE);
    CHECK(Op8CmdDbFind(db, DB_BYTES, "ldoa18", OP8_RPMH_VRM, &e) && e.Addr == 0x41c00 && e.AuxBytes == 4 &&
          e.Aux[0] == 1);
    CHECK(Op8CmdDbFind(db, DB_BYTES, "smpa4", OP8_RPMH_VRM, &e) && e.Addr == 0x40000);
    CHECK(!Op8CmdDbFind(db, DB_BYTES, "twice", OP8_RPMH_VRM, &e));
    CHECK(!Op8CmdDbFind(db, DB_BYTES, "ldoa18", OP8_RPMH_ARC, &e));
    CHECK(!Op8CmdDbFind(db, DB_BYTES, "ldoa1", OP8_RPMH_VRM, &e) &&
          !Op8CmdDbFind(db, DB_BYTES, "mmcx.lvl2", OP8_RPMH_ARC, &e));
    CHECK(!Op8CmdDbFind(db, DB_BYTES, "wrong", OP8_RPMH_ARC, &e));
    CHECK(!Op8CmdDbRail(db, DB_BYTES, "falls", &t) && !Op8CmdDbRail(db, DB_BYTES, "gap", &t) &&
          !Op8CmdDbRail(db, DB_BYTES, "start", &t));
    db[4] ^= 1;
    CHECK(!Op8CmdDbRail(db, DB_BYTES, "mmcx.lvl", &t));
    db[4] ^= 1;
    /* Any length and any damage: no access outside the copy (run with -fsanitize=address). */
    for (n = 0; n <= DB_BYTES; n++) {
        UCHAR *copy = malloc(n ? n : 1);
        memcpy(copy, db, n);
        Op8CmdDbRail(copy, n, "mmcx.lvl", &t);
        Op8CmdDbFind(copy, n, "ldoa18", OP8_RPMH_VRM, &e);
        free(copy);
    }
    srand(1);
    for (n = 0; n < 200000; n++) {
        UCHAR *copy = malloc(DB_BYTES);
        memcpy(cut, db, DB_BYTES);
        cut[8 + rand() % (DB_BYTES - 8)] = (UCHAR)rand();
        cut[8 + rand() % 40] = (UCHAR)rand();
        memcpy(copy, cut, DB_BYTES);
        Op8CmdDbRail(copy, DB_BYTES, "mmcx.lvl", &t);
        Op8CmdDbFind(copy, DB_BYTES, "ldoa18", OP8_RPMH_VRM, &e);
        free(copy);
    }
}

static void testPhoneDb(const char *path)
{
    UCHAR *db = malloc(OP8_CMDDB_BYTES);
    OP8_RAIL_TABLE t;
    OP8_RPMH_ENTRY e;
    FILE *f = fopen(path, "rb");
    CHECK(f && fread(db, 1, OP8_CMDDB_BYTES, f) == OP8_CMDDB_BYTES);
    if (f)
        fclose(f);
    CHECK(Op8CmdDbRail(db, OP8_CMDDB_BYTES, "mmcx.lvl", &t) && t.Addr == 0x30080 && t.Count == 6 &&
          Op8RailCorner(&t, 64) == 1 && Op8RailCorner(&t, 256) == 4);
    CHECK(Op8CmdDbRail(db, OP8_CMDDB_BYTES, "cx.lvl", &t) && t.Addr == 0x30000 && t.Count == 9);
    CHECK(Op8CmdDbRail(db, OP8_CMDDB_BYTES, "ebi.lvl", &t) && t.Count == 14);
    CHECK(!Op8CmdDbRail(db, OP8_CMDDB_BYTES, "mss.lvl", &t)); /* this phone has no level table for it */
    CHECK(Op8CmdDbFind(db, OP8_CMDDB_BYTES, "ldoa18", OP8_RPMH_VRM, &e) && e.Addr == 0x41c00);
    CHECK(Op8CmdDbFind(db, OP8_CMDDB_BYTES, "ldoa9", OP8_RPMH_VRM, &e) && e.Addr == 0x41e00);
    CHECK(Op8CmdDbFind(db, OP8_CMDDB_BYTES, "MM0", OP8_RPMH_BCM, &e) && e.Addr == 0x5009c && e.AuxBytes == 8);
    free(db);
}

/* ---- transport ---- */

static void testRsc(void)
{
    static const OP8_RPMH_CMD two[2] = { { 0x30080, 4 }, { 0x41c04, 1 } }, same[2] = { { 0x30080, 4 }, { 0x30080, 5 } };
    OP8_RPMH_CMD many[17];
    SIM s;
    OP8_RSC r;
    int i, w;
    simNew(&s, &r);
    CHECK(Op8RscInit(&r) == OP8_RSC_OK && r.Tcs == 8 && r.Commands == 16 && !s.writes);
    CHECK(Op8RscSend(&r, two, 2) == OP8_RSC_OK && s.sends == 2 && s.sentAddr[0] == 0x30080 && s.sent[0] == 4 &&
          s.sent[1] == 1);
    CHECK(r.LastUs >= 120 && r.LastUs <= 140 && !r.Broken && !s.foreign);
    CHECK(!s.reg[(TCS0 + 0x1c) / 4] && !s.reg[(TCS0 + 0x14) / 4] && !s.irqLatch);
    /* The second transfer must not take the first one's completion for its own. */
    s.delay = 3000;
    CHECK(Op8RscSend(&r, two, 1) == OP8_RSC_OK && s.sends == 3 && r.LastUs >= 2990);
    for (i = 0; i < 17; i++) {
        many[i].Addr = 0x30000 + 16 * (ULONG)i;
        many[i].Data = 1;
    }
    s.delay = 50;
    CHECK(Op8RscSend(&r, many, 16) == OP8_RSC_OK && s.sends == 19);
    w = s.writes;
    CHECK(Op8RscSend(&r, many, 17) == OP8_RSC_BAD_REQUEST && Op8RscSend(&r, many, 0) == OP8_RSC_BAD_REQUEST &&
          Op8RscSend(&r, same, 2) == OP8_RSC_BAD_REQUEST && s.writes == w);
    r.AllowWrite = FALSE;
    CHECK(Op8RscSend(&r, two, 1) == OP8_RSC_READ_ONLY && s.writes == w && !r.Broken);

    simNew(&s, &r); /* the interrupt status is enabled when the firmware left it off */
    Op8RscInit(&r);
    s.reg[0xd00 / 4] = 6;
    CHECK(Op8RscSend(&r, two, 1) == OP8_RSC_OK && s.sends == 1 && s.reg[0xd00 / 4] == 7);

    simNew(&s, &r); /* somebody else's commands */
    Op8RscInit(&r);
    s.reg[(TCS0 + 0x1c) / 4] = 1;
    CHECK(Op8RscSend(&r, two, 1) == OP8_RSC_BUSY && !s.writes && !r.Broken);
    simNew(&s, &r);
    Op8RscInit(&r);
    s.running = 1;
    CHECK(Op8RscSend(&r, two, 1) == OP8_RSC_BUSY && !s.writes);

    simNew(&s, &r); /* no answer: give up, then never touch it again */
    Op8RscInit(&r);
    s.never = 1;
    CHECK(Op8RscSend(&r, two, 1) == OP8_RSC_TIMEOUT && r.Broken && s.waited >= 100000 && s.waited < 101000);
    w = s.writes;
    CHECK(Op8RscSend(&r, two, 1) == OP8_RSC_WRONG_HW && s.writes == w);

    simNew(&s, &r); /* one command is not answered */
    Op8RscInit(&r);
    s.drop = 2;
    CHECK(Op8RscSend(&r, two, 2) == OP8_RSC_INCOMPLETE && r.Broken);

    simNew(&s, &r);
    Op8RscInit(&r);
    s.irqStuck = 1;
    CHECK(Op8RscSend(&r, two, 1) == OP8_RSC_STUCK && r.Broken && !s.triggers);
    simNew(&s, &r);
    Op8RscInit(&r);
    s.controlStuck = 1;
    CHECK(Op8RscSend(&r, two, 1) == OP8_RSC_STUCK && r.Broken && !s.triggers && !s.reg[(TCS0 + 0x1c) / 4]);
    simNew(&s, &r);
    Op8RscInit(&r);
    s.enableStuck = 1;
    CHECK(Op8RscSend(&r, two, 1) == OP8_RSC_STUCK && r.Broken && !s.triggers);

    simNew(&s, &r); /* another chip */
    s.reg[0] = 0x00030000;
    CHECK(Op8RscInit(&r) == OP8_RSC_WRONG_HW && Op8RscSend(&r, two, 1) == OP8_RSC_WRONG_HW && !s.writes);
    simNew(&s, &r);
    s.reg[0xc / 4] = 16u << 27 | 7u << 12;
    CHECK(Op8RscInit(&r) == OP8_RSC_WRONG_HW && !s.writes);
    simNew(&s, &r);
    {
        ULONG snap[OP8_RSC_SNAP_WORDS], t;
        for (t = 0; t < OP8_RSC_TCS_COUNT; t++)
            Op8RscSnapshot(&r, t, snap);
        CHECK(!s.writes);
    }
}

/* ---- votes ---- */

static void testVote(void)
{
    UCHAR db[DB_BYTES];
    OP8_RAIL_TABLE t;
    OP8_RAIL a;
    SIM s;
    OP8_RSC r;
    int i;
    dbNew(db);
    Op8CmdDbRail(db, DB_BYTES, "mmcx.lvl", &t);
    CHECK(!Op8RailInit(&a, &t, 0) && !Op8RailInit(&a, &t, 400));
    simNew(&s, &r);
    Op8RscInit(&r);
    CHECK(Op8RailVote(&a, &r, 0, 64) == OP8_RSC_BAD_REQUEST && !s.writes); /* not initialised */
    CHECK(Op8RailInit(&a, &t, 64) && a.Floor == 1);
    CHECK(Op8RailVote(&a, &r, 0, 256) == OP8_RSC_OK && s.rail[8] == 4);
    CHECK(Op8RailVote(&a, &r, 1, 128) == OP8_RSC_OK && s.triggers == 1); /* lower: nothing to send */
    CHECK(Op8RailVote(&a, &r, 1, 384) == OP8_RSC_OK && s.rail[8] == 5);
    CHECK(Op8RailVote(&a, &r, 0, 0) == OP8_RSC_OK && s.rail[8] == 5 && s.triggers == 2);
    CHECK(Op8RailVote(&a, &r, 1, 0) == OP8_RSC_OK && s.rail[8] == 1); /* the floor, never off */
    CHECK(Op8RailVote(&a, &r, 4, 64) == OP8_RSC_BAD_REQUEST && Op8RailVote(&a, &r, 0, 385) == OP8_RSC_BAD_REQUEST);
    CHECK(a.Want[0] == 0 && a.Sent == 1);

    s.reg[(TCS0 + 0x1c) / 4] = 1; /* a failed vote changes nothing and can be repeated */
    CHECK(Op8RailVote(&a, &r, 0, 256) == OP8_RSC_BUSY && a.Want[0] == 0 && a.Sent == 1);
    s.reg[(TCS0 + 0x1c) / 4] = 0;
    CHECK(Op8RailVote(&a, &r, 0, 256) == OP8_RSC_OK && s.rail[8] == 4);

    /* Random users: the rail is always the highest vote, never below the floor. */
    srand(2);
    Op8RailInit(&a, &t, 128);
    for (i = 0; i < 50000; i++) {
        static const ULONG lv[6] = { 0, 64, 128, 192, 256, 384 };
        static ULONG want[4];
        ULONG u = (ULONG)rand() % 4, k = (ULONG)rand() % 6, j, top = 2;
        s.sends = 0;
        s.delay = rand() % 300;
        want[u] = k;
        CHECK(Op8RailVote(&a, &r, u, lv[k]) == OP8_RSC_OK);
        for (j = 0; j < 4; j++)
            if (want[j] > top)
                top = want[j];
        CHECK(s.rail[8] == top && a.Sent == top);
    }
    CHECK(!s.foreign);
}

int main(int argc, char **argv)
{
    testDb();
    testRsc();
    testVote();
    if (argc > 1)
        testPhoneDb(argv[1]);
    printf("%d checks, %d failed\n", checks, bad);
    return bad != 0;
}
