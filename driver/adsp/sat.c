/* SPDX-License-Identifier: APSL-2.0
 * Windows IN2010 port, derived from instantnoodle-xnu (instantnoodle_cell.c, hk_adsp.c). Modified 2026-12-23 to
 * 2026-12-24; see NOTICE.md and LICENSE-APSL-2.0.txt. */
/*
 * The audio DSP's GLINK channel "mhi_sat" and the modem's driver.
 * For a call's sound the DSP talks to the modem by itself, over MHI channels of its own. It asks the processor's side
 * for help with that on this channel, which it opens at boot: where the modem's registers are, its memory shown to the
 * modem, its rings entered in the modem's tables, its channels started. op8mdm.sys answers those (as Linux's
 * drivers/bus/mhi/devices/mhi_satellite.c does); this file only carries the messages between GLINK, which this driver
 * owns, and \Callback\Op8Voice (../common/op8voice.h), where op8mdm listens.
 *   The DSP opens first; then our OPEN_ACK and our own OPEN as local channel 0x40 (0x41 ... after a close), and receive
 *   intents: six of 0x200 bytes and two of 0x400, two more of 0x400 for when the DSP asks.
 *   From the DSP: whole messages only, handed to op8mdm in this driver's thread; one it does not take within 2 s is
 *   dropped (a stale request must not reach the modem's next run).
 *   To the DSP: op8mdm's thread queues (8 at most), this driver's thread sends into the DSP's intents.
 * op8mdm also says here which run of the modem this is and whether a call wants its sound (voice.c acts on it), and is
 * answered whether the channel is open and how far the sound is.
 */
#include "op8adsp.h"
#include "aprlink.h"
#include "sat.h"
#include "../common/op8voice.h"
#include <string.h>

#define SAT_LCID0 0x40u
#define SAT_RXN   10u
#define SAT_FIRST 8u
#define SAT_PEERS 16u
#define SAT_OUT   8u
static const CHAR SatName[] = "mhi_sat";

enum { SAT_UNUSED, SAT_OFFER, SAT_FREE, SAT_FILLING, SAT_COMPLETE, SAT_DONE };

static struct {
    USHORT lcid, rcid, nextRcid;
    BOOLEAN peerOpen, peerAck, peerClosed, openSent, openAck, up, closing, closeSent, closeAcked, closeReply, nextOpen;
    BOOLEAN reqPending, reqAck, reqGrant;
    ULONG ups, closes, in, out, bad, dropped, retryAt;

    struct {
        ULONG id, size;
        BOOLEAN present, used;
    } peer[SAT_PEERS];

    struct {
        UCHAR phase;
        ULONG fill, left, since;
        UCHAR data[OP8_VOICE_BYTES];
    } rx[SAT_RXN];
} St;

static ULONG SatSize(ULONG slot) { return slot < 6 || slot >= SAT_RXN ? 0x200u : 0x400u; }

static KSPIN_LOCK VoiceLock; /* SatOut and its indices: op8mdm's thread fills, ours empties */

static struct {
    ULONG n;
    UCHAR d[OP8_VOICE_BYTES];
} SatOut[SAT_OUT];

static ULONG SatOutHead, SatOutTail;
static OP8_VOICE_MESSAGE SatUp;
static PCALLBACK_OBJECT VoiceCbObj;
static PVOID VoiceCbReg;
volatile ULONG WantRun, WantCall, WantSpeaker, WantAt;
static volatile ULONG PubOpen;
volatile ULONG PubMailbox, PubSound, PubStep, PubStatus, PubRoute;

/* op8mdm's thread. Nothing here touches GLINK or the log. */
static VOID VoiceCallback(PVOID ctx, PVOID op, PVOID arg)
{
    UNREFERENCED_PARAMETER(ctx);
    if ((ULONG_PTR)op == OP8_VOICE_TO_DSP) {
        OP8_VOICE_MESSAGE *g = (OP8_VOICE_MESSAGE *)arg;
        KIRQL irql;
        if (!g || g->Magic != OP8_VOICE_MAGIC || !g->Length || g->Length > OP8_VOICE_BYTES)
            return;
        KeAcquireSpinLock(&VoiceLock, &irql);
        if (PubOpen && SatOutHead - SatOutTail < SAT_OUT) {
            SatOut[SatOutHead % SAT_OUT].n = g->Length;
            RtlCopyMemory(SatOut[SatOutHead % SAT_OUT].d, g->Data, g->Length);
            SatOutHead++;
            g->Taken = 1;
        }
        KeReleaseSpinLock(&VoiceLock, irql);
    } else if ((ULONG_PTR)op == OP8_VOICE_MODEM) {
        OP8_VOICE_STATE *v = (OP8_VOICE_STATE *)arg;
        if (!v || v->Magic != OP8_VOICE_MAGIC)
            return;
        WantRun = v->Run;
        WantCall = v->Call;
        WantSpeaker = v->Speaker;
        WantAt = ElapsedMs();
        v->DspOpen = PubOpen;
        v->Mailbox = PubMailbox;
        v->Sound = PubSound;
        v->Step = PubStep;
        v->Status = PubStatus;
        v->Route = PubRoute;
    }
}

/* The switch, service value VoiceArm, so that a fault in this part cannot stop every boot:
     absent or 0  off: the DSP's OPEN stays unanswered as before, nothing of sat.c or voice.c runs
     1            on for this start only: set to 0, and that on the disk, before anything else
     2 or 3       on: counted up by one at the start, and back to 2 once the serve loop has run for 30 s
     4 or more    two starts in a row did not get that far: off, until somebody sets it again
   Whatever cannot be written and flushed leaves it off. (op8adsp is started by a task after the services,
   so the flush is a real one.) */
BOOLEAN VoiceArmed;
static ULONG VoiceArmFound, VoiceConfirmAt;

static BOOLEAN ArmWrite(ULONG v)
{
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    HANDLE h;
    BOOLEAN ok;
    InitializeObjectAttributes(&oa, ServiceKey, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&h, KEY_SET_VALUE, &oa)))
        return FALSE;
    RtlInitUnicodeString(&name, L"VoiceArm");
    ok = NT_SUCCESS(ZwSetValueKey(h, &name, 0, REG_DWORD, &v, sizeof(v))) && NT_SUCCESS(ZwFlushKey(h));
    ZwClose(h);
    return ok;
}

static ULONG ArmRead(VOID)
{
    ULONG v = 0, d0 = 0;
    RTL_QUERY_REGISTRY_TABLE q[2] = {0};
    q[0].Flags = RTL_QUERY_REGISTRY_DIRECT;
    q[0].Name = L"VoiceArm";
    q[0].EntryContext = &v;
    q[0].DefaultType = REG_DWORD;
    q[0].DefaultData = &d0;
    q[0].DefaultLength = sizeof(d0);
    RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, ServiceKey->Buffer, q, NULL, NULL);
    return v;
}

VOID SatInit(VOID)
{
    UNICODE_STRING n;
    OBJECT_ATTRIBUTES oa;
    NTSTATUS s;
    RtlZeroMemory(&St, sizeof(St));
    St.lcid = SAT_LCID0;
    VoiceArmFound = ArmRead();
    if (VoiceArmFound == 1)
        VoiceArmed = ArmWrite(0);
    else if (VoiceArmFound == 2 || VoiceArmFound == 3) {
        VoiceArmed = ArmWrite(VoiceArmFound + 1);
        if (VoiceArmed)
            VoiceConfirmAt = ElapsedMs() + 30000;
    }
    LogPrint("[%6lu ms] voice: the switch VoiceArm was %lu: a call's sound is %s\n", ElapsedMs(), VoiceArmFound,
             VoiceArmed ? "ON" : "off");
    if (!VoiceArmed)
        return;
    KeInitializeSpinLock(&VoiceLock);
    RtlInitUnicodeString(&n, OP8_VOICE_CALLBACK);
    InitializeObjectAttributes(&oa, &n, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
    s = ExCreateCallback(&VoiceCbObj, &oa, TRUE, TRUE);
    if (NT_SUCCESS(s))
        VoiceCbReg = ExRegisterCallback(VoiceCbObj, VoiceCallback, NULL);
    LogPrint("[%6lu ms] sat: callback %#lx registered %p\n", ElapsedMs(), (ULONG)s, VoiceCbReg);
}

VOID SatConfirm(VOID)
{
    if (!VoiceConfirmAt || ElapsedMs() < VoiceConfirmAt)
        return;
    BOOLEAN ok = ArmWrite(2);
    VoiceConfirmAt = 0;
    LogPrint("[%6lu ms] voice: 30 s of serving: VoiceArm %s\n", ElapsedMs(),
             ok ? "is 2 again" : "could NOT be set back to 2");
}

VOID SatDetach(VOID)
{
    PubOpen = 0;
    if (VoiceConfirmAt) {
        ArmWrite(2);
        VoiceConfirmAt = 0;
    } /* an end in order counts as a start that got through */
    if (VoiceCbReg)
        ExUnregisterCallback(VoiceCbReg);
    if (VoiceCbObj)
        ObDereferenceObject(VoiceCbObj);
    VoiceCbReg = NULL;
    VoiceCbObj = NULL;
}

static VOID SatForget(VOID) /* what was queued for the DSP belongs to a channel that is gone */
{
    KIRQL irql;
    PubOpen = 0;
    KeAcquireSpinLock(&VoiceLock, &irql);
    SatOutTail = SatOutHead;
    KeReleaseSpinLock(&VoiceLock, irql);
}

static VOID SatClose(VOID)
{
    if (St.closing)
        return;
    St.closing = TRUE;
    St.up = FALSE;
    St.closes++;
    SatForget();
    LogPrint("[%6lu ms] sat: the channel closes (%lu in, %lu out so far)\n", ElapsedMs(), St.in, St.out);
}

static VOID SatReopen(VOID)
{
    BOOLEAN open = St.nextOpen;
    USHORT peer = St.nextRcid, lcid = (USHORT)(St.lcid + 1);
    ULONG ups = St.ups, closes = St.closes, in = St.in, out = St.out, bad = St.bad, dropped = St.dropped;
    RtlZeroMemory(&St, sizeof(St));
    St.lcid = lcid;
    St.peerOpen = open;
    St.rcid = peer;
    St.ups = ups;
    St.closes = closes;
    St.in = in;
    St.out = out;
    St.bad = bad;
    St.dropped = dropped;
}

/* TRUE: the frame was this channel's. */
BOOLEAN SatFrame(const UCHAR *b, ULONG n)
{
    if (!VoiceArmed || n < 8)
        return FALSE;
    ULONG c = b[0] | b[1] << 8, id = b[2] | b[3] << 8, p;
    RtlCopyMemory(&p, b + 4, 4);
    if (c == 2) {
        if ((p & 0xffff) != sizeof(SatName) || n < 8 + sizeof(SatName) || memcmp(b + 8, SatName, sizeof(SatName)))
            return FALSE;
        if (St.closing) {
            St.nextOpen = TRUE;
            St.nextRcid = (USHORT)id;
        } else if (!St.peerOpen || St.rcid == id) {
            St.peerOpen = TRUE;
            St.peerAck = FALSE;
            St.rcid = (USHORT)id;
        } else
            St.bad++;
        LogPrint("[%6lu ms] sat: the DSP opens \"%s\" as its channel %lu\n", ElapsedMs(), SatName, id);
        return TRUE;
    }
    if (c == 4 || c == 11) {
        if (id != St.lcid)
            return FALSE;
        if (c == 4 && St.openSent && !St.closing)
            St.openAck = TRUE;
        if (c == 11 && St.closing && St.closeSent)
            St.closeAcked = TRUE;
        return TRUE;
    }
    if (!St.peerOpen || id != St.rcid)
        return FALSE;
    if (c == 3) {
        SatClose();
        St.peerClosed = St.closeReply = TRUE;
        return TRUE;
    }
    if (St.closing)
        return TRUE;
    switch (c) {
    case 5: /* their receive buffers */
        if (p > (n - 8) / 8) {
            St.bad++;
            break;
        }
        for (ULONG j = 0; j < p; j++) {
            ULONG size, key;
            LONG found = -1, empty = -1;
            RtlCopyMemory(&size, b + 8 + 8 * j, 4);
            RtlCopyMemory(&key, b + 12 + 8 * j, 4);
            for (ULONG k = 0; k < SAT_PEERS; k++) {
                if (St.peer[k].present && St.peer[k].id == key)
                    found = (LONG)k;
                if (!St.peer[k].present && empty < 0)
                    empty = (LONG)k;
            }
            if (found >= 0)
                continue; /* (said twice: no second credit) */
            if (empty >= 0) {
                St.peer[empty].id = key;
                St.peer[empty].size = size;
                St.peer[empty].present = TRUE;
                St.peer[empty].used = FALSE;
            }
        }
        St.reqPending = FALSE;
        break;
    case 6:
    case 14: /* our message was taken (14: the buffer is ours again) */
        for (ULONG k = 0; k < SAT_PEERS; k++)
            if (St.peer[k].present && St.peer[k].id == p && St.peer[k].used) {
                St.peer[k].used = FALSE;
                St.peer[k].present = c == 14;
                break;
            }
        break;
    case 7: /* they ask for a buffer of p bytes: one of the two spare ones, if it is big enough */
        St.reqAck = TRUE;
        St.reqGrant = FALSE;
        for (ULONG i = SAT_FIRST; p && p <= 0x400 && i < SAT_RXN; i++)
            if (St.rx[i].phase == SAT_UNUSED) {
                St.rx[i].phase = SAT_OFFER;
                St.reqGrant = TRUE;
                break;
            }
        if (!St.reqGrant)
            LogPrint("[%6lu ms] sat: the DSP asks for a %lu-byte buffer: none\n", ElapsedMs(), p);
        break;
    case 8:
        if (!p) {
            St.reqPending = FALSE;
            St.retryAt = ElapsedMs() + 100;
        }
        break;
    case 9:
    case 12: { /* data (12: more of it) into our buffer p */
        ULONG chunk, left, room;
        if (!St.up || !p || p > SAT_RXN || n < 16) {
            St.bad++;
            break;
        }
        RtlCopyMemory(&chunk, b + 8, 4);
        RtlCopyMemory(&left, b + 12, 4);
        room = SatSize(p - 1) - St.rx[p - 1].fill;
        if (!chunk || chunk > n - 16 || chunk > room || left > room - chunk ||
            (c == 9 ? St.rx[p - 1].phase != SAT_FREE
                    : (St.rx[p - 1].phase != SAT_FILLING || St.rx[p - 1].left != chunk + left))) {
            St.bad++;
            if (St.rx[p - 1].phase == SAT_FREE || St.rx[p - 1].phase == SAT_FILLING) {
                St.rx[p - 1].fill = St.rx[p - 1].left = 0;
                St.rx[p - 1].phase = SAT_DONE;
            }
            break;
        }
        RtlCopyMemory(St.rx[p - 1].data + St.rx[p - 1].fill, b + 16, chunk);
        St.rx[p - 1].fill += chunk;
        St.rx[p - 1].left = left;
        St.rx[p - 1].phase = left ? SAT_FILLING : SAT_COMPLETE;
        St.rx[p - 1].since = ElapsedMs();
        break;
    }
    default:
        return FALSE;
    }
    return TRUE;
}

/* Our thread, with every pump of the link. */
VOID SatTick(VOID)
{
    BOOLEAN reuse = GlReuse();
    if (!VoiceArmed || !GlAgreed() || GlBroken())
        return;
    if (St.closing) {
        if (St.closeReply) {
            if (!GlEmit(11, St.rcid, 0, NULL, 0))
                return;
            St.closeReply = FALSE;
        }
        if (St.openSent && !St.closeSent) {
            if (!GlEmit(3, St.lcid, 0, NULL, 0))
                return;
            St.closeSent = TRUE;
        }
        if ((St.openSent && !St.closeAcked) || (St.peerOpen && !St.peerClosed))
            return;
        SatReopen();
    }
    if (!St.peerOpen)
        return;
    if (!St.peerAck) {
        if (!GlEmit(4, St.rcid, 0, NULL, 0))
            return;
        St.peerAck = TRUE;
    }
    if (!St.openSent) {
        if (!GlEmit(2, St.lcid, sizeof(SatName), SatName, sizeof(SatName)))
            return;
        St.openSent = TRUE;
    }
    if (!St.openAck)
        return;
    if (!St.up) {
        St.up = TRUE;
        St.ups++;
        for (ULONG i = 0; i < SAT_FIRST; i++)
            St.rx[i].phase = SAT_OFFER;
        LogPrint("[%6lu ms] sat: \"%s\" open (ours %u, theirs %u)\n", ElapsedMs(), SatName, St.lcid, St.rcid);
    }
    for (ULONG i = 0; i < SAT_RXN; i++) {
        if (St.rx[i].phase == SAT_COMPLETE) {
            SatUp.Magic = OP8_VOICE_MAGIC;
            SatUp.Length = St.rx[i].fill;
            SatUp.Taken = 0;
            RtlCopyMemory(SatUp.Data, St.rx[i].data, St.rx[i].fill);
            if (VoiceCbObj)
                ExNotifyCallback(VoiceCbObj, (PVOID)(ULONG_PTR)OP8_VOICE_TO_MODEM, &SatUp);
            if (SatUp.Taken)
                St.in++;
            else if (ElapsedMs() - St.rx[i].since < 2000)
                continue;
            else {
                St.dropped++;
                LogPrint(
                    "[%6lu ms] sat: a message of %lu bytes from the DSP was not taken by the modem's driver: dropped\n",
                    ElapsedMs(), St.rx[i].fill);
            }
            St.rx[i].phase = SAT_DONE;
        }
        if (St.rx[i].phase == SAT_DONE) {
            if (!GlEmit(reuse ? 14 : 6, St.lcid, i + 1, NULL, 0))
                return;
            St.rx[i].fill = St.rx[i].left = 0;
            St.rx[i].phase = reuse ? SAT_FREE : SAT_OFFER;
        }
        if (St.rx[i].phase == SAT_OFFER) {
            ULONG offer[2] = {SatSize(i), i + 1};
            if (!GlEmit(5, St.lcid, 1, offer, sizeof(offer)))
                return;
            St.rx[i].phase = SAT_FREE;
        }
    }
    if (St.reqAck && GlEmit(8, St.lcid, St.reqGrant, NULL, 0))
        St.reqAck = FALSE;
    PubOpen = 1;
    for (;;) { /* to the DSP, in order */
        static UCHAR body[8 + OP8_VOICE_BYTES];
        ULONG n = 0, zero = 0;
        KIRQL irql;
        LONG slot = -1;
        KeAcquireSpinLock(&VoiceLock, &irql);
        if (SatOutTail != SatOutHead) {
            n = SatOut[SatOutTail % SAT_OUT].n;
            RtlCopyMemory(body + 8, SatOut[SatOutTail % SAT_OUT].d, n);
        }
        KeReleaseSpinLock(&VoiceLock, irql);
        if (!n)
            break;
        for (ULONG k = 0; k < SAT_PEERS && slot < 0; k++)
            if (St.peer[k].present && !St.peer[k].used && St.peer[k].size >= n)
                slot = (LONG)k;
        if (slot < 0) {
            if (!St.reqPending && (!St.retryAt || (LONG)(ElapsedMs() - St.retryAt) >= 0) &&
                GlEmit(7, St.lcid, n, NULL, 0)) {
                St.reqPending = TRUE;
                St.retryAt = 0;
            }
            break;
        }
        RtlCopyMemory(body, &n, 4);
        RtlCopyMemory(body + 4, &zero, 4);
        if (!GlEmit(9, St.lcid, St.peer[slot].id, body, 8 + n))
            break;
        St.peer[slot].used = TRUE;
        St.out++;
        KeAcquireSpinLock(&VoiceLock, &irql);
        SatOutTail++;
        KeReleaseSpinLock(&VoiceLock, irql);
    }
}
