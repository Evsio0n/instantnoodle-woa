/* SPDX-License-Identifier: GPL-2.0-only */
/* Polled HFI transport. No interrupt handler. Send commands via the shared
   rings and dispatch firmware messages into CTX and the result record.
   The caller owns the queue memory and the MMIO mappings. */
#include "venus.h"
#include "op8venus.h"
#include "hfi.h"
#include "session.h"

#define NOT_READY_LIMIT_US 100000ULL /* retry an unreadable packet at the same index for 100 ms */

ULONG64 NowUs(void)
{
    ULONG64 qpc;
    return KeQueryInterruptTimePrecise(&qpc) / 10;
}

void SleepMs(LONG ms)
{
    LARGE_INTEGER delay;
    delay.QuadPart = -10000LL * ms;
    KeDelayExecutionThread(KernelMode, FALSE, &delay);
}

ULONG Since(CTX *c) { return (ULONG)(NowUs() - c->t0); }

void SetProgress(CTX *c, ULONG stage, BOOLEAN flush) { SetResultProgress(c->r, stage, flush); }

/* ---- step table --------------------------------------------------------------------------------------------- */
ULONG StepBegin(CTX *c, ULONG id, BOOLEAN flush)
{
    VD4_RESULT *r = c->r;
    ULONG i = r->StepCount++;
    if (i < VD4_STEP_MAX) {
        uint32_t *s = &r->Steps[i * VD4_STEP_WORDS];
        s[0] = id;
        s[1] = VD4_ST_PENDING;
        s[2] = Since(c);
        s[3] = 0;
        s[4] = 0;
    }
    SetProgress(c, id, flush);
    return i;
}

ULONG StepEnd(CTX *c, ULONG i, ULONG status, ULONG detail)
{
    if (i < VD4_STEP_MAX) {
        uint32_t *s = &c->r->Steps[i * VD4_STEP_WORDS];
        s[1] = status;
        s[3] = Since(c) - s[2];
        s[4] = detail;
    }
    return status;
}

void StepSkip(CTX *c, ULONG id, ULONG detail) { StepEnd(c, StepBegin(c, id, FALSE), VD4_ST_SKIPPED, detail); }

/* ---- packet log + firmware debug text ----------------------------------------------------------------------- */
static void LogPkt(CTX *c, ULONG dir, ULONG queue, const uint32_t *p, ULONG bytes)
{
    VD4_RESULT *r = c->r;
    ULONG i = r->PktCount < VD4_PKT_MAX ? r->PktCount++ : VD4_PKT_MAX - 1; /* full: keep overwriting the last */
    r->PktTotal++;
    uint32_t *e = &r->Pkts[i * VD4_PKT_WORDS];
    ULONG words = bytes / 4;
    e[0] = Since(c);
    e[1] = (dir << 31) | (queue << 24) | (bytes & 0xFFFFFFu);
    for (ULONG k = 1; k < 7; ++k)
        e[k + 1] = k < words ? p[k] : 0;
}

static void DbgPut(VD4_RESULT *r, UCHAR ch)
{
    r->DbgText[r->DbgTextTotal % VD4_DBG_TEXT] = ch;
    r->DbgTextTotal++;
}

/* struct hfi_msg_sys_debug_pkt {hdr, msg_type, msg_size, time_stamp_hi, time_stamp_lo, msg_data[]}
   (hfi_msgs.h:253-260); venus_flush_debug_queue prints msg_data as a string (hfi_venus.c). */
static void AppendDbgText(CTX *c, const uint32_t *p, ULONG bytes)
{
    if (bytes <= 24)
        return;
    const UCHAR *s = (const UCHAR *)(p + 6);
    UCHAR last = 0;
    for (ULONG i = 0; i < bytes - 24 && s[i]; ++i) {
        DbgPut(c->r, s[i]);
        last = s[i];
    }
    if (last != '\n')
        DbgPut(c->r, '\n');
}

/* ---- Venus MMIO --------------------------------------------------------------------------------------------- */
static volatile ULONG *VenusReg(VENUS_IO *io, ULONG off)
{
    ULONG block = off >> 16, index = block == 0 ? 0 : block == 0xA ? 1 : block == 0xB ? 2 : 3;
    if (index > 2 || (off & 0xF003) || !io->Page[index])
        return NULL;
    return (volatile ULONG *)(io->Page[index] + (off & 0xFFF));
}

ULONG ReadVenusReg(VENUS_IO *io, ULONG off)
{
    volatile ULONG *p = VenusReg(io, off);
    return p ? READ_REGISTER_ULONG(p) : 0xFFFFFFFFu;
}

void WriteVenusReg(VENUS_IO *io, ULONG off, ULONG value)
{
    volatile ULONG *p = VenusReg(io, off);
    if (p)
        WRITE_REGISTER_ULONG(p, value);
}

/* ---- HFI transport ------------------------------------------------------------------------------------------ */
static void SoftInt(CTX *c)
{
    DSB();                                    /* queue words and cursors before the doorbell */
    WriteVenusReg(&c->io, CPU_IC_SOFTINT, 1); /* venus_soft_int, hfi_venus.c:378-389 */
    c->r->SoftInts++;
}

static BOOLEAN IsSessionMsg(ULONG type)
{
    return type != HFI_MSG_SYS_INIT && type != HFI_MSG_SYS_DEBUG && type != HFI_MSG_SYS_PROPERTY_INFO;
}

/* Image version string "14:VIDEO.VPU.1.0-00113-PROD-1" (sys_get_prop_image_version, hfi_msgs.c:289-330). */
static ULONG ParseNumber(const UCHAR *s, ULONG n, ULONG *i, ULONG *out)
{
    ULONG digits = 0, v = 0;
    while (*i < n && s[*i] >= '0' && s[*i] <= '9' && digits < 9) {
        v = v * 10 + (s[*i] - '0');
        ++*i;
        ++digits;
    }
    *out = v;
    return digits;
}

static void ParseVersion(CTX *c, const uint32_t *p, ULONG bytes)
{
    VD4_RESULT *r = c->r;
    static const UCHAR key[] = "VIDEO.VPU.";
    if (bytes <= 16)
        return;
    const UCHAR *s = (const UCHAR *)(p + 4);
    ULONG n = bytes - 16;
    if (n > sizeof(r->FwVersion))
        n = sizeof(r->FwVersion);
    for (ULONG i = 0; i < n; ++i)
        r->FwVersion[i] = s[i];
    for (ULONG i = 0; i + sizeof(key) - 1 < n; ++i) {
        ULONG k = 0;
        while (k < sizeof(key) - 1 && s[i + k] == key[k])
            ++k;
        if (k != sizeof(key) - 1)
            continue;
        ULONG at = i + k, major, minor, rev;
        if (!ParseNumber(s, n, &at, &major) || at >= n || s[at++] != '.')
            return;
        if (!ParseNumber(s, n, &at, &minor) || at >= n || s[at++] != '-')
            return;
        if (!ParseNumber(s, n, &at, &rev))
            return;
        r->FwRev = (major << 24) | ((minor & 0xFF) << 16) | (rev & 0xFFFF);
        r->Flags2 |= F2_VERSION_PARSED;
        /* Report the Linux EOS address for this firmware (vdec.c:569-580). No EOS is sent. */
        r->DrainAddr = (major == 1 && minor == 0 && rev <= 87) ? 0 : 0xdeadb000u;
        return;
    }
}

/* event_seq_changed (hfi_msgs.c:22-160); iris_hfi_gen1_read_changed_params (iris_hfi_gen1_response.c:15-151) */
static void ParseSeq(CTX *c, const uint32_t *p, ULONG bytes)
{
    VD4_RESULT *r = c->r;
    ULONG words = bytes / 4;
    r->SeqEvents++;
    r->SeqData1 = p[4];
    r->SeqProps = p[5];
    r->SeqUs = Since(c);
    for (ULONG i = 0; i < VD4_SEQ_RAW; ++i)
        r->SeqRaw[i] = 6 + i < words ? p[6 + i] : 0;
    r->Flags2 |= F2_SEQ_EVENT | F2_PROGRESS;
    if (p[4] == HFI_EVENT_DATA_SEQ_INSUFFICIENT)
        r->Flags2 |= F2_INSUFFICIENT;
    if (p[4] != HFI_EVENT_DATA_SEQ_SUFFICIENT && p[4] != HFI_EVENT_DATA_SEQ_INSUFFICIENT) {
        r->SeqParseEnd = 0xFFFF0001u;
        return;
    }
    ULONG n = p[5], at = 6;
    if (!n) {
        r->SeqParseEnd = 0xFFFF0002u;
        return;
    }
    while (n--) {
        if (at >= words) {
            r->SeqParseEnd = 0xFFFF0003u;
            return;
        }
        ULONG ptype = p[at++], need = 0;
        switch (ptype) {
        case HFI_PROPERTY_PARAM_FRAME_SIZE:
            need = 3;
            break; /* hfi_framesize {type, w, h} */
        case HFI_PROPERTY_PARAM_PROFILE_LEVEL_CURRENT:
            need = 2;
            break; /* {profile, level} */
        case HFI_PROPERTY_PARAM_VDEC_PIXEL_BITDEPTH:
            need = 2;
            break; /* {buffer_type, bit_depth} */
        case HFI_PROPERTY_PARAM_VDEC_PIC_STRUCT:
            need = 1;
            break; /* {progressive_only} */
        case HFI_PROPERTY_PARAM_VDEC_COLOUR_SPACE:
            need = 1;
            break; /* {colour_space} */
        case HFI_PROPERTY_CONFIG_VDEC_ENTROPY:
            need = 1;
            break;
        case HFI_PROPERTY_CONFIG_BUFFER_REQUIREMENTS:
            need = 8;
            break; /* hfi_buffer_requirements */
        case HFI_INDEX_EXTRADATA_INPUT_CROP:
            need = 7;
            break; /* {size, version, port, l, t, w, h} */
        case HFI_PROPERTY_PARAM_VDEC_DPB_COUNTS:
            need = 5;
            break; /* {..., fw_min_cnt} */
        default:
            need = 0;
            break; /* Linux: size_read = 0 */
        }
        if (at + need > words) {
            r->SeqParseEnd = 0xFFFF0004u;
            return;
        }
        const uint32_t *d = p + at;
        switch (ptype) {
        case HFI_PROPERTY_PARAM_FRAME_SIZE:
            r->SeqWidth = d[1];
            r->SeqHeight = d[2];
            break;
        case HFI_PROPERTY_PARAM_PROFILE_LEVEL_CURRENT:
            r->SeqProfile = d[0];
            r->SeqLevel = d[1];
            break;
        case HFI_PROPERTY_PARAM_VDEC_PIXEL_BITDEPTH:
            r->SeqBitDepth = d[1];
            break;
        case HFI_PROPERTY_PARAM_VDEC_PIC_STRUCT:
            r->SeqPicStruct = d[0];
            break;
        case HFI_PROPERTY_PARAM_VDEC_COLOUR_SPACE:
            r->SeqColour = d[0];
            break;
        case HFI_PROPERTY_CONFIG_BUFFER_REQUIREMENTS:
            r->SeqBufCountMin = d[4];
            break; /* count_min (6xx order) */
        case HFI_INDEX_EXTRADATA_INPUT_CROP:
            r->SeqCropW = d[5];
            r->SeqCropH = d[6];
            break;
        case HFI_PROPERTY_PARAM_VDEC_DPB_COUNTS:
            r->SeqDpbFwMin = d[4];
            break;
        default:
            break;
        }
        at += need;
    }
    r->SeqParseEnd = at * 4;
}

/* hfi_event_notify (hfi_msgs.c:225-280) and event_session_error (:195-223) */
static void HandleEvent(CTX *c, const uint32_t *p, ULONG bytes)
{
    VD4_RESULT *r = c->r;
    if (bytes < 24)
        return;
    ULONG id = p[3];
    if (!(r->Flags & F_EVENT)) {
        r->Flags |= F_EVENT;
        r->EventId = id;
        r->EventData1 = p[4];
    }
    switch (id) {
    case HFI_EVENT_SYS_ERROR:
        r->Flags |= F_SYS_ERROR;
        c->fatal = TRUE;
        break;
    case HFI_EVENT_SESSION_ERROR:
        r->SessionErrorCount++;
        r->SessionErrorData1 = p[4];
        r->SessionErrorData2 = p[5];
        switch (p[4]) {
        case 0x1012:
        case 0x1010:
        case 0x1008:
        case 0x1013: /* non-fatal in Linux (hfi_msgs.c:207-213) */
            break;
        default:
            r->Flags2 |= F2_SESSION_ERROR;
            c->sessionError = TRUE;
            break;
        }
        break;
    case HFI_EVENT_SESSION_SEQUENCE_CHANGED:
        ParseSeq(c, p, bytes);
        break;
    case HFI_EVENT_RELEASE_BUFFER_REFERENCE: /* {packet_buffer, extradata_buffer, output_tag} hfi_msgs.h:56-60 */
        r->ReleaseRefCount++;
        if (bytes >= 36 && p[8] < 32 &&
            c->opbHeld[p[8]]) { /* ext_event_data = {packet_buffer, extradata_buffer, output_tag} */
            c->opbHeld[p[8]] = FALSE;
            r->Flags2 |= F2_PROGRESS;
        }
        break;
    default:
        r->OtherEvents++;
        break;
    }
}

static void HandleMsg(CTX *c, const uint32_t *p, ULONG bytes)
{
    VD4_RESULT *r = c->r;
    ULONG type = p[1];
    if (bytes < 8)
        return;
    if (IsSessionMsg(type) && (bytes < 12 || p[2] != c->sid) && type != HFI_MSG_EVENT_NOTIFY) {
        r->OtherEvents += 0x10000; /* a session message that is not ours */
        return;
    }
    switch (type) {
    case HFI_MSG_SYS_INIT:
        if (bytes >= 16 && !(r->Flags & F_INIT_DONE)) { /* {hdr, error_type, num_properties, data} */
            r->Flags |= F_INIT_DONE;
            r->InitDoneError = p[2];
            r->InitDoneProps = p[3];
            r->InitDoneBytes = bytes;
            r->InitDoneUs = Since(c);
            if (p[2] == HFI_ERR_NONE)
                r->Flags |= F_INIT_DONE_OK;
        }
        break;
    case HFI_MSG_SYS_PROPERTY_INFO: /* {hdr, num_properties, property, data[]} hfi_msgs.h:113-118 */
        if (!(r->Flags & F_VERSION)) {
            r->Flags |= F_VERSION;
            r->VersionBytes = bytes;
            r->VersionUs = Since(c);
            if (bytes >= 16 && p[3] == HFI_PROPERTY_SYS_IMAGE_VERSION)
                ParseVersion(c, p, bytes);
        }
        break;
    case HFI_MSG_EVENT_NOTIFY:
        HandleEvent(c, p, bytes);
        break;
    case HFI_MSG_SESSION_PROPERTY_INFO: /* {shdr, num_properties, property, bufreq[]} (:234-239, :422-451) */
        if (bytes >= 20 && p[4] == HFI_PROPERTY_CONFIG_BUFFER_REQUIREMENTS) {
            ULONG n = (bytes - 20) / 32;
            r->FwReqBytes = bytes;
            r->FwReqUs = Since(c);
            r->FwReqCount = n;
            r->FwReqError = (bytes - 20) % 32;
            for (ULONG i = 0; i < n && i < VD4_FWREQ_MAX; ++i)
                for (ULONG k = 0; k < 8; ++k)
                    r->FwReq[i * 8 + k] = p[5 + i * 8 + k];
            if (n)
                r->Flags2 |= F2_FWREQ;
        }
        return;
    case HFI_MSG_SESSION_EMPTY_BUFFER: /* {shdr, error_type, offset, filled_len, input_tag, packet_buffer..} */
        if (bytes >= EBD_WORDS * 4) {
            r->EbdCount++;
            ULONG slot = NO_BUF;
            for (ULONG i = 0; i < INPUT_BUFS; ++i)
                if (c->inBusy[i] && BufDev(c, c->inFirst + i) == p[EBD_PACKET_BUFFER])
                    slot = i;
            if (slot != NO_BUF && c->inFrame[slot] == p[EBD_INPUT_TAG]) {
                c->inBusy[slot] = FALSE;
                r->InputsReturned++;
                if (p[EBD_ERROR])
                    r->InputErrors++;
            } else {
                r->BadReturns++;
            }
            if (!(r->Flags2 & F2_EBD)) {
                r->EbdError = p[EBD_ERROR];
                r->EbdFilled = p[EBD_FILLED_LEN];
                r->EbdUs = Since(c);
            }
            r->Flags2 |= F2_EBD | F2_PROGRESS;
        }
        break;
    case HFI_MSG_SESSION_FILL_BUFFER: /* hfi_msg_session_fbd_uncompressed_plane0_pkt, hfi_msgs.h:182-207 */
        if (bytes >= FBD_WORDS * 4) {
            r->FbdCount++;
            for (ULONG k = 0; k < FBD_WORDS; ++k)
                r->FbdLast[k] = p[k];
            if (p[FBD_FLAGS] & HFI_BUFFERFLAG_EOS)
                r->EosSeen++;
            if (p[FBD_STREAM_ID] == 1) {
                r->FbdOpbCount++;
                if (c->outWrite - c->outRead < OUT_MAX) {
                    for (ULONG k = 0; k < FBD_WORDS; ++k)
                        c->out[c->outWrite % OUT_MAX][k] = p[k];
                    c->outUs[c->outWrite % OUT_MAX] = Since(c);
                    c->outWrite++;
                    r->Flags2 |= F2_PROGRESS;
                } else {
                    r->BadReturns++;
                }
                if (p[FBD_FILLED_LEN] && !(r->Flags2 & F2_FBD_OPB)) {
                    for (ULONG k = 0; k < FBD_WORDS; ++k)
                        r->FbdOpb[k] = p[k];
                    r->FbdOpbUs = Since(c);
                    r->DecodeUs = c->etbUs ? (ULONG)(NowUs() - c->etbUs) : 0;
                    r->Flags2 |= F2_FBD_OPB;
                }
            } else {
                r->FbdDpbCount++;
            }
        }
        break;
    default:
        break;
    }
    /* the session "done" replies awaited here carry error_type in word 3 (hfi_msgs.h:62-251) */
    if (c->wantType == type && bytes >= 16) {
        c->got = TRUE;
        c->gotError = p[3];
    }
}

static void RecordBad(CTX *c, unsigned which, enum venus_queue_result res, const VENUS_RECV_DIAG *d)
{
    VD4_RESULT *r = c->r;
    if (r->BadRecvCount++)
        return;
    r->BadRecvFirstUs = Since(c);
    r->BadRecvFirst = (which << 8) | (ULONG)res;
    r->BadDiagSize = d->SizeWord;
    r->BadDiagCopied0 = d->Copied0;
    for (ULONG i = 0; i < VenusHeaderWords; ++i)
        r->BadDiagHeader[i] = d->Header[i];
    for (ULONG i = 0; i < 8; ++i)
        r->BadDiagRing[i] = d->Ring[i];
}

/* Drain one firmware-to-host queue (venus_isr_thread + venus_flush_debug_queue).
   Return TRUE on a persistent receive error at the same read index. */
static BOOLEAN DrainQueue(CTX *c, unsigned which)
{
    VD4_RESULT *r = c->r;
    for (ULONG n = 0; n < 512; ++n) {
        size_t bytes = 0;
        int notify = 0;
        VENUS_RECV_DIAG diag;
        RtlZeroMemory(&diag, sizeof(diag));
        enum venus_queue_result res = venus_queue_receive(c->q, which, c->rx, VenusPacketMax, &bytes, &notify, &diag);
        if (which == 1)
            r->LastRecv = (which << 8) | (ULONG)res; /* message queue only */
        if (res == VenusQueueEmpty) {
            c->nrActive[which] = FALSE;
            return FALSE;
        }
        if (res == VenusQueueDropped) { /* Linux: -EBADMSG, read = write, keep going */
            r->DroppedCount++;
            RecordBad(c, which, res, &diag);
            if (notify)
                SoftInt(c);
            continue;
        }
        if (res != VenusQueueOk) { /* NotReady / Invalid: nothing consumed, retry on the next poll */
            ULONG rd = diag.Header[12];
            ULONG64 now = NowUs();
            if (!c->nrActive[which] || c->nrRead[which] != rd) {
                c->nrActive[which] = TRUE;
                c->nrRead[which] = rd;
                c->nrSince[which] = now;
                RecordBad(c, which, res, &diag);
            } else if (now - c->nrSince[which] > NOT_READY_LIMIT_US) {
                r->Flags |= F_QUEUE_BAD;
                r->QueueBadUs = Since(c);
                return TRUE;
            }
            return FALSE;
        }
        if (c->nrActive[which]) {
            c->nrActive[which] = FALSE;
            r->BadRecvResolved++;
            r->Flags2 |= F2_NOT_READY_SEEN;
        }
        if (which == 2) {
            r->DbgCount++;
            r->DbgBytes += (ULONG)bytes;
            if (c->rx[1] == HFI_MSG_SYS_DEBUG)
                AppendDbgText(c, c->rx, (ULONG)bytes);
        } else {
            r->MsgCount++;
            r->MsgBytes += (ULONG)bytes;
            LogPkt(c, 0, 1, c->rx, (ULONG)bytes);
            HandleMsg(c, c->rx, (ULONG)bytes);
        }
        if (notify)
            SoftInt(c); /* firmware asked for tx space (tx_req) */
    }
    return FALSE;
}

/* Bounded poll (no ISR): clear A2H like venus_isr (hfi_venus.c:1132-1168, IRIS2 writes A2HSOFTINTCLR only), drain
   both queues, stop on the wanted reply, a Flags/Flags2 bit, SYS_ERROR, watchdog, a bad queue, or a deadline. */
ULONG WaitForEvents(CTX *c, ULONG ms, ULONG flagsMask, ULONG flags2Mask)
{
    VD4_RESULT *r = c->r;
    ULONG64 start = NowUs(), limit = start + (ULONG64)ms * 1000;
    if (limit > c->t0 + c->deadline)
        limit = c->t0 + c->deadline;
    for (;;) {
        r->MsgPolls++;
        ULONG status = ReadVenusReg(&c->io, WRAPPER_INTR_STATUS);
        r->LastIntrStatus = status;
        if (status & (INTR_A2HCPU | INTR_A2HWD)) {
            if (!r->IntrClears)
                r->FirstIntrStatus = status;
            WriteVenusReg(&c->io, CPU_CS_A2HSOFTINTCLR, 1);
            r->IntrClears++;
        }
        if (status & INTR_A2HWD) {
            r->Flags |= F_WATCHDOG;
            c->fatal = TRUE;
        }
        DSB();
        BOOLEAN bad = DrainQueue(c, 1);
        bad |= DrainQueue(c, 2);
        if (bad)
            c->fatal = TRUE;
        if (c->fatal)
            return PumpFatal;
        if (c->wantType && c->got)
            return PumpDone;
        if ((flagsMask && (r->Flags & flagsMask)) || (flags2Mask && (r->Flags2 & flags2Mask)))
            return PumpDone;
        ULONG64 now = NowUs();
        if (now >= c->t0 + c->deadline) {
            c->expired = TRUE;
            r->Flags2 |= F2_DEADLINE;
            if (!r->DeadlineHit)
                r->DeadlineHit = r->Stage;
            return PumpExpired;
        }
        if (now >= limit)
            return PumpTimeout;
        SleepMs(1);
    }
}

/* venus_iface_cmdq_write_nolock (hfi_venus.c:391-428): write, ring the doorbell if the firmware asked (rx_req). */
ULONG SendPacket(CTX *c, BOOLEAN sync)
{
    int notify = 0;
    ULONG bytes = c->tx[0];
    enum venus_queue_result res = venus_queue_send(c->q, c->tx, bytes, sync, &notify);
    if (res == VenusQueueFull) { /* 800 KiB ring: not expected; give the firmware 20 ms, retry once */
        WaitForEvents(c, 20, 0, 0);
        res = venus_queue_send(c->q, c->tx, bytes, sync, &notify);
    }
    LogPkt(c, 1, 0, c->tx, res == VenusQueueOk ? bytes : 0);
    if (res != VenusQueueOk)
        return VD4_ST_SEND;
    if (notify)
        SoftInt(c);
    return 0;
}

/* A synchronous command (Linux sync = true, then wait_session_msg): send, wait for `want` from our session. */
ULONG Request(CTX *c, ULONG want, ULONG ms)
{
    if (c->fatal || c->expired)
        return VD4_ST_FATAL;
    c->wantType = want;
    c->got = FALSE;
    c->gotError = 0;
    if (SendPacket(c, TRUE)) {
        c->wantType = 0;
        return VD4_ST_SEND;
    }
    ULONG p = WaitForEvents(c, ms, 0, 0);
    c->wantType = 0;
    if (c->got)
        return c->gotError;
    return p == PumpTimeout ? VD4_ST_TIMEOUT : VD4_ST_FATAL;
}

BOOLEAN Stopped(CTX *c) { return c->fatal || c->expired || c->sessionError; }

/* SESSION_SET_PROPERTY (no reply; errors arrive as session-error events). Returns 0 or VD4_ST_SEND. */
ULONG SetProperty(CTX *c, ULONG ptype, const uint32_t *payload, ULONG words)
{
    pkt_session_set_property(c->tx, c->sid, ptype, payload, words);
    return SendPacket(c, FALSE);
}

/* System initialization and firmware properties */
void SysInit(CTX *c)
{
    VD4_RESULT *r = c->r;
    ULONG k = StepBegin(c, VD4_STEP_SYS_INIT, TRUE);
    int notify = 0;
    pkt_sys_init(c->tx); /* venus_core_init (hfi_venus.c:1170-1197) */
    r->SysInitQueue = venus_queue_send(c->q, c->tx, c->tx[0], 0, &notify);
    r->SysInitNotify = (ULONG)notify;
    LogPkt(c, 1, 0, c->tx, c->tx[0]);
    if (r->SysInitQueue != VenusQueueOk) {
        StepEnd(c, k, VD4_ST_SEND, r->SysInitQueue);
        return;
    }
    r->Flags |= F_SYS_INIT_SENT;
    if (r->SysInitNotify)
        SoftInt(c);
    ULONG64 start = NowUs();
    ULONG p = WaitForEvents(c, 2000, F_INIT_DONE, 0);
    r->MsgElapsedUs = (ULONG)(NowUs() - start);
    StepEnd(c, k,
            (r->Flags & F_INIT_DONE) ? r->InitDoneError
            : p == PumpTimeout       ? VD4_ST_TIMEOUT
                                     : VD4_ST_FATAL,
            r->InitDoneUs);
    if (!(r->Flags & F_INIT_DONE))
        return;
    SetProgress(c, VD4_STEP_SYS_INIT, TRUE);

    /* pkt_sys_image_version (hfi_cmds.c:154-160) */
    k = StepBegin(c, VD4_STEP_IMAGE_VERSION, FALSE);
    pkt_sys_get_property(c->tx, HFI_PROPERTY_SYS_IMAGE_VERSION);
    r->VersionQueue = SendPacket(c, FALSE);
    if (!r->VersionQueue)
        WaitForEvents(c, 500, F_VERSION, 0);
    WaitForEvents(c, 20, 0, 0); /* anything published right behind it */
    StepEnd(c, k,
            r->VersionQueue            ? VD4_ST_SEND
            : (r->Flags & F_QUEUE_BAD) ? VD4_ST_FATAL
            : (r->Flags & F_VERSION)   ? 0
                                       : VD4_ST_TIMEOUT,
            r->FwRev);
}

void SysProps(CTX *c)
{
    VD4_RESULT *r = c->r;
    ULONG k = StepBegin(c, VD4_STEP_SYS_PROPS, TRUE), e = 0;
    pkt_sys_debug_config(c->tx, HFI_DEBUG_MODE_QUEUE, r->FwDebugMask); /* venus_sys_set_debug :859-869 */
    e |= SendPacket(c, FALSE);
    pkt_sys_power_control(c->tx, 0); /* venus_sys_set_power_control :899-910 */
    e |= SendPacket(c, FALSE);
    /* sm8250 has no ubwc_conf (core.c), so no UBWC_CONFIG (hfi_venus.c:967-972) */
    WaitForEvents(c, 20, 0, 0);
    StepEnd(c, k, e ? e : c->fatal ? VD4_ST_FATAL : 0, r->DbgCount);
    if (!e)
        r->Flags2 |= F2_SYS_PROPS;
}
