/* SPDX-License-Identifier: MIT */
/* volbus.c -- see volbus.h. The arbiter (v5) is used as in Linux' spmi-pmic-arb.c, the pins as in pinctrl-spmi-gpio.c. */
#include "volbus.h"

#define SPMI_CORE  0x0c440000ULL /* 0x900 + 4n: which peripheral channel n serves, bits 19:8 */
#define SPMI_CNFG  0x0c40a000ULL /* 0x700 + 4n: whose channel n is, bits 2:0, 0 = this processor */
#define SPMI_CHNLS 0x0c600000ULL /* 0x10000 per channel */

enum { CMD = 0x00, STATUS = 0x08, WDATA = 0x10, RDATA = 0x18, GATE = 0x100, PENDING = 0x104, CLEAR = 0x108 };

enum {
    PIN_TYPE = 0x04,
    PIN_LEVEL = 0x10,
    SET_EDGE = 0x11,
    ON_HIGH = 0x12,
    ON_LOW = 0x13,
    LATCH_CLEAR = 0x14,
    IRQ_ON = 0x15,
    IRQ_OFF = 0x16,
    PIN_MODE = 0x40,
    PIN_ENABLE = 0x46
};

#define TRIES 8u
static const USHORT Part[VOLUME_KEYS] = {0x0c5, 0x0c6}; /* slave 0, GPIO 6 and GPIO 7 */

static volatile UCHAR *MapRegisters(ULONGLONG pa, SIZE_T bytes)
{
    PHYSICAL_ADDRESS a;
    a.QuadPart = (LONGLONG)pa;
    return MmMapIoSpaceEx(a, bytes, PAGE_READWRITE | PAGE_NOCACHE);
}

static ULONG ReadReg(volatile UCHAR *b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }

static VOID WriteReg(volatile UCHAR *b, ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(b + o), v); }

static BOOLEAN RunSpmiCommand(volatile UCHAR *page, ULONG command)
{
    ULONG k, st;
    WriteReg(page, CMD, command);
    for (k = 0; k < 2000; k++) {
        st = ReadReg(page, STATUS);
        if (st & 1)
            return !(st & 0xe);
        KeStallExecutionProcessor(1);
    }
    return FALSE;
}

/* About 1 in 200 transfers is dropped or wrong on this phone: a value counts when two reads in a row agree. */
static BOOLEAN ReadPmicReg(volatile UCHAR *page, UCHAR reg, UCHAR *value)
{
    ULONG k, good = 0;
    UCHAR last = 0, now;
    for (k = 0; k < 2 * TRIES; k++) {
        if (!RunSpmiCommand(page, 1u << 27 | (ULONG)reg << 4)) {
            good = 0;
            continue;
        }
        now = (UCHAR)ReadReg(page, RDATA);
        if (good && now == last) {
            *value = now;
            return TRUE;
        }
        last = now;
        good = 1;
    }
    return FALSE;
}

/* Every register written here is a plain 1, or a "write 1 to do it" bit: doing it twice changes nothing. */
static BOOLEAN WritePmicOne(volatile UCHAR *page, UCHAR reg)
{
    ULONG k;
    for (k = 0; k < TRIES; k++) {
        WriteReg(page, WDATA, 1);
        if (RunSpmiCommand(page, (ULONG)reg << 4))
            return TRUE;
    }
    return FALSE;
}

static BOOLEAN PmicRegIs(volatile UCHAR *page, UCHAR reg, UCHAR mask, UCHAR want)
{
    UCHAR v;
    return ReadPmicReg(page, reg, &v) && (v & mask) == want;
}

NTSTATUS VolumeBusOpen(VOLUME_BUS *b)
{
    volatile UCHAR *core = MapRegisters(SPMI_CORE, 0x2000), *cnfg = MapRegisters(SPMI_CNFG, 0x1000);
    ULONG k, n;
    if (core && cnfg && ReadReg(core, 0) >> 28 == 5)
        for (n = 0; n < 512; n++) {
            ULONG map = ReadReg(core, 0x900 + 4 * n);
            for (k = 0; map && k < VOLUME_KEYS; k++)
                if ((map >> 8 & 0xfff) == Part[k] && !(ReadReg(cnfg, 0x700 + 4 * n) & 7) && !b->page[k])
                    b->page[k] = MapRegisters(SPMI_CHNLS + 0x10000ULL * n, 0x1000);
        }
    if (core)
        MmUnmapIoSpace((PVOID)core, 0x2000);
    if (cnfg)
        MmUnmapIoSpace((PVOID)cnfg, 0x1000);
    for (k = 0; k < VOLUME_KEYS; k++)
        if (!b->page[k] || !PmicRegIs(b->page[k], PIN_TYPE, 0xff, 0x10) || !PmicRegIs(b->page[k], PIN_MODE, 3, 0) ||
            !PmicRegIs(b->page[k], PIN_ENABLE, 0x80, 0x80)) {
            NTSTATUS why = b->page[k] ? STATUS_DEVICE_CONFIGURATION_ERROR : STATUS_NOT_FOUND;
            VolumeBusClose(b);
            return why;
        }
    return STATUS_SUCCESS;
}

VOID VolumeBusClose(VOLUME_BUS *b)
{
    ULONG k;
    VolumeBusDisarm(b);
    ExAcquireFastMutex(&b->busy);
    for (k = 0; k < VOLUME_KEYS; k++)
        if (b->page[k]) {
            MmUnmapIoSpace((PVOID)b->page[k], 0x1000);
            b->page[k] = NULL;
        }
    ExReleaseFastMutex(&b->busy);
}

/* The gate is a register of the arbiter itself, so closing it cannot be dropped: it always silences the key. */
static VOID DisarmKey(VOLUME_BUS *b, ULONG k)
{
    WriteReg(b->page[k], GATE, 0);
    WritePmicOne(b->page[k], IRQ_OFF);
    b->armed[k] = FALSE;
}

BOOLEAN VolumeBusArm(VOLUME_BUS *b)
{
    ULONG k;
    BOOLEAN all = TRUE;
    ExAcquireFastMutex(&b->busy);
    for (k = 0; k < VOLUME_KEYS; k++) {
        volatile UCHAR *p = b->page[k];
        if (!p || b->armed[k]) {
            all = all && p;
            continue;
        }
        if (WritePmicOne(p, SET_EDGE) && WritePmicOne(p, ON_HIGH) && WritePmicOne(p, ON_LOW) &&
            WritePmicOne(p, LATCH_CLEAR) && WritePmicOne(p, IRQ_ON) && PmicRegIs(p, SET_EDGE, 1, 1) &&
            PmicRegIs(p, ON_HIGH, 1, 1) && PmicRegIs(p, ON_LOW, 1, 1) && PmicRegIs(p, IRQ_ON, 1, 1)) {
            WriteReg(p, CLEAR, ReadReg(p, PENDING));
            WriteReg(p, GATE, 1);
            b->armed[k] = ReadReg(p, GATE) & 1;
        }
        if (!b->armed[k]) {
            DisarmKey(b, k);
            all = FALSE;
        }
    }
    ExReleaseFastMutex(&b->busy);
    return all;
}

VOID VolumeBusDisarm(VOLUME_BUS *b)
{
    ULONG k;
    ExAcquireFastMutex(&b->busy);
    for (k = 0; k < VOLUME_KEYS; k++)
        if (b->page[k] && b->armed[k])
            DisarmKey(b, k);
    ExReleaseFastMutex(&b->busy);
}

BOOLEAN VolumeBusInterrupt(VOLUME_BUS *b)
{
    ULONG k;
    BOOLEAN ours = FALSE;
    ExAcquireFastMutex(&b->busy);
    for (k = 0; k < VOLUME_KEYS; k++) {
        volatile UCHAR *p = b->page[k];
        ULONG pending = p && b->armed[k] ? ReadReg(p, PENDING) : 0;
        if (!pending)
            continue;
        ours = TRUE;
        WriteReg(p, CLEAR, pending); /* first here, then in the power chip: an edge in between is reported again */
        if (!WritePmicOne(p, LATCH_CLEAR)) {
            /* The interrupt line is shared with the power key and stays high while a source is on. */
            DisarmKey(b, k);
            b->faults++;
        }
    }
    ExReleaseFastMutex(&b->busy);
    return ours;
}

UCHAR VolumeBusPressed(VOLUME_BUS *b)
{
    ULONG k;
    UCHAR mask = 0;
    ExAcquireFastMutex(&b->busy);
    for (k = 0; k < VOLUME_KEYS; k++)
        if (b->page[k] && b->armed[k] && PmicRegIs(b->page[k], PIN_LEVEL, 1, 0))
            mask |= (UCHAR)(1u << k);
    ExReleaseFastMutex(&b->busy);
    return mask;
}
