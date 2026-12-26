/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_slpi_boot.c). Modified 2026-12-02 to 2026-12-18; see
 * NOTICE.md and ../adsp/LICENSE-APSL-2.0.txt. */
/* Serve the registry pack through apps_std and publish fixed-point samples to
 * \Callback\Op8Sensors at PASSIVE_LEVEL. op8sens handles HID. Registry writes
 * stay in memory. Two noncached argument pages serve the listener and module open. */
#include "op8slpi.h"
#include "boot.h"
#include "glink.h"
#include "xnu/slpi_oem130.h"
#include "xnu/slpi_apps_std.h"
#include "../sensors/op8sample.h"

#include <ntstrsafe.h>

static UCHAR LinkFrame[SG_MAX + 16];
static PCALLBACK_OBJECT SampleCb;

static LONG FloatScaled(ULONG bits, LONG scale) /* IEEE single * scale, truncated, no floating point */
{
    LONG e = (LONG)(bits >> 23 & 0xff) - 150;
    if ((bits >> 23 & 0xff) == 0)
        return 0;
    ULONG64 v = ((bits & 0x7fffff) | 0x800000) * (ULONG64)scale;
    if (e >= 0)
        v = e < 30 ? v << e : 0x7fffffff;
    else
        v = e > -60 ? v >> -e : 0;
    if (v > 0x7fffffff)
        v = 0x7fffffff;
    return (bits >> 31) ? -(LONG)v : (LONG)v;
}

/* TRUE records notification of the callback object. Consumers do not acknowledge delivery. */
static BOOLEAN Publish(ULONG kind, ULONG64 ticks, ULONG status, LONG a, LONG b, LONG c)
{
    if (!SampleCb)
        return FALSE;
    OP8_SAMPLE m = {kind, status, ticks, {a, b, c, 0}};
    ExNotifyCallback(SampleCb, &m, NULL);
    return TRUE;
}

static BLOB Pack;
static struct ssc_session Files;
static struct ssc_output Reply;
static UCHAR *ArgPage; /* 2 pages: attach / listener, then the default_open page */
static struct so130_state Board;

static ULONG64 NowUs(VOID) { return KeQueryInterruptTime() / 10; }

/* Release the startup timer resolution after the first wise_light sample of
 * each SEE generation. Wait 20 ms only when no complete receive frame is pending. */
#define OP8_SLPI_STEADY_US 20000
static BOOLEAN ResHeld;
static ULONG SteadyEntries;

static VOID SteadyWait(ULONG pumped)
{
    if (ResHeld) {
        ExSetTimerResolution(5000, FALSE);
        ResHeld = FALSE;
        ++SteadyEntries;
        SaveValue(L"SteadyIdleUs", OP8_SLPI_STEADY_US);
        SaveValue(L"SteadyEntries", SteadyEntries);
        LogPrint("[%6lu ms] steady: timer resolution released, empty ring waits %u us (entry %lu)\n", ElapsedMs(),
                 OP8_SLPI_STEADY_US, SteadyEntries);
    }
    if (!pumped)
        Sleep(OP8_SLPI_STEADY_US);
}

static int SmemRead(void *ctx, uint32_t off, void *dst, uint32_t n)
{
    UNREFERENCED_PARAMETER(ctx);
    if (off > SMEM_SIZE || n > SMEM_SIZE - off)
        return 0;
    for (uint32_t i = 0; i < n; i++)
        ((UCHAR *)dst)[i] = (UCHAR)(ReadSmem32((off + i) & ~3u) >> (((off + i) & 3) * 8));
    return 1;
}

static void SmemWrite(void *ctx, uint32_t off, uint32_t v)
{
    UNREFERENCED_PARAMETER(ctx);
    WriteSmem32(off, v);
    __asm__ volatile("dsb sy" ::: "memory");
}

BOOLEAN AlsPrepare(VOID) /* before PAS: the pack */
{
    if (!ReadAll(L"\\??\\C:\\op8\\slpi\\slpi-registry.pack", &Pack) || Pack.size != SSC_PACK_SIZE) {
        LogPrint("registry pack missing or %lu bytes (want %u)\n", Pack.size, SSC_PACK_SIZE);
        return FALSE;
    }
    RtlZeroMemory(&Files, sizeof(Files));
    Files.pack = Pack.data;
    Files.size = Pack.size;
    LogPrint("registry pack %lu bytes\n", Pack.size);
    return TRUE;
}

BOOLEAN AlsBoard(VOID) /* before auth: OEM board words in item 130 */
{
    struct slpi_report r;
    ULONG owner = ~0u;
    BOOLEAN ok = FALSE;
    for (ULONG until = ElapsedMs() + 1000; ElapsedMs() < until;) {
        WriteReg(Mutex, 0, 1);
        if ((owner = ReadReg(Mutex, 0)) == 1)
            break;
        Sleep(500);
    }
    if (owner != 1) {
        LogPrint("oem130: smem lock held by %lu\n", owner);
        return FALSE;
    }
    const char *e = slpi_observe(SmemRead, NULL, &r);
    if (!e)
        ok = so130_publish_locked(&Board, &r, SmemRead, SmemWrite, NULL) != 0;
    __asm__ volatile("dsb sy" ::: "memory");
    WriteReg(Mutex, 0, 0);
    LogPrint("oem130: observe %s; publish ok %u words %u owned %#llx at %#lx\n", e ? e : "ok", ok,
             (unsigned)SO130_NWORDS, (ULONG64)Board.owned, (ULONG)Board.offset);
    return ok;
}

static ULONG64 ArgPa;

/* The bypass bank uses the physical address as the IOVA. The incoming
 * callback ends at byte 2047. Its reply occupies the second half of the page. */
static bool ReplyEncode(struct hk_fastrpc_invoke *message, uint8_t *page, uint32_t tgid, uint32_t tid, uint32_t seq,
                        uint32_t ctx, uint32_t status, const uint8_t *reply, unsigned length)
{
    const uint64_t va = ArgPa;
    const size_t prev = 2048;
    if (length > 2048 || (length && !reply) || (status && length) || seq < 6 ||
        !hk_fastrpc_encode_next_receive(message, page, 4096, va, ArgPa, SDSP_SID, tgid, tid, HK_LISTENER_RX_CAP))
        return false;
    uint32_t input[4] = {ctx, status, length, HK_LISTENER_RX_CAP};
    memcpy(page + 640, input, sizeof(input));
    if (length) {
        struct hk_fastrpc_remote_buf buf = {va + prev, length};
        struct hk_fastrpc_invoke_buf list = {1, 1};
        struct hk_fastrpc_phy_page phy = {message->addr, 4096};
        memcpy(page + 16, &buf, sizeof(buf));
        memcpy(page + 72, &list, sizeof(list));
        memcpy(page + 112, &phy, sizeof(phy));
        memcpy(page + prev, reply, length);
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
        LogPrint("std: callback outside receive capacity handle %x sc %x required %d\n", work.handle, work.scalars,
                 work.required);
        return false;
    }
    unsigned status = ssc_dispatch(&Files, work.handle, work.scalars, ArgPage + data, (unsigned)work.required, &Reply);
    Link.std_activity_us = NowUs();
    if (!status && work.scalars == 0x1f030000 && Files.path[0])
        Link.wrote_registry = true;
    if (seq < 40 || status || (seq % 256) == 0)
        LogPrint("std: call %u handle %x sc %x bytes %d result %u reply %u path %s\n", seq - 5, work.handle,
                 work.scalars, work.required, status, status ? 0 : Reply.used, Files.path);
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
    LogPrint("module: resolved handle %x dlerror %d\n", out[0], (int32_t)out[1]);
    if (!out[0] || out[0] == UINT32_MAX || out[1])
        return false;
    m->ctx = hk_fastrpc_ctx(5, 1, HK_FASTRPC_SENSORS_PD);
    m->handle = out[0];
    m->scalars = 0;
    m->addr = 0;
    m->size = 4096;
    return true;
}

/* lux x100 from the IEEE single the sensor reports (no floating point in the kernel) */
static LONG LuxX100(ULONG bits)
{
    LONG e = (LONG)(bits >> 23 & 0xff) - 150;
    ULONG64 m = (bits & 0x7fffff) | 0x800000, v = m * 100;
    if ((bits >> 23 & 0xff) == 0)
        return 0;
    if (e >= 0)
        v = e < 30 ? v << e : 0;
    else
        v = e > -60 ? v >> -e : 0;
    return (bits >> 31) ? -(LONG)v : (LONG)v;
}

static VOID PollSeeRebind(VOID)
{
    ULONG nonce = 0, zero = 0;
    RTL_QUERY_REGISTRY_TABLE query[2] = {0};
    query[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    query[0].Name = L"QrtrRebindRequest";
    query[0].EntryContext = &nonce;
    query[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD;
    query[0].DefaultData = &zero;
    query[0].DefaultLength = sizeof(zero);
    if (!NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, ServiceKey->Buffer, query, NULL, NULL)) || !nonce ||
        nonce <= LastRebindRequest)
        return;
    LastRebindRequest = nonce;
    if (Rebind.Phase == RebindQueued || Rebind.Phase == RebindPublished) {
        SaveValue(L"QrtrRebindStatus", (ULONG)STATUS_DEVICE_BUSY);
        SaveValue(L"QrtrRebindAck", nonce);
        return;
    }
    Rebind.Nonce = nonce;
    Rebind.FromEpoch = Rebind.ToEpoch = Link.see_epoch;
    Rebind.OldLocal = Rebind.NewLocal = Link.see_local_port;
    Rebind.Node = Link.lookup_node;
    Rebind.Port = Link.lookup_port;
    if (!SeeReceipt.AccelPublishCount || SeeReceipt.Generation != Link.see_epoch ||
        SeeReceipt.Node != Link.lookup_node || SeeReceipt.Port != Link.lookup_port || !sg_close_see_client(&Link)) {
        SaveRebind(RebindRejected, STATUS_DEVICE_NOT_READY);
        return;
    }
    Rebind.ToEpoch = Link.see_epoch;
    Rebind.NewLocal = Link.see_local_port;
    SaveRebind(RebindQueued, STATUS_PENDING);
}

/* Stage 21 releases the QRTR startup wait. The same worker then drives
 * GLINK, listener callbacks, SEE discovery and sample delivery until stop or failure. */
VOID AttachAls(VOID)
{
    ULONG b = 0;
    if (!RouteSdsp()) {
        SetFailed(20);
        return;
    }
    SetStage(20);
    PHYSICAL_ADDRESS lo, hi, bd = {0};
    lo.QuadPart = 0x80000000LL;
    hi.QuadPart = 0xF7FFFFFFLL;
    ArgPage = MmAllocateContiguousMemorySpecifyCache(2 * PAGE_SIZE, lo, hi, bd, MmNonCached);
    if (!ArgPage) {
        SetFailed(20);
        return;
    }
    ArgPa = (ULONG64)MmGetPhysicalAddress(ArgPage).QuadPart;
    struct hk_fastrpc_invoke msg;
    RtlZeroMemory(&Link, sizeof(Link));
    Link.rpc_tgid = 1;
    if (!hk_fastrpc_encode_attach(&msg, ArgPage, PAGE_SIZE, ArgPa, ArgPa, SDSP_SID, 1, 0, 1, 1) ||
        !hk_fastrpc_encode_default_open(&Link.foreground.message, ArgPage + 4096, 4096, ArgPa + 4096, ArgPa + 4096, 1,
                                        2)) {
        LogPrint("als: encode refused (pa %#llx)\n", ArgPa);
        SetFailed(20);
        return;
    }
    Link.foreground.prepared = true;
    LogPrint("als: pages pa %#llx; attach ctx %#llx; open ctx %#llx handle %u\n", ArgPa, (ULONG64)msg.ctx,
             (ULONG64)Link.foreground.message.ctx, Link.foreground.message.handle);
    if (!LinkMake(478, 32) || !LinkMake(479, 16384)) {
        SetFailed(21);
        return;
    }
    LinkDesc = ItemAny(478, &b);
    LinkTx = ItemAny(479, &LinkTxSize);
    if (!LinkDesc || !LinkTx || LinkTxSize != 16384 || ReadSmem32(LinkDesc) || ReadSmem32(LinkDesc + 4) ||
        ReadSmem32(LinkDesc + 8)) {
        SetFailed(21);
        return;
    }
    SetStage(21);

    Link.lookup = SG_INITIAL;
    Link.rpc.message = msg;
    Link.rpc.prepared = true;
    Link.prepare_next = PrepNext;
    Link.reply_callback = ReplyCb;
    Link.prepare_module_start = PrepModule;
    if (!sg_init(&Link, NULL, LinkEmit, LinkNote)) {
        SetFailed(21);
        return;
    }
    for (ULONG until = ElapsedMs() + 3000; ElapsedMs() < until && !LinkRx;) {
        ULONG n = 0, at = ItemAny(480, &n);
        if (at) {
            LinkRx = at;
            LinkRxSize = n;
        } else
            Sleep(1000);
    }
    if (!LinkRx || LinkRxSize < 1024 || LinkRxSize > 65536 || (LinkRxSize & 7)) {
        SetFailed(22);
        return;
    }
    SetStage(22);

    ULONG beat = 0, logged = 0, oxLogged = 0;
    BOOLEAN said[7] = {0};
    ULONG published = 0, accelEvents = 0, seenEpoch = Link.see_epoch;
    ULONG64 lastReceiptUs = 0, nextRebindPoll = 0;
    SeeReceipt.LocalPort = Link.see_local_port;
    SaveSee();
    UNICODE_STRING cbn;
    RtlInitUnicodeString(&cbn, OP8_SAMPLE_CALLBACK);
    OBJECT_ATTRIBUTES coa;
    InitializeObjectAttributes(&coa, &cbn, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
    NTSTATUS cs = ExCreateCallback(&SampleCb, &coa, TRUE, TRUE);
    if (!NT_SUCCESS(cs)) {
        SetFailed((ULONG)cs);
        return;
    }
    LogPrint("service: callback %s %#lx\n", "\\Callback\\Op8Sensors", (ULONG)cs);
    /* Short waits during the registry build keep the listener responsive. */
    ULONG res = ExSetTimerResolution(5000, TRUE);
    ResHeld = TRUE;
    LogPrint("timer resolution %lu x100ns\n", res);
    while (!Stop && !Link.broken) {
        if (ElapsedMs() >= beat) {
            if (ElapsedMs() < 30000 || (ElapsedMs() / 2000) % 30 == 0)
                LogPrint(
                    "[%6lu ms] als beat: frames %u callbacks %u replies %u wise sent %u accepted %u samples %u reg sent %#x ack %#x\n",
                    ElapsedMs(), Link.received, Link.callbacks, Link.reply_count, Link.wise.sent, Link.wise.accepted,
                    Link.wise.count, Link.registry.sent, Link.registry.ack_ok);
            beat = ElapsedMs() + 2000;
        }
        Smp2pListen();
        if (Theirs && EntryValue(Theirs, "slave-kernel") != ~0u && (EntryValue(Theirs, "slave-kernel") & 1)) {
            LogPrint("[%6lu ms] SLPI FATAL\n", ElapsedMs());
            SetFailed(0x5f);
            break;
        }
        ULONG pumped = 0;
        for (; pumped < 32; pumped++) {
            ULONG rt = ReadSmem32(LinkDesc + 8), rh = ReadSmem32(LinkDesc + 12);
            if (!sg_ring_bounds(LinkRxSize, rh, rt)) {
                Link.broken = 1;
                break;
            }
            ULONG avail = sg_ring_used(LinkRxSize, rh, rt);
            if (avail < 8)
                break;
            LinkPeek(rt, LinkFrame, avail < 16 ? avail : 16);
            int n = sg_frame_length(LinkFrame, avail, LinkRxSize);
            if (n < 0 || (unsigned)n > sizeof(LinkFrame)) {
                Link.broken = 1;
                break;
            }
            if (!n)
                break;
            LinkPeek(rt, LinkFrame, (ULONG)n);
            WriteSmem32(LinkDesc + 8, (rt + (ULONG)n) % LinkRxSize);
            __asm__ volatile("dsb sy" ::: "memory");
            if (!sg_receive(&Link, LinkFrame, (unsigned)n)) {
                LogPrint("[%6lu ms] glink: rejected RX cmd %u channel %u arg %lu bytes %d\n", ElapsedMs(),
                         slpi_u16(LinkFrame), slpi_u16(LinkFrame + 2), (ULONG)slpi_u32(LinkFrame + 4), n);
                Link.broken = 1;
                break;
            }
        }
        if (NowUs() >= nextRebindPoll) {
            nextRebindPoll = NowUs() + 1000000ULL;
            PollSeeRebind();
        }
        if (seenEpoch != Link.see_epoch) {
            seenEpoch = Link.see_epoch;
            if (!ResHeld) {
                ExSetTimerResolution(5000, TRUE);
                ResHeld = TRUE;
            }
            logged = oxLogged = 0;
            said[5] = said[6] = FALSE;
            SeeReceipt.Generation = seenEpoch;
            SeeReceipt.LocalPort = Link.see_local_port;
            SeeReceipt.Node = SeeReceipt.Port = 0;
            SeeReceipt.State = SeeWaiting;
            SeeReceipt.FirstAccelUtc = SeeReceipt.FirstAccelDspTicks = SeeReceipt.AccelPublishCount = 0;
            lastReceiptUs = 0;
            SaveValue(L"QrtrSeeGeneration", seenEpoch);
            SaveSee();
        }
        /* Repeat discovery after four seconds of file service inactivity. */
        if (sg_begin_late_inventory(&Link, NowUs())) {
            LogPrint("[%6lu ms] see: late inventory after registry activity; callbacks %u\n", ElapsedMs(),
                     Link.callbacks);
        }
        if (!sg_tick(&Link))
            break;
        if (Rebind.Phase == RebindQueued || Rebind.Phase == RebindPublished) {
            if (Link.see_epoch != Rebind.ToEpoch ||
                (Link.lookup_node && (Link.lookup_node != Rebind.Node || Link.lookup_port != Rebind.Port)))
                SaveRebind(RebindFailed, STATUS_CONNECTION_DISCONNECTED);
            else if (Rebind.Phase == RebindQueued && Link.close_published_port == Rebind.OldLocal)
                SaveRebind(RebindPublished, STATUS_PENDING);
        }
        if (Link.lookup_node && Link.lookup_port &&
            (Link.lookup_node != SeeReceipt.Node || Link.lookup_port != SeeReceipt.Port)) {
            SeeReceipt.Node = Link.lookup_node;
            SeeReceipt.Port = Link.lookup_port;
            SeeReceipt.State = SeeBound;
            SaveSee();
        }
        if (Link.agreed && !said[0]) {
            said[0] = TRUE;
            SetStage(23);
        }
        if (Link.rpc_ack && !said[1]) {
            said[1] = TRUE;
            SetStage(24);
        }
        if (Link.rpc.completed && !said[2]) {
            said[2] = TRUE;
            LogPrint("attach: complete retval %d\n", Link.rpc.retval);
            SetStage(26);
        }
        if (Link.listener_started && !said[3]) {
            said[3] = TRUE;
            SetStage(27);
        }
        if (Link.next_started && !said[4]) {
            said[4] = TRUE;
            SetStage(28);
        }
        if (Link.wise.accepted && !said[5]) {
            said[5] = TRUE;
            SetStage(29);
        }
        if (Link.wise.count && !said[6]) {
            said[6] = TRUE;
            SetStage(30);
        }
        while (logged < Link.wise.count) {
            const struct vw_sample *m = &Link.wise.samples[logged];
            LONG l = LuxX100(m->lux_bits);
            if (published < 40)
                LogPrint("[%6lu ms] lux %ld.%02ld (bits %#x) status %u\n", ElapsedMs(), l / 100, (l < 0 ? -l : l) % 100,
                         m->lux_bits, m->status);
            Publish(OP8_ALS, m->ticks, m->status, l, 0, 0);
            published++;
            logged++;
        }
        if (Link.wise.count >= VW_MAX - 8) {
            Link.wise.count = 0;
            logged = 0;
        } /* start the array over near capacity */
        while (oxLogged < Link.ox.count) {
            const struct ox_event *o = &Link.ox.ev[oxLogged++];
            if (o->id == 1025 && o->nv >= 3 && (o->floats & 7) == 7) {
                ULONG st = o->nv > 3 ? o->v[3] : 0;
                if (o->which == 0) {
                    BOOLEAN delivered = Publish(OP8_ACCEL, o->ticks, st, FloatScaled(o->v[0], 1000),
                                                FloatScaled(o->v[1], 1000), FloatScaled(o->v[2], 1000));
                    if (delivered)
                        ++accelEvents;
                    if (delivered && SeeReceipt.Node && (Link.ox.sent & 1)) {
                        ++SeeReceipt.AccelPublishCount;
                        ULONG64 now = NowUs();
                        if (SeeReceipt.AccelPublishCount == 1) {
                            SeeReceipt.FirstAccelUtc = SeeUtc();
                            SeeReceipt.FirstAccelDspTicks = o->ticks;
                            SeeReceipt.State = SeeAccelPublished;
                        }
                        if (SeeReceipt.AccelPublishCount == 1 || now - lastReceiptUs >= 60000000ULL) {
                            lastReceiptUs = now;
                            SaveSee();
                        }
                    }
                } else if (o->which == 2)
                    Publish(OP8_GYRO, o->ticks, st, FloatScaled(o->v[0], 1000), FloatScaled(o->v[1], 1000),
                            FloatScaled(o->v[2], 1000));
                else if (o->which == 3)
                    Publish(OP8_MAG, o->ticks, st, FloatScaled(o->v[0], 100), FloatScaled(o->v[1], 100),
                            FloatScaled(o->v[2], 100));
                published++;
            } else if (o->which == 1 && o->id == 769 && o->nv >= 2) {
                Publish(OP8_PROX, o->ticks, o->nv > 2 ? o->v[2] : 0, o->v[0], o->v[1], 0);
                published++;
            }
            if (published > 60)
                continue; /* the log keeps only the start */
            static ULONG seen[OX_N];
            if (o->which != 1 && o->id == 1025 && (seen[o->which]++ % 5))
                continue; /* streams: log every 5th event */
            CHAR line[200];
            size_t left = sizeof(line);
            CHAR *at = line;
            RtlStringCbPrintfExA(at, left, &at, &left, 0, "[%6lu ms] %s id %u", ElapsedMs(), ox_names[o->which], o->id);
            for (unsigned k = 0; k < o->nv; k++) {
                if (o->floats >> k & 1) {
                    LONG v = LuxX100(o->v[k]);
                    RtlStringCbPrintfExA(at, left, &at, &left, 0, " f%u=%s%ld.%02ld", o->fn[k], v < 0 ? "-" : "",
                                         (v < 0 ? -v : v) / 100, (v < 0 ? -v : v) % 100);
                } else
                    RtlStringCbPrintfExA(at, left, &at, &left, 0, " f%u=%lu", o->fn[k], (ULONG)o->v[k]);
            }
            LogPrint("%s\n", line);
        }
        if (Rebind.Phase == RebindPublished && Rebind.ToEpoch == Link.see_epoch &&
            Rebind.NewLocal == Link.see_local_port && Link.lookup_node == Rebind.Node &&
            Link.lookup_port == Rebind.Port && SeeReceipt.AccelPublishCount && (Link.ox.ack & 1u))
            SaveRebind(RebindProven, STATUS_SUCCESS);
        if (Link.ox.count >= OX_MAX - 64) {
            Link.ox.count = 0;
            oxLogged = 0;
        } /* start the array over near capacity */
        if (said[6]) {
            SteadyWait(pumped);
            continue;
        }
        if (pumped < 32 && sg_registry_reads_done(&Link)) {
            ULONG64 now = NowUs();
            if (sg_begin_dependencies(&Link, now)) {
                LogPrint("[%6lu ms] reg: all four reads terminal; observing dependency SUIDs\n", ElapsedMs());
            }
        }
        if (Link.rpc.retval)
            break;
        if (!pumped)
            Sleep(1000);
    }
    if (Rebind.Phase == RebindQueued || Rebind.Phase == RebindPublished)
        SaveRebind(RebindFailed, Stop ? STATUS_CANCELLED : STATUS_CONNECTION_DISCONNECTED);
    if (!Err && !Stop && (Link.broken || Link.rpc.retval))
        SetFailed(0x2e);
    if (!Err)
        SeeReceipt.State = SeeStopped;
    SaveSee();
    if (ResHeld) {
        ExSetTimerResolution(0, FALSE);
        ResHeld = FALSE;
    }
    LogPrint("glink: negotiated %u open %u hello %u frames %u broken %u callbacks %u\n", Link.agreed, Link.open,
             Link.hello_received, Link.received, Link.broken, Link.callbacks);
    LogPrint("rpc: attach complete %u retval %d; listener %u next %u; module start %u fg complete %u retval %d\n",
             Link.rpc.completed, Link.rpc.retval, Link.listener_started, Link.next_started, Link.module_start,
             Link.foreground.completed, Link.foreground.retval);
    const struct vw_state *w = &Link.wise;
    LogPrint("wise: sent %u accepted %u rejected %u invalid %u samples %u malformed %u\n", w->sent, w->accepted,
             w->rejected, w->invalid, w->count, w->bad_events);
    SaveValue(L"WiseSamples", w->count);
    SaveValue(L"WiseAccepted", w->accepted);
    for (unsigned i = 0; i < w->count; i++) {
        const struct vw_sample *m = &w->samples[i];
        LogPrint("wise: sample %u ticks %llu status %u n %u lux_bits %#x c_bits %#x period_ms_bits %#x\n", i,
                 (ULONG64)m->ticks, m->status, m->fields, m->lux_bits, m->c_bits, m->period_bits);
        if (i == 0)
            SaveValue(L"WiseLuxBits0", m->lux_bits);
    }
    LogPrint(
        "ox: have %#x sent %#x ack %#x failed %#x events %u dropped %u uids accel %u proximity %u gyro %u mag %u\n",
        Link.ox.have, Link.ox.sent, Link.ox.ack, Link.ox.failed, Link.ox.count, Link.ox.dropped, Link.ox.uids[0],
        Link.ox.uids[1], Link.ox.uids[2], Link.ox.uids[3]);
    SaveValue(L"AccelEvents", accelEvents);
    SaveValue(L"OxEvents", Link.ox.count);
    SaveValue(L"OxAck", Link.ox.ack);
    const struct va_state *v = &Link.vendor;
    LogPrint("vattr: seen %#x sent %#x ack %#x failed %#x attrs %#x invalid %#x\n", v->seen, v->sent, v->ack, v->failed,
             v->received, v->invalid);
    for (unsigned i = 0; i < VA_COUNT; i++)
        if (v->received & (1u << i)) {
            const struct sl_attrs *a = &v->attrs[i];
            LogPrint("vattr: %s name %s vendor %s type %s available %u stream %llu rates %u\n", va_names[i], a->name,
                     a->vendor, a->type, a->available, (ULONG64)a->stream, a->rate_count);
        }
    const struct sr_client *reg = &Link.registry;
    LogPrint("reg: sent %#x ack_ok %#x ack_fail %#x events %#x invalidated %u\n", reg->sent, reg->ack_ok, reg->ack_fail,
             reg->received, reg->invalidated);
    const struct sd_state *deps = &Link.deps;
    LogPrint("deps: sent %#x ack_ok %#x ack_fail %#x events %#x available %#x\n", deps->sent, deps->ack_ok,
             deps->ack_fail, deps->observed, deps->available);
    struct qr_snapshot observed = {0};
    QrApi.snapshot(QrToken, &observed);
    for (unsigned i = 0; i < 64; i++)
        if (observed.servers[i].present)
            LogPrint("qrtr: service %u version %u instance %u node %u port %u\n", observed.servers[i].service,
                     observed.servers[i].instance & 255, observed.servers[i].instance >> 8, observed.servers[i].node,
                     observed.servers[i].port);
    LogFlush();
}
