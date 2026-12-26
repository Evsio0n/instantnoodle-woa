/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_adsp.c). Modified 2026-12-02 to 2026-12-18; see NOTICE.md
 * and LICENSES/APSL-2.0.txt. */
/*
 * Polled SMEM v12 (Linux qcom/smem.c). Allocate uncached items under
 * TCSR mutex 3, publish master-kernel and acknowledge ADSP restarts.
 * IPCC signals outgoing changes only. Diagnostics go to the driver log.
 */
#include "op8adsp.h"
#include "smem.h"

#define SMP2P_OURS 429

volatile UCHAR *Smem, *Mutex, *Ipcc;

VOID IpccSend(ULONG client, ULONG sig) { WriteReg(Ipcc, 0x0c, client << 16 | sig); }

ULONG ReadSmem32(ULONG off) { return ReadReg(Smem, off); }

USHORT ReadSmem16(ULONG off) { return (USHORT)(ReadReg(Smem, off & ~3u) >> ((off & 2) * 8)); }

VOID WriteSmem32(ULONG off, ULONG v) { WriteReg(Smem, off, v); }

ULONG PartFind(USHORT a, USHORT b, ULONG *size)
{
    ULONG toc = SMEM_SIZE - 0x1000;
    if (ReadSmem32(toc) != 0x434f5424)
        return 0; /* "$TOC" */
    ULONG n = ReadSmem32(toc + 8);
    for (ULONG i = 0; i < n && i < 64; i++) {
        ULONG e = toc + 32 + 48 * i, off = ReadSmem32(e), sz = ReadSmem32(e + 4);
        USHORT h0 = ReadSmem16(e + 12), h1 = ReadSmem16(e + 14);
        if ((h0 == a && h1 == b) || (h0 == b && h1 == a)) {
            *size = sz;
            return off;
        }
    }
    return 0;
}

VOID PartList(ULONG p, ULONG size, PCSTR what)
{
    ULONG freeU = ReadSmem32(p + 12), freeC = ReadSmem32(p + 16);
    LogPrint("partition %s at %#lx: magic %08lx hosts %u/%u size %#lx free_uncached %#lx free_cached %#lx\n", what, p,
             ReadSmem32(p), ReadSmem16(p + 4), ReadSmem16(p + 6), ReadSmem32(p + 8), freeU, freeC);
    if (ReadSmem32(p) != 0x54525024 || freeU > size)
        return;
    for (ULONG e = p + 32, k = 0; e + 16 <= p + freeU && k < 200; k++) {
        USHORT canary = ReadSmem16(e), item = ReadSmem16(e + 2);
        ULONG sz = ReadSmem32(e + 4);
        USHORT pd = ReadSmem16(e + 8), ph = ReadSmem16(e + 10);
        if (canary != 0xa5a5) {
            LogPrint("  uncached entry at %#lx: bad canary %04x\n", e, canary);
            break;
        }
        LogPrint("  item %4u: %#7lx bytes at %#lx\n", item, sz - pd, e + 16 + ph);
        e += 16 + ph + sz;
    }
}

ULONG ItemFind(ULONG p, ULONG size, USHORT want, ULONG *bytes)
{
    ULONG freeU = ReadSmem32(p + 12);
    if (ReadSmem32(p) != 0x54525024 || freeU > size)
        return 0;
    for (ULONG e = p + 32, k = 0; e + 16 <= p + freeU && k < 400; k++) {
        USHORT canary = ReadSmem16(e), item = ReadSmem16(e + 2);
        ULONG sz = ReadSmem32(e + 4);
        USHORT pd = ReadSmem16(e + 8), ph = ReadSmem16(e + 10);
        if (canary != 0xa5a5)
            break;
        if (item == want) {
            *bytes = sz - pd;
            return e + 16 + ph;
        }
        e += 16 + ph + sz;
    }
    return 0;
}

VOID ShowSmp2p(ULONG at, PCSTR who)
{
    LogPrint("  SMP2P %s at %#lx: magic %08lx version %#lx local/remote %u/%u total/valid %u/%u flags %#lx\n", who, at,
             ReadSmem32(at), ReadSmem32(at + 4), ReadSmem16(at + 8), ReadSmem16(at + 10), ReadSmem16(at + 12),
             ReadSmem16(at + 14), ReadSmem32(at + 16));
    for (ULONG i = 0; i < ReadSmem16(at + 14) && i < 16; i++) {
        CHAR name[17] = {0};
        for (ULONG c = 0; c < 16; c++)
            name[c] = (CHAR)(ReadReg(Smem, (at + 20 + 20 * i + c) & ~3u) >> (((at + 20 + 20 * i + c) & 3) * 8));
        LogPrint("    %-16s = %#lx\n", name, ReadSmem32(at + 36 + 20 * i));
    }
}

/* ---- SMEM allocation (TCSR mutex 3, uncached heap of the APSS<->ADSP partition) ---- */
ULONG Part, PartSize;

BOOLEAN ItemMake(USHORT item, ULONG bytes)
{
    const ULONG isz = (bytes + 7) & ~7u, need = 16 + isz;
    ULONG owner = ~0u;
    BOOLEAN made = FALSE;
    for (ULONG until = ElapsedMs() + 1000; ElapsedMs() < until;) {
        WriteReg(Mutex, 0, 1);
        if ((owner = ReadReg(Mutex, 0)) == 1)
            break;
        Sleep(500);
    }
    if (owner != 1) {
        LogPrint("smem lock held by %lu\n", owner);
        return FALSE;
    }
    ULONG freeU = ReadSmem32(Part + 12), freeC = ReadSmem32(Part + 16), at = 32;
    while (at < freeU) {
        if (ReadSmem16(Part + at) != 0xa5a5 || ReadSmem16(Part + at + 2) == item)
            break;
        at += 16 + ReadSmem16(Part + at + 10) + ReadSmem32(Part + at + 4);
    }
    if (at == freeU && at + need <= freeC) {
        for (ULONG o = 0; o < isz; o += 4)
            WriteSmem32(Part + at + 16 + o, 0);
        WriteSmem32(Part + at, 0xa5a5 | (ULONG)item << 16);
        WriteSmem32(Part + at + 4, isz);
        WriteSmem32(Part + at + 8, isz - bytes);
        WriteSmem32(Part + at + 12, 0);
        __asm__ volatile("dsb sy" ::: "memory");
        WriteSmem32(Part + 12, at + need);
        made = TRUE;
    } else
        LogPrint("smem: entries end at +%#lx, mark +%#lx, cached +%#lx\n", at, freeU, freeC);
    __asm__ volatile("dsb sy" ::: "memory");
    WriteReg(Mutex, 0, 0);
    return made;
}

/* ---- SMP2P: ours 429 (master-kernel), the ADSP's 443 (slave-kernel) ---- */
static ULONG Ours;
ULONG Theirs;
BOOLEAN Agreed;
static BOOLEAN AckFeature, Acked;

ULONG EntryValue(ULONG at, PCSTR name)
{
    for (ULONG i = 0; i < ReadSmem16(at + 14) && i < 16; i++) {
        ULONG e = at + 20 + 20 * i, k = 0;
        for (; k < 16 && name[k]; k++)
            if ((CHAR)(ReadSmem32((e + k) & ~3u) >> (((e + k) & 3) * 8)) != name[k])
                break;
        if (k < 16 && !name[k] && !(CHAR)(ReadSmem32((e + k) & ~3u) >> (((e + k) & 3) * 8)))
            return ReadSmem32(e + 16);
    }
    return ~0u;
}

BOOLEAN Smp2pPublish(VOID)
{
    ULONG b = 0;
    if (ItemFind(Part, PartSize, SMP2P_OURS, &b) || !ItemMake(SMP2P_OURS, 340))
        return FALSE;
    if (!(Ours = ItemFind(Part, PartSize, SMP2P_OURS, &b)) || b < 340)
        return FALSE;
    for (ULONG o = 0; o < 340; o += 4)
        WriteSmem32(Ours + o, 0);
    WriteSmem32(Ours, 0x504d5324);
    WriteSmem32(Ours + 8, 0 | (ULONG)HOST_ADSP << 16);
    WriteSmem32(Ours + 20, 'tsam');
    WriteSmem32(Ours + 24, 'k-re');
    WriteSmem32(Ours + 28, 'enre');
    WriteSmem32(Ours + 32, 'l'); /* "master-kernel" */
    WriteSmem32(Ours + 12, 16 | 1u << 16);
    WriteSmem32(Ours + 4, 1u << 8);
    __asm__ volatile("dsb sy" ::: "memory");
    WriteSmem32(Ours + 4, 1u << 8 | 1);
    __asm__ volatile("dsb sy" ::: "memory");
    LogPrint("our SMP2P item %u at %#lx: master-kernel = %#lx\n", SMP2P_OURS, Ours, EntryValue(Ours, "master-kernel"));
    return EntryValue(Ours, "master-kernel") == 0;
}

VOID Smp2pListen(VOID)
{
    ULONG b = 0;
    if (!Theirs && (Theirs = ItemFind(Part, PartSize, SMP2P_THEIRS, &b)) != 0)
        LogPrint("[%6lu ms] ADSP's SMP2P item %u appeared\n", ElapsedMs(), SMP2P_THEIRS);
    if (!Theirs || ReadSmem32(Theirs) != 0x504d5324)
        return;
    ULONG tv = ReadSmem32(Theirs + 4), ov = ReadSmem32(Ours + 4);
    if (!Agreed) {
        if ((tv & 0xff) != (ov & 0xff))
            return;
        ULONG f = (ov >> 8) & (tv >> 8);
        if (f != ov >> 8)
            WriteSmem32(Ours + 4, f << 8 | (ov & 0xff));
        AckFeature = (f & 1) != 0;
        Agreed = TRUE;
        LogPrint("[%6lu ms] SMP2P agreed: version %lu features %#lx\n", ElapsedMs(), ov & 0xff, f);
    }
    if (AckFeature && ((ReadSmem32(Theirs + 16) & 1) != 0) != Acked) {
        Acked = !Acked;
        WriteSmem32(Ours + 16, (ReadSmem32(Ours + 16) & ~2u) | (Acked ? 2u : 0));
        __asm__ volatile("dsb sy" ::: "memory");
        IpccSend(IPCC_LPASS, SIG_SMP2P);
        LogPrint("[%6lu ms] ADSP restart flag %#lx answered\n", ElapsedMs(), ReadSmem32(Theirs + 16));
    }
}

VOID CrashReason(VOID)
{
    ULONG gsize = 0, g = PartFind(0xfffe, 0xfffe, &gsize), b = 0, at = g ? ItemFind(g, gsize, CRASH_ITEM, &b) : 0;
    if (!at || !b)
        return;
    CHAR txt[121] = {0};
    for (ULONG i = 0; i < 120 && i < b; i++)
        txt[i] = (CHAR)(ReadSmem32((at + i) & ~3u) >> (((at + i) & 3) * 8));
    if (txt[0])
        LogPrint("  ADSP crash reason (item %u): \"%s\"\n", CRASH_ITEM, txt);
}
