/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_slpi_boot.c). Modified 2026-12-02 to 2026-12-15; see NOTICE.md and ../adsp/LICENSE-APSL-2.0.txt. */
/* op8slpi Mode 2: after READY, one Windows -> SLPI SensorsPD attach over GLINK, the XNU branch's slpi_glink_probe
   with rpc_probe 3 (slpi_glink_core.h / hk_fastrpc_wire.h unchanged, compiled into this driver):
     SDSP stream 0x541 routed through a bypass-emulating bank (route.inc), so IOVA = PA;
     a 4 KiB argument page below 4 GiB in [0x80000000, 0xF8000000), Normal non-cached (no maintenance needed);
     hk_fastrpc_encode_attach(job 1, slot 0, tid 1, tgid 1) -> ctx 0x1002 (sequence 1, slot 0, PD 2);
     GLINK SMEM transport: APSS creates 478 (descriptor, 32 B) and 479 (TX FIFO, 16 KiB), SLPI makes 480 (RX FIFO);
     IPCC signal 0 of client 4 rings both ways.
   The engine opens IPCRTR (channel 1), answers the SLPI's "fastrpcglink-apps-dsp" OPEN on channel 2, offers an
   intent for the reply, sends the attach when the SLPI's intent arrives and records the reply's ctx and retval.
   Stage values: 20 SDSP routed, 21 GLINK items, 22 SLPI's RX FIFO seen, 23 negotiated, 24 RPC channel open,
   25 attach sent, 26 attach reply (AttachCtx, AttachRetval). */
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "xnu/slpi_glink_core.h"

static struct sg_core Link;
static UCHAR LinkFrame[SG_MAX + 16];

static ULONG ItemAny(USHORT want, ULONG *bytes)   /* uncached or cached entry of the APSS<->SLPI partition */
{
    ULONG at = ItemFind(Part, PartSize, want, bytes);
    if (at) return at;
    ULONG freeC = S32(Part + 16);
    for (ULONG e = Part + PartSize - 64, k = 0; e > Part + freeC && k < 200; k++) {
        USHORT canary = S16(e), item = S16(e + 2); ULONG sz = S32(e + 4), pd = S16(e + 8);
        if (canary != 0xa5a5 || sz + 64 > e - Part) break;
        if (item == want) { *bytes = sz - pd; return e - sz; }
        e -= sz + 64;
    }
    return 0;
}
static BOOLEAN LinkMake(USHORT id, ULONG bytes)
{
    ULONG b = 0, owner = ~0u; BOOLEAN ok = FALSE;
    if (ItemAny(id, &b)) return b == bytes;
    for (ULONG until = Ms() + 1000; Ms() < until;) { Wr(Mutex, 0, 1); if ((owner = Rd(Mutex, 0)) == 1) break; Sleep(500); }
    if (owner != 1) return FALSE;
    ULONG freeU = S32(Part + 12), freeC = S32(Part + 16);
    if (freeU >= 32 && freeU <= freeC && bytes + 16 <= freeC - freeU) {
        ULONG at = Part + freeU;
        for (ULONG p = 0; p < bytes; p += 4) SW(at + 16 + p, 0);
        SW(at, 0xa5a5 | (ULONG)id << 16); SW(at + 4, bytes); SW(at + 8, 0); SW(at + 12, 0);
        __asm__ volatile("dsb sy" ::: "memory");
        SW(Part + 12, freeU + 16 + bytes);
        ok = TRUE;
    }
    __asm__ volatile("dsb sy" ::: "memory");
    Wr(Mutex, 0, 0);
    Say("[%6lu ms] glink: item %u (%lu bytes) %s\n", Ms(), id, bytes, ok ? "made" : "NOT made");
    return ok;
}
static int LinkEmit(void *ctx, const uint8_t *b, unsigned n)
{
    UNREFERENCED_PARAMETER(ctx);
    ULONG h = S32(LinkDesc + 4), t = S32(LinkDesc);
    if (!sg_ring_bounds(LinkTxSize, h, t) || n < 8 || (n & 7)) return 0;
    if (n > sg_ring_room(LinkTxSize, h, t)) return 0;
    for (unsigned i = 0; i < n; i += 4) {   /* n is a multiple of 8, h 8-aligned, the ring size too */
        ULONG w = (ULONG)b[i] | (ULONG)b[i + 1] << 8 | (ULONG)b[i + 2] << 16 | (ULONG)b[i + 3] << 24;
        SW(LinkTx + (h + i) % LinkTxSize, w);
    }
    __asm__ volatile("dsb sy" ::: "memory");
    SW(LinkDesc + 4, (h + n) % LinkTxSize);
    IpccSend(IPCC_SLPI, SIG_GLINK);
    if (Link.sent < 40) Say("[%6lu ms] glink: TX cmd %u p1 %u p2 %lu (%u bytes)\n", Ms(), (unsigned)(b[0] | b[1] << 8),
                            (unsigned)(b[2] | b[3] << 8), (ULONG)(b[4] | b[5] << 8 | b[6] << 16 | (ULONG)b[7] << 24), n);
    Link.sent++;
    return 1;
}
static void LinkNote(void *ctx, unsigned event, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    UNREFERENCED_PARAMETER(ctx);
    if (event == 13) { IpccSend(IPCC_SLPI, SIG_GLINK); return; }
    if (event == 20) Say("[%6lu ms] glink: IPCRTR open ours=%u theirs=%u features=%#x\n", Ms(), a, b, c);
    else if (event == 21) Say("[%6lu ms] glink: remote channel %u name=%s left unanswered\n", Ms(), a, Link.others[b]);
    else if (event == 4 || event == 5) Say("[%6lu ms] qrtr: %s service=%u version=%u instance=%u node=%u port=%u\n", Ms(),
                                           event == 4 ? "NEW" : "DEL", a, b & 255, b >> 8, c, d);
    else if (event == 2) Say("[%6lu ms] qrtr: HELLO node %u\n", Ms(), a);
    else Say("[%6lu ms] glink: note %u %#x %#x %#x %#x\n", Ms(), event, a, b, c, d);
}
static VOID LinkPeek(ULONG tail, UCHAR *out, ULONG n)
{
    for (ULONG i = 0; i < n; i++) {
        ULONG at = LinkRx + (tail + i) % LinkRxSize;
        out[i] = (UCHAR)(S32(at & ~3u) >> ((at & 3) * 8));
    }
}

static VOID Attach(VOID)
{
    ULONG b = 0;
    if (!RouteSdsp()) { Fail(20); return; }
    StageIs(20);

    PHYSICAL_ADDRESS lo, hi, bd = {0};
    lo.QuadPart = 0x80000000LL; hi.QuadPart = 0xF7FFFFFFLL;
    UCHAR *page = MmAllocateContiguousMemorySpecifyCache(PAGE_SIZE, lo, hi, bd, MmNonCached);
    if (!page) { Fail(20); return; }
    ULONG64 pa = (ULONG64)MmGetPhysicalAddress(page).QuadPart;
    struct hk_fastrpc_invoke msg;
    if (!hk_fastrpc_encode_attach(&msg, page, PAGE_SIZE, pa, pa, SDSP_SID, 1, 0, 1, 1)) { Say("attach encode refused (pa %#llx)\n", pa); Fail(20); return; }
    Say("attach: page pa %#llx, msg ctx %#llx handle %u scalars %#x addr %#llx size %#llx\n", pa, (ULONG64)msg.ctx,
        msg.handle, msg.scalars, (ULONG64)msg.addr, (ULONG64)msg.size);
    Put(L"AttachPagePa", (ULONG)pa);

    if (!LinkMake(478, 32) || !LinkMake(479, 16384)) { Fail(21); return; }
    LinkDesc = ItemAny(478, &b); LinkTx = ItemAny(479, &LinkTxSize);
    if (!LinkDesc || !LinkTx || LinkTxSize != 16384 || S32(LinkDesc) || S32(LinkDesc + 4) || S32(LinkDesc + 8)) {
        Say("glink: descriptor %#lx tx %#lx/%lu indices %lu %lu %lu\n", LinkDesc, LinkTx, LinkTxSize, S32(LinkDesc), S32(LinkDesc + 4), S32(LinkDesc + 8));
        Fail(21); return;
    }
    StageIs(21);

    RtlZeroMemory(&Link, sizeof(Link));
    Link.rpc_probe = 3; Link.lookup = 0;
    Link.rpc.message = msg; Link.rpc.prepared = true;
    if (!sg_init(&Link, NULL, LinkEmit, LinkNote)) { Fail(21); return; }   /* sends VERSION */
    for (ULONG until = Ms() + 3000; Ms() < until && !LinkRx;) {
        IpccPoll(); Smp2pListen();
        ULONG n = 0, at = ItemAny(480, &n);
        if (at) { LinkRx = at; LinkRxSize = n; }
        else Sleep(1000);
    }
    if (!LinkRx || LinkRxSize < 1024 || LinkRxSize > 65536 || (LinkRxSize & 7)) { Say("glink: no RX FIFO from SLPI\n"); Fail(22); return; }
    Say("glink: descriptor %#lx TX %#lx/%lu RX %#lx/%lu\n", LinkDesc, LinkTx, LinkTxSize, LinkRx, LinkRxSize);
    StageIs(22);

    ULONG frames = 0, beat = 0; BOOLEAN said23 = FALSE, said24 = FALSE, said25 = FALSE;
    for (ULONG until = Ms() + 10000; Ms() < until && !Stop && !Link.broken;) {
        if (Ms() >= beat) {
            Say("[%6lu ms] glink beat: desc %lu/%lu/%lu/%lu slave-kernel %#lx sent %u received %u\n", Ms(), S32(LinkDesc),
                S32(LinkDesc + 4), S32(LinkDesc + 8), S32(LinkDesc + 12), Theirs ? EntryValue(Theirs, "slave-kernel") : 0,
                Link.sent, Link.received);
            beat = Ms() + 100;
        }
        IpccPoll(); Smp2pListen();
        if (Theirs && EntryValue(Theirs, "slave-kernel") != ~0u && (EntryValue(Theirs, "slave-kernel") & 1)) {
            Say("[%6lu ms] SLPI FATAL during GLINK\n", Ms()); Fail(0x2f); break;
        }
        for (ULONG pumped = 0; pumped < 32; pumped++) {
            ULONG rt = S32(LinkDesc + 8), rh = S32(LinkDesc + 12);
            if (!sg_ring_bounds(LinkRxSize, rh, rt)) { Link.broken = 1; break; }
            ULONG avail = sg_ring_used(LinkRxSize, rh, rt);
            if (avail < 8) break;
            LinkPeek(rt, LinkFrame, avail < 16 ? avail : 16);
            int n = sg_frame_length(LinkFrame, avail, LinkRxSize);
            if (n < 0 || (unsigned)n > sizeof(LinkFrame)) { Link.broken = 1; break; }
            if (!n) break;
            LinkPeek(rt, LinkFrame, (ULONG)n);
            SW(LinkDesc + 8, (rt + (ULONG)n) % LinkRxSize);
            __asm__ volatile("dsb sy" ::: "memory");
            if (frames++ < 40) Say("[%6lu ms] glink: RX cmd %u p1 %u p2 %lu (%d bytes)\n", Ms(), slpi_u16(LinkFrame),
                                   slpi_u16(LinkFrame + 2), (ULONG)slpi_u32(LinkFrame + 4), n);
            if (!sg_receive(&Link, LinkFrame, (unsigned)n)) {
                Say("[%6lu ms] glink: rejected RX cmd %u\n", Ms(), slpi_u16(LinkFrame)); Link.broken = 1; break;
            }
        }
        if (!sg_tick(&Link)) break;
        if (Link.agreed && !said23) { said23 = TRUE; StageIs(23); }
        if (Link.rpc_ack && !said24) { said24 = TRUE; StageIs(24); }
        if (Link.rpc.sent && !said25) { said25 = TRUE; StageIs(25); }
        if (Link.rpc.completed && Link.rpc.tx_done) break;
        Sleep(1000);
    }
    Say("glink: negotiated %u open %u hello %u frames %u broken %u; rpc remote %u requested %u ack %u intents %u\n",
        Link.agreed, Link.open, Link.hello_received, Link.received, Link.broken, Link.rpc_remote, Link.rpc_requested,
        Link.rpc_ack, Link.rpc_intents);
    Say("attach: sent %u tx_done %u complete %u retval %d flags %u early %u stale %u\n", Link.rpc.sent, Link.rpc.tx_done,
        Link.rpc.completed, Link.rpc.retval, Link.rpc.flags, Link.rpc.early, Link.rpc.stale);
    if (Link.rpc.completed) {
        ULONG64 rctx = 0; int32_t rv = 0;
        RtlCopyMemory(&rctx, Link.rpc.response, sizeof(rctx));
        RtlCopyMemory(&rv, Link.rpc.response + 8, sizeof(rv));
        Say("attach: reply ctx %#llx retval %d (sent ctx %#llx)\n", rctx, rv, (ULONG64)msg.ctx);
        Put(L"AttachCtx", (ULONG)rctx); Put(L"AttachRetval", (ULONG)rv); Put(L"AttachSentCtx", (ULONG)msg.ctx);
        StageIs(26);
    } else if (!Err) Fail(0x2e);
#ifdef OP8_QRTR_EDGE
    struct qr_snapshot observed={0};
    QrApi.snapshot(QrToken,&observed);
#define SLPI_SERVERS observed.servers
#else
#define SLPI_SERVERS Link.directory.servers
#endif
    for (unsigned i = 0; i < 64; i++)
        if (SLPI_SERVERS[i].present)
            Say("qrtr: service %u version %u instance %u node %u port %u\n", SLPI_SERVERS[i].service,
                SLPI_SERVERS[i].instance & 255, SLPI_SERVERS[i].instance >> 8, SLPI_SERVERS[i].node, SLPI_SERVERS[i].port);
#undef SLPI_SERVERS
    LogFlush();
}
