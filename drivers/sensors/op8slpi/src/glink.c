/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_slpi_boot.c). Modified 2026-12-02 to 2026-12-18; see
 * NOTICE.md and ../adsp/LICENSES/APSL-2.0.txt. */
/* GLINK over SMEM. Create the descriptor (478) and TX FIFO (479) under TCSR mutex 3.
 * Read the DSP's RX FIFO (480) and ring IPCC signal 0 after publishing a TX head.
 * Packet handling lives in src/core/glink_core.c. */
#include "op8slpi.h"
#include "boot.h"
#include "glink.h"

ULONG LinkDesc, LinkTx, LinkTxSize, LinkRx, LinkRxSize;
struct sg_core Link;

ULONG ItemAny(USHORT want, ULONG *bytes) /* uncached or cached entry of the APSS<->SLPI partition */
{
    ULONG at = ItemFind(Part, PartSize, want, bytes);
    if (at)
        return at;
    ULONG freeC = ReadSmem32(Part + 16);
    for (ULONG e = Part + PartSize - 64, k = 0; e > Part + freeC && k < 200; k++) {
        USHORT canary = ReadSmem16(e), item = ReadSmem16(e + 2);
        ULONG sz = ReadSmem32(e + 4), pd = ReadSmem16(e + 8);
        if (canary != 0xa5a5 || sz + 64 > e - Part)
            break;
        if (item == want) {
            *bytes = sz - pd;
            return e - sz;
        }
        e -= sz + 64;
    }
    return 0;
}

BOOLEAN LinkMake(USHORT id, ULONG bytes)
{
    ULONG b = 0, owner = ~0u;
    BOOLEAN ok = FALSE;
    if (ItemAny(id, &b))
        return b == bytes;
    for (ULONG until = ElapsedMs() + 1000; ElapsedMs() < until;) {
        WriteReg(Mutex, 0, 1);
        if ((owner = ReadReg(Mutex, 0)) == 1)
            break;
        Sleep(500);
    }
    if (owner != 1)
        return FALSE;
    ULONG freeU = ReadSmem32(Part + 12), freeC = ReadSmem32(Part + 16);
    if (freeU >= 32 && freeU <= freeC && bytes + 16 <= freeC - freeU) {
        ULONG at = Part + freeU;
        for (ULONG p = 0; p < bytes; p += 4)
            WriteSmem32(at + 16 + p, 0);
        WriteSmem32(at, 0xa5a5 | (ULONG)id << 16);
        WriteSmem32(at + 4, bytes);
        WriteSmem32(at + 8, 0);
        WriteSmem32(at + 12, 0);
        __asm__ volatile("dsb sy" ::: "memory");
        WriteSmem32(Part + 12, freeU + 16 + bytes);
        ok = TRUE;
    }
    __asm__ volatile("dsb sy" ::: "memory");
    WriteReg(Mutex, 0, 0);
    LogPrint("[%6lu ms] glink: item %u (%lu bytes) %s\n", ElapsedMs(), id, bytes, ok ? "made" : "NOT made");
    return ok;
}

int LinkEmit(void *ctx, const uint8_t *b, unsigned n)
{
    UNREFERENCED_PARAMETER(ctx);
    ULONG h = ReadSmem32(LinkDesc + 4), t = ReadSmem32(LinkDesc);
    if (!sg_ring_bounds(LinkTxSize, h, t) || n < 8 || (n & 7))
        return 0;
    if (n > sg_ring_room(LinkTxSize, h, t))
        return 0;
    for (unsigned i = 0; i < n; i += 4) { /* n is a multiple of 8, h 8-aligned, the ring size too */
        ULONG w = (ULONG)b[i] | (ULONG)b[i + 1] << 8 | (ULONG)b[i + 2] << 16 | (ULONG)b[i + 3] << 24;
        WriteSmem32(LinkTx + (h + i) % LinkTxSize, w);
    }
    __asm__ volatile("dsb sy" ::: "memory");
    WriteSmem32(LinkDesc + 4, (h + n) % LinkTxSize);
    IpccSend(IPCC_SLPI, SIG_GLINK);
    if (Link.sent < 40)
        LogPrint("[%6lu ms] glink: TX cmd %u p1 %u p2 %lu (%u bytes)\n", ElapsedMs(), (unsigned)(b[0] | b[1] << 8),
                 (unsigned)(b[2] | b[3] << 8), (ULONG)(b[4] | b[5] << 8 | b[6] << 16 | (ULONG)b[7] << 24), n);
    return 1;
}

void LinkNote(void *ctx, unsigned event, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    UNREFERENCED_PARAMETER(ctx);
    if (event == 13) {
        IpccSend(IPCC_SLPI, SIG_GLINK);
        return;
    }
    if (event == 20)
        LogPrint("[%6lu ms] glink: IPCRTR open ours=%u theirs=%u features=%#x\n", ElapsedMs(), a, b, c);
    else if (event == 21)
        LogPrint("[%6lu ms] glink: remote channel %u name=%s left unanswered\n", ElapsedMs(), a, Link.others[b]);
    else if (event == 4 || event == 5)
        LogPrint("[%6lu ms] qrtr: %s service=%u version=%u instance=%u node=%u port=%u\n", ElapsedMs(),
                 event == 4 ? "NEW" : "DEL", a, b & 255, b >> 8, c, d);
    else if (event == 2)
        LogPrint("[%6lu ms] qrtr: HELLO node %u\n", ElapsedMs(), a);
    else
        LogPrint("[%6lu ms] glink: note %u %#x %#x %#x %#x\n", ElapsedMs(), event, a, b, c, d);
}

VOID LinkPeek(ULONG tail, UCHAR *out, ULONG n)
{
    for (ULONG i = 0; i < n; i++) {
        ULONG at = LinkRx + (tail + i) % LinkRxSize;
        out[i] = (UCHAR)(ReadSmem32(at & ~3u) >> ((at & 3) * 8));
    }
}
