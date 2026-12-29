/* SPDX-License-Identifier: GPL-2.0-only */
/* One HFI 6xx decode session. No file input or display reordering.
   Consume requests from SrvNext and return linear NV12 through SrvDone.
   The capture format and size are set before the first packet, which may
   reconfigure them. A later sequence change fails; the caller opens a new session. */
#include "venus.h"
#include "op8venus.h"
#include "platform.h"
#include "hfi.h"
#include "session.h"
#include "core/bufsize.h"
#ifdef OP8_VENUS_PLANE_COPY
#include "core/copy_nv12.h"
#ifdef OP8_VP9_BATCH
#include "core/pair_tag.h"
#endif
#endif

#define SESSION_ID 0x56443401u /* any u32; Linux uses hash32_ptr(inst) (hfi_cmds.c:170) */
static const ULONG IntType[IntCount] = {
    /* intbuf_types_6xx order, helpers.c:332-338 */
    HFI_BUFFER_INTERNAL_SCRATCH, HFI_BUFFER_INTERNAL_SCRATCH_1, HFI_BUFFER_INTERNAL_SCRATCH_2,
    HFI_BUFFER_INTERNAL_PERSIST, HFI_BUFFER_INTERNAL_PERSIST_1,
};

/* ---- session buffers (4 KiB allocations in B and P) ----------------------------- */
static ULONG Alloc(CTX *c, ULONG type, ULONG size, ULONG tag)
{
    VD4_RESULT *r = c->r;
    ULONG aligned = (size + 0xFFF) & ~0xFFFu;
    const BOOLEAN pic = type == HFI_BUFFER_OUTPUT2; /* pictures live in the cached arena P */
    const VCM_ARENA *a = pic ? &c->v->P : &c->v->B;
    ULONG *bump = pic ? &c->pbump : &c->bump;
    if (!a->Va || !size || r->BufCount >= VD4_BUF_MAX || aligned > (ULONG)a->Bytes - *bump) {
        r->Flags2 |= F2_ALLOC_FAIL;
        return NO_BUF;
    }
    ULONG i = r->BufCount++;
    uint32_t *e = &r->BufTable[i * VD4_BUF_WORDS];
    e[0] = type;
    e[1] = (ULONG)a->Dev + *bump;
    e[2] = size;
    e[3] = tag;
    *bump += aligned;
    r->BufUsed = c->bump + c->pbump;
    return i;
}

ULONG BufDev(CTX *c, ULONG i) { return c->r->BufTable[i * VD4_BUF_WORDS + 1]; }

static ULONG BufSize(CTX *c, ULONG i) { return c->r->BufTable[i * VD4_BUF_WORDS + 2]; }

static volatile UCHAR *BufVa(CTX *c, ULONG i)
{
    const VCM_ARENA *a = c->r->BufTable[i * VD4_BUF_WORDS] == HFI_BUFFER_OUTPUT2 ? &c->v->P : &c->v->B;
    return a->Va + (BufDev(c, i) - (ULONG)a->Dev);
}

/* Host buffer sizes, Linux v6 (platform_get_bufreq helpers.c:619-665 -> bufreq_dec hfi_plat_bufs_v6.c:1182-1257):
   params width/height = the capture size (inst->width/height, height aligned to 32 by vdec_try_fmt_common
   vdec.c:211-212); split mode, 4 VPP pipes (core.c:1047). */
static ULONG IntSize(ULONG codec, ULONG which, ULONG w, ULONG h)
{
    if (codec == HFI_VIDEO_CODEC_H264)
        switch (which) {
        case IntScratch:
            return v6_h264_scratch(w, h);
        case IntScratch1:
            return v6_h264_scratch1(w, h, 1, 4);
        case IntPersist1:
            return v6_h264_persist1();
        default:
            return 0;
        }
    if (codec == HFI_VIDEO_CODEC_HEVC)
        switch (which) {
        case IntScratch:
            return v6_h265_scratch(w, h);
        case IntScratch1:
            return v6_h265_scratch1(w, h, 1, 4);
        case IntPersist1:
            return v6_h265_persist1();
        default:
            return 0;
        }
    switch (which) {
    case IntScratch:
        return v6_vp9_scratch(w, h);
    case IntScratch1:
        return v6_vp9_scratch1(w, h, 1, 4);
    case IntPersist1:
        return v6_vp9_persist1();
    default:
        return 0; /* SCRATCH_2 and PERSIST: bufreq size 0 for decoders -> skipped */
    }
}

/* Use any buffer requirements received in SESSION_PROPERTY_INFO, even without a query. */
static ULONG FwSize(CTX *c, ULONG type)
{
    VD4_RESULT *r = c->r;
    for (ULONG i = 0; i < r->FwReqCount && i < VD4_FWREQ_MAX; ++i)
        if (r->FwReq[i * 8] == type)
            return r->FwReq[i * 8 + 1];
    return 0;
}

/* ---- the decode session ------------------------------------------------------------------------------------- */
/* vdec_output_conf (vdec.c:748-871) for split mode: OPB = OUTPUT2 NV12, DPB = OUTPUT NV12_UBWC. */
static ULONG OutputConf(CTX *c, ULONG w, ULONG h)
{
    VD4_RESULT *r = c->r;
    ULONG e = 0;
    uint32_t a[10];
    /* venus_helper_get_work_mode helpers.c:1152-1172: mode 1 up to 3600 macroblocks, else 2 (both VPP stages) */
    a[0] = (V6_ALIGN(w, 16) / 16) * (V6_ALIGN(h, 16) / 16) <= 3600 ? VIDC_WORK_MODE_1 : VIDC_WORK_MODE_2;
    r->WorkMode = a[0];
    e |= SetProperty(c, HFI_PROPERTY_PARAM_WORK_MODE, a, 1);
    a[0] = HFI_BUFFER_OUTPUT2;
    a[1] = HFI_COLOR_FORMAT_NV12; /* set_raw_format(opb) helpers.c:1250-1280 */
    e |= SetProperty(c, HFI_PROPERTY_PARAM_UNCOMPRESSED_FORMAT_SELECT, a, 2);
    a[0] = HFI_BUFFER_OUTPUT2;
    a[1] = 2; /* set_format_constraints helpers.c:1189-1215 */
    a[2] = 128;
    a[3] = 8192;
    a[4] = 32;
    a[5] = 256; /* plane 0: stride x128, max 8192, height x32, align 256 */
    a[6] = 128;
    a[7] = 8192;
    a[8] = 16;
    a[9] = 256; /* plane 1: height x16 */
    e |= SetProperty(c, HFI_PROPERTY_PARAM_UNCOMPRESSED_PLANE_ACTUAL_CONSTRAINTS_INFO, a, 10);
    a[0] = HFI_BUFFER_OUTPUT;
    a[1] = 0; /* set_multistream(false, true) helpers.c:1282-1301, */
    e |=
        SetProperty(c, HFI_PROPERTY_PARAM_VDEC_MULTI_STREAM, a, 2); /* 3xx packer {type, enable} hfi_cmds.c:1147-1154 */
    a[0] = HFI_BUFFER_OUTPUT2;
    a[1] = 1;
    e |= SetProperty(c, HFI_PROPERTY_PARAM_VDEC_MULTI_STREAM, a, 2);
    a[0] = HFI_BUFFER_OUTPUT;
    a[1] = HFI_COLOR_FORMAT_NV12_UBWC; /* set_raw_format(dpb) */
    e |= SetProperty(c, HFI_PROPERTY_PARAM_UNCOMPRESSED_FORMAT_SELECT, a, 2);
    a[0] = HFI_BUFFER_OUTPUT2;
    a[1] = w;
    a[2] = h; /* set_output_resolution helpers.c:1137-1150 */
    e |= SetProperty(c, HFI_PROPERTY_PARAM_FRAME_SIZE, a, 3);
    a[0] = HFI_BUFFER_OUTPUT2;
    a[1] = c->opbSize; /* set_bufsize {type, size} helpers.c:1325-1334, */
    e |= SetProperty(c, HFI_PROPERTY_PARAM_BUFFER_SIZE_ACTUAL, a, 2); /* OUTPUT2 first (vdec.c:847-861) */
    a[0] = HFI_BUFFER_OUTPUT;
    a[1] = c->dpbSize;
    e |= SetProperty(c, HFI_PROPERTY_PARAM_BUFFER_SIZE_ACTUAL, a, 2);
    /* BUFFER_ALLOC_MODE (set_dyn_bufmode) is -ENOTSUPP on 4xx/6xx (hfi_cmds.c:1283-1290): not sent */
    c->width = w;
    c->height = h;
    return e;
}

/* venus_helper_set_num_bufs (helpers.c:1217-1248) with the 4xx packer {type, count_actual, count_min_host =
   count_actual} (hfi_cmds.c:1211-1219). Input 32 like iris (iris_hfi_gen1_command.c:888-899), outputs
   VB2_MAX_FRAME = 32 (vdec.c:1159-1161, 1063-1066). */
#define BUFS_TOLD 32u /* count we give the firmware for INPUT/OUTPUT/OUTPUT2; it sends this back as fw_min_cnt */

static ULONG NumBufs(CTX *c)
{
    ULONG e = 0;
    uint32_t a[3];
    a[0] = HFI_BUFFER_INPUT;
    a[1] = BUFS_TOLD;
    a[2] = BUFS_TOLD;
    e |= SetProperty(c, HFI_PROPERTY_PARAM_BUFFER_COUNT_ACTUAL, a, 3);
    a[0] = HFI_BUFFER_OUTPUT;
    a[1] = BUFS_TOLD;
    a[2] = BUFS_TOLD;
    e |= SetProperty(c, HFI_PROPERTY_PARAM_BUFFER_COUNT_ACTUAL, a, 3);
    a[0] = HFI_BUFFER_OUTPUT2;
    a[1] = BUFS_TOLD;
    a[2] = BUFS_TOLD;
    e |= SetProperty(c, HFI_PROPERTY_PARAM_BUFFER_COUNT_ACTUAL, a, 3);
    return e;
}

/* intbufs_set_buffer (helpers.c:233-290): one SET_BUFFERS per buffer, not synchronous. */
static ULONG SetInternal(CTX *c, ULONG which)
{
    ULONG i = c->intBuf[which];
    if (i == NO_BUF)
        return 0;
    pkt_session_set_buffers(c->tx, c->sid, IntType[which], BufSize(c, i), BufDev(c, i));
    ULONG s = SendPacket(c, FALSE);
    if (!s)
        c->intSet[which] = TRUE;
    return s;
}

/* intbufs_unset_buffers (helpers.c:292-318): RELEASE_BUFFERS with response_required, synchronous. */
static ULONG ReleaseInternal(CTX *c, ULONG which)
{
    ULONG i = c->intBuf[which];
    if (i == NO_BUF || !c->intSet[which])
        return 0;
    pkt_session_release_buffers(c->tx, c->sid, IntType[which], BufSize(c, i), BufDev(c, i), 1);
    ULONG s = Request(c, HFI_MSG_SESSION_RELEASE_BUFFERS, 500);
    c->intSet[which] = FALSE; /* Linux frees the memory whatever the answer */
    return s;
}

/* output_buffer_count (hfi_plat_bufs_v6.c:1157-1180): how many pictures of each kind (OUTPUT and OUTPUT2) the
 * decoder gets. */
static ULONG Pictures(ULONG codec)
{
    return codec == HFI_VIDEO_CODEC_H264   ? V6_H264_OUTPUT_MIN_COUNT
           : codec == HFI_VIDEO_CODEC_HEVC ? V6_H265_OUTPUT_MIN_COUNT
                                           : V6_VP9_OUTPUT_MIN_COUNT;
}

/* Only the cached OUTPUT2 pictures go in arena P. */
ULONG64 PlanPictures(ULONG codec, ULONG w, ULONG h)
{
    ULONG64 n =
        (ULONG64)Pictures(codec) * V6_ALIGN(v6_max(v6_nv12_bytes(w, V6_ALIGN(h, 32)), v6_nv12_bytes(w, h)), 4096);
    return (n + 0xFFFF) & ~0xFFFFULL;
}

/* Total for B and P, including 2 MiB for reconfiguration. */
ULONG64 PlanBytes(ULONG codec, ULONG w, ULONG h)
{
    ULONG h32 = V6_ALIGN(h, 32);
    ULONG64 n = 0x200000;
    for (ULONG k = 0; k < IntCount; ++k)
        n += V6_ALIGN(v6_max(IntSize(codec, k, w, h32), IntSize(codec, k, w, h)), 4096);
    n += (ULONG64)Pictures(codec) * V6_ALIGN(v6_max(v6_nv12_ubwc_bytes(w, h32), v6_nv12_ubwc_bytes(w, h)), 4096);
    n += (ULONG64)Pictures(codec) * V6_ALIGN(v6_max(v6_nv12_bytes(w, h32), v6_nv12_bytes(w, h)), 4096);
    n += (ULONG64)INPUT_BUFS * V6_ALIGN(v6_compressed_v4l2(w, h), 4096);
    return (n + 0xFFFF) & ~0xFFFFULL;
}

static ULONG AllocAll(CTX *c)
{
    VD4_RESULT *r = c->r;
    ULONG w = c->codedWidth, h = c->codedHeight, h32 = V6_ALIGN(h, 32);
    const ULONG pictures = Pictures(c->codec);
    r->LinuxSize[0] = IntSize(c->codec, IntScratch, w, h32);
    r->LinuxSize[1] = IntSize(c->codec, IntScratch1, w, h32);
    r->LinuxSize[2] = IntSize(c->codec, IntPersist1, w, h32);
    r->LinuxSize[3] = v6_nv12_bytes(w, h32);
    r->LinuxSize[4] = v6_nv12_ubwc_bytes(w, h32);
    r->LinuxSize[5] = v6_compressed_v4l2(w, h);
    r->LinuxSize[6] = v6_vp9_input_linux(w, h32);
    r->LinuxSize[7] = IntSize(c->codec, IntScratch, w, h);
    r->LinuxSize[8] = IntSize(c->codec, IntScratch1, w, h);
    r->LinuxSize[9] = 4;
    r->LinuxSize[10] = pictures;
    r->LinuxSize[11] = pictures;
    for (ULONG k = 0; k < IntCount; ++k) {
        ULONG size = v6_max3(IntSize(c->codec, k, w, h32), IntSize(c->codec, k, w, h), FwSize(c, IntType[k]));
        c->intBuf[k] = size ? Alloc(c, IntType[k], size, 0) : NO_BUF;
        if (size && c->intBuf[k] == NO_BUF)
            return 1;
    }
    c->dpbSize = v6_max3(r->LinuxSize[4], v6_nv12_ubwc_bytes(w, h), FwSize(c, HFI_BUFFER_OUTPUT));
    c->opbSize = v6_max3(r->LinuxSize[3], v6_nv12_bytes(w, h), FwSize(c, HFI_BUFFER_OUTPUT2));
    c->inputSize = r->LinuxSize[5]; /* the V4L2 default compressed sizeimage (Linux never tells the fw) */
    c->dpbFirst = r->BufCount;
    for (ULONG k = 0; k < pictures; ++k) /* dpb_out_tag from VB2_MAX_FRAME (helpers.c:214) */
        if (Alloc(c, HFI_BUFFER_OUTPUT, c->dpbSize, 32 + k) == NO_BUF)
            return 2;
    c->opbFirst = r->BufCount;
    for (ULONG k = 0; k < pictures; ++k)
        if (Alloc(c, HFI_BUFFER_OUTPUT2, c->opbSize, k) == NO_BUF)
            return 3;
    c->inFirst = r->BufCount;
    for (ULONG k = 0; k < INPUT_BUFS; ++k)
        if (Alloc(c, HFI_BUFFER_INPUT, c->inputSize, k) == NO_BUF)
            return 4;
    r->DpbCount = r->OpbCount = pictures;
    DSB();
    return 0;
}

/* venus_helper_queue_dpb_bufs (helpers.c:103-160) then venus_helper_process_initial_cap_bufs: FTB stream 0 for
   the DPB (OUTPUT), stream 1 for the OPB (OUTPUT2) (pkt_session_ftb hfi_cmds.c:313-337). */
static ULONG QueueOutputs(CTX *c)
{
    VD4_RESULT *r = c->r;
    for (ULONG k = 0; k < r->DpbCount; ++k) {
        ULONG i = c->dpbFirst + k;
        pkt_session_ftb(c->tx, c->sid, 0, BufSize(c, i), 32 + k, BufDev(c, i));
        if (SendPacket(c, FALSE))
            return VD4_ST_SEND;
        r->DpbQueued++;
    }
    for (ULONG k = 0; k < r->OpbCount; ++k) {
        ULONG i = c->opbFirst + k;
        CacheSync(c, BufVa(c, i), BufSize(c, i)); /* no dirty line may be written back over a picture later */
        pkt_session_ftb(c->tx, c->sid, 1, BufSize(c, i), k, BufDev(c, i));
        if (SendPacket(c, FALSE))
            return VD4_ST_SEND;
        r->OpbQueued++;
        c->opbFw[k] = TRUE;
    }
    r->Flags2 |= F2_OUTPUTS_QUEUED;
    return 0;
}

/* Submit one packet. A hidden VP9 frame also needs a show_existing_frame
   packet to return its picture. DPBs stay with the firmware until flush
   (vdec.c:1051, 1127). */
static ULONG SendFrame(CTX *c)
{
    VD4_RESULT *r = c->r;
    const uint8_t *data;
    uint32_t size;
    ULONG slot = NO_BUF;
    for (ULONG i = 0; i < INPUT_BUFS && slot == NO_BUF; ++i)
        if (!c->inBusy[i])
            slot = i;
    if (slot == NO_BUF)
        return 20;
    SRV_REQ *q = c->req;
    if (!q || c->reqSent >= q->packets)
        return 21;
    data = c->reqSent ? &q->showByte : q->data;
    size = c->reqSent ? 1 : q->size;
#ifdef OP8_VP9_BATCH
    /* Enqueue the visible input before the first wait
     * for the preceding hidden/show returns. Keep the original slot checks. */
    if (q->nextData && c->reqSent==2) {data=q->nextData;size=q->nextSize;}
#endif
    if (size > c->inputSize)
        return 22;
    ULONG buf = c->inFirst + slot;
    RtlCopyMemory((PVOID)BufVa(c, buf), data, size);
    DSB();
    c->inBusy[slot] = TRUE;
    c->inFrame[slot] = c->nextFrame;
    c->sentUs = Since(c);
    pkt_session_etb(c->tx, c->sid, 0, c->inputSize, size, c->nextFrame, BufDev(c, buf));
    if (SendPacket(c, FALSE))
        return 23;
#ifdef OP8_VP9_TIMELINE
    /* Timestamp packet handoff, including the separate VP9 show packet. */
    if(q->clocks[0][0])q->clocks[c->reqSent==2][c->reqSent==1?5:4]=
        (ULONG64)KeQueryPerformanceCounter(NULL).QuadPart;
#endif
    c->nextFrame++;
    c->reqSent++;
    r->InputsSent++;
    r->InputBytes += size;
    ULONG busy = 0;
    for (ULONG i = 0; i < INPUT_BUFS; ++i)
        busy += c->inBusy[i];
    if (busy > r->MaxInputs)
        r->MaxInputs = busy;
    return 0;
}

static ULONG Requeue(CTX *c, ULONG k)
{
    ULONG i = c->opbFirst + k;
    pkt_session_ftb(c->tx, c->sid, 1, BufSize(c, i), k, BufDev(c, i));
    if (SendPacket(c, FALSE))
        return 30;
    c->opbFw[k] = TRUE;
    c->r->Requeued++;
    return 0;
}

/* Take the next request. The session deadline moves along: it bounds each request, not the life of the decoder. */
static BOOLEAN ServeWait(CTX *c)
{
    SRV_REQ *q = SrvNext(c);
    if (!q)
        return FALSE;
    c->req = q;
    c->reqSent = 0;
    c->reqFirst = c->nextFrame;
    c->reqOut = c->outRead;
    q->picture = q->corrupt = FALSE;
    c->deadline = NowUs() - c->t0 + 6000000;
    return TRUE;
}

/* Output buffer k -> the caller's NV12. The device is not coherent: the lines the CPU may have fetched meanwhile go
 * first. */
static void CopyPicture(CTX *c, ULONG k, SRV_REQ *q)
{
    VD4_RESULT *r = c->r;
    ULONG stride = v6_nv12_y_stride(c->width), w = c->codedWidth, h = c->codedHeight;
    ULONG chroma = stride * v6_nv12_y_scanlines(c->height);
    volatile UCHAR *base = BufVa(c, c->opbFirst + k);
    ULONG64 t = NowUs();
#ifdef OP8_VP9_TIMELINE
    ULONG64 *clock=c->req->clocks[q->out!=c->req->out];
    if(clock[0])clock[6]=(ULONG64)KeQueryPerformanceCounter(NULL).QuadPart;
#endif
    CacheSync(c, base, stride * h);
    CacheSync(c, base + chroma, stride * (h / 2));
    ULONG sync = (ULONG)(NowUs() - t);
#ifdef OP8_VP9_TIMELINE
    if(clock[0])clock[7]=(ULONG64)KeQueryPerformanceCounter(NULL).QuadPart;
#endif
    /* Keep the two cache synchronizations above
     * and the exact firmware UV offset. One copy per plane only for tightly
     * packed UHD VP9. Leave the original paths for the other profiles. */
#ifdef OP8_VENUS_PLANE_COPY
    if (c->codec == HFI_VIDEO_CODEC_VP9 && w >= 3840 && h >= 2160 &&
        stride == w && q->pitch == w) {
        op8_copy_nv12(q->out, q->pitch, (const UCHAR *)base, stride, chroma, w, h);
    } else
#endif
    for (ULONG y = 0; y < h + h / 2; ++y) {
        ULONG at = y < h ? y * stride : chroma + (y - h) * stride;
        RtlCopyMemory(q->out + (SIZE_T)y * q->pitch, (const VOID *)(base + at), w);
    }
#ifdef OP8_VP9_TIMELINE
    if(clock[0])clock[8]=(ULONG64)KeQueryPerformanceCounter(NULL).QuadPart;
#endif
    ULONG all = (ULONG)(NowUs() - t);
    r->SyncSumUs += sync;
    if (sync > r->SyncMaxUs)
        r->SyncMaxUs = sync;
    r->CopySumUs += all;
    if (all > r->CopyMaxUs)
        r->CopyMaxUs = all;
}

/* Only the last input tag of the request selects a picture for the caller. */
static ULONG TakeServed(CTX *c, const uint32_t *f)
{
    VD4_RESULT *r = c->r;
    SRV_REQ *q = c->req;
    ULONG k = f[FBD_OUTPUT_TAG], flags = f[FBD_FLAGS], filled = f[FBD_FILLED_LEN];
    if (k >= r->OpbCount || k >= 32 || !c->opbFw[k] || f[FBD_PACKET_BUFFER] != BufDev(c, c->opbFirst + k)) {
        r->BadReturns++;
        return 40;
    }
#ifdef OP8_VP9_BATCH
    unsigned part=Op8VRefOnly;
    if(q->nextData) {
        part=op8v_match_tag(c->reqFirst,f[FBD_INPUT_TAG],c->reqSent,
                            !filled && (flags&HFI_BUFFERFLAG_DROP_FRAME),&q->seen);
        if(part==Op8VBadReturn) {r->BadReturns++;return 40;}
    }
#endif
    c->opbFw[k] = FALSE;
    if (flags & HFI_BUFFERFLAG_EOS)
        return 55; /* we never send one */
    if (flags & HFI_BUFFERFLAG_DROP_FRAME)
        r->DroppedOutputs++;
    if (filled && !(flags & HFI_BUFFERFLAG_DROP_FRAME)) {
        if (f[FBD_FRAME_WIDTH] != c->codedWidth || f[FBD_FRAME_HEIGHT] != c->codedHeight || f[FBD_OFFSET] ||
            filled > BufSize(c, c->opbFirst + k))
            return 42;
        r->Outputs++;
#ifdef OP8_VP9_BATCH
        /* Storage and consumer identity are independent of the OPB index. */
        if(q->nextData) {
            if (part==Op8VShowRef || part==Op8VShowNext) {
                SRV_REQ view=*q;
                if(part==Op8VShowNext) view.out=q->nextOut;
                CopyPicture(c,k,&view);
                BOOLEAN damage=(flags&HFI_BUFFERFLAG_DATACORRUPT)!=0;
                if(part==Op8VShowNext) {q->nextPicture=TRUE;q->nextCorrupt=damage;}
                else {q->picture=TRUE;q->corrupt=damage;}
                if(damage) r->CorruptOutputs++;
            }
        } else
#endif
        if (f[FBD_INPUT_TAG] == c->reqFirst + q->packets - 1) {
            CopyPicture(c, k, q);
            q->picture = TRUE;
            if (flags & HFI_BUFFERFLAG_DATACORRUPT) {
                q->corrupt = TRUE;
                r->CorruptOutputs++;
            }
        }
    } else {
        r->EmptyOutputs++;
    }
    if (flags & HFI_BUFFERFLAG_READONLY) {
        c->opbHeld[k] = TRUE;
        r->HeldOutputs++;
        return 0;
    }
    return Requeue(c, k);
}

/* Expect one return per packet, including dropped outputs. Zero means
   the request finished. A protocol error ends the session. */
static ULONG ServeOne(CTX *c, ULONG sequence)
{
    VD4_RESULT *r = c->r;
    SRV_REQ *q = c->req;
    ULONG e;
    for (;;) {
        while (c->outRead != c->outWrite) {
            uint32_t f[FBD_WORDS];
            for (ULONG k = 0; k < FBD_WORDS; ++k)
                f[k] = c->out[c->outRead % OUT_MAX][k];
            ULONG lat = c->outUs[c->outRead % OUT_MAX] - c->sentUs;
            c->outRead++;
            if (c->reqSent == q->packets && c->outRead - c->reqOut == q->packets &&
                c->reqFirst) { /* send of the last packet -> its output */
                if (!r->LatCount || lat < r->LatMinUs)
                    r->LatMinUs = lat;
                if (lat > r->LatMaxUs)
                    r->LatMaxUs = lat;
                r->LatSumUs += lat;
                r->LatCount++;
            }
            e = TakeServed(c, f);
            if (e)
                return e;
        }
        for (ULONG k = 0; k < r->OpbCount && k < 32; ++k)
            if (!c->opbHeld[k] && !c->opbFw[k] && (e = Requeue(c, k)) != 0)
                return e;
        if (c->outRead - c->reqOut >= q->packets)
            return 0;
        while (c->reqSent < q->packets) {
            e = SendFrame(c);
            if (e == 20)
                break;
            if (e)
                return e;
        }
        if (c->outRead != c->outWrite)
            continue;
        r->Flags2 &= ~F2_PROGRESS;
        ULONG p = WaitForEvents(c, 2000, 0, F2_PROGRESS);
        if (Stopped(c))
            return 51;
        if (r->SeqEvents != sequence)
            return 53; /* any sequence event after start-up requires a new session */
        if (p != PumpDone)
            return 52;
        if (r->BadReturns)
            return 54;
    }
}

static ULONG ServiceLoop(CTX *c)
{
    VD4_RESULT *r = c->r;
    const ULONG sequence = r->SeqEvents;
    do {
        ULONG e = ServeOne(c, sequence);
        SRV_REQ *q = c->req;
        if (e)
            return e; /* Session() answers the request */
        c->req = NULL;
#ifdef OP8_VP9_BATCH
        if (q->nextData) {
            if(q->seen!=7 || c->reqSent!=3 || c->outRead-c->reqOut!=3) {
                r->BadReturns++;
                SrvDone(c,q,STATUS_UNSUCCESSFUL);
                return 40;
            }
            r->Served+=2;
            r->ServeNoPicture+=!q->picture+!q->nextPicture;
            SrvDone(c,q,STATUS_SUCCESS);
            continue;
        }
#endif
        r->Served++;
        if (!q->picture)
            r->ServeNoPicture++;
        SrvDone(c, q, !q->picture ? STATUS_NO_DATA_DETECTED : q->corrupt ? STATUS_DATA_ERROR : STATUS_SUCCESS);
    } while (ServeWait(c));
    return 0; /* CLOSE requested. Teardown flushes outstanding buffers. */
}

/* Sequence-change reconfigure, vdec_start_capture (vdec.c:1040-1110): output_conf, set_num_bufs, intbufs_realloc
   (helpers.c:377-418: release every non-persist internal buffer with a response, then set SCRATCH/_1/_2 again),
   then (caller) SESSION_CONTINUE and the DPB/OPB FTBs. VP9 DPB count stays 11 (vdec.c:1513-1516). */
static void Reconfigure(CTX *c)
{
    VD4_RESULT *r = c->r;
    ULONG w = r->SeqWidth ? r->SeqWidth : c->codedWidth, h = r->SeqHeight ? r->SeqHeight : c->codedHeight;
    if (w < 128)
        w = 128; /* vdec_try_fmt_common clamp to the v6 VP9 minimum (hfi_platform_v6.c:90-91) */
    if (h < 128)
        h = 128;
    ULONG h32 = V6_ALIGN(h, 32);
    ULONG k = StepBegin(c, VD4_STEP_RECONFIG, TRUE);
    r->ReconfigCount++;
    ULONG need = v6_max(v6_nv12_bytes(w, h32), v6_nv12_bytes(w, h));
    ULONG needDpb = v6_max(v6_nv12_ubwc_bytes(w, h32), v6_nv12_ubwc_bytes(w, h));
    if (need > c->opbSize || needDpb > c->dpbSize) { /* stop setup if the initial allocation is too small */
        StepEnd(c, k, VD4_ST_FAILED, need);
        r->Flags2 |= F2_ALLOC_FAIL;
        return;
    }
    ULONG e = OutputConf(c, w, h32);
    e |= NumBufs(c);
    StepEnd(c, k, e, (w << 16) | h32);
    if (e || Stopped(c))
        return;
    r->Flags2 |= F2_RECONFIG;
    k = StepBegin(c, VD4_STEP_REALLOC, FALSE);
    ULONG first = 0, done = 0;
    for (ULONG which = 0; which < IntCount && !Stopped(c); ++which) {
        if (IntType[which] == HFI_BUFFER_INTERNAL_PERSIST || IntType[which] == HFI_BUFFER_INTERNAL_PERSIST_1)
            continue;
        ULONG s = ReleaseInternal(c, which);
        if (s && !first)
            first = s;
    }
    for (ULONG which = IntScratch; which <= IntScratch2 && !Stopped(c); ++which) {
        ULONG size = v6_max(IntSize(c->codec, which, w, h32), FwSize(c, IntType[which]));
        if (!size)
            continue;
        if (c->intBuf[which] == NO_BUF || BufSize(c, c->intBuf[which]) < size) {
            c->intBuf[which] = Alloc(c, IntType[which], size, 1);
            if (c->intBuf[which] == NO_BUF) {
                if (!first)
                    first = VD4_ST_FAILED;
                break;
            }
        }
        ULONG s = SetInternal(c, which);
        if (s && !first)
            first = s;
        ++done;
    }
    if (first)
        r->Flags2 |= F2_ALLOC_FAIL;
    r->ReallocCount++;
    StepEnd(c, k, Stopped(c) && !first ? VD4_ST_FATAL : first, done);
}

static void Teardown(CTX *c, BOOLEAN inited, BOOLEAN loaded, BOOLEAN started)
{
    VD4_RESULT *r = c->r;
    ULONG k, s;
    BOOLEAN abort = c->sessionError;
    c->deadline = NowUs() - c->t0 + 12000000; /* a session may have run for hours */
    c->expired = FALSE;
    if (!inited)
        return;
    if (r->Flags & (F_QUEUE_BAD | F_SYS_ERROR | F_WATCHDOG)) { /* cannot talk to the firmware: PAS shutdown next */
        StepSkip(c, VD4_STEP_SESSION_END, r->Flags & (F_QUEUE_BAD | F_SYS_ERROR | F_WATCHDOG));
        return;
    }
    if (started) { /* vdec_stop_output / vdec_stop_capture: hfi_session_flush(HFI_FLUSH_ALL, true) */
        k = StepBegin(c, VD4_STEP_FLUSH, TRUE);
        pkt_session_flush(c->tx, c->sid, HFI_FLUSH_ALL);
        s = r->FlushError = Request(c, HFI_MSG_SESSION_FLUSH, 1000);
        StepEnd(c, k, s, r->FbdCount);
        if (!s)
            r->Flags2 |= F2_FLUSHED;
        WaitForEvents(c, 20, 0, 0);             /* late buffer returns */
        k = StepBegin(c, VD4_STEP_STOP, FALSE); /* vdec_session_release (vdec.c:1312-1342) */
        pkt_session_cmd(c->tx, HFI_CMD_SESSION_STOP, c->sid);
        s = r->StopError = Request(c, HFI_MSG_SESSION_STOP, 1000);
        StepEnd(c, k, s, 0);
        if (!s)
            r->Flags2 |= F2_STOPPED;
        else
            abort = TRUE;
    }
    if (loaded) {
        k = StepBegin(c, VD4_STEP_RELEASE_RES, FALSE);
        pkt_session_cmd(c->tx, HFI_CMD_SESSION_RELEASE_RESOURCES, c->sid);
        s = r->ReleaseResError = Request(c, HFI_MSG_SESSION_RELEASE_RESOURCES, 1000);
        StepEnd(c, k, s, 0);
        if (!s)
            r->Flags2 |= F2_RELEASED;
        else
            abort = TRUE;
    }
    k = StepBegin(c, VD4_STEP_RELEASE_BUFS, TRUE); /* venus_helper_intbufs_free */
    ULONG first = 0, count = 0;
    for (ULONG which = 0; which < IntCount; ++which) {
        if (!c->intSet[which])
            continue;
        s = ReleaseInternal(c, which);
        ++count;
        if (s && !first)
            first = s;
    }
    r->ReleaseBufError = first;
    StepEnd(c, k, first, count);
    if (!first)
        r->Flags2 |= F2_BUFS_RELEASED;
    else
        abort = TRUE;
    k = StepBegin(c, VD4_STEP_SESSION_END, FALSE); /* hfi_session_deinit */
    pkt_session_cmd(c->tx, HFI_CMD_SYS_SESSION_END, c->sid);
    s = r->EndError = Request(c, HFI_MSG_SYS_SESSION_END, 1000);
    StepEnd(c, k, s, 0);
    if (!s)
        r->Flags2 |= F2_ENDED;
    else
        abort = TRUE;
    if (abort && !(r->Flags & (F_QUEUE_BAD | F_SYS_ERROR | F_WATCHDOG))) { /* hfi_session_abort */
        k = StepBegin(c, VD4_STEP_ABORT, FALSE);
        pkt_session_cmd(c->tx, HFI_CMD_SYS_SESSION_ABORT, c->sid);
        s = r->AbortError = Request(c, HFI_MSG_SYS_SESSION_ABORT, 1000);
        StepEnd(c, k, s, 0);
        if (!s)
            r->Flags2 |= F2_ABORTED;
    }
}

/* fw_min_cnt can echo BUFS_TOLD even with 11 VP9 DPBs (vdec.c:1513-1516).
   Check it against the advertised count and the OPB minimum against our pool.
   An HEVC size is a multiple of the smallest coding block (8), so the firmware may name it rounded up. That is fine as
   long as the buffers come out the same: 16 in width (stride 128), 32 in height. Interlace is only a hint in HEVC. */
static BOOLEAN SequenceFits(CTX *c)
{
    const VD4_RESULT *r = c->r;
    const BOOLEAN hevc = c->codec == HFI_VIDEO_CODEC_HEVC;
    return r->SeqWidth >= c->codedWidth && r->SeqWidth <= (hevc ? V6_ALIGN(c->codedWidth, 16) : c->codedWidth) &&
           r->SeqHeight >= c->codedHeight && r->SeqHeight <= (hevc ? V6_ALIGN(c->codedHeight, 32) : c->codedHeight) &&
           !r->SeqBitDepth && r->SeqParseEnd < 0xffff0000u &&
           (c->codec != HFI_VIDEO_CODEC_H264 || r->SeqPicStruct) && /* PIC_STRUCT 1 = progressive only */
           r->SeqDpbFwMin <= BUFS_TOLD && r->SeqBufCountMin <= r->OpbCount;
}

void Session(CTX *c)
{
    VD4_RESULT *r = c->r;
    BOOLEAN inited = FALSE, loaded = FALSE, started = FALSE;
    ULONG k, s, e;
    uint32_t a[4];
    c->sid = SESSION_ID;
    r->SessionId = c->sid;
    for (ULONG i = 0; i < IntCount; ++i)
        c->intBuf[i] = NO_BUF;

    /* hfi_session_init -> pkt_session_init (hfi_cmds.c:162-175), synchronous */
    k = StepBegin(c, VD4_STEP_SESSION_INIT, TRUE);
    pkt_session_init(c->tx, c->sid, VIDC_SESSION_TYPE_DEC, c->codec);
    s = r->SessionInitError = Request(c, HFI_MSG_SYS_SESSION_INIT, 1000);
    StepEnd(c, k, s, 0);
    if (s)
        goto teardown;
    inited = TRUE;
    r->Flags2 |= F2_SESSION;

    /* FRAME_SIZE(INPUT) uses the coded dimensions (iris_hfi_gen1_command.c:789-813), VIDEOCORES_USAGE core 1
       (pm_helpers.c:774-832 decide_core legacy, iris :815-822), CONCEAL_COLOR (vdec.c:716-723, default 0x8000800010
       vdec_ctrls.c:179-180 packed by hfi_cmds.c:1242-1251), WORK_ROUTE = num_vpp_pipes 4 (vdec.c:730-743,
       core.c:1047, hfi_cmds.c 6xx packer) */
    k = StepBegin(c, VD4_STEP_CONFIG_INPUT, FALSE);
    e = 0;
    a[0] = HFI_BUFFER_INPUT;
    a[1] = c->codedWidth;
    a[2] = c->codedHeight;
    e |= SetProperty(c, HFI_PROPERTY_PARAM_FRAME_SIZE, a, 3);
    a[0] = VIDC_CORE_ID_1;
    e |= SetProperty(c, HFI_PROPERTY_CONFIG_VIDEOCORES_USAGE, a, 1);
    a[0] = 0x808010u;   /* 8-bit: Y 0x10, Cb 0x80, Cr 0x80 */
    a[1] = 0x08020010u; /* 10-bit packed as by vdec_set_properties */
    e |= SetProperty(c, HFI_PROPERTY_PARAM_VDEC_CONCEAL_COLOR, a, 2);
    /* DXVA hands over pictures in decode order and shows them itself, so the firmware must not reorder
     * (vdec_set_properties, vdec.c:701-708) */
    if (c->codec != HFI_VIDEO_CODEC_VP9) {
        a[0] = HFI_OUTPUT_ORDER_DECODE;
        e |= SetProperty(c, HFI_PROPERTY_PARAM_VDEC_OUTPUT_ORDER, a, 1);
    }
    a[0] = 4;
    e |= SetProperty(c, HFI_PROPERTY_PARAM_WORK_ROUTE, a, 1);
    StepEnd(c, k, e, 0);
    if (e)
        goto teardown;

    /* Linux capture height rounds up to 32 lines */
    c->dpbSize = v6_nv12_ubwc_bytes(c->codedWidth, V6_ALIGN(c->codedHeight, 32));
    c->opbSize = v6_nv12_bytes(c->codedWidth, V6_ALIGN(c->codedHeight, 32));
    k = StepBegin(c, VD4_STEP_CONFIG_OUTPUT, FALSE);
    e = OutputConf(c, c->codedWidth, V6_ALIGN(c->codedHeight, 32));
    StepEnd(c, k, e, (c->width << 16) | c->height);
    if (e)
        goto teardown;
    k = StepBegin(c, VD4_STEP_NUM_BUFS, FALSE);
    e = NumBufs(c);
    WaitForEvents(c, 30, 0, 0); /* let any session-error event for the properties arrive */
    StepEnd(c, k, e ? e : Stopped(c) ? VD4_ST_FATAL : 0, r->SessionErrorCount);
    r->Flags2 |= F2_CONFIGURED;
    if (e || Stopped(c))
        goto teardown;

    k = StepBegin(c, VD4_STEP_ALLOC, FALSE);
    s = AllocAll(c);
    StepEnd(c, k, s ? VD4_ST_FAILED : 0, s ? s : r->BufUsed);
    if (s)
        goto teardown;

    k = StepBegin(c, VD4_STEP_SET_BUFFERS, FALSE); /* venus_helper_intbufs_alloc order, helpers.c:340-369 */
    e = 0;
    for (ULONG which = 0; which < IntCount; ++which)
        e |= SetInternal(c, which);
    StepEnd(c, k, e, r->BufCount);
    if (e)
        goto teardown;
    r->Flags2 |= F2_BUFS_SET;

    k = StepBegin(c, VD4_STEP_LOAD_RES, TRUE);
    pkt_session_cmd(c->tx, HFI_CMD_SESSION_LOAD_RESOURCES, c->sid);
    s = r->LoadResError = Request(c, HFI_MSG_SESSION_LOAD_RESOURCES, 1000);
    StepEnd(c, k, s, r->SessionErrorCount);
    if (s != VD4_ST_SEND && s != VD4_ST_FATAL)
        loaded = TRUE; /* also on timeout: release it in the teardown */
    if (s || Stopped(c))
        goto teardown;
    r->Flags2 |= F2_LOADED;

    k = StepBegin(c, VD4_STEP_START, TRUE);
    pkt_session_cmd(c->tx, HFI_CMD_SESSION_START, c->sid);
    s = r->StartError = Request(c, HFI_MSG_SESSION_START, 1000);
    StepEnd(c, k, s, r->SessionErrorCount);
    if (s != VD4_ST_SEND && s != VD4_ST_FATAL)
        started = TRUE;
    if (s || Stopped(c))
        goto teardown;
    r->Flags2 |= F2_STARTED;

    if (!ServeWait(c))
        goto teardown; /* closed before the first frame */
    /* venus_helper_process_initial_out_bufs -> pkt_session_etb_decoder (hfi_cmds.c:264-285) */
    k = StepBegin(c, VD4_STEP_ETB, TRUE);
    c->etbUs = NowUs();
    s = SendFrame(c); /* only the first packet: the rest follow once the outputs are queued */
    StepEnd(c, k, s, r->InputBytes);
    if (s)
        goto teardown;
    r->Flags2 |= F2_ETB;

    k = StepBegin(c, VD4_STEP_WAIT_EVENT, FALSE);
    s = WaitForEvents(c, 1500, 0, F2_SEQ_EVENT | F2_FBD_OPB);
    StepEnd(c, k,
            s == PumpDone      ? 0
            : s == PumpTimeout ? VD4_ST_TIMEOUT
                               : VD4_ST_FATAL,
            (r->Flags2 & F2_SEQ_EVENT) ? r->SeqData1 : r->EbdCount);
    if (Stopped(c))
        goto teardown;
    SetProgress(c, VD4_STEP_WAIT_EVENT, TRUE);

    if (r->Flags2 & F2_SEQ_EVENT) {
        if (!SequenceFits(c)) {
            r->Flags2 |= F2_ALLOC_FAIL;
            goto teardown;
        }
        Reconfigure(c);
        if (Stopped(c) || !(r->Flags2 & F2_RECONFIG) || (r->Flags2 & F2_ALLOC_FAIL))
            goto teardown;
        k = StepBegin(c, VD4_STEP_CONTINUE, FALSE); /* hfi_session_continue: venus_session_cmd(.., false) */
        pkt_session_cmd(c->tx, HFI_CMD_SESSION_CONTINUE, c->sid);
        s = SendPacket(c, FALSE);
        StepEnd(c, k, s, 0);
        if (s)
            goto teardown;
        r->ContinueSent++;
    }
    k = StepBegin(c, VD4_STEP_FTB, TRUE);
    s = QueueOutputs(c);
    StepEnd(c, k, s, (r->DpbQueued << 16) | r->OpbQueued);
    if (s)
        goto teardown;
    if (c->req->packets > 1 && SendFrame(c))
        goto teardown; /* a hidden first frame: ask for its picture too */

    {
        BOOLEAN hadEvent = (r->Flags2 & F2_SEQ_EVENT) != 0;
        k = StepBegin(c, VD4_STEP_WAIT_PICTURE, FALSE);
        s = WaitForEvents(c, 2000, 0, F2_FBD_OPB | (hadEvent ? 0 : F2_SEQ_EVENT));
        StepEnd(c, k, s == PumpDone ? 0 : s == PumpTimeout ? VD4_ST_TIMEOUT : VD4_ST_FATAL, r->FbdCount);
        if (!hadEvent && (r->Flags2 & F2_SEQ_EVENT) && !(r->Flags2 & F2_FBD_OPB) && !Stopped(c)) {
            /* the event came only after the outputs were queued: they already have the sizes it asks for, so
               only resume (hfi_session_continue) and keep waiting */
            if (!SequenceFits(c)) {
                r->Flags2 |= F2_ALLOC_FAIL;
                goto teardown;
            }
            k = StepBegin(c, VD4_STEP_CONTINUE, TRUE);
            pkt_session_cmd(c->tx, HFI_CMD_SESSION_CONTINUE, c->sid);
            s = SendPacket(c, FALSE);
            StepEnd(c, k, s, 2);
            if (!s)
                r->ContinueSent++;
            k = StepBegin(c, VD4_STEP_WAIT_PICTURE, FALSE);
            s = WaitForEvents(c, 2000, 0, F2_FBD_OPB);
            StepEnd(c, k, s == PumpDone ? 0 : s == PumpTimeout ? VD4_ST_TIMEOUT : VD4_ST_FATAL, r->FbdCount);
        }
    }
    if (r->Flags2 & F2_FBD_OPB) {
        k = StepBegin(c, VD4_STEP_STREAM, TRUE);
        s = ServiceLoop(c);
        r->StreamExit = s;
        StepEnd(c, k, s ? VD4_ST_FAILED : 0, s ? s : r->Outputs);
        SetProgress(c, VD4_STEP_STREAM, TRUE);
    }
teardown:
    if (c->req) { /* the caller must not wait for the teardown */
        r->ServeFail++;
        SrvDone(c, c->req, STATUS_UNSUCCESSFUL);
        c->req = NULL;
    }
    Teardown(c, inited, loaded, started);
}
