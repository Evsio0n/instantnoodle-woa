/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_adsp.c, hk_sound.c). Modified 2026-12-02 to 2026-12-24; see NOTICE.md and LICENSE-APSL-2.0.txt. */
/*
 * One polled GLINK reader handles apr_audio_svc and IPCRTR. SMEM item
 * 478 holds the descriptor, 479 our TX FIFO and 480 the ADSP's TX FIFO.
 * Stages 20 to 27 cover negotiation, APR readiness and framework version.
 * Serve pumps both endpoints on this worker. It has no receive interrupt.
 * See Linux qcom_glink_native.c and OnePlus ipc/apr.c and dsp/q6core.c.
 */
#include "op8adsp.h"
#include "smem.h"
#include "aprlink.h"
#include "afe.h"
#include "stream.h"
#include "amp.h"
#include "ring.h"
#include "mic.h"
#include "sat.h"
#include "voice.h"
#include "qrtr/windows.h"
#include <string.h>

#define SIG_GLINK 0u
#define GL_LCID   1u
#define GL_RXN    8u
#define GL_RXSZ   0x2000u
static const CHAR ApName[] = "apr_audio_svc";
ULONG AdspReady;

static ULONG LinkDesc, LinkTx, LinkTxSize, LinkRx, LinkRxSize;

static struct {
    ULONG features, rounds, rcid, sent, received, others;
    BOOLEAN agreed, openSent, openAcked, theirOpen, ackSent, up, broken, reqPending;

    struct {
        ULONG id, size;
        BOOLEAN present, used;
    } peer[32];

    struct {
        ULONG fill, left;
    } rx[GL_RXN];
} G;

static UCHAR RxBuf[GL_RXN][GL_RXSZ];
static UCHAR Frame[GL_RXSZ + 64];

static ULONG ItemAny(USHORT want, ULONG *bytes) /* uncached or cached entry of the APSS<->ADSP partition */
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

static ULONG RingUsed(ULONG size, ULONG h, ULONG t) { return h >= t ? h - t : size - t + h; }

static BOOLEAN RingOk(ULONG size, ULONG h, ULONG t)
{
    return size >= 1024 && size <= 65536 && !(size & 7) && h < size && t < size && !((h | t) & 7);
}

BOOLEAN GlEmit(ULONG cmd, ULONG p1, ULONG p2, const VOID *body, ULONG n)
{
    UCHAR b[8 + 16 + 1024];
    ULONG bytes = (8 + n + 7) & ~7u;
    if (G.broken || n > sizeof(b) - 8)
        return FALSE;
    RtlZeroMemory(b, bytes);
    b[0] = (UCHAR)cmd;
    b[1] = (UCHAR)(cmd >> 8);
    b[2] = (UCHAR)p1;
    b[3] = (UCHAR)(p1 >> 8);
    RtlCopyMemory(b + 4, &p2, 4);
    if (n)
        RtlCopyMemory(b + 8, body, n);
    ULONG h = ReadSmem32(LinkDesc + 4), t = ReadSmem32(LinkDesc);
    if (!RingOk(LinkTxSize, h, t)) {
        LogPrint("glink: TX ring indices broken (h %lu t %lu)\n", h, t);
        G.broken = TRUE;
        return FALSE;
    }
    ULONG room = LinkTxSize - RingUsed(LinkTxSize, h, t);
    if (room < bytes + 16) {
        LogPrint("glink: TX ring full\n");
        return FALSE;
    }
    for (ULONG i = 0; i < bytes; i += 4) {
        ULONG w = (ULONG)b[i] | (ULONG)b[i + 1] << 8 | (ULONG)b[i + 2] << 16 | (ULONG)b[i + 3] << 24;
        WriteSmem32(LinkTx + (h + i) % LinkTxSize, w);
    }
    __asm__ volatile("dsb sy" ::: "memory");
    WriteSmem32(LinkDesc + 4, (h + bytes) % LinkTxSize);
    IpccSend(IPCC_LPASS, SIG_GLINK);
    if (G.sent++ < 60)
        LogPrint("[%6lu ms] glink: TX cmd %lu p1 %lu p2 %lu (%lu bytes)\n", ElapsedMs(), cmd, p1, p2, bytes);
    return TRUE;
}

static bool QrEmit(void *p, uint16_t c, uint16_t id, uint32_t arg, const void *body, unsigned len)
{
    UNREFERENCED_PARAMETER(p);
    /* Keep room for a maximum APR transfer (1000-byte payload) and
       its control/credit frames. Retry QRTR work on the next RX-pump tick. */
    ULONG h = ReadSmem32(LinkDesc + 4), t = ReadSmem32(LinkDesc);
    if (!RingOk(LinkTxSize, h, t) || LinkTxSize - RingUsed(LinkTxSize, h, t) < 1152 + ((8 + len + 7) & ~7u))
        return false;
    return GlEmit(c, id, arg, body, len) != FALSE;
}

static ULONG QrObservedTick;

static VOID QrObserve(VOID)
{
    ULONG now = ElapsedMs();
    if ((LONG)(now - QrObservedTick) < 0)
        return;
    QrObservedTick = now + 1000;
    if (G.broken && Qr.up)
        aq_close(&Qr);
    QrPublish(FALSE);
}

static BOOLEAN GlOffer(VOID)
{
    ULONG body[2 * GL_RXN];
    for (ULONG i = 0; i < GL_RXN; i++) {
        body[2 * i] = GL_RXSZ;
        body[2 * i + 1] = i + 1;
    }
    return GlEmit(5, GL_LCID, GL_RXN, body, sizeof(body));
}

static BOOLEAN GlSend(const VOID *data, ULONG n) /* one APR packet into a free ADSP intent; FALSE: try again later */
{
    if (!G.up || n > 1000)
        return FALSE;
    for (ULONG i = 0; i < 32; i++) {
        if (!G.peer[i].present || G.peer[i].used || G.peer[i].size < n)
            continue;
        UCHAR body[8 + 1000];
        ULONG left = 0;
        RtlCopyMemory(body, &n, 4);
        RtlCopyMemory(body + 4, &left, 4);
        RtlCopyMemory(body + 8, data, n);
        if (!GlEmit(9, GL_LCID, G.peer[i].id, body, 8 + n))
            return FALSE;
        G.peer[i].used = TRUE;
        return TRUE;
    }
    if (!G.reqPending) {
        G.reqPending = TRUE;
        GlEmit(7, GL_LCID, n, NULL, 0);
    }
    return FALSE;
}

static VOID AprRx(const UCHAR *p, ULONG n);

static VOID GlFrame(const UCHAR *b, ULONG n)
{
    ULONG c = b[0] | b[1] << 8, p1 = b[2] | b[3] << 8, p2;
    RtlCopyMemory(&p2, b + 4, 4);
    if (G.received++ < 60 && c != 9 && c != 12)
        LogPrint("[%6lu ms] glink: RX cmd %lu p1 %lu p2 %lu (%lu bytes)\n", ElapsedMs(), c, p1, p2, n);
    /* A remote id already owned by APR cannot also name IPCRTR. */
    if (c == 2 && G.theirOpen && p1 == G.rcid && (p2 & 0xffff) == 7 && n >= 15 && !memcmp(b + 8, "IPCRTR", 7)) {
        ++Qr.invalid;
        return;
    }
    if (aq_frame(&Qr, b, n, ElapsedMs()))
        return;
    if (SatFrame(b, n))
        return;
    /* Other logical channels can close or send a late completion while APR
       is still active. They never own APR receive buffers. */
    if ((c == 9 || c == 12) && (!G.theirOpen || p1 != G.rcid))
        return;
    switch (c) {
    case 0: /* VERSION */
        if (!p1 || ++G.rounds > 8) {
            G.broken = TRUE;
            return;
        }
        if (p1 == 1)
            G.features &= p2;
        GlEmit(1, 1, G.features, NULL, 0);
        break;
    case 1: /* VERSION_ACK */
        if (!p1 || ++G.rounds > 8) {
            G.broken = TRUE;
            return;
        }
        if (p1 == 1 && p2 == G.features) {
            if (!G.agreed)
                LogPrint("[%6lu ms] glink: negotiated, features %#lx\n", ElapsedMs(), G.features);
            G.agreed = TRUE;
        } else {
            if (p1 == 1)
                G.features &= p2;
            GlEmit(0, 1, G.features, NULL, 0);
        }
        break;
    case 2: { /* OPEN: p1 remote channel id, p2 name length with the NUL */
        CHAR name[40] = {0};
        for (ULONG i = 0; i < p2 && i < sizeof(name) - 1 && 8 + i < n; i++)
            name[i] = (CHAR)b[8 + i];
        BOOLEAN same = (p2 & 0xffff) == sizeof(ApName);
        for (ULONG i = 0; same && i < sizeof(ApName); i++)
            same = name[i] == ApName[i];
        if (same) {
            G.rcid = p1;
            G.theirOpen = TRUE;
            LogPrint("[%6lu ms] glink: ADSP opens \"%s\" as channel %lu\n", ElapsedMs(), name, p1);
            if (GlEmit(4, p1, 0, NULL, 0))
                G.ackSent = TRUE;
        } else if (G.others++ < 16)
            LogPrint("[%6lu ms] glink: ADSP opens \"%s\" (channel %lu), left unanswered\n", ElapsedMs(), name, p1);
        break;
    }
    case 4: /* OPEN_ACK of ours */
        if (p1 == GL_LCID) {
            G.openAcked = TRUE;
            LogPrint("[%6lu ms] glink: our OPEN acknowledged\n", ElapsedMs());
        }
        break;
    case 3: /* CLOSE */
        if (p1 == G.rcid && G.rcid) {
            LogPrint("[%6lu ms] glink: ADSP closes the channel\n", ElapsedMs());
            GlEmit(11, p1, 0, NULL, 0);
            G.up = FALSE;
            G.theirOpen = FALSE;
        }
        break;
    case 5: /* INTENT: their receive buffers */
        if (p1 != G.rcid)
            break;
        G.reqPending = FALSE;
        for (ULONG j = 0; j < p2 && 16 + 8 * j <= n; j++) {
            ULONG size, id;
            RtlCopyMemory(&size, b + 8 + 8 * j, 4);
            RtlCopyMemory(&id, b + 12 + 8 * j, 4);
            LONG found = -1, empty = -1;
            for (ULONG k = 0; k < 32; k++) {
                if (G.peer[k].present && G.peer[k].id == id)
                    found = (LONG)k;
                if (!G.peer[k].present && empty < 0)
                    empty = (LONG)k;
            }
            if (found < 0)
                found = empty;
            if (found >= 0) {
                G.peer[found].id = id;
                G.peer[found].size = size;
                G.peer[found].present = TRUE;
                G.peer[found].used = FALSE;
            }
        }
        break;
    case 6:
    case 14: /* RX_DONE (14: with reuse) for our TX_DATA */
        if (p1 != G.rcid)
            break;
        for (ULONG k = 0; k < 32; k++)
            if (G.peer[k].present && G.peer[k].id == p2) {
                G.peer[k].used = FALSE;
                G.peer[k].present = c == 14;
            }
        break;
    case 7: /* RX_INTENT_REQ. APR has a fixed pool of eight receive buffers. */
        if (p1 == G.rcid) {
            LogPrint("[%6lu ms] glink: ADSP asks for a %lu-byte intent, denied\n", ElapsedMs(), p2);
            GlEmit(8, GL_LCID, 0, NULL, 0);
        }
        break;
    case 8: /* RX_INTENT_REQ_ACK */
        if (p1 == G.rcid && !p2) {
            LogPrint("[%6lu ms] glink: ADSP denies our intent request\n", ElapsedMs());
            G.reqPending = FALSE;
        }
        break;
    case 9:
    case 12: { /* TX_DATA (12: continuation) into our intent p2 */
        if (n < 16) {
            LogPrint("glink: short data header\n");
            G.broken = TRUE;
            return;
        }
        ULONG chunk, left;
        RtlCopyMemory(&chunk, b + 8, 4);
        RtlCopyMemory(&left, b + 12, 4);
        if (p1 != G.rcid || !p2 || p2 > GL_RXN) {
            LogPrint("glink: data on channel %lu intent %lu\n", p1, p2);
            G.broken = TRUE;
            return;
        }
        ULONG k = p2 - 1;
        if (chunk > n - 16 || chunk > GL_RXSZ - G.rx[k].fill || left > GL_RXSZ - G.rx[k].fill - chunk ||
            (c == 9 && G.rx[k].fill) || (c == 12 && (!G.rx[k].fill || G.rx[k].left != chunk + left))) {
            LogPrint("glink: invalid fragment (chunk %lu left %lu frame %lu)\n", chunk, left, n);
            G.broken = TRUE;
            return;
        }
        RtlCopyMemory(RxBuf[k] + G.rx[k].fill, b + 16, chunk);
        G.rx[k].fill += chunk;
        G.rx[k].left = left;
        if (left)
            break;
        AprRx(RxBuf[k], G.rx[k].fill);
        G.rx[k].fill = 0;
        GlEmit(G.features & 1 ? 14 : 6, GL_LCID, p2, NULL, 0);
        if (!(G.features & 1)) {
            ULONG one[2] = {GL_RXSZ, p2};
            GlEmit(5, GL_LCID, 1, one, sizeof(one));
        }
        break;
    }
    case 13: /* READ_NOTIF */
        IpccSend(IPCC_LPASS, SIG_GLINK);
        break;
    default:
        break; /* 11 CLOSE_ACK, 15 SIGNALS */
    }
    if (G.agreed && !G.openSent) {
        if (GlEmit(2, GL_LCID, sizeof(ApName), ApName, sizeof(ApName)))
            G.openSent = TRUE;
    }
    if (!G.up && G.theirOpen && G.ackSent && G.openAcked) {
        if (GlOffer()) {
            G.up = TRUE;
            LogPrint("[%6lu ms] glink: \"%s\" open (ours %u, theirs %lu), intents offered\n", ElapsedMs(), ApName,
                     GL_LCID, G.rcid);
        }
    }
}

static LONG GlFrameLength(ULONG tail, ULONG avail)
{
    UCHAR h[16];
    if (avail < 8)
        return 0;
    for (ULONG i = 0; i < 16 && i < avail; i++) {
        ULONG at = LinkRx + (tail + i) % LinkRxSize;
        h[i] = (UCHAR)(ReadSmem32(at & ~3u) >> ((at & 3) * 8));
    }
    ULONG c = h[0] | h[1] << 8, p2, n = 8;
    RtlCopyMemory(&p2, h + 4, 4);
    if (c == 2) {
        p2 &= 0xffff;
        if (!p2 || p2 > 32)
            return -1;
        n += p2;
    } else if (c == 5) {
        if (p2 > 64)
            return -1;
        n += p2 * 8;
    } else if (c == 9 || c == 12) {
        if (avail < 16)
            return 0;
        ULONG chunk;
        RtlCopyMemory(&chunk, h + 8, 4);
        if (chunk > GL_RXSZ)
            return -1;
        n = 16 + chunk;
    }
    n = (n + 7) & ~7u;
    if (n > LinkRxSize - 16 || n > sizeof(Frame))
        return -1;
    return avail < n ? 0 : (LONG)n;
}

VOID GlPump(VOID)
{
    aq_tick(&Qr, G.agreed != FALSE, (G.features & 1) != 0, ElapsedMs());
    SatTick();
    for (ULONG k = 0; k < 64 && !G.broken; k++) {
        ULONG rt = ReadSmem32(LinkDesc + 8), rh = ReadSmem32(LinkDesc + 12);
        if (!RingOk(LinkRxSize, rh, rt)) {
            LogPrint("glink: RX ring indices broken (h %lu t %lu)\n", rh, rt);
            G.broken = TRUE;
            return;
        }
        ULONG avail = RingUsed(LinkRxSize, rh, rt);
        LONG n = GlFrameLength(rt, avail);
        if (n < 0) {
            LogPrint("glink: bad frame at %lu\n", rt);
            G.broken = TRUE;
            return;
        }
        if (!n)
            return;
        for (LONG i = 0; i < n; i++) {
            ULONG at = LinkRx + (rt + (ULONG)i) % LinkRxSize;
            Frame[i] = (UCHAR)(ReadSmem32(at & ~3u) >> ((at & 3) * 8));
        }
        WriteSmem32(LinkDesc + 8, (rt + (ULONG)n) % LinkRxSize);
        __asm__ volatile("dsb sy" ::: "memory");
        GlFrame(Frame, (ULONG)n);
        if (!G.broken) {
            aq_tick(&Qr, G.agreed != FALSE, (G.features & 1) != 0, ElapsedMs());
            SatTick();
        }
    }
}

static BOOLEAN LinkMake(USHORT id, ULONG bytes)
{
    ULONG b = 0;
    if (ItemAny(id, &b))
        return b == bytes;
    BOOLEAN ok = ItemMake(id, bytes);
    LogPrint("[%6lu ms] glink: item %u (%lu bytes) %s\n", ElapsedMs(), id, bytes, ok ? "made" : "NOT made");
    return ok;
}

/* ---- APR ---- */
#define APR_DOMAIN_APPS                  5
#define APR_DOMAIN_ADSP                  4
#define APR_SVC_CORE                     3
#define AVCS_CMD_ADSP_EVENT_GET_STATE    0x0001290Cu
#define AVCS_CMDRSP_ADSP_EVENT_GET_STATE 0x0001290Du
#define AVCS_CMD_GET_FWK_VERSION         0x0001292Cu
#define AVCS_CMDRSP_GET_FWK_VERSION      0x0001292Du
#define ASM_DATA_EVENT_WRITE_DONE_V2     0x00010D99u
#define ASM_DATA_EVENT_READ_DONE_V2      0x00010D9Au
#define APR_BASIC_RSP_RESULT             0x000110E8u
static ULONG AprToken = 1, AprAnswers, FwkGot;
static ULONG LastOp, LastStatus, LastToken, Answered;
static USHORT LastPort; /* the port an answer came from: a voice session's handle */
static ULONG AprTxLogged;

BOOLEAN AprSend(UCHAR svc, USHORT port, ULONG token, ULONG opcode, const VOID *payload, ULONG plen)
{
    UCHAR p[32 + 256];
    if (plen > 256)
        return FALSE;
    USHORT field = (USHORT)(2u << 8 | (32u / 4) << 4), size = (USHORT)(32 + plen); /* SEQ_CMD, 8-word header, v0 */
    RtlZeroMemory(p, sizeof(p));
    RtlCopyMemory(p, &field, 2);
    RtlCopyMemory(p + 2, &size, 2);
    p[4] = svc;
    p[5] = APR_DOMAIN_APPS;
    RtlCopyMemory(p + 6, &port, 2); /* src svc / domain / port */
    p[8] = svc;
    p[9] = APR_DOMAIN_ADSP;
    RtlCopyMemory(p + 10, &port, 2); /* dest svc / domain / port */
    RtlCopyMemory(p + 12, &token, 4);
    RtlCopyMemory(p + 16, &opcode, 4);
    if (plen)
        RtlCopyMemory(p + 32, payload, plen);
    BOOLEAN ok = GlSend(p, 32 + plen);
    if (!ok || !(token & 0x80000000u) || AprTxLogged < 8)
        LogPrint("[%6lu ms] apr: TX svc %u port %#x opcode %#lx token %#lx %s\n", ElapsedMs(), svc, port, opcode, token,
                 ok ? "sent" : "NOT sent (no intent)");
    if (token & 0x80000000u)
        AprTxLogged++;
    return ok;
}

static BOOLEAN AprCmd(UCHAR svc, ULONG opcode, const VOID *payload, ULONG plen)
{
    return AprSend(svc, 0, AprToken++, opcode, payload, plen);
}

ULONG LastWords[4];
volatile ULONG MicReady, MicReadsDone, MicReadErrors, MicSizes[8];
volatile ULONG Returned, WriteDone, WriteErr, Underflows;

static VOID AprRx(const UCHAR *p, ULONG n)
{
    if (n < 32) {
        LogPrint("[%6lu ms] apr: RX %lu bytes, too short\n", ElapsedMs(), n);
        return;
    }
    USHORT field, size;
    ULONG token, opcode;
    RtlCopyMemory(&field, p, 2);
    RtlCopyMemory(&size, p + 2, 2);
    ULONG hl = ((field >> 4) & 0xf) * 4;
    if (hl < 20 || hl > size || size > n) {
        LogPrint("[%6lu ms] apr: invalid header %lu, packet %u, received %lu\n", ElapsedMs(), hl, size, n);
        return;
    }
    RtlCopyMemory(&token, p + 12, 4);
    RtlCopyMemory(&opcode, p + 16, 4);
    ULONG pl = size - hl;
    const ULONG *w = (const ULONG *)(p + hl);
    /* Reject partial replies before returning a period or satisfying AprCallEx. */
    if ((opcode == APR_BASIC_RSP_RESULT && pl < 8) || (opcode == ASM_DATA_EVENT_WRITE_DONE_V2 && pl < 16) ||
        (opcode == ASM_DATA_EVENT_READ_DONE_V2 && pl < 24) || (opcode == ADM_CMDRSP_DEVICE_OPEN_V5 && pl < 8) ||
        ((opcode == ASM_CMDRSP_SHARED_MEM_MAP_REGIONS || opcode == AFE_CMD_RSP_REMOTE_LPASS_CORE_HW_VOTE_REQUEST ||
          opcode == AVCS_CMDRSP_ADSP_EVENT_GET_STATE) &&
         pl < 4) ||
        (opcode == AVCS_CMDRSP_GET_FWK_VERSION && (pl < 20 || w[4] > (pl - 20) / 12))) {
        LogPrint("[%6lu ms] apr: short payload for %#lx (%lu bytes)\n", ElapsedMs(), opcode, pl);
        return;
    }
    if (opcode == ASM_DATA_EVENT_WRITE_DONE_V2 && (token & 0x80000000u)) {
        if (w[3]) {
            if (WriteErr++ < 4)
                LogPrint("[%6lu ms] asm: write %lu done with status %#lx\n", ElapsedMs(), token & 31, w[3]);
        }
        WriteDone++;
        Returned |= 1u << (token & 31);
        return;
    }
    if (opcode == APR_BASIC_RSP_RESULT && (token & 0x80000000u)) { /* a write refused as a command */
        if (WriteErr++ < 4)
            LogPrint("[%6lu ms] asm: write %lu refused, status %#lx\n", ElapsedMs(), token & 31, w[1]);
        WriteDone++;
        Returned |= 1u << (token & 31);
        return;
    }
    if (opcode == 0x00010C17u) {
        if (Underflows++ < 4)
            LogPrint("[%6lu ms] asm: underflow\n", ElapsedMs());
        return;
    } /* ASM_SESSION_EVENT_RX_UNDERFLOW */
    if ((token & 0xC0000000u) == 0x40000000u && (token & 0xffff) < 8 &&
        (opcode == ASM_DATA_EVENT_READ_DONE_V2 || opcode == APR_BASIC_RSP_RESULT)) {
        ULONG k = token & 7; /* ASM_DATA_EVENT_READ_DONE_V2 (or a read refused): the microphone's period k */
        if (opcode == APR_BASIC_RSP_RESULT || w[0]) {
            if (MicReadErrors++ < 4)
                LogPrint("[%6lu ms] mic: read %lu: opcode %#lx status %#lx\n", ElapsedMs(), k, opcode,
                         w[opcode == APR_BASIC_RSP_RESULT]);
            MicSizes[k] = 0;
        } else
            MicSizes[k] = w[4];
        MicReadsDone++;
        InterlockedOr((volatile LONG *)&MicReady, (LONG)(1u << k));
        return;
    }
    if (AprAnswers++ < 40) {
        LogPrint("[%6lu ms] apr: RX type %lu src %u/%u port %u dest %u/%u port %u token %lu opcode %#lx payload %lu:",
                 ElapsedMs(), (field >> 8) & 3, p[5], p[4], p[6] | p[7] << 8, p[9], p[8], p[10] | p[11] << 8, token,
                 opcode, pl);
        for (ULONG i = 0; i < pl / 4 && i < 12 && hl + 4 * i + 4 <= n; i++)
            LogPrint(" %08lx", w[i]);
        LogPrint("\n");
    }
    SaveValue(L"AprResponses", AprAnswers);
    for (ULONG i = 0; i < 4; i++)
        LastWords[i] = i * 4 + 4 <= pl ? w[i] : 0;
    LastPort = (USHORT)(p[6] | p[7] << 8);
    LastToken = token;
    LastOp = opcode == APR_BASIC_RSP_RESULT ? w[0] : opcode;
    LastStatus = opcode == APR_BASIC_RSP_RESULT ? w[1] : 0;
    Answered = 1;
    if (Stage < 25)
        SetStage(25);
    if (opcode == AVCS_CMDRSP_ADSP_EVENT_GET_STATE) {
        AdspReady = w[0];
        SaveValue(L"AprState", w[0]);
    } else if (opcode == AVCS_CMDRSP_GET_FWK_VERSION) {
        FwkGot = 1;
        SaveValue(L"FwkMajor", w[0]);
        SaveValue(L"FwkMinor", w[1]);
        SaveValue(L"FwkServices", w[4]);
        LogPrint("apr: framework build %lu.%lu branch %lu.%lu, %lu services\n", w[0], w[1], w[2], w[3], w[4]);
        for (ULONG i = 0; i < w[4] && i < 40 && 20 + 12 * i + 12 <= pl; i++)
            LogPrint("  service %#lx api version %#lx branch %#lx\n", w[5 + 3 * i], w[6 + 3 * i], w[7 + 3 * i]);
    } else if (opcode == APR_BASIC_RSP_RESULT)
        LogPrint("apr: result for %#lx: status %#lx\n", w[0], w[1]);
}

VOID AprLink(VOID)
{
    ULONG b = 0;
    RtlZeroMemory(&G, sizeof(G));
    G.features = 1;
    AdspReady = ~0u;
    aq_init(&Qr, QrEmit, NULL);
    SatInit();
    SaveValue(L"QrtrCloseGeneration", 0); /* Clear the service value on each link start. */
    QrPublish(TRUE);
    if (!LinkMake(478, 32) || !LinkMake(479, 16384)) {
        SetFailed(20);
        return;
    }
    LinkDesc = ItemAny(478, &b);
    LinkTx = ItemAny(479, &LinkTxSize);
    if (!LinkDesc || !LinkTx || LinkTxSize != 16384 || ReadSmem32(LinkDesc) || ReadSmem32(LinkDesc + 4) ||
        ReadSmem32(LinkDesc + 8)) {
        LogPrint("glink: descriptor %#lx tx %#lx/%lu\n", LinkDesc, LinkTx, LinkTxSize);
        SetFailed(20);
        return;
    }
    SetStage(20);
    GlEmit(0, 1, G.features, NULL, 0); /* VERSION 1 */
    for (ULONG until = ElapsedMs() + 5000; ElapsedMs() < until && !LinkRx && !Stop;) {
        Smp2pListen();
        ULONG n = 0, at = ItemAny(480, &n);
        if (at) {
            LinkRx = at;
            LinkRxSize = n;
        } else
            Sleep(2000);
    }
    if (!LinkRx || !RingOk(LinkRxSize, 0, 0)) {
        LogPrint("glink: no RX FIFO from the ADSP (%#lx, %lu bytes)\n", LinkRx, LinkRxSize);
        SetFailed(21);
        return;
    }
    LogPrint("glink: descriptor %#lx TX %#lx/%lu RX %#lx/%lu\n", LinkDesc, LinkTx, LinkTxSize, LinkRx, LinkRxSize);
    SetStage(21);

    ULONG nextApr = 0, tries = 0, done = 0, beat = 0;
    BOOLEAN said22 = FALSE, said23 = FALSE;
    for (ULONG until = ElapsedMs() + 20000; ElapsedMs() < until && !Stop && !G.broken;) {
        GlPump();
        QrObserve();
        Smp2pListen();
        if (Theirs && EntryValue(Theirs, "slave-kernel") != ~0u && (EntryValue(Theirs, "slave-kernel") & 1)) {
            LogPrint("[%6lu ms] ADSP FATAL during GLINK\n", ElapsedMs());
            CrashReason();
            SetFailed(0x2f);
            break;
        }
        if (ElapsedMs() >= beat) {
            LogPrint("[%6lu ms] glink beat: desc %lu/%lu/%lu/%lu agreed %u open %u/%u/%u up %u sent %lu received %lu\n",
                     ElapsedMs(), ReadSmem32(LinkDesc), ReadSmem32(LinkDesc + 4), ReadSmem32(LinkDesc + 8),
                     ReadSmem32(LinkDesc + 12), G.agreed, G.openSent, G.openAcked, G.theirOpen, G.up, G.sent,
                     G.received);
            beat = ElapsedMs() + 1000;
        }
        if (G.agreed && !said22) {
            said22 = TRUE;
            SetStage(22);
        }
        if (G.up && !said23) {
            said23 = TRUE;
            SetStage(23);
        }
        if (G.up && ElapsedMs() >= nextApr) {
            if (AdspReady != 1) {
                if (tries < 40 && AprCmd(APR_SVC_CORE, AVCS_CMD_ADSP_EVENT_GET_STATE, NULL, 0)) {
                    tries++;
                    if (Stage < 24)
                        SetStage(24);
                }
                nextApr = ElapsedMs() + 300;
            } else if (!FwkGot && !done) {
                if (Stage < 26)
                    SetStage(26);
                if (AprCmd(APR_SVC_CORE, AVCS_CMD_GET_FWK_VERSION, NULL, 0))
                    done = ElapsedMs();
                nextApr = ElapsedMs() + 300;
            }
        }
        if (FwkGot) {
            if (Stage < 27)
                SetStage(27);
            break;
        }
        if (done && ElapsedMs() > done + 3000)
            break;
        Sleep(1000);
    }
    LogPrint(
        "glink: agreed %u open %u/%u/%u up %u broken %u sent %lu received %lu; apr answers %lu ready %#lx fwk %lu\n",
        G.agreed, G.openSent, G.openAcked, G.theirOpen, G.up, G.broken, G.sent, G.received, AprAnswers, AdspReady,
        FwkGot);
    if (!G.up && !Err)
        SetFailed(0x23);
    else if (AdspReady != 1 && !Err)
        SetFailed(0x26);
    LogFlush();
}

BOOLEAN GlReuse(VOID) { return (G.features & 1) != 0; }

BOOLEAN GlAgreed(VOID) { return G.agreed; }

BOOLEAN GlinkIsUp(VOID) { return G.up; }

BOOLEAN GlBroken(VOID) { return G.broken; }

ULONG AprBegin(VOID)
{
    Answered = 0;
    return AprToken++;
}

BOOLEAN AprAnswered(ULONG token, ULONG opcode, ULONG *status, USHORT *port)
{
    if (!Answered || LastToken != token || LastOp != opcode)
        return FALSE;
    *status = LastStatus;
    *port = LastPort;
    return TRUE;
}

/* One command and its answer. With want 0: the basic result, TRUE for status 0.
   With want set: TRUE only when opcode `want' answers (words in LastWords). */
BOOLEAN AprCallEx(UCHAR svc, USHORT port, ULONG opcode, const VOID *payload, ULONG plen, ULONG want, ULONG *status)
{
    ULONG token = AprToken++;
    Answered = 0;
    for (ULONG until = ElapsedMs() + 1000;
         !AprSend(svc, port, token, opcode, payload, plen);) { /* wait for an intent */
        if (ElapsedMs() > until || G.broken) {
            *status = ~0u;
            return FALSE;
        }
        GlPump();
        Sleep(2000);
    }
    for (ULONG until = ElapsedMs() + 1500; ElapsedMs() < until && !G.broken;) {
        GlPump();
        if (Answered && LastToken == token && (LastOp == opcode || (want && LastOp == want))) {
            if (want && LastOp == want) {
                *status = 0;
                return TRUE;
            }
            *status = LastStatus;
            if (LastStatus)
                LogPrint("[%6lu ms] apr: %#lx refused, status %#lx\n", ElapsedMs(), opcode, LastStatus);
            return LastStatus == 0 && !want;
        }
        Sleep(1000);
    }
    LogPrint("[%6lu ms] apr: no answer to %#lx\n", ElapsedMs(), opcode);
    *status = ~0u;
    return FALSE;
}

BOOLEAN AprCall(UCHAR svc, ULONG opcode, const VOID *payload, ULONG plen, ULONG *status)
{
    return AprCallEx(svc, 0, opcode, payload, plen, 0, status);
}

VOID Serve(VOID)
{
    /* Only WaveRT callbacks request audio. */
    LogPrint("[%6lu ms] serve: ready for playback and capture\n", ElapsedMs());
    RingAttach();
    LogFlush();
    ULONG beat = 0, nextPoll = 0, nap = 100000;
    while (!Stop && !G.broken) {
        nap = RingStep();
        {
            ULONG mn = MicStep();
            if (mn < nap)
                nap = mn;
        }
        if (nap < 100000 && ElapsedMs() < nextPoll) {
            Sleep(nap);
            continue;
        } /* Poll link health every 100 ms while streaming. */
        nextPoll = ElapsedMs() + 100;
        GlPump();
        Smp2pListen();
        QrObserve();
        if (Theirs && EntryValue(Theirs, "slave-kernel") != ~0u && (EntryValue(Theirs, "slave-kernel") & 1)) {
            LogPrint("[%6lu ms] ADSP FATAL while serving\n", ElapsedMs());
            CrashReason();
            SetFailed(0x3f);
            break;
        }
        VoiceStep();
        if (ElapsedMs() >= beat) {
            SaveValue(L"ServeMs", ElapsedMs());
            beat = ElapsedMs() + 10000;
        }
        Sleep(nap);
    }
    VoiceEnd();
    RingStop();
    MicCapStop();
    RingDetach();
    AmpStop();
    StreamOff();
    AfeOff();
    LogPrint("[%6lu ms] serve: ended (stop %ld broken %u)\n", ElapsedMs(), Stop, G.broken);
    LogFlush();
}
