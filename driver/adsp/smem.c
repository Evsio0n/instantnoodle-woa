/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_adsp.c). Modified 2026-12-02 to 2026-12-18; see NOTICE.md and LICENSE-APSL-2.0.txt. */
/*
 * Polled SMEM v12 (Linux qcom/smem.c). Allocate uncached items under
 * TCSR mutex 3, publish master-kernel and acknowledge ADSP restarts.
 * IPCC signals outgoing changes only. Diagnostics go to the driver log.
 */
#include "op8adsp.h"
#include "smem.h"

#define SMP2P_OURS      429

volatile UCHAR *Smem, *Mutex, *Ipcc;
VOID IpccSend(ULONG client, ULONG sig) { Wr(Ipcc, 0x0c, client << 16 | sig); }

ULONG S32(ULONG off) { return Rd(Smem, off); }
USHORT S16(ULONG off) { return (USHORT)(Rd(Smem, off & ~3u) >> ((off & 2) * 8)); }
VOID SW(ULONG off, ULONG v) { Wr(Smem, off, v); }
ULONG PartFind(USHORT a, USHORT b, ULONG *size)
{
    ULONG toc = SMEM_SIZE - 0x1000;
    if (S32(toc) != 0x434f5424) return 0;   /* "$TOC" */
    ULONG n = S32(toc + 8);
    for (ULONG i = 0; i < n && i < 64; i++) {
        ULONG e = toc + 32 + 48 * i, off = S32(e), sz = S32(e + 4);
        USHORT h0 = S16(e + 12), h1 = S16(e + 14);
        if ((h0 == a && h1 == b) || (h0 == b && h1 == a)) { *size = sz; return off; }
    }
    return 0;
}
VOID PartList(ULONG p, ULONG size, PCSTR what)
{
    ULONG freeU = S32(p + 12), freeC = S32(p + 16);
    Say("partition %s at %#lx: magic %08lx hosts %u/%u size %#lx free_uncached %#lx free_cached %#lx\n", what, p, S32(p),
        S16(p + 4), S16(p + 6), S32(p + 8), freeU, freeC);
    if (S32(p) != 0x54525024 || freeU > size) return;
    for (ULONG e = p + 32, k = 0; e + 16 <= p + freeU && k < 200; k++) {
        USHORT canary = S16(e), item = S16(e + 2);
        ULONG sz = S32(e + 4); USHORT pd = S16(e + 8), ph = S16(e + 10);
        if (canary != 0xa5a5) { Say("  uncached entry at %#lx: bad canary %04x\n", e, canary); break; }
        Say("  item %4u: %#7lx bytes at %#lx\n", item, sz - pd, e + 16 + ph);
        e += 16 + ph + sz;
    }
}
ULONG ItemFind(ULONG p, ULONG size, USHORT want, ULONG *bytes)
{
    ULONG freeU = S32(p + 12);
    if (S32(p) != 0x54525024 || freeU > size) return 0;
    for (ULONG e = p + 32, k = 0; e + 16 <= p + freeU && k < 400; k++) {
        USHORT canary = S16(e), item = S16(e + 2);
        ULONG sz = S32(e + 4); USHORT pd = S16(e + 8), ph = S16(e + 10);
        if (canary != 0xa5a5) break;
        if (item == want) { *bytes = sz - pd; return e + 16 + ph; }
        e += 16 + ph + sz;
    }
    return 0;
}
VOID ShowSmp2p(ULONG at, PCSTR who)
{
    Say("  SMP2P %s at %#lx: magic %08lx version %#lx local/remote %u/%u total/valid %u/%u flags %#lx\n", who, at,
        S32(at), S32(at + 4), S16(at + 8), S16(at + 10), S16(at + 12), S16(at + 14), S32(at + 16));
    for (ULONG i = 0; i < S16(at + 14) && i < 16; i++) {
        CHAR name[17] = {0};
        for (ULONG c = 0; c < 16; c++) name[c] = (CHAR)(Rd(Smem, (at + 20 + 20 * i + c) & ~3u) >> (((at + 20 + 20 * i + c) & 3) * 8));
        Say("    %-16s = %#lx\n", name, S32(at + 36 + 20 * i));
    }
}

/* ---- SMEM allocation (TCSR mutex 3, uncached heap of the APSS<->ADSP partition) ---- */
ULONG Part, PartSize;
BOOLEAN ItemMake(USHORT item, ULONG bytes)
{
    const ULONG isz = (bytes + 7) & ~7u, need = 16 + isz;
    ULONG owner = ~0u; BOOLEAN made = FALSE;
    for (ULONG until = Ms() + 1000; Ms() < until;) { Wr(Mutex, 0, 1); if ((owner = Rd(Mutex, 0)) == 1) break; Sleep(500); }
    if (owner != 1) { Say("smem lock held by %lu\n", owner); return FALSE; }
    ULONG freeU = S32(Part + 12), freeC = S32(Part + 16), at = 32;
    while (at < freeU) {
        if (S16(Part + at) != 0xa5a5 || S16(Part + at + 2) == item) break;
        at += 16 + S16(Part + at + 10) + S32(Part + at + 4);
    }
    if (at == freeU && at + need <= freeC) {
        for (ULONG o = 0; o < isz; o += 4) SW(Part + at + 16 + o, 0);
        SW(Part + at, 0xa5a5 | (ULONG)item << 16); SW(Part + at + 4, isz); SW(Part + at + 8, isz - bytes); SW(Part + at + 12, 0);
        __asm__ volatile("dsb sy" ::: "memory");
        SW(Part + 12, at + need);
        made = TRUE;
    } else Say("smem: entries end at +%#lx, mark +%#lx, cached +%#lx\n", at, freeU, freeC);
    __asm__ volatile("dsb sy" ::: "memory");
    Wr(Mutex, 0, 0);
    return made;
}

/* ---- SMP2P: ours 429 (master-kernel), the ADSP's 443 (slave-kernel) ---- */
static ULONG Ours;
ULONG Theirs;
BOOLEAN Agreed;
static BOOLEAN AckFeature, Acked;
ULONG EntryValue(ULONG at, PCSTR name)
{
    for (ULONG i = 0; i < S16(at + 14) && i < 16; i++) {
        ULONG e = at + 20 + 20 * i, k = 0;
        for (; k < 16 && name[k]; k++) if ((CHAR)(S32((e + k) & ~3u) >> (((e + k) & 3) * 8)) != name[k]) break;
        if (k < 16 && !name[k] && !(CHAR)(S32((e + k) & ~3u) >> (((e + k) & 3) * 8))) return S32(e + 16);
    }
    return ~0u;
}
BOOLEAN Smp2pPublish(VOID)
{
    ULONG b = 0;
    if (ItemFind(Part, PartSize, SMP2P_OURS, &b) || !ItemMake(SMP2P_OURS, 340)) return FALSE;
    if (!(Ours = ItemFind(Part, PartSize, SMP2P_OURS, &b)) || b < 340) return FALSE;
    for (ULONG o = 0; o < 340; o += 4) SW(Ours + o, 0);
    SW(Ours, 0x504d5324);
    SW(Ours + 8, 0 | (ULONG)HOST_ADSP << 16);
    SW(Ours + 20, 'tsam'); SW(Ours + 24, 'k-re'); SW(Ours + 28, 'enre'); SW(Ours + 32, 'l');   /* "master-kernel" */
    SW(Ours + 12, 16 | 1u << 16);
    SW(Ours + 4, 1u << 8);
    __asm__ volatile("dsb sy" ::: "memory");
    SW(Ours + 4, 1u << 8 | 1);
    __asm__ volatile("dsb sy" ::: "memory");
    Say("our SMP2P item %u at %#lx: master-kernel = %#lx\n", SMP2P_OURS, Ours, EntryValue(Ours, "master-kernel"));
    return EntryValue(Ours, "master-kernel") == 0;
}
VOID Smp2pListen(VOID)
{
    ULONG b = 0;
    if (!Theirs && (Theirs = ItemFind(Part, PartSize, SMP2P_THEIRS, &b)) != 0) Say("[%6lu ms] ADSP's SMP2P item %u appeared\n", Ms(), SMP2P_THEIRS);
    if (!Theirs || S32(Theirs) != 0x504d5324) return;
    ULONG tv = S32(Theirs + 4), ov = S32(Ours + 4);
    if (!Agreed) {
        if ((tv & 0xff) != (ov & 0xff)) return;
        ULONG f = (ov >> 8) & (tv >> 8);
        if (f != ov >> 8) SW(Ours + 4, f << 8 | (ov & 0xff));
        AckFeature = (f & 1) != 0; Agreed = TRUE;
        Say("[%6lu ms] SMP2P agreed: version %lu features %#lx\n", Ms(), ov & 0xff, f);
    }
    if (AckFeature && ((S32(Theirs + 16) & 1) != 0) != Acked) {
        Acked = !Acked;
        SW(Ours + 16, (S32(Ours + 16) & ~2u) | (Acked ? 2u : 0));
        __asm__ volatile("dsb sy" ::: "memory");
        IpccSend(IPCC_LPASS, SIG_SMP2P);
        Say("[%6lu ms] ADSP restart flag %#lx answered\n", Ms(), S32(Theirs + 16));
    }
}
VOID CrashReason(VOID)
{
    ULONG gsize = 0, g = PartFind(0xfffe, 0xfffe, &gsize), b = 0, at = g ? ItemFind(g, gsize, CRASH_ITEM, &b) : 0;
    if (!at || !b) return;
    CHAR txt[121] = {0};
    for (ULONG i = 0; i < 120 && i < b; i++) txt[i] = (CHAR)(S32((at + i) & ~3u) >> (((at + i) & 3) * 8));
    if (txt[0]) Say("  ADSP crash reason (item %u): \"%s\"\n", CRASH_ITEM, txt);
}
