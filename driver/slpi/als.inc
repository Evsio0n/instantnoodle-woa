/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_slpi_boot.c). Modified 2026-12-02 to 2026-12-15; see NOTICE.md and ../adsp/LICENSE-APSL-2.0.txt. */
/* op8slpi Mode 5: ambient light samples, the XNU branch's slpi_glink_probe=12 + slpi_oem_board=1 + slpi_oem_attrs=2
   (hk_slpi_boot.c slpi_attach_while_mapped / slpi_reply_callback / slpi_glink_probe.inc), on Windows:
     before PAS auth: the 17 stock board words into the generic SMEM item 130 (slpi_oem130_trial.h), under TCSR mutex 3;
     C:\op8\slpi\slpi-registry.pack (315976 bytes, the XNU branch's verified pack) answers the SLPI's apps_std file calls;
     two argument pages (attach + adsp_default_listener open), listener init2/next2 with a 1152-byte receive area;
     the engine then reads the registry, looks up the dependency SUIDs, wise_light's attributes, and asks for its stream.
   Pages are non-cached, so the XNU cache maintenance (dc ivac/cvac) has no counterpart here. */
#include "xnu/slpi_oem130_trial.h"
#include "xnu/slpi_apps_std.h"
#include "../sensors/op8sample.h"

/* Mode 6 (service): samples go to \Callback\Op8Sensors for op8sens.sys, fixed point (op8sample.h). */
static PCALLBACK_OBJECT SampleCb;
static LONG FloatScaled(ULONG bits, LONG scale)   /* IEEE single * scale, truncated, no floating point */
{
    LONG e = (LONG)(bits >> 23 & 0xff) - 150;
    if ((bits >> 23 & 0xff) == 0) return 0;
    ULONG64 v = ((bits & 0x7fffff) | 0x800000) * (ULONG64)scale;
    if (e >= 0) v = e < 30 ? v << e : 0x7fffffff; else v = e > -60 ? v >> -e : 0;
    if (v > 0x7fffffff) v = 0x7fffffff;
    return (bits >> 31) ? -(LONG)v : (LONG)v;
}
static BOOLEAN Publish(ULONG kind, ULONG64 ticks, ULONG status, LONG a, LONG b, LONG c)
{
    if (!SampleCb) return FALSE;
    OP8_SAMPLE m = { kind, status, ticks, { a, b, c, 0 } };
    ExNotifyCallback(SampleCb, &m, NULL);
    return TRUE;
}

static BLOB Pack;
static struct ssc_session Files;
static struct ssc_output Reply;
static UCHAR *ArgPage;   /* 2 pages: attach / listener, then the default_open page */
static struct so130_trial Board;

static ULONG64 NowUs(VOID) { return KeQueryInterruptTime() / 10; }
/* 2026-12-15 (PEP stage 6b-1): steady-state idle back-off. A WPR trace
   of one power-key standby showed this loop waking the platform 425-790 times a second: the service
   branch waits Sleep(1000) us = 1 ms whenever the ring is empty, and the 0.5 ms system timer resolution taken for the
   startup exchanges (the registry build needs ~4500 callbacks, see the Round 13 note below) stayed held for the whole
   service life. Now, once the service reaches stage 30 (first wise sample, after the registry build and the late
   inventory), the resolution request is released and an empty ring waits OP8_SLPI_STEADY_US. A ring with frames is
   still drained at once (no wait while pumped). A new SEE epoch (SLPI restart) takes the 0.5 ms resolution again so
   the startup exchanges run at the old pace. Values: SteadyIdleUs / SteadyEntries under the service key. */
#define OP8_SLPI_STEADY_US 20000
static BOOLEAN ResHeld;
static ULONG SteadyEntries;
static VOID SteadyWait(ULONG pumped)
{
    if (ResHeld) {
        ExSetTimerResolution(5000, FALSE); ResHeld = FALSE; ++SteadyEntries;
        Put(L"SteadyIdleUs", OP8_SLPI_STEADY_US); Put(L"SteadyEntries", SteadyEntries);
        Say("[%6lu ms] steady: timer resolution released, empty ring waits %u us (entry %lu)\n", Ms(), OP8_SLPI_STEADY_US, SteadyEntries);
    }
    if (!pumped) Sleep(OP8_SLPI_STEADY_US);
}
static int SmemRead(void *ctx, uint32_t off, void *dst, uint32_t n)
{
    UNREFERENCED_PARAMETER(ctx);
    if (off > SMEM_SIZE || n > SMEM_SIZE - off) return 0;
    for (uint32_t i = 0; i < n; i++) ((UCHAR *)dst)[i] = (UCHAR)(S32((off + i) & ~3u) >> (((off + i) & 3) * 8));
    return 1;
}
static void SmemWrite(void *ctx, uint32_t off, uint32_t v) { UNREFERENCED_PARAMETER(ctx); SW(off, v); __asm__ volatile("dsb sy" ::: "memory"); }

static BOOLEAN AlsPrepare(VOID)   /* before PAS: the pack */
{
    if (!ReadAll(L"\\??\\C:\\op8\\slpi\\slpi-registry.pack", &Pack) || Pack.size != SSC_PACK_SIZE) {
        Say("registry pack missing or %lu bytes (want %u)\n", Pack.size, SSC_PACK_SIZE); return FALSE;
    }
    RtlZeroMemory(&Files, sizeof(Files));
    Files.pack = Pack.data; Files.size = Pack.size;
    Say("registry pack %lu bytes\n", Pack.size);
    return TRUE;
}
static BOOLEAN AlsBoard(VOID)   /* before auth: OEM board words in item 130 */
{
    struct slpi_report r; ULONG owner = ~0u; BOOLEAN ok = FALSE;
    for (ULONG until = Ms() + 1000; Ms() < until;) { Wr(Mutex, 0, 1); if ((owner = Rd(Mutex, 0)) == 1) break; Sleep(500); }
    if (owner != 1) { Say("oem130: smem lock held by %lu\n", owner); return FALSE; }
    const char *e = slpi_observe(SmemRead, NULL, &r);
    if (!e) ok = so130_publish_locked(&Board, &r, SmemRead, SmemWrite, NULL) != 0;
    __asm__ volatile("dsb sy" ::: "memory");
    Wr(Mutex, 0, 0);
    Say("oem130: observe %s; publish ok %u words %u owned %#llx at %#lx\n", e ? e : "ok", ok, (unsigned)SO130_NWORDS,
        (ULONG64)Board.owned, (ULONG)Board.offset);
    return ok;
}

static ULONG64 ArgPa;
/* hk_fastrpc_encode_callback_reply with this driver's addresses: the XNU original takes the page's kernel VA and its
   own IOVA window (HK_FASTRPC_IOVA_BASE 0x80000000, private page tables); here IOVA = PA (bypass bank), so the SLPI
   would otherwise DMA to physical 0x80000000 (round 12: A2NOC decode error right after the first callback reply). */
static bool ReplyEncode(struct hk_fastrpc_invoke *message, uint8_t *page, uint32_t tgid, uint32_t tid, uint32_t seq,
                        uint32_t ctx, uint32_t status, const uint8_t *reply, unsigned length)
{
    const uint64_t va = ArgPa;
    const size_t prev = 2048;
    if (length > 2048 || (length && !reply) || (status && length) || seq < 6 ||
        !hk_fastrpc_encode_next_receive(message, page, 4096, va, ArgPa, SDSP_SID, tgid, tid, HK_LISTENER_RX_CAP)) return false;
    uint32_t input[4] = { ctx, status, length, HK_LISTENER_RX_CAP };
    memcpy(page + 640, input, sizeof(input));
    if (length) {
        struct hk_fastrpc_remote_buf buf = { va + prev, length };
        struct hk_fastrpc_invoke_buf list = { 1, 1 };
        struct hk_fastrpc_phy_page phy = { message->addr, 4096 };
        memcpy(page + 16, &buf, sizeof(buf)); memcpy(page + 72, &list, sizeof(list));
        memcpy(page + 112, &phy, sizeof(phy)); memcpy(page + prev, reply, length);
    }
    message->ctx = hk_fastrpc_ctx(seq, 0, HK_FASTRPC_SENSORS_PD);
    return true;
}
static bool ReplyCb(void *owner, struct hk_fastrpc_invoke *msg, unsigned seq)
{
    UNREFERENCED_PARAMETER(owner);
    size_t at = hk_listener_output_offset(), data = hk_fastrpc_align(at + 16);
    struct hk_listener_work work;
    RtlCopyMemory(&work, ArgPage + at, sizeof(work));
    if (work.required < 0 || work.required > (int32_t)HK_LISTENER_RX_CAP) {
        Say("std: callback outside receive capacity handle %x sc %x required %d\n", work.handle, work.scalars, work.required);
        return false;
    }
    unsigned status = ssc_dispatch(&Files, work.handle, work.scalars, ArgPage + data, (unsigned)work.required, &Reply);
    Link.std_activity_us = NowUs();
    if (!status && work.scalars == 0x1f030000 && Files.path[0]) Link.wrote_registry = true;
    if (seq < 40 || status || (seq % 256) == 0)
        Say("std: call %u handle %x sc %x bytes %d result %u reply %u path %s\n", seq - 5, work.handle, work.scalars,
            work.required, status, status ? 0 : Reply.used, Files.path);
    return ReplyEncode(msg, ArgPage, Link.rpc_tgid, 1, seq, work.ctx, status, Reply.bytes, status ? 0 : Reply.used);
}
static bool PrepNext(void *owner, struct hk_fastrpc_invoke *m)
{
    UNREFERENCED_PARAMETER(owner);
    return hk_fastrpc_encode_next_receive(m, ArgPage, 4096, ArgPa, ArgPa, SDSP_SID, Link.rpc_tgid, (uint32_t)m->tid,
                                          HK_LISTENER_RX_CAP);
}
static bool PrepModule(void *owner, struct hk_fastrpc_invoke *m)
{
    UNREFERENCED_PARAMETER(owner);
    uint32_t out[2];
    RtlCopyMemory(out, ArgPage + 4096 + HK_OPEN_RESULT_OFFSET, sizeof(out));
    Say("module: resolved handle %x dlerror %d\n", out[0], (int32_t)out[1]);
    if (!out[0] || out[0] == UINT32_MAX || out[1]) return false;
    m->ctx = hk_fastrpc_ctx(5, 1, HK_FASTRPC_SENSORS_PD);
    m->handle = out[0]; m->scalars = 0; m->addr = 0; m->size = 4096;
    return true;
}

/* lux x100 from the IEEE single the sensor reports (no floating point in the kernel) */
static LONG LuxX100(ULONG bits)
{
    LONG e = (LONG)(bits >> 23 & 0xff) - 150;
    ULONG64 m = (bits & 0x7fffff) | 0x800000, v = m * 100;
    if ((bits >> 23 & 0xff) == 0) return 0;
    if (e >= 0) v = e < 30 ? v << e : 0; else v = e > -60 ? v >> -e : 0;
    return (bits >> 31) ? -(LONG)v : (LONG)v;
}

static VOID PollSeeRebind(VOID)
{
    ULONG nonce=0, zero=0;
    RTL_QUERY_REGISTRY_TABLE query[2]={0};
    query[0].Flags=RTL_QUERY_REGISTRY_DIRECT|RTL_QUERY_REGISTRY_TYPECHECK;
    query[0].Name=L"QrtrRebindRequest";query[0].EntryContext=&nonce;
    query[0].DefaultType=(REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT)|REG_DWORD;
    query[0].DefaultData=&zero;query[0].DefaultLength=sizeof(zero);
    if (!NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE,ServiceKey->Buffer,query,NULL,NULL)) ||
        !nonce || nonce<=LastRebindRequest) return;
    LastRebindRequest=nonce;
    if (Rebind.Phase==RebindQueued || Rebind.Phase==RebindPublished) {
        Put(L"QrtrRebindStatus",(ULONG)STATUS_DEVICE_BUSY);Put(L"QrtrRebindAck",nonce);
        return;
    }
    Rebind.Nonce=nonce;Rebind.FromEpoch=Rebind.ToEpoch=Link.see_epoch;
    Rebind.OldLocal=Rebind.NewLocal=Link.see_local_port;
    Rebind.Node=Link.lookup_node;Rebind.Port=Link.lookup_port;
    if (!SeeReceipt.AccelPublishCount || SeeReceipt.Generation!=Link.see_epoch ||
        SeeReceipt.Node!=Link.lookup_node || SeeReceipt.Port!=Link.lookup_port ||
        !sg_close_see_client(&Link)) {
        SaveRebind(RebindRejected,STATUS_DEVICE_NOT_READY);
        return;
    }
    Rebind.ToEpoch=Link.see_epoch;Rebind.NewLocal=Link.see_local_port;
    SaveRebind(RebindQueued,STATUS_PENDING);
}
static VOID AttachAls(VOID)
{
    ULONG b = 0;
    if (!RouteSdsp()) { Fail(20); return; }
    StageIs(20);
    PHYSICAL_ADDRESS lo, hi, bd = {0};
    lo.QuadPart = 0x80000000LL; hi.QuadPart = 0xF7FFFFFFLL;
    ArgPage = MmAllocateContiguousMemorySpecifyCache(2 * PAGE_SIZE, lo, hi, bd, MmNonCached);
    if (!ArgPage) { Fail(20); return; }
    ArgPa = (ULONG64)MmGetPhysicalAddress(ArgPage).QuadPart;
    struct hk_fastrpc_invoke msg;
    RtlZeroMemory(&Link, sizeof(Link));
    Link.rpc_tgid = 1;
    if (!hk_fastrpc_encode_attach(&msg, ArgPage, PAGE_SIZE, ArgPa, ArgPa, SDSP_SID, 1, 0, 1, 1) ||
        !hk_fastrpc_encode_default_open(&Link.foreground.message, ArgPage + 4096, 4096, ArgPa + 4096, ArgPa + 4096, 1, 2)) {
        Say("als: encode refused (pa %#llx)\n", ArgPa); Fail(20); return;
    }
    Link.foreground.prepared = true;
    Say("als: pages pa %#llx; attach ctx %#llx; open ctx %#llx handle %u\n", ArgPa, (ULONG64)msg.ctx,
        (ULONG64)Link.foreground.message.ctx, Link.foreground.message.handle);
    if (!LinkMake(478, 32) || !LinkMake(479, 16384)) { Fail(21); return; }
    LinkDesc = ItemAny(478, &b); LinkTx = ItemAny(479, &LinkTxSize);
    if (!LinkDesc || !LinkTx || LinkTxSize != 16384 || S32(LinkDesc) || S32(LinkDesc + 4) || S32(LinkDesc + 8)) { Fail(21); return; }
    StageIs(21);

    Link.rpc_probe = 8; Link.wise_stream = true; Link.vendor_attrs = true; Link.lookup = 2;
    Link.ox.enabled = true;   /* accel 10 Hz + proximity on change (xnu/op8x.h) */
    Link.rpc.message = msg; Link.rpc.prepared = true;
    Link.prepare_next = PrepNext; Link.reply_callback = ReplyCb; Link.prepare_module_start = PrepModule;
    if (!sg_init(&Link, NULL, LinkEmit, LinkNote)) { Fail(21); return; }
    for (ULONG until = Ms() + 3000; Ms() < until && !LinkRx;) {
        ULONG n = 0, at = ItemAny(480, &n);
        if (at) { LinkRx = at; LinkRxSize = n; } else Sleep(1000);
    }
    if (!LinkRx || LinkRxSize < 1024 || LinkRxSize > 65536 || (LinkRxSize & 7)) { Fail(22); return; }
    StageIs(22);

    ULONG frames = 0, beat = 0, logged = 0, oxLogged = 0; ULONG64 firstSample = 0; BOOLEAN said[8] = {0};
    /* Round 13: 3865 callbacks in 60 s = one per 15.6 ms, the default timer tick (every idle Sleep). The registry
       build needs about 4500 (XNU ticket 196): 0.5 ms resolution for the loop, and up to 180 s. */
    BOOLEAN service = Mode == 6;
    ULONG published = 0, seenEpoch = Link.see_epoch;
    ULONG64 lastReceiptUs=0, nextRebindPoll=0;
    SeeReceipt.LocalPort=Link.see_local_port;
    SaveSee();
    if (service) {
        UNICODE_STRING cbn; RtlInitUnicodeString(&cbn, OP8_SAMPLE_CALLBACK);
        OBJECT_ATTRIBUTES coa; InitializeObjectAttributes(&coa, &cbn, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
        NTSTATUS cs = ExCreateCallback(&SampleCb, &coa, TRUE, TRUE);
        Say("service: callback %s %#lx\n", "\\Callback\\Op8Sensors", (ULONG)cs);
    }
    ULONG res = ExSetTimerResolution(5000, TRUE); ResHeld = TRUE;   /* 6b-1: released at stage 30 (SteadyWait) */
    Say("timer resolution %lu x100ns\n", res);
    ULONG64 began = NowUs();
    while ((service || NowUs() - began < 180000000ULL) && !Stop && !Link.broken) {
        if (Ms() >= beat) {
            if (!service || Ms() < 30000 || (Ms() / 2000) % 30 == 0) Say("[%6lu ms] als beat: frames %u callbacks %u replies %u wise sent %u accepted %u samples %u reg sent %#x ack %#x\n",
                Ms(), Link.received, Link.callbacks, Link.reply_count, Link.wise.sent, Link.wise.accepted, Link.wise.count,
                Link.registry.sent, Link.registry.ack_ok);
            beat = Ms() + 2000;
        }
        Smp2pListen();
        if (Theirs && EntryValue(Theirs, "slave-kernel") != ~0u && (EntryValue(Theirs, "slave-kernel") & 1)) {
            Say("[%6lu ms] SLPI FATAL\n", Ms()); Fail(0x5f); break;
        }
        ULONG pumped = 0;
        for (; pumped < 32; pumped++) {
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
            frames++;
            if (!sg_receive(&Link, LinkFrame, (unsigned)n)) {
                Say("[%6lu ms] glink: rejected RX cmd %u channel %u arg %lu bytes %d\n", Ms(), slpi_u16(LinkFrame),
                    slpi_u16(LinkFrame + 2), (ULONG)slpi_u32(LinkFrame + 4), n);
                Link.broken = 1; break;
            }
        }
        if (service && NowUs()>=nextRebindPoll) {
            nextRebindPoll=NowUs()+1000000ULL;
            PollSeeRebind();
        }
        if (seenEpoch != Link.see_epoch) {
            seenEpoch=Link.see_epoch;
            if (!ResHeld) { ExSetTimerResolution(5000, TRUE); ResHeld = TRUE; }   /* 6b-1: startup pace again */
            logged=oxLogged=0;
            firstSample=0;
            said[5]=said[6]=FALSE;
            SeeReceipt.Generation=seenEpoch; SeeReceipt.LocalPort=Link.see_local_port;
            SeeReceipt.Node=SeeReceipt.Port=0; SeeReceipt.State=SeeWaiting;
            SeeReceipt.FirstAccelUtc=SeeReceipt.FirstAccelDspTicks=SeeReceipt.AccelPublishCount=0;
            lastReceiptUs=0;
            Put(L"QrtrSeeGeneration",seenEpoch);
            SaveSee();
        }
        /* the XNU loop: a late inventory once the registry writes have gone quiet, then the dependency window */
        if (sg_begin_late_inventory(&Link,NowUs())) {
            Say("[%6lu ms] see: late inventory after registry activity; callbacks %u\n", Ms(), Link.callbacks);
        }
        if (!sg_tick(&Link)) break;
        if (service && (Rebind.Phase==RebindQueued || Rebind.Phase==RebindPublished)) {
            if (Link.see_epoch!=Rebind.ToEpoch ||
                (Link.lookup_node && (Link.lookup_node!=Rebind.Node || Link.lookup_port!=Rebind.Port)))
                SaveRebind(RebindFailed,STATUS_CONNECTION_DISCONNECTED);
            else if (Rebind.Phase==RebindQueued && Link.close_published_port==Rebind.OldLocal)
                SaveRebind(RebindPublished,STATUS_PENDING);
        }
        if (Link.lookup_node && Link.lookup_port &&
            (Link.lookup_node!=SeeReceipt.Node || Link.lookup_port!=SeeReceipt.Port)) {
            SeeReceipt.Node=Link.lookup_node; SeeReceipt.Port=Link.lookup_port;
            SeeReceipt.State=SeeBound;
            SaveSee();
        }
        if (Link.agreed && !said[0]) { said[0] = TRUE; StageIs(23); }
        if (Link.rpc_ack && !said[1]) { said[1] = TRUE; StageIs(24); }
        if (Link.rpc.completed && !said[2]) { said[2] = TRUE; Say("attach: complete retval %d\n", Link.rpc.retval); StageIs(26); }
        if (Link.listener_started && !said[3]) { said[3] = TRUE; StageIs(27); }
        if (Link.next_started && !said[4]) { said[4] = TRUE; StageIs(28); }
        if (Link.wise.accepted && !said[5]) { said[5] = TRUE; StageIs(29); }
        if (Link.wise.count && !said[6]) { said[6] = TRUE; StageIs(30); firstSample = NowUs(); }
        while (logged < Link.wise.count) {   /* every sample as it comes: the cover test reads these */
            const struct vw_sample *m = &Link.wise.samples[logged];
            LONG l = LuxX100(m->lux_bits);
            if (!service || published < 40)
                Say("[%6lu ms] lux %ld.%02ld (bits %#x) status %u\n", Ms(), l / 100, (l < 0 ? -l : l) % 100, m->lux_bits, m->status);
            if (service) { Publish(OP8_ALS, m->ticks, m->status, l, 0, 0); published++; }
            logged++;
        }
        if (service && Link.wise.count >= VW_MAX - 8) { Link.wise.count = 0; logged = 0; }   /* ring */
        while (oxLogged < Link.ox.count) {   /* accel / proximity events, every value as it came */
            const struct ox_event *o = &Link.ox.ev[oxLogged++];
            if (service) {
                if (o->id == 1025 && o->nv >= 3 && (o->floats & 7) == 7) {
                    ULONG st = o->nv > 3 ? o->v[3] : 0;
                    if (o->which == 0) {
                        BOOLEAN delivered=Publish(OP8_ACCEL,o->ticks,st,FloatScaled(o->v[0],1000),
                                                  FloatScaled(o->v[1],1000),FloatScaled(o->v[2],1000));
                        if (delivered && SeeReceipt.Node && (Link.ox.sent & 1)) {
                            ++SeeReceipt.AccelPublishCount;
                            ULONG64 now=NowUs();
                            if (SeeReceipt.AccelPublishCount==1) {
                                SeeReceipt.FirstAccelUtc=SeeUtc(); SeeReceipt.FirstAccelDspTicks=o->ticks;
                                SeeReceipt.State=SeeAccelPublished;
                            }
                            if (SeeReceipt.AccelPublishCount==1 || now-lastReceiptUs>=60000000ULL) {
                                lastReceiptUs=now;
                                SaveSee();
                            }
                        }
                    }
                    else if (o->which == 2) Publish(OP8_GYRO, o->ticks, st, FloatScaled(o->v[0], 1000), FloatScaled(o->v[1], 1000), FloatScaled(o->v[2], 1000));
                    else if (o->which == 3) Publish(OP8_MAG, o->ticks, st, FloatScaled(o->v[0], 100), FloatScaled(o->v[1], 100), FloatScaled(o->v[2], 100));
                    published++;
                } else if (o->which == 1 && o->id == 769 && o->nv >= 2) { Publish(OP8_PROX, o->ticks, o->nv > 2 ? o->v[2] : 0, o->v[0], o->v[1], 0); published++; }
                if (published > 60) continue;   /* the log keeps only the start */
            }
            static ULONG seen[OX_N];
            if (o->which != 1 && o->id == 1025 && (seen[o->which]++ % 5)) continue;   /* streams: log every 5th event */
            CHAR line[200]; size_t left = sizeof(line); CHAR *at = line;
            RtlStringCbPrintfExA(at, left, &at, &left, 0, "[%6lu ms] %s id %u", Ms(), ox_names[o->which], o->id);
            for (unsigned k = 0; k < o->nv; k++) {
                if (o->floats >> k & 1) { LONG v = LuxX100(o->v[k]); RtlStringCbPrintfExA(at, left, &at, &left, 0, " f%u=%s%ld.%02ld", o->fn[k], v < 0 ? "-" : "", (v < 0 ? -v : v) / 100, (v < 0 ? -v : v) % 100); }
                else RtlStringCbPrintfExA(at, left, &at, &left, 0, " f%u=%lu", o->fn[k], (ULONG)o->v[k]);
            }
            Say("%s\n", line);
        }
        if (service && Rebind.Phase==RebindPublished && Rebind.ToEpoch==Link.see_epoch &&
            Rebind.NewLocal==Link.see_local_port && Link.lookup_node==Rebind.Node && Link.lookup_port==Rebind.Port &&
            SeeReceipt.AccelPublishCount && (Link.ox.ack&1u))
            SaveRebind(RebindProven,STATUS_SUCCESS);
        if (service && Link.ox.count >= OX_MAX - 64) { Link.ox.count = 0; oxLogged = 0; }   /* ring */
        if (service && said[6]) { SteadyWait(pumped); continue; }   /* run until sc stop; 6b-1: was if (!pumped) Sleep(1000) */
        if (firstSample && NowUs() - firstSample < 120000000ULL && !Link.wise.rejected && !Link.wise.invalid) {
            if (!pumped) Sleep(1000);
            continue;   /* keep the stream for two minutes after the first sample */
        }
        if (pumped < 32 && sg_registry_reads_done(&Link)) {
            struct sd_state *deps = &Link.deps; ULONG64 now = NowUs();
            if (sg_begin_dependencies(&Link,now)) {
                Say("[%6lu ms] reg: all four reads terminal; observing dependency SUIDs\n", Ms());
            } else if (!service && sd_window_done(deps, now) &&
                       (va_terminal(&Link.vendor) || now - deps->started_us >= 8000000ULL) &&
                       (Link.wise.invalid || Link.wise.rejected || (Link.wise.accepted && Link.wise.count >= 3) ||
                        now - deps->started_us >= 8000000ULL)) {
                Say("[%6lu ms] deps: observation ended after %llu ms\n", Ms(), (now - deps->started_us) / 1000);
                break;
            }
        }
        if (Link.rpc.retval) break;
        if (!pumped) Sleep(1000);
    }
    if (service) {
        if (Rebind.Phase==RebindQueued || Rebind.Phase==RebindPublished)
            SaveRebind(RebindFailed,Stop?STATUS_CANCELLED:STATUS_CONNECTION_DISCONNECTED);
        if (!Err && !Stop && (Link.broken || Link.rpc.retval)) Fail(0x2e);
        if (!Err) SeeReceipt.State=SeeStopped;
        SaveSee();
    }
    if (ResHeld) { ExSetTimerResolution(0, FALSE); ResHeld = FALSE; }   /* 6b-1: release only what is held */
    Say("glink: negotiated %u open %u hello %u frames %u broken %u callbacks %u\n", Link.agreed, Link.open,
        Link.hello_received, Link.received, Link.broken, Link.callbacks);
    Say("rpc: attach complete %u retval %d; listener %u next %u; module start %u fg complete %u retval %d\n",
        Link.rpc.completed, Link.rpc.retval, Link.listener_started, Link.next_started, Link.module_start,
        Link.foreground.completed, Link.foreground.retval);
    const struct vw_state *w = &Link.wise;
    Say("wise: sent %u accepted %u rejected %u invalid %u samples %u malformed %u\n", w->sent, w->accepted, w->rejected,
        w->invalid, w->count, w->bad_events);
    Put(L"WiseSamples", w->count); Put(L"WiseAccepted", w->accepted);
    for (unsigned i = 0; i < w->count; i++) {
        const struct vw_sample *m = &w->samples[i];
        Say("wise: sample %u ticks %llu status %u n %u lux_bits %#x c_bits %#x period_ms_bits %#x\n", i,
            (ULONG64)m->ticks, m->status, m->fields, m->lux_bits, m->c_bits, m->period_bits);
        if (i == 0) Put(L"WiseLuxBits0", m->lux_bits);
    }
    Say("ox: have %#x sent %#x ack %#x failed %#x events %u dropped %u uids accel %u proximity %u gyro %u mag %u\n",
        Link.ox.have, Link.ox.sent, Link.ox.ack, Link.ox.failed, Link.ox.count, Link.ox.dropped, Link.ox.uids[0],
        Link.ox.uids[1], Link.ox.uids[2], Link.ox.uids[3]);
    Put(L"AccelEvents", 0); Put(L"OxEvents", Link.ox.count); Put(L"OxAck", Link.ox.ack);
    const struct va_state *v = &Link.vendor;
    Say("vattr: seen %#x sent %#x ack %#x failed %#x attrs %#x invalid %#x\n", v->seen, v->sent, v->ack, v->failed,
        v->received, v->invalid);
    for (unsigned i = 0; i < VA_COUNT; i++) if (v->received & (1u << i)) {
        const struct sl_attrs *a = &v->attrs[i];
        Say("vattr: %s name %s vendor %s type %s available %u stream %llu rates %u\n", va_names[i], a->name, a->vendor,
            a->type, a->available, (ULONG64)a->stream, a->rate_count);
    }
    const struct sr_client *reg = &Link.registry;
    Say("reg: sent %#x ack_ok %#x ack_fail %#x events %#x invalidated %u\n", reg->sent, reg->ack_ok, reg->ack_fail,
        reg->received, reg->invalidated);
    const struct sd_state *deps = &Link.deps;
    Say("deps: sent %#x ack_ok %#x ack_fail %#x events %#x available %#x\n", deps->sent, deps->ack_ok, deps->ack_fail,
        deps->observed, deps->available);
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

/* Mode 7: synthetic samples for op8sens, no SLPI: accel cycles portrait / landscape left / upside down / landscape
   right / face up every 5 s (Android axes, m/s^2 x1000), ALS 100 lux, proximity far, gyro 0, for 60 s. */
static VOID FakeSamples(VOID)
{
    UNICODE_STRING cbn; RtlInitUnicodeString(&cbn, OP8_SAMPLE_CALLBACK);
    OBJECT_ATTRIBUTES coa; InitializeObjectAttributes(&coa, &cbn, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
    NTSTATUS cs = ExCreateCallback(&SampleCb, &coa, TRUE, TRUE);
    Say("fake: callback %#lx\n", (ULONG)cs); LogFlush();
    static const LONG pose[5][3] = { { 0, 9807, 0 }, { 9807, 0, 0 }, { 0, -9807, 0 }, { -9807, 0, 0 }, { 0, 0, 9807 } };
    for (ULONG n = 0; n < 1500 && !Stop; n++) {
        const LONG *g = pose[(n / 125) % 5];
        Publish(OP8_ACCEL, n, 3, g[0], g[1], g[2]);
        Publish(OP8_GYRO, n, 3, 0, 0, 0);
        if (n % 5 == 0) Publish(OP8_ALS, n, 3, 10000, 0, 0);
        if (n % 50 == 0) Publish(OP8_PROX, n, 3, 0, 900, 0);
        Sleep(40000);
    }
    Say("fake: done\n"); LogFlush();
}
