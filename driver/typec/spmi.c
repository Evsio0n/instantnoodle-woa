/* SPDX-License-Identifier: MIT */
/* PMIC arbiter v5. Read through the observer window and write through
 * apps-owned channels. Poll completion and leave interrupt forwarding alone.
 * Cached mappings also supply the bugcheck callback's VCONN page. */
#include "op8pd.h"
#include "spmi.h"

#define SPMI_CORE 0x0c440000ULL
#define SPMI_CNFG 0x0c40a000ULL
#define SPMI_OBS  0x0e600000ULL

volatile UCHAR *MapRegisters(ULONGLONG p, SIZE_T n, BOOLEAN rw)
{
    PHYSICAL_ADDRESS a;
    a.QuadPart = (LONGLONG)p;
    return MmMapIoSpaceEx(a, n, (rw ? PAGE_READWRITE : PAGE_READONLY) | PAGE_NOCACHE);
}

ULONG ReadReg(volatile UCHAR *b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }

VOID WriteReg(volatile UCHAR *b, ULONG o, ULONG v)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)(b + o), v);
    __asm__ volatile("dsb sy" ::: "memory");
}

LONG SpmiChannel(ULONG id, BOOLEAN writable, ULONG *owner)
{
    volatile UCHAR *core = MapRegisters(SPMI_CORE, 0x2000, FALSE), *cnfg = MapRegisters(SPMI_CNFG, 0x1000, FALSE);
    LONG ch = -1;
    if (core && cnfg && (ReadReg(core, 0) >> 28) == 5)
        for (ULONG n = 0; n < 512 && ch < 0; n++) {
            ULONG map = ReadReg(core, 0x900 + 4 * n);
            if (map && (map >> 8 & 0xfff) == id && (!writable || (ReadReg(cnfg, 0x700 + 4 * n) & 7) == 0)) {
                ch = (LONG)n;
                if (owner)
                    *owner = ReadReg(cnfg, 0x700 + 4 * n) & 7;
            }
        }
    if (core)
        MmUnmapIoSpace((PVOID)core, 0x2000);
    if (cnfg)
        MmUnmapIoSpace((PVOID)cnfg, 0x1000);
    return ch;
}

static BOOLEAN SpmiDone(volatile UCHAR *c)
{
    for (ULONG i = 0; i < 2000; i++) {
        ULONG st = ReadReg(c, 8);
        if (st & 1)
            return (st & 0xe) == 0;
        KeStallExecutionProcessor(1);
    }
    return FALSE;
}

/* Reuse pages across polls to avoid a TLB flush on every access. */
static struct {
    ULONGLONG pa;
    volatile UCHAR *va;
} Pages[16];

volatile UCHAR *MapSpmiPage(ULONGLONG pa)
{
    for (ULONG i = 0; i < 16; i++)
        if (Pages[i].va && Pages[i].pa == pa)
            return Pages[i].va;
    for (ULONG i = 0; i < 16; i++)
        if (!Pages[i].va) {
            Pages[i].va = MapRegisters(pa, 0x1000, TRUE);
            Pages[i].pa = pa;
            return Pages[i].va;
        }
    return NULL;
}

VOID UnmapPages(VOID)
{
    for (ULONG i = 0; i < 16; i++)
        if (Pages[i].va) {
            MmUnmapIoSpace((PVOID)Pages[i].va, 0x1000);
            Pages[i].va = NULL;
        }
}

BOOLEAN SpmiRead(LONG ch, UCHAR reg, UCHAR *v)
{
    if (ch < 0)
        return FALSE;
    ULONGLONG a = SPMI_OBS + 0x80ULL * (ULONG)ch;
    volatile UCHAR *page = MapSpmiPage(a & ~0xfffULL);
    if (!page)
        return FALSE;
    volatile UCHAR *r = page + (a & 0xfff);
    WriteReg(r, 0, 1u << 27 | (ULONG)reg << 4);
    BOOLEAN ok = SpmiDone(r);
    if (ok)
        *v = (UCHAR)ReadReg(r, 0x18);
    return ok;
}

ULONG SpmiFails;

UCHAR ReadPmicReg(LONG ch, UCHAR r) /* Return 0xee after three failed reads. */
{
    UCHAR v = 0xee;
    for (ULONG i = 0; i < 3; i++) {
        if (SpmiRead(ch, r, &v))
            return v;
        SpmiFails++;
        KeStallExecutionProcessor(50);
    }
    return 0xee;
}

BOOLEAN SpmiWriteRaw(LONG ch, UCHAR reg, UCHAR v)
{
    if (ch < 0)
        return FALSE;
    volatile UCHAR *w = MapSpmiPage(SPMI_CHNLS + 0x10000ULL * (ULONG)ch);
    if (!w)
        return FALSE;
    WriteReg(w, 0x10, v);
    WriteReg(w, 0, (ULONG)reg << 4);
    return SpmiDone(w);
}
