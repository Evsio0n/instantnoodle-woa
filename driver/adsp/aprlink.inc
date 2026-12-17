/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (hk_adsp.c, hk_sound.c). Modified 2026-12-02 to 2026-12-11; see NOTICE.md and LICENSE-APSL-2.0.txt. */
/* op8adsp Mode 2: GLINK over SMEM on the "lpass" edge and one channel, "apr_audio_svc" (Linux qcom_glink_native.c
   commands; OnePlus techpack/audio ipc/apr.c + dsp/q6core.c for the APR side).
     items in the APSS<->ADSP partition: 478 descriptor (we make, 32 B), 479 our TX FIFO (we make, 16 KiB),
     480 the ADSP's TX FIFO = our RX (the ADSP makes it); IPCC client 3 signal 0 rings both ways.
     GLINK: VERSION 1 / features 1 (intent reuse) -> OPEN "apr_audio_svc" as local channel 1 (and OPEN_ACK the ADSP's
     OPEN of the same name) -> offer 8 receive intents of 8 KiB -> TX_DATA into the ADSP's intents.
     APR: 32-byte header, src APPS (5) / dest ADSP (4), service CORE (3); AVCS_CMD_ADSP_EVENT_GET_STATE (0x1290C)
     every 300 ms until the answer (0x1290D) says 1, then AVCS_CMD_GET_FWK_VERSION (0x1292C -> 0x1292D).
   Stage values: 20 GLINK items, 21 ADSP's RX FIFO seen, 22 negotiated, 23 channel open, 24 first APR sent,
   25 first APR answer, 26 ADSP ready (GET_STATE 1), 27 framework version. */

#define GL_LCID   1u
#define GL_RXN    8u
#define GL_RXSZ   0x2000u
static const CHAR ApName[] = "apr_audio_svc";

static ULONG LinkDesc, LinkTx, LinkTxSize, LinkRx, LinkRxSize;
static struct {
    ULONG features, rounds, rcid, sent, received, others;
    BOOLEAN agreed, openSent, openAcked, theirOpen, ackSent, up, broken, reqPending;
    struct { ULONG id, size; BOOLEAN present, used; } peer[32];
    struct { ULONG fill, left; } rx[GL_RXN];
} G;
static UCHAR RxBuf[GL_RXN][GL_RXSZ];
static UCHAR Frame[GL_RXSZ + 64];

static ULONG ItemAny(USHORT want, ULONG *bytes)   /* uncached or cached entry of the APSS<->ADSP partition */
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
static ULONG RingUsed(ULONG size, ULONG h, ULONG t) { return h >= t ? h - t : size - t + h; }
static BOOLEAN RingOk(ULONG size, ULONG h, ULONG t) { return size >= 1024 && size <= 65536 && !(size & 7) && h < size && t < size && !((h | t) & 7); }

static BOOLEAN GlEmit(ULONG cmd, ULONG p1, ULONG p2, const VOID *body, ULONG n)
{
    UCHAR b[8 + 16 + 1024];
    ULONG bytes = (8 + n + 7) & ~7u;
    if (G.broken || n > sizeof(b) - 8) return FALSE;
    RtlZeroMemory(b, bytes);
    b[0] = (UCHAR)cmd; b[1] = (UCHAR)(cmd >> 8); b[2] = (UCHAR)p1; b[3] = (UCHAR)(p1 >> 8);
    RtlCopyMemory(b + 4, &p2, 4);
    if (n) RtlCopyMemory(b + 8, body, n);
    ULONG h = S32(LinkDesc + 4), t = S32(LinkDesc);
    if (!RingOk(LinkTxSize, h, t)) { Say("glink: TX ring indices broken (h %lu t %lu)\n", h, t); G.broken = TRUE; return FALSE; }
    ULONG room = LinkTxSize - RingUsed(LinkTxSize, h, t);
    if (room < bytes + 16) { Say("glink: TX ring full\n"); return FALSE; }
    for (ULONG i = 0; i < bytes; i += 4) {
        ULONG w = (ULONG)b[i] | (ULONG)b[i + 1] << 8 | (ULONG)b[i + 2] << 16 | (ULONG)b[i + 3] << 24;
        SW(LinkTx + (h + i) % LinkTxSize, w);
    }
    __asm__ volatile("dsb sy" ::: "memory");
    SW(LinkDesc + 4, (h + bytes) % LinkTxSize);
    IpccSend(IPCC_LPASS, SIG_GLINK);
    if (G.sent++ < 60) Say("[%6lu ms] glink: TX cmd %lu p1 %lu p2 %lu (%lu bytes)\n", Ms(), cmd, p1, p2, bytes);
    return TRUE;
}
#include "qrtr/windows.inc"

static BOOLEAN GlOffer(VOID)
{
    ULONG body[2 * GL_RXN];
    for (ULONG i = 0; i < GL_RXN; i++) { body[2 * i] = GL_RXSZ; body[2 * i + 1] = i + 1; }
    return GlEmit(5, GL_LCID, GL_RXN, body, sizeof(body));
}
static BOOLEAN GlSend(const VOID *data, ULONG n)   /* one APR packet into a free ADSP intent; FALSE: try again later */
{
    if (!G.up || n > 1000) return FALSE;
    for (ULONG i = 0; i < 32; i++) {
        if (!G.peer[i].present || G.peer[i].used || G.peer[i].size < n) continue;
        UCHAR body[8 + 1000];
        ULONG left = 0;
        RtlCopyMemory(body, &n, 4); RtlCopyMemory(body + 4, &left, 4); RtlCopyMemory(body + 8, data, n);
        if (!GlEmit(9, GL_LCID, G.peer[i].id, body, 8 + n)) return FALSE;
        G.peer[i].used = TRUE;
        return TRUE;
    }
    if (!G.reqPending) { G.reqPending = TRUE; GlEmit(7, GL_LCID, n, NULL, 0); }
    return FALSE;
}

static VOID AprRx(const UCHAR *p, ULONG n);
static VOID GlFrame(const UCHAR *b, ULONG n)
{
    ULONG c = b[0] | b[1] << 8, p1 = b[2] | b[3] << 8, p2; RtlCopyMemory(&p2, b + 4, 4);
    if (G.received++ < 60 && c != 9 && c != 12) Say("[%6lu ms] glink: RX cmd %lu p1 %lu p2 %lu (%lu bytes)\n", Ms(), c, p1, p2, n);
    /* A remote id already owned by APR cannot also name IPCRTR. */
    if (c==2 && G.theirOpen && p1==G.rcid && (p2&0xffff)==7 && n>=15 &&
        !memcmp(b+8,"IPCRTR",7)) { ++Qr.invalid; return; }
    if (aq_frame(&Qr,b,n,Ms())) return;
    /* Other logical channels can close or send a late completion while APR
       is still active. They never own APR receive buffers. */
    if ((c==9 || c==12) && (!G.theirOpen || p1!=G.rcid)) return;
    switch (c) {
    case 0:   /* VERSION */
        if (!p1 || ++G.rounds > 8) { G.broken = TRUE; return; }
        if (p1 == 1) G.features &= p2;
        GlEmit(1, 1, G.features, NULL, 0);
        break;
    case 1:   /* VERSION_ACK */
        if (!p1 || ++G.rounds > 8) { G.broken = TRUE; return; }
        if (p1 == 1 && p2 == G.features) { if (!G.agreed) Say("[%6lu ms] glink: negotiated, features %#lx\n", Ms(), G.features); G.agreed = TRUE; }
        else { if (p1 == 1) G.features &= p2; GlEmit(0, 1, G.features, NULL, 0); }
        break;
    case 2: { /* OPEN: p1 remote channel id, p2 name length with the NUL */
        CHAR name[40] = {0};
        for (ULONG i = 0; i < p2 && i < sizeof(name) - 1 && 8 + i < n; i++) name[i] = (CHAR)b[8 + i];
        BOOLEAN same = (p2 & 0xffff) == sizeof(ApName);
        for (ULONG i = 0; same && i < sizeof(ApName); i++) same = name[i] == ApName[i];
        if (same) {
            G.rcid = p1; G.theirOpen = TRUE;
            Say("[%6lu ms] glink: ADSP opens \"%s\" as channel %lu\n", Ms(), name, p1);
            if (GlEmit(4, p1, 0, NULL, 0)) G.ackSent = TRUE;
        } else if (G.others++ < 16) Say("[%6lu ms] glink: ADSP opens \"%s\" (channel %lu), left unanswered\n", Ms(), name, p1);
        break; }
    case 4:   /* OPEN_ACK of ours */
        if (p1 == GL_LCID) { G.openAcked = TRUE; Say("[%6lu ms] glink: our OPEN acknowledged\n", Ms()); }
        break;
    case 3:   /* CLOSE */
        if (p1 == G.rcid && G.rcid) { Say("[%6lu ms] glink: ADSP closes the channel\n", Ms()); GlEmit(11, p1, 0, NULL, 0); G.up = FALSE; G.theirOpen = FALSE; }
        break;
    case 5:   /* INTENT: their receive buffers */
        if (p1 != G.rcid) break;
        G.reqPending = FALSE;
        for (ULONG j = 0; j < p2 && 16 + 8 * j <= n; j++) {
            ULONG size, id; RtlCopyMemory(&size, b + 8 + 8 * j, 4); RtlCopyMemory(&id, b + 12 + 8 * j, 4);
            LONG found = -1, empty = -1;
            for (ULONG k = 0; k < 32; k++) { if (G.peer[k].present && G.peer[k].id == id) found = (LONG)k; if (!G.peer[k].present && empty < 0) empty = (LONG)k; }
            if (found < 0) found = empty;
            if (found >= 0) { G.peer[found].id = id; G.peer[found].size = size; G.peer[found].present = TRUE; G.peer[found].used = FALSE; }
        }
        break;
    case 6: case 14:   /* RX_DONE (14: with reuse) for our TX_DATA */
        if (p1 != G.rcid) break;
        for (ULONG k = 0; k < 32; k++) if (G.peer[k].present && G.peer[k].id == p2) { G.peer[k].used = FALSE; G.peer[k].present = c == 14; }
        break;
    case 7:   /* RX_INTENT_REQ: all eight of ours are offered and recycled at once, so a request means a bigger size */
        if (p1 == G.rcid) { Say("[%6lu ms] glink: ADSP asks for a %lu-byte intent, denied\n", Ms(), p2); GlEmit(8, GL_LCID, 0, NULL, 0); }
        break;
    case 8:   /* RX_INTENT_REQ_ACK */
        if (p1 == G.rcid && !p2) { Say("[%6lu ms] glink: ADSP denies our intent request\n", Ms()); G.reqPending = FALSE; }
        break;
    case 9: case 12: { /* TX_DATA (12: continuation) into our intent p2 */
        ULONG chunk, left; RtlCopyMemory(&chunk, b + 8, 4); RtlCopyMemory(&left, b + 12, 4);
        if (p1 != G.rcid || !p2 || p2 > GL_RXN) { Say("glink: data on channel %lu intent %lu\n", p1, p2); G.broken = TRUE; return; }
        ULONG k = p2 - 1;
        if ((c == 9 && G.rx[k].fill) || (c == 12 && (!G.rx[k].fill || G.rx[k].left != chunk + left)) ||
            chunk > GL_RXSZ - G.rx[k].fill || left > GL_RXSZ - G.rx[k].fill - chunk || 16 + chunk > n) { G.broken = TRUE; return; }
        RtlCopyMemory(RxBuf[k] + G.rx[k].fill, b + 16, chunk); G.rx[k].fill += chunk; G.rx[k].left = left;
        if (left) break;
        AprRx(RxBuf[k], G.rx[k].fill);
        G.rx[k].fill = 0;
        GlEmit(G.features & 1 ? 14 : 6, GL_LCID, p2, NULL, 0);
        if (!(G.features & 1)) { ULONG one[2] = { GL_RXSZ, p2 }; GlEmit(5, GL_LCID, 1, one, sizeof(one)); }
        break; }
    case 13:  /* READ_NOTIF */
        IpccSend(IPCC_LPASS, SIG_GLINK);
        break;
    default: break;   /* 11 CLOSE_ACK, 15 SIGNALS */
    }
    if (G.agreed && !G.openSent) {
        if (GlEmit(2, GL_LCID, sizeof(ApName), ApName, sizeof(ApName))) G.openSent = TRUE;
    }
    if (!G.up && G.theirOpen && G.ackSent && G.openAcked) {
        if (GlOffer()) { G.up = TRUE; Say("[%6lu ms] glink: \"%s\" open (ours %u, theirs %lu), intents offered\n", Ms(), ApName, GL_LCID, G.rcid); }
    }
}
static LONG GlFrameLength(ULONG tail, ULONG avail)
{
    UCHAR h[16];
    if (avail < 8) return 0;
    for (ULONG i = 0; i < 16 && i < avail; i++) { ULONG at = LinkRx + (tail + i) % LinkRxSize; h[i] = (UCHAR)(S32(at & ~3u) >> ((at & 3) * 8)); }
    ULONG c = h[0] | h[1] << 8, p2, n = 8; RtlCopyMemory(&p2, h + 4, 4);
    if (c == 2) { p2 &= 0xffff; if (!p2 || p2 > 32) return -1; n += p2; }
    else if (c == 5) { if (p2 > 64) return -1; n += p2 * 8; }
    else if (c == 9 || c == 12) { if (avail < 16) return 0; ULONG chunk; RtlCopyMemory(&chunk, h + 8, 4); if (chunk > GL_RXSZ) return -1; n = 16 + chunk; }
    n = (n + 7) & ~7u;
    if (n > LinkRxSize - 16 || n > sizeof(Frame)) return -1;
    return avail < n ? 0 : (LONG)n;
}
static VOID GlPump(VOID)
{
    aq_tick(&Qr,G.agreed!=FALSE,(G.features&1)!=0,Ms());
    for (ULONG k = 0; k < 64 && !G.broken; k++) {
        ULONG rt = S32(LinkDesc + 8), rh = S32(LinkDesc + 12);
        if (!RingOk(LinkRxSize, rh, rt)) { Say("glink: RX ring indices broken (h %lu t %lu)\n", rh, rt); G.broken = TRUE; return; }
        ULONG avail = RingUsed(LinkRxSize, rh, rt);
        LONG n = GlFrameLength(rt, avail);
        if (n < 0) { Say("glink: bad frame at %lu\n", rt); G.broken = TRUE; return; }
        if (!n) return;
        for (LONG i = 0; i < n; i++) { ULONG at = LinkRx + (rt + (ULONG)i) % LinkRxSize; Frame[i] = (UCHAR)(S32(at & ~3u) >> ((at & 3) * 8)); }
        SW(LinkDesc + 8, (rt + (ULONG)n) % LinkRxSize);
        __asm__ volatile("dsb sy" ::: "memory");
        GlFrame(Frame, (ULONG)n);
        if (!G.broken) aq_tick(&Qr,G.agreed!=FALSE,(G.features&1)!=0,Ms());
    }
}
static VOID QrWatchTick(VOID) { if (Qr.emit && !G.broken) { GlPump(); QrObserve(); } }
static BOOLEAN LinkMake(USHORT id, ULONG bytes)
{
    ULONG b = 0;
    if (ItemAny(id, &b)) return b == bytes;
    BOOLEAN ok = ItemMake(id, bytes);
    Say("[%6lu ms] glink: item %u (%lu bytes) %s\n", Ms(), id, bytes, ok ? "made" : "NOT made");
    return ok;
}

/* ---- APR ---- */
#define APR_DOMAIN_APPS 5
#define APR_DOMAIN_ADSP 4
#define APR_SVC_CORE    3
#define AVCS_CMD_ADSP_EVENT_GET_STATE     0x0001290Cu
#define AVCS_CMDRSP_ADSP_EVENT_GET_STATE  0x0001290Du
#define AVCS_CMD_GET_FWK_VERSION          0x0001292Cu
#define AVCS_CMDRSP_GET_FWK_VERSION       0x0001292Du
#define APR_BASIC_RSP_RESULT              0x000110E8u
static ULONG AprToken = 1, AprAnswers, FwkGot;
static ULONG LastOp, LastStatus, LastToken, Answered;
static ULONG AprTxLogged;
static BOOLEAN AprSend(UCHAR svc, USHORT port, ULONG token, ULONG opcode, const VOID *payload, ULONG plen)
{
    UCHAR p[32 + 256];
    if (plen > 256) return FALSE;
    USHORT field = (USHORT)(2u << 8 | (32u / 4) << 4), size = (USHORT)(32 + plen);   /* SEQ_CMD, 8-word header, v0 */
    RtlZeroMemory(p, sizeof(p));
    RtlCopyMemory(p, &field, 2); RtlCopyMemory(p + 2, &size, 2);
    p[4] = svc; p[5] = APR_DOMAIN_APPS; RtlCopyMemory(p + 6, &port, 2);     /* src svc / domain / port */
    p[8] = svc; p[9] = APR_DOMAIN_ADSP; RtlCopyMemory(p + 10, &port, 2);    /* dest svc / domain / port */
    RtlCopyMemory(p + 12, &token, 4); RtlCopyMemory(p + 16, &opcode, 4);
    if (plen) RtlCopyMemory(p + 32, payload, plen);
    BOOLEAN ok = GlSend(p, 32 + plen);
    if (!ok || !(token & 0x80000000u) || AprTxLogged < 8)
        Say("[%6lu ms] apr: TX svc %u port %#x opcode %#lx token %#lx %s\n", Ms(), svc, port, opcode, token, ok ? "sent" : "NOT sent (no intent)");
    if (token & 0x80000000u) AprTxLogged++;
    return ok;
}
static BOOLEAN AprCmd(UCHAR svc, ULONG opcode, const VOID *payload, ULONG plen) { return AprSend(svc, 0, AprToken++, opcode, payload, plen); }
static ULONG LastWords[4], LastPl;
static volatile ULONG MicReady, MicReadsDone, MicReadErrors, MicSizes[8];
static volatile ULONG Returned, WriteDone, WriteErr, Underflows;
static VOID AprRx(const UCHAR *p, ULONG n)
{
    if (n < 32) { Say("[%6lu ms] apr: RX %lu bytes, too short\n", Ms(), n); return; }
    USHORT field, size; ULONG token, opcode;
    RtlCopyMemory(&field, p, 2); RtlCopyMemory(&size, p + 2, 2); RtlCopyMemory(&token, p + 12, 4); RtlCopyMemory(&opcode, p + 16, 4);
    ULONG hl = ((field >> 4) & 0xf) * 4, pl = size > hl ? size - hl : 0;
    const ULONG *w = (const ULONG *)(p + (hl <= n ? hl : 32));
    if (opcode == 0x00010D99u && (token & 0x80000000u)) {           /* ASM_DATA_EVENT_WRITE_DONE_V2 */
        if (pl >= 16 && w[3]) { if (WriteErr++ < 4) Say("[%6lu ms] asm: write %lu done with status %#lx\n", Ms(), token & 31, w[3]); }
        WriteDone++; Returned |= 1u << (token & 31);
        return;
    }
    if (opcode == APR_BASIC_RSP_RESULT && (token & 0x80000000u)) {   /* a write refused as a command */
        if (WriteErr++ < 4) Say("[%6lu ms] asm: write %lu refused, status %#lx\n", Ms(), token & 31, pl >= 8 ? w[1] : 0);
        WriteDone++; Returned |= 1u << (token & 31);
        return;
    }
    if (opcode == 0x00010C17u) { if (Underflows++ < 4) Say("[%6lu ms] asm: underflow\n", Ms()); return; }   /* ASM_SESSION_EVENT_RX_UNDERFLOW */
    if ((token & 0xC0000000u) == 0x40000000u && (token & 0xffff) < 8 && (opcode == 0x00010D9Au || opcode == APR_BASIC_RSP_RESULT)) {
        ULONG k = token & 7;   /* ASM_DATA_EVENT_READ_DONE_V2 (or a read refused): the microphone's period k */
        if (opcode == APR_BASIC_RSP_RESULT || pl < 24 || w[0]) { if (MicReadErrors++ < 4) Say("[%6lu ms] mic: read %lu: opcode %#lx status %#lx\n", Ms(), k, opcode, pl >= 8 ? w[opcode == APR_BASIC_RSP_RESULT] : 0); MicSizes[k] = 0; }
        else MicSizes[k] = w[4];
        MicReadsDone++; InterlockedOr((volatile LONG *)&MicReady, (LONG)(1u << k));
        return;
    }
    if (AprAnswers++ < 40) {
        Say("[%6lu ms] apr: RX type %lu src %u/%u port %u dest %u/%u port %u token %lu opcode %#lx payload %lu:", Ms(), (field >> 8) & 3,
            p[5], p[4], p[6] | p[7] << 8, p[9], p[8], p[10] | p[11] << 8, token, opcode, pl);
        for (ULONG i = 0; i < pl / 4 && i < 12 && hl + 4 * i + 4 <= n; i++) Say(" %08lx", w[i]);
        Say("\n");
    }
    Put(L"AprResponses", AprAnswers);
    for (ULONG i = 0; i < 4; i++) LastWords[i] = i * 4 + 4 <= pl ? w[i] : 0;
    LastPl = pl;
    LastToken = token; LastOp = opcode == APR_BASIC_RSP_RESULT && pl >= 8 ? w[0] : opcode;
    LastStatus = opcode == APR_BASIC_RSP_RESULT && pl >= 8 ? w[1] : 0; Answered = 1;
    if (Stage < 25) StageIs(25);
    if (opcode == AVCS_CMDRSP_ADSP_EVENT_GET_STATE && pl >= 4) { AdspReady = w[0]; Put(L"AprState", w[0]); }
    else if (opcode == AVCS_CMDRSP_GET_FWK_VERSION && pl >= 20) {
        FwkGot = 1; Put(L"FwkMajor", w[0]); Put(L"FwkMinor", w[1]); Put(L"FwkServices", w[4]);
        Say("apr: framework build %lu.%lu branch %lu.%lu, %lu services\n", w[0], w[1], w[2], w[3], w[4]);
        for (ULONG i = 0; i < w[4] && i < 40 && 20 + 12 * i + 12 <= pl; i++)
            Say("  service %#lx api version %#lx branch %#lx\n", w[5 + 3 * i], w[6 + 3 * i], w[7 + 3 * i]);
    } else if (opcode == APR_BASIC_RSP_RESULT && pl >= 8) Say("apr: result for %#lx: status %#lx\n", w[0], w[1]);
}

static VOID AprLink(VOID)
{
    ULONG b = 0;
    RtlZeroMemory(&G, sizeof(G)); G.features = 1; AdspReady = ~0u;
    aq_init(&Qr,QrEmit,NULL);
    Put(L"QrtrCloseGeneration",0);
    QrPublish(TRUE);
    if (!LinkMake(478, 32) || !LinkMake(479, 16384)) { Fail(20); return; }
    LinkDesc = ItemAny(478, &b); LinkTx = ItemAny(479, &LinkTxSize);
    if (!LinkDesc || !LinkTx || LinkTxSize != 16384 || S32(LinkDesc) || S32(LinkDesc + 4) || S32(LinkDesc + 8)) {
        Say("glink: descriptor %#lx tx %#lx/%lu\n", LinkDesc, LinkTx, LinkTxSize); Fail(20); return;
    }
    StageIs(20);
    GlEmit(0, 1, G.features, NULL, 0);   /* VERSION 1 */
    for (ULONG until = Ms() + 5000; Ms() < until && !LinkRx && !Stop;) {
        Smp2pListen();
        ULONG n = 0, at = ItemAny(480, &n);
        if (at) { LinkRx = at; LinkRxSize = n; } else Sleep(2000);
    }
    if (!LinkRx || !RingOk(LinkRxSize, 0, 0)) { Say("glink: no RX FIFO from the ADSP (%#lx, %lu bytes)\n", LinkRx, LinkRxSize); Fail(21); return; }
    Say("glink: descriptor %#lx TX %#lx/%lu RX %#lx/%lu\n", LinkDesc, LinkTx, LinkTxSize, LinkRx, LinkRxSize);
    StageIs(21);

    ULONG nextApr = 0, tries = 0, done = 0, beat = 0; BOOLEAN said22 = FALSE, said23 = FALSE;
    for (ULONG until = Ms() + 20000; Ms() < until && !Stop && !G.broken;) {
        GlPump(); QrObserve();
        Smp2pListen();
        if (Theirs && EntryValue(Theirs, "slave-kernel") != ~0u && (EntryValue(Theirs, "slave-kernel") & 1)) {
            Say("[%6lu ms] ADSP FATAL during GLINK\n", Ms()); CrashReason(); Fail(0x2f); break;
        }
        if (Ms() >= beat) {
            Say("[%6lu ms] glink beat: desc %lu/%lu/%lu/%lu agreed %u open %u/%u/%u up %u sent %lu received %lu\n", Ms(), S32(LinkDesc),
                S32(LinkDesc + 4), S32(LinkDesc + 8), S32(LinkDesc + 12), G.agreed, G.openSent, G.openAcked, G.theirOpen, G.up, G.sent, G.received);
            beat = Ms() + 1000;
        }
        if (G.agreed && !said22) { said22 = TRUE; StageIs(22); }
        if (G.up && !said23) { said23 = TRUE; StageIs(23); }
        if (G.up && Ms() >= nextApr) {
            if (AdspReady != 1) {
                if (tries < 40 && AprCmd(APR_SVC_CORE, AVCS_CMD_ADSP_EVENT_GET_STATE, NULL, 0)) { tries++; if (Stage < 24) StageIs(24); }
                nextApr = Ms() + 300;
            } else if (!FwkGot && !done) {
                if (Stage < 26) StageIs(26);
                if (AprCmd(APR_SVC_CORE, AVCS_CMD_GET_FWK_VERSION, NULL, 0)) done = Ms();
                nextApr = Ms() + 300;
            }
        }
        if (FwkGot) { if (Stage < 27) StageIs(27); break; }
        if (done && Ms() > done + 3000) break;
        Sleep(1000);
    }
    Say("glink: agreed %u open %u/%u/%u up %u broken %u sent %lu received %lu; apr answers %lu ready %#lx fwk %lu\n", G.agreed,
        G.openSent, G.openAcked, G.theirOpen, G.up, G.broken, G.sent, G.received, AprAnswers, AdspReady, FwkGot);
    if (!G.up && !Err) Fail(0x23);
    else if (AdspReady != 1 && !Err) Fail(0x26);
    LogFlush();
}

/* ---- Mode 3: stay resident with the link up and take commands from the service key ----------------------------
   REG_DWORD Cmd (the driver sets it back to 0 and writes CmdResult = Cmd << 16 | step reached, CmdErr = DSP status):
     1  AFE on: TERT_MI2S pins (GPIO 133 bit clock, 135 word select, 134 data in: function 1; 137 data out: function 3;
        8 mA, no pull; WEST tile, as XNU's hk_sound.c), bit clock 0x104 at 3.072 MHz (AFE_MODULE_CLOCK_SET, couple no),
        port 0x1004 I2S config (24 bits, SD1, stereo, internal word select, 48 kHz), AFE_PORT_CMD_DEVICE_START;
        then the pins' activity (transitions in 20000 reads of each pin's input bit) is counted.
     2  AFE off: device stop, clock off, pins back.
     3  count the pins' activity only.
   On sc stop the port is stopped and the clock released before the thread ends. */
#define APR_SVC_AFE                       4
#define AFE_PORT_CMD_DEVICE_START         0x000100E5u
#define AFE_PORT_CMD_DEVICE_STOP          0x000100E6u
#define AFE_PORT_CMD_SET_PARAM_V2         0x000100EFu
#define AFE_SVC_CMD_SET_PARAM             0x000100F3u
#define AFE_MODULE_AUDIO_DEV_INTERFACE    0x0001020Cu
#define AFE_PARAM_ID_I2S_CONFIG           0x0001020Du
#define AFE_MODULE_CLOCK_SET              0x0001028Fu
#define AFE_PARAM_ID_CLOCK_SET            0x00010290u
#define PORT_TERT_MI2S_RX                 0x1004u
#define CLK_TER_MI2S_IBIT                 0x104u
#define TLMM_WEST                         0x0f100000ULL

/* One command and its answer: the basic result (TRUE for status 0), or the opcode `want' (TRUE; words in LastWords). */
static BOOLEAN AprCallEx(UCHAR svc, USHORT port, ULONG opcode, const VOID *payload, ULONG plen, ULONG want, ULONG *status)
{
    ULONG token = AprToken++;
    Answered = 0;
    for (ULONG until = Ms() + 1000; !AprSend(svc, port, token, opcode, payload, plen); ) {   /* wait for an intent */
        if (Ms() > until || G.broken) { *status = ~0u; return FALSE; }
        GlPump(); Sleep(2000);
    }
    for (ULONG until = Ms() + 1500; Ms() < until && !G.broken;) {
        GlPump();
        if (Answered && LastToken == token && (LastOp == opcode || (want && LastOp == want))) {
            if (want && LastOp == want) { *status = 0; return TRUE; }
            *status = LastStatus; if (LastStatus) Say("[%6lu ms] apr: %#lx refused, status %#lx\n", Ms(), opcode, LastStatus);
            return LastStatus == 0 && !want;
        }
        Sleep(1000);
    }
    Say("[%6lu ms] apr: no answer to %#lx\n", Ms(), opcode);
    *status = ~0u;
    return FALSE;
}
static BOOLEAN AprCall(UCHAR svc, ULONG opcode, const VOID *payload, ULONG plen, ULONG *status)
{
    return AprCallEx(svc, 0, opcode, payload, plen, 0, status);
}
static BOOLEAN AfeServiceParam(ULONG module, ULONG param, const VOID *data, USHORT size, ULONG *status)
{
    UCHAR p[16 + 12 + 64] = {0};
    ULONG psize = 12u + size; USHORT ps = size;
    if (size > 64) return FALSE;
    RtlCopyMemory(p, &psize, 4);                         /* payload size; address 0, handle 0: in band */
    RtlCopyMemory(p + 16, &module, 4); RtlCopyMemory(p + 20, &param, 4); RtlCopyMemory(p + 24, &ps, 2);
    RtlCopyMemory(p + 28, data, size);
    return AprCall(APR_SVC_AFE, AFE_SVC_CMD_SET_PARAM, p, 28u + size, status);
}
static BOOLEAN AfePortParam(USHORT port, ULONG module, ULONG param, const VOID *data, USHORT size, ULONG *status)
{
    UCHAR p[16 + 12 + 64] = {0};
    USHORT psize = (USHORT)(12u + size), ps = size;
    if (size > 64) return FALSE;
    RtlCopyMemory(p, &port, 2); RtlCopyMemory(p + 2, &psize, 2);
    RtlCopyMemory(p + 16, &module, 4); RtlCopyMemory(p + 20, &param, 4); RtlCopyMemory(p + 24, &ps, 2);
    RtlCopyMemory(p + 28, data, size);
    return AprCall(APR_SVC_AFE, AFE_PORT_CMD_SET_PARAM_V2, p, 28u + size, status);
}

static volatile UCHAR *Tlmm;   /* WEST tile, GPIO 133..137 */
static const struct { ULONG pin, cfg; PCSTR name; } MiPins[4] = {
    { 133, 1u << 2 | 3u << 6, "133 bit clock" }, { 135, 1u << 2 | 3u << 6, "135 word select" },
    { 134, 1u << 2 | 3u << 6, "134 data in" },   { 137, 3u << 2 | 3u << 6, "137 data out" },
};
static ULONG MiSaved[4][2]; static BOOLEAN MiTaken, ClockOn, PortOn;
static ULONG PinOff(ULONG pin) { return 0x1000u * (pin - 133); }
static VOID PinsOn(VOID)
{
    if (!Tlmm && !(Tlmm = MapRw(TLMM_WEST + 0x1000u * 133, 0x5000))) return;
    for (ULONG i = 0; i < 4; i++) {
        if (!MiTaken) { MiSaved[i][0] = Rd(Tlmm, PinOff(MiPins[i].pin)); MiSaved[i][1] = Rd(Tlmm, PinOff(MiPins[i].pin) + 4); }
        Wr(Tlmm, PinOff(MiPins[i].pin) + 4, 0); Wr(Tlmm, PinOff(MiPins[i].pin), MiPins[i].cfg);
        Say("  pin %s: cfg %#lx -> %#lx (io was %#lx)\n", MiPins[i].name, MiSaved[i][0], Rd(Tlmm, PinOff(MiPins[i].pin)), MiSaved[i][1]);
    }
    MiTaken = TRUE;
}
static VOID PinsBack(VOID)
{
    if (!Tlmm || !MiTaken) return;
    for (ULONG i = 0; i < 4; i++) { Wr(Tlmm, PinOff(MiPins[i].pin), MiSaved[i][0]); Wr(Tlmm, PinOff(MiPins[i].pin) + 4, MiSaved[i][1] & 2); }
    MiTaken = FALSE;
    Say("  pins back to cfg %#lx %#lx %#lx %#lx\n", MiSaved[0][0], MiSaved[1][0], MiSaved[2][0], MiSaved[3][0]);
}
static ULONG Activity(ULONG pin)
{
    if (!Tlmm && !(Tlmm = MapRw(TLMM_WEST + 0x1000u * 133, 0x5000))) return ~0u;
    ULONG last = Rd(Tlmm, PinOff(pin) + 4) & 1, flips = 0;
    for (ULONG i = 0; i < 20000; i++) { ULONG now = Rd(Tlmm, PinOff(pin) + 4) & 1; flips += now != last; last = now; }
    return flips;
}
static VOID ShowActivity(PCSTR when)
{
    ULONG a = Activity(133), b = Activity(135), c = Activity(137);
    Say("[%6lu ms] pins %s: bit clock %lu, word select %lu, data out %lu transitions in 20000 reads\n", Ms(), when, a, b, c);
    Put(L"ActBclk", a); Put(L"ActWs", b); Put(L"ActData", c);
}
static BOOLEAN AfeQuick;   /* the endpoint's start: no pin activity count, no 20 ms wait */
static ULONG AfeOn(ULONG *dspStatus)
{
    struct { ULONG version, id, hz; USHORT attr, root; ULONG enable; } clk = { 1, CLK_TER_MI2S_IBIT, 48000u * 2 * 32, 1, 0, 1 };
    struct { ULONG version; USHORT bits, channel_mode, mono_stereo, ws_src; ULONG rate; USHORT data_format, reserved; } i2s =
        { 1, 24, 2, 1, 1, 48000, 0, 0 };
    USHORT start[2] = { PORT_TERT_MI2S_RX, 0 };
    PinsOn();
    if (!AfeQuick) ShowActivity("before");
    if (!AfeServiceParam(AFE_MODULE_CLOCK_SET, AFE_PARAM_ID_CLOCK_SET, &clk, (USHORT)sizeof(clk), dspStatus)) return 1;
    ClockOn = TRUE; Say("[%6lu ms] afe: bit clock 0x104 at 3.072 MHz on\n", Ms());
    if (!AfePortParam(PORT_TERT_MI2S_RX, AFE_MODULE_AUDIO_DEV_INTERFACE, AFE_PARAM_ID_I2S_CONFIG, &i2s, (USHORT)sizeof(i2s), dspStatus)) return 2;
    Say("[%6lu ms] afe: port 0x1004 I2S config taken\n", Ms());
    if (!AprCall(APR_SVC_AFE, AFE_PORT_CMD_DEVICE_START, start, sizeof(start), dspStatus)) return 3;
    PortOn = TRUE; Say("[%6lu ms] afe: port 0x1004 started\n", Ms());
    if (AfeQuick) return 4;
    Sleep(20000);
    ShowActivity("after start");
    return 4;
}
static VOID AfeOff(VOID)
{
    ULONG st = 0;
    USHORT stop[2] = { PORT_TERT_MI2S_RX, 0 };
    struct { ULONG version, id, hz; USHORT attr, root; ULONG enable; } clk = { 1, CLK_TER_MI2S_IBIT, 48000u * 2 * 32, 1, 0, 0 };
    if (PortOn) { PortOn = !AprCall(APR_SVC_AFE, AFE_PORT_CMD_DEVICE_STOP, stop, sizeof(stop), &st); Say("[%6lu ms] afe: port stop status %#lx\n", Ms(), st); }
    if (ClockOn) { ClockOn = !AfeServiceParam(AFE_MODULE_CLOCK_SET, AFE_PARAM_ID_CLOCK_SET, &clk, (USHORT)sizeof(clk), &st); Say("[%6lu ms] afe: clock off status %#lx\n", Ms(), st); }
    if (!AfeQuick) ShowActivity("after stop");
    PinsBack();
}
static ULONG PlayTone(ULONG *dspStatus);
static ULONG MicRecord(ULONG *dspStatus);
static VOID StreamOff(VOID);
static ULONG RingStep(VOID); static VOID RingAttach(VOID); static VOID RingDetach(VOID); static VOID RingStop(VOID);
static ULONG MicStep(VOID); static VOID MicCapStop(VOID);
static BOOLEAN RingOn;
static VOID Serve(VOID)
{
    Say("[%6lu ms] serve: waiting for Cmd (1 AFE on, 2 AFE off, 3 activity, 4 tone, 5 stream and amplifiers off)\n", Ms());
    RingAttach();
    LogFlush();
    ULONG beat = 0, nextReg = 0, nap = 100000;
    while (!Stop && !G.broken) {
        nap = RingStep();
        { ULONG mn = MicStep(); if (mn < nap) nap = mn; }
        if (nap < 100000 && Ms() < nextReg) { Sleep(nap); continue; }   /* streaming: the registry every 100 ms only */
        nextReg = Ms() + 100;
        GlPump(); Smp2pListen(); QrObserve();
        if (Theirs && EntryValue(Theirs, "slave-kernel") != ~0u && (EntryValue(Theirs, "slave-kernel") & 1)) {
            Say("[%6lu ms] ADSP FATAL while serving\n", Ms()); CrashReason(); Fail(0x3f); break;
        }
        ULONG cmd = 0, d0 = 0; RTL_QUERY_REGISTRY_TABLE q[2] = {0};
        q[0].Flags = RTL_QUERY_REGISTRY_DIRECT; q[0].Name = L"Cmd"; q[0].EntryContext = &cmd;
        q[0].DefaultType = REG_DWORD; q[0].DefaultData = &d0; q[0].DefaultLength = sizeof(d0);
        RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, ServiceKey->Buffer, q, NULL, NULL);
        if (cmd) {
            Put(L"Cmd", 0);
            ULONG st = 0, step = 0;
            Say("[%6lu ms] serve: Cmd %lu\n", Ms(), cmd);
            if (RingOn && cmd != 3) { step = 0xee; Say("serve: Cmd %lu refused while the endpoint streams\n", cmd); }
            else if (cmd == 1) { AfeQuick = FALSE; step = AfeOn(&st); }
            else if (cmd == 2) { AfeOff(); step = 1; }
            else if (cmd == 3) { ShowActivity("now"); step = 1; }
            else if (cmd == 4) step = PlayTone(&st);
            else if (cmd == 5) { StreamOff(); AmpStop(); step = 1; }
            else if (cmd == 6) step = MicRecord(&st);
            Put(L"CmdResult", cmd << 16 | step); Put(L"CmdErr", st);
            Say("[%6lu ms] serve: Cmd %lu reached step %lu, DSP status %#lx\n", Ms(), cmd, step, st);
            LogFlush();
        }
        if (Ms() >= beat) { Put(L"ServeMs", Ms()); beat = Ms() + 10000; }
        Sleep(nap);
    }
    RingStop(); MicCapStop(); RingDetach();
    AmpStop(); StreamOff();
    AfeOff();
    Say("[%6lu ms] serve: ended (stop %ld broken %u)\n", Ms(), Stop, G.broken);
    LogFlush();
}
