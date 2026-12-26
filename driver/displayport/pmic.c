/* SPDX-License-Identifier: MIT */
/* pmic.c -- SPMI arbiter v5, the application processor's channels. See op8dp.h. */
#include "op8dp.h"
#include "pmic.h"

#define SPMI_CORE  0x0c440000ULL
#define SPMI_CNFG  0x0c40a000ULL
#define SPMI_OBS   0x0e600000ULL
#define SPMI_CHNLS 0x0c600000ULL
#define TRIES      6u

static struct {
    ULONGLONG pa;
    volatile UCHAR *va;
} Pages[8];

static volatile UCHAR *MapSpmiPage(ULONGLONG pa)
{
    ULONG k;
    for (k = 0; k < RTL_NUMBER_OF(Pages); k++) {
        if (!Pages[k].va) {
            Pages[k].va = MapRegisters(pa, 0x1000);
            Pages[k].pa = pa;
        }
        if (Pages[k].pa == pa)
            return Pages[k].va;
    }
    return NULL;
}

VOID SpmiUnmap(VOID)
{
    ULONG k;
    for (k = 0; k < RTL_NUMBER_OF(Pages); k++) {
        if (Pages[k].va)
            MmUnmapIoSpace((PVOID)Pages[k].va, 0x1000);
        Pages[k].va = NULL;
        Pages[k].pa = 0;
    }
}

LONG SpmiChannel(ULONG peripheral, BOOLEAN writable)
{
    volatile UCHAR *core = MapRegisters(SPMI_CORE, 0x2000), *cnfg = MapRegisters(SPMI_CNFG, 0x1000);
    LONG channel = -1;
    ULONG n;
    if (core && cnfg && ReadReg(core, 0) >> 28 == 5)
        for (n = 0; n < 512 && channel < 0; n++) {
            ULONG map = ReadReg(core, 0x900 + 4 * n);
            if (map && (map >> 8 & 0xfff) == peripheral && (!writable || !(ReadReg(cnfg, 0x700 + 4 * n) & 7)))
                channel = (LONG)n;
        }
    if (core)
        MmUnmapIoSpace((PVOID)core, 0x2000);
    if (cnfg)
        MmUnmapIoSpace((PVOID)cnfg, 0x1000);
    return channel;
}

static BOOLEAN WaitForTransfer(volatile UCHAR *c)
{
    ULONG k, st;
    for (k = 0; k < 2000; k++) {
        st = ReadReg(c, 8);
        if (st & 1)
            return !(st & 0xe);
        KeStallExecutionProcessor(1);
    }
    return FALSE;
}

BOOLEAN SpmiReadOnce(LONG channel, UCHAR reg, UCHAR *value)
{
    ULONGLONG a = SPMI_OBS + 0x80ULL * (ULONG)channel;
    volatile UCHAR *page = channel < 0 ? NULL : MapSpmiPage(a & ~0xfffULL);
    if (!page)
        return FALSE;
    page += a & 0xfff;
    WriteReg(page, 0, 1u << 27 | (ULONG)reg << 4);
    if (!WaitForTransfer(page))
        return FALSE;
    *value = (UCHAR)ReadReg(page, 0x18);
    return TRUE;
}

BOOLEAN SpmiRead(LONG channel, UCHAR reg, UCHAR *value)
{
    ULONG k;
    UCHAR a, b;
    for (k = 0; k < TRIES; k++) {
        if (SpmiReadOnce(channel, reg, &a)) {
            KeStallExecutionProcessor(20);
            if (SpmiReadOnce(channel, reg, &b) && a == b) {
                *value = a;
                return TRUE;
            }
        }
        KeStallExecutionProcessor(50);
    }
    return FALSE;
}

volatile UCHAR *SpmiWritePage(LONG channel)
{
    return channel < 0 ? NULL : MapSpmiPage(SPMI_CHNLS + 0x10000ULL * (ULONG)channel);
}

BOOLEAN SpmiWrite(LONG channel, UCHAR reg, UCHAR value)
{
    volatile UCHAR *w = SpmiWritePage(channel);
    ULONG k;
    for (k = 0; w && k < TRIES; k++) {
        WriteReg(w, 0x10, value);
        WriteReg(w, 0, (ULONG)reg << 4);
        if (WaitForTransfer(w))
            return TRUE;
        KeStallExecutionProcessor(50);
    }
    return FALSE;
}
