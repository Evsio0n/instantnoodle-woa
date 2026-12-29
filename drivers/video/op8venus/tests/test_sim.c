/* SPDX-License-Identifier: GPL-2.0-only */
/* Host test of the request path. A queue peer checks HFI commands and
   generates synthetic NV12, including error cases. No hardware or codec.
   Supply a VP9 IVF file. Optional sim/ receives result and layout dumps. */
#include <stdio.h>
#include <stdarg.h>
#include "venus.h"
#include "op8venus.h"
#include "platform.h"
#include "hfi.h"
#include "session.h"
#include "core/bufsize.h"
#include "stream.h"

typedef struct {
    const uint8_t *data;
    uint32_t bytes, width, height, frames;
} IVF;

static inline uint32_t ivf_u32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* Frame at *pos (first one at 32). Returns 1 and moves *pos, or 0 at the end / on a broken size. */
static inline int ivf_next(const IVF *s, uint32_t *pos, const uint8_t **frame, uint32_t *size)
{
    if (*pos > s->bytes || s->bytes - *pos < 12)
        return 0;
    uint32_t n = ivf_u32(s->data + *pos);
    if (!n || n > s->bytes - *pos - 12)
        return 0;
    *frame = s->data + *pos + 12;
    *size = n;
    *pos += 12 + n;
    return 1;
}

/* 0 = ok; 1 short, 2 not IVF v0, 3 not VP9, 4 size outside 128..4096 x 128..2304 (v6 VP9 minimum, 4K buffers) or
   odd, 5 no frames or trailing bytes */
static inline int ivf_open(IVF *s, const uint8_t *data, uint32_t bytes)
{
    s->data = data;
    s->bytes = bytes;
    s->frames = 0;
    if (bytes < 44)
        return 1;
    if (ivf_u32(data) != 0x46494B44u || data[4] || data[5] || data[6] != 32 || data[7])
        return 2;
    if (ivf_u32(data + 8) != 0x30395056u)
        return 3;
    s->width = data[12] | (uint32_t)data[13] << 8;
    s->height = data[14] | (uint32_t)data[15] << 8;
    if (s->width < 128 || s->width > 4096 || s->height < 128 || s->height > 2304 || ((s->width | s->height) & 1))
        return 4;
    uint32_t pos = 32, size;
    const uint8_t *f;
    while (ivf_next(s, &pos, &f, &size))
        s->frames++;
    return s->frames && pos == bytes ? 0 : 5;
}

/* Hash of the visible NV12 picture, row by row (luma rows, then interleaved chroma rows), 8 bytes at a time. Not
   cryptographic: it only has to notice any wrong byte. Each step is a bijection of h for a fixed word, so one
   different word always changes the result. */
#define PIC_HASH_SEED 0x6F70387664360001ull

static inline uint64_t pic_hash_row(uint64_t h, const uint8_t *row, uint32_t bytes)
{
    uint32_t i = 0;
    for (; i + 8 <= bytes; i += 8) {
        uint64_t w = (uint64_t)ivf_u32(row + i) | (uint64_t)ivf_u32(row + i + 4) << 32;
        h ^= w;
        h = (h << 29 | h >> 35) * 0x9E3779B97F4A7C15ull;
    }
    for (; i < bytes; ++i) {
        h ^= row[i];
        h = (h << 29 | h >> 35) * 0x9E3779B97F4A7C15ull;
    }
    return h;
}

/* ---- checks -------------------------------------------------------------------------------------------------- */
static int g_fail;
#define CHECK(cond)                                                             \
    do {                                                                        \
        if (!(cond)) {                                                          \
            g_fail++;                                                           \
            fprintf(stderr, "    FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                       \
    } while (0)

/* The host has coherent memory. Check every range the driver would sync. */
void CacheSync(CTX *c, volatile UCHAR *va, ULONG bytes)
{
    VCM_ARENA *p = &c->v->P;
    CHECK(va >= p->Va && va + bytes <= p->Va + p->Bytes);
}

void SetResultProgress(VD4_RESULT *r, ULONG stage, BOOLEAN flush)
{
    (void)flush;
    r->Stage = stage;
}

/* ---- virtual time, registers ---------------------------------------------------------------------- */
static uint64_t g_vt = 1000000;
static uint8_t g_pages[3][4096] __attribute__((aligned(4096)));
static uint32_t g_intr;
static unsigned g_doorbells;
static IVF g_ivf; /* the stream under test; the mock "decodes" it to a synthetic picture per frame */
static uint64_t g_refs[4096];
static const uint8_t *g_pkt[4096];
static uint32_t g_pktSize[4096];
static uint32_t g_codec = HFI_VIDEO_CODEC_VP9;
static uint32_t g_round; /* HEVC: the size in the sequence event is rounded up to this */
#define PICS (g_codec != HFI_VIDEO_CODEC_VP9 ? 18 : 11)
#define SW   g_ivf.width
#define SH   g_ivf.height

static uint8_t Pixel(uint32_t frame, uint32_t x, uint32_t y)
{
    return (uint8_t)((x * 7 + y * 13 + frame * 31) ^ (x >> 4) ^ (y * frame));
}

static void fw_step(void);

ULONG64 KeQueryInterruptTimePrecise(ULONG64 *qpc)
{
    g_vt += 1;
    if (qpc)
        *qpc = 0;
    return g_vt * 10;
}

NTSTATUS KeDelayExecutionThread(int mode, BOOLEAN alertable, LARGE_INTEGER *delay)
{
    (void)mode;
    (void)alertable;
    g_vt += (uint64_t)(-delay->QuadPart) / 10;
    return 0;
}

ULONG READ_REGISTER_ULONG(volatile ULONG *reg)
{
    if ((uintptr_t)reg == (uintptr_t)&g_pages[2][WRAPPER_INTR_STATUS & 0xFFF]) {
        fw_step();
        return g_intr;
    }
    return *reg;
}

void WRITE_REGISTER_ULONG(volatile ULONG *reg, ULONG value)
{
    if ((uintptr_t)reg == (uintptr_t)&g_pages[1][CPU_CS_A2HSOFTINTCLR & 0xFFF]) {
        g_intr = 0;
        return;
    }
    if ((uintptr_t)reg == (uintptr_t)&g_pages[1][CPU_IC_SOFTINT & 0xFFF]) {
        g_doorbells++;
        return;
    }
    *reg = value;
}

/* ---- mock firmware ------------------------------------------------------------------------------------------- */
enum {
    SC_REAL,
    SC_NOEVENT,
    SC_TORN,
    SC_STUCK,
    SC_SILENT,
    SC_SYSERR,
    SC_RESIZE,
    SC_READONLY,
    SC_CORRUPT,
    SC_STALL,
    SC_MIDSEQ,
    SC_BAD_TAG,
    SC_BAD_INPUT,
    SC_INTERLACED,
    SC_DAMAGED,
    SC_MISSING
};

typedef struct {
    uint32_t dev, alloc, tag;
} FWBUF;

static struct {
    int sc;
    VENUS_HFI_QUEUES *q;
    uint8_t *bva;
    uint32_t bdev, bbytes, sid;
    int sessionUp, loaded, started, paused, decoded, tornArmed, stuck;
    uint32_t tornIndex, tornSize;
    uint32_t inW, inH, out2W, out2H, out2Fmt, outFmt, ms[4], out2Size, outSize, cnt[4], workMode, workRoute, core;
    uint32_t order, conceal8, conceal10, dbgConfig, dbgMode, power, concealSeen;
    uint32_t intSize[9], intAddr[9], constraints[10];
    FWBUF opb[64], dpb[64];
    FWBUF in[16], held;
    int nin, heldFor, maxIn;
    int nopb, ndpb, errors, conts, flushes, stops, relres, aborts, ends;
} fw;

static void fwerr(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fw.errors++;
    fprintf(stderr, "    fw error: ");
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

static uint32_t *Ring(int i) { return (uint32_t *)fw.q->Ring[i]; }

static volatile VENUS_QUEUE_HEADER *Hdr(int i) { return &fw.q->Table->Header[i]; }

static void post_q(int qi, const uint32_t *p, uint32_t words, int torn)
{
    volatile VENUS_QUEUE_HEADER *h = Hdr(qi);
    uint32_t wr = h->Write, qs = h->Words, start = wr;
    for (uint32_t i = 0; i < words; ++i) {
        Ring(qi)[wr] = (torn && i == 0) ? 0 : p[i];
        wr = (wr + 1) % qs;
    }
    h->Write = wr; /* torn: the index is visible before the size word */
    if (torn) {
        fw.tornArmed = 1;
        fw.tornIndex = start;
        fw.tornSize = p[0];
    }
    if (qi == 1)
        g_intr |= INTR_A2HCPU;
}

static void post(const uint32_t *p) { post_q(1, p, p[0] / 4, 0); }

static void dbg(const char *text)
{
    uint32_t p[64] = {0};
    size_t n = strlen(text) + 1;
    uint32_t words = 6 + (uint32_t)((n + 3) / 4);
    p[0] = words * 4;
    p[1] = HFI_MSG_SYS_DEBUG;
    p[2] = HFI_DEBUG_MSG_HIGH;
    p[3] = (uint32_t)n;
    memcpy(p + 6, text, n);
    post_q(2, p, words, 0);
}

static void done(uint32_t type, uint32_t extra_words, uint32_t e1, uint32_t e2)
{
    uint32_t p[8] = {16 + 4 * extra_words, type, fw.sid, HFI_ERR_NONE, e1, e2, 0, 0};
    post(p);
}

static int in_arena(uint32_t dev, uint32_t size)
{
    return dev >= fw.bdev && dev + size <= fw.bdev + fw.bbytes && !(dev & 0xFFF);
}

static void event_seq(uint32_t data1)
{
    uint32_t p[64], n = 6;
    p[1] = HFI_MSG_EVENT_NOTIFY;
    p[2] = fw.sid;
    p[3] = HFI_EVENT_SESSION_SEQUENCE_CHANGED;
    p[4] = data1;
    p[5] = 8;
    uint32_t props[] = {
        HFI_PROPERTY_PARAM_FRAME_SIZE,
        HFI_BUFFER_OUTPUT,
        SW,
        SH,
        HFI_PROPERTY_PARAM_PROFILE_LEVEL_CURRENT,
        1,
        0x200,
        HFI_PROPERTY_PARAM_VDEC_PIXEL_BITDEPTH,
        HFI_BUFFER_OUTPUT,
        0,
        HFI_PROPERTY_PARAM_VDEC_PIC_STRUCT,
        1,
        HFI_PROPERTY_PARAM_VDEC_COLOUR_SPACE,
        0,
        HFI_PROPERTY_CONFIG_BUFFER_REQUIREMENTS,
        HFI_BUFFER_OUTPUT,
        90112,
        0,
        1,
        11,
        11,
        1,
        256,
        HFI_INDEX_EXTRADATA_INPUT_CROP,
        28,
        1,
        0,
        0,
        0,
        SW,
        SH,
        HFI_PROPERTY_PARAM_VDEC_DPB_COUNTS,
        8,
        8,
        8,
        0,
        11,
    };
    if (fw.sc == SC_RESIZE)
        props[2] = SW == 1920 ? 1280 : 1920;
    if (g_codec != HFI_VIDEO_CODEC_VP9) {
        props[16] = props[17] = PICS;
        props[34] = PICS;
    }
    if (g_round) {
        props[2] = V6_ALIGN(SW, g_round);
        props[3] = V6_ALIGN(SH, g_round);
    }
    if (fw.sc == SC_INTERLACED)
        props[11] = 0;
    /* Firmware 00113 reports the 32 buffers advertised by NumBufs as fw_min_cnt. */
    uint32_t real[] = {
        0x00001001u, 0x00000000u, 0x000000b0u, 0x00000090u, 0x00001005u, 0x00000001u, 0x00000800u, 0x01003007u,
        0x00000002u, 0x00000000u, 0x01003009u, 0x00000001u, 0x01204004u, 0x00000002u, 0x00202001u, 0x00000000u,
        0x00000000u, 0x00000000u, 0x00000020u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x0700000eu,
        0x0000001cu, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x000000b0u, 0x00000090u, 0x0120300eu,
        0x00000008u, 0x00000008u, 0x00000008u, 0x00000000u, 0x00000020u,
    };
    real[2] = real[29] = SW;
    real[3] = real[30] = SH;
    if (fw.sc == SC_REAL) {
        for (uint32_t i = 0; i < sizeof(real) / 4; ++i)
            p[n++] = real[i];
        p[0] = n * 4;
        post(p);
        fw.paused = 1;
        return;
    }
    for (uint32_t i = 0; i < sizeof(props) / 4; ++i)
        p[n++] = props[i];
    p[0] = n * 4;
    post(p);
    fw.paused = 1;
    dbg("VIDC_HIGH: sequence changed 176x144\n");
}

static void sess_prop(const uint32_t *p, uint32_t size)
{
    uint32_t t = p[4], words = (size - 20) / 4;
    const uint32_t *d = p + 5;
    uint32_t want = 0;
    switch (t) {
    case HFI_PROPERTY_PARAM_FRAME_SIZE:
        want = 3;
        if (d[0] == HFI_BUFFER_INPUT) {
            fw.inW = d[1];
            fw.inH = d[2];
        } else if (d[0] == HFI_BUFFER_OUTPUT2) {
            fw.out2W = d[1];
            fw.out2H = d[2];
        } else
            fwerr("frame size type %u", d[0]);
        break;
    case HFI_PROPERTY_CONFIG_VIDEOCORES_USAGE:
        want = 1;
        fw.core = d[0];
        break;
    case HFI_PROPERTY_PARAM_VDEC_CONCEAL_COLOR:
        want = 2;
        fw.conceal8 = d[0];
        fw.conceal10 = d[1];
        fw.concealSeen++;
        break;
    case HFI_PROPERTY_PARAM_VDEC_OUTPUT_ORDER:
        want = 1;
        fw.order = d[0];
        if (fw.started)
            fwerr("output order after START");
        break;
    case HFI_PROPERTY_PARAM_WORK_ROUTE:
        want = 1;
        fw.workRoute = d[0];
        break;
    case HFI_PROPERTY_PARAM_WORK_MODE:
        want = 1;
        fw.workMode = d[0];
        break;
    case HFI_PROPERTY_PARAM_UNCOMPRESSED_FORMAT_SELECT:
        want = 2;
        if (d[0] == HFI_BUFFER_OUTPUT2)
            fw.out2Fmt = d[1];
        else if (d[0] == HFI_BUFFER_OUTPUT)
            fw.outFmt = d[1];
        else
            fwerr("format type %u", d[0]);
        break;
    case HFI_PROPERTY_PARAM_UNCOMPRESSED_PLANE_ACTUAL_CONSTRAINTS_INFO:
        want = 10;
        memcpy(fw.constraints, d, 40);
        break;
    case HFI_PROPERTY_PARAM_VDEC_MULTI_STREAM:
        want = 2;
        if (d[0] < 4)
            fw.ms[d[0]] = d[1] + 1;
        break;
    case HFI_PROPERTY_PARAM_BUFFER_SIZE_ACTUAL:
        want = 2;
        if (d[0] == HFI_BUFFER_OUTPUT2)
            fw.out2Size = d[1];
        else if (d[0] == HFI_BUFFER_OUTPUT)
            fw.outSize = d[1];
        else
            fwerr("bufsize type %u", d[0]);
        break;
    case HFI_PROPERTY_PARAM_BUFFER_COUNT_ACTUAL:
        want = 3;
        if (d[0] < 4)
            fw.cnt[d[0]] = d[1];
        if (d[2] != d[1])
            fwerr("count_min_host %u != %u", d[2], d[1]);
        break;
    default:
        fwerr("unexpected session property %#x", t);
        return;
    }
    if (p[3] != 1 || words != want)
        fwerr("property %#x: num %u, %u payload words (want %u)", t, p[3], words, want);
}

static void fbd(FWBUF b, uint32_t stream, uint32_t filled, uint32_t flags)
{
    uint32_t p[FBD_WORDS] = {0};
    p[0] = FBD_WORDS * 4;
    p[1] = HFI_MSG_SESSION_FILL_BUFFER;
    p[2] = fw.sid;
    p[FBD_STREAM_ID] = stream;
    p[FBD_FLAGS] = flags;
    p[FBD_ALLOC_LEN] = b.alloc;
    p[FBD_FILLED_LEN] = filled;
    p[FBD_OFFSET] = 0;
    p[FBD_FRAME_WIDTH] = filled ? SW : 0;
    p[FBD_FRAME_HEIGHT] = filled ? SH : 0;
    p[FBD_OUTPUT_TAG] = b.tag;
    if (filled)
        p[FBD_INPUT_TAG] = (unsigned)fw.decoded - 1;
    p[FBD_PICTURE_TYPE] = filled ? 1 : 0;
    p[FBD_PACKET_BUFFER] = b.dev;
    post(p);
}

static void cmd(const uint32_t *p, uint32_t size)
{
    uint32_t type = p[1];
    if (type != HFI_CMD_SYS_INIT && type != HFI_CMD_SYS_GET_PROPERTY && type != HFI_CMD_SYS_SET_PROPERTY &&
        type != HFI_CMD_SYS_SESSION_INIT && p[2] != fw.sid) {
        fwerr("cmd %#x for session %#x", type, p[2]);
        return;
    }
    switch (type) {
    case HFI_CMD_SYS_INIT: {
        if (size != 12 || p[2] != HFI_VIDEO_ARCH_OX)
            fwerr("SYS_INIT %u %u", size, p[2]);
        static uint32_t big[798]; /* 798-word SYS_INIT_DONE */
        big[0] = sizeof(big);
        big[1] = HFI_MSG_SYS_INIT;
        big[2] = HFI_ERR_NONE;
        big[3] = 1;
        for (uint32_t i = 4; i < 798; ++i)
            big[i] = 0x11110000u + i;
        post(big);
        dbg("VIDC_HIGH: sys init done\n");
        break;
    }
    case HFI_CMD_SYS_GET_PROPERTY: {
        if (size != 16 || p[2] != 1 || p[3] != HFI_PROPERTY_SYS_IMAGE_VERSION)
            fwerr("SYS_GET_PROPERTY");
        uint32_t v[36] = {144, HFI_MSG_SYS_PROPERTY_INFO, 1, HFI_PROPERTY_SYS_IMAGE_VERSION};
        memcpy(v + 4, "14:VIDEO.VPU.1.0-00113-PROD-1", 30);
        post_q(1, v, 36, fw.sc == SC_TORN || fw.sc == SC_STUCK);
        if (fw.sc == SC_STUCK)
            fw.stuck = 1;
        break;
    }
    case HFI_CMD_SYS_SET_PROPERTY:
        if (p[3] == HFI_PROPERTY_SYS_DEBUG_CONFIG && size == 24 && p[2] == 1) {
            fw.dbgConfig = p[4];
            fw.dbgMode = p[5];
        } else if (p[3] == HFI_PROPERTY_SYS_CODEC_POWER_PLANE_CTRL && size == 20 && p[2] == 1)
            fw.power = p[4] + 1;
        else
            fwerr("SYS_SET_PROPERTY %#x size %u", p[3], size);
        break;
    case HFI_CMD_SYS_SESSION_INIT:
        if (size != 20 || p[3] != VIDC_SESSION_TYPE_DEC || p[4] != g_codec)
            fwerr("SESSION_INIT");
        fw.sid = p[2];
        fw.sessionUp = 1;
        {
            uint32_t d[5] = {20, HFI_MSG_SYS_SESSION_INIT, fw.sid, HFI_ERR_NONE, 0};
            post(d);
        }
        break;
    case HFI_CMD_SESSION_SET_PROPERTY:
        if (fw.started && !fw.paused)
            fwerr("property while running");
        sess_prop(p, size);
        break;
    case HFI_CMD_SESSION_SET_BUFFERS:
        if (size != 36 || p[3] < 4 || p[3] > 8 || p[6] != p[4] || p[5] != 0 || p[7] != 1 || !in_arena(p[8], p[4]))
            fwerr("SET_BUFFERS type %u size %u addr %#x", p[3], p[4], p[8]);
        else {
            fw.intSize[p[3]] = p[4];
            fw.intAddr[p[3]] = p[8];
        }
        break;
    case HFI_CMD_SESSION_RELEASE_BUFFERS:
        if (size != 36 || p[6] != 1 || p[7] != 1 || p[3] < 4 || p[3] > 8 || fw.intAddr[p[3]] != p[8])
            fwerr("RELEASE_BUFFERS type %u addr %#x", p[3], p[8]);
        else
            fw.intAddr[p[3]] = 0;
        done(HFI_MSG_SESSION_RELEASE_BUFFERS, 1, 0, 0);
        break;
    case HFI_CMD_SESSION_LOAD_RESOURCES:
        if (fw.order != (g_codec != HFI_VIDEO_CODEC_VP9 ? HFI_OUTPUT_ORDER_DECODE : 0))
            fwerr("output order %#x", fw.order);
        if (g_codec == HFI_VIDEO_CODEC_H264 && fw.intSize[7] < v6_h264_scratch1(SW, V6_ALIGN(SH, 32), 1, 4))
            fwerr("scratch1 %u", fw.intSize[7]);
        if (g_codec == HFI_VIDEO_CODEC_HEVC && fw.intSize[7] < v6_h265_scratch1(SW, V6_ALIGN(SH, 32), 1, 4))
            fwerr("scratch1 %u", fw.intSize[7]);
        if (fw.intSize[6] < 5652480 ||
            fw.intSize[5] < (g_codec == HFI_VIDEO_CODEC_H264   ? 278528u
                             : g_codec == HFI_VIDEO_CODEC_HEVC ? 250112u
                                                               : 9068288u) ||
            !fw.intAddr[7] || fw.intAddr[4] || fw.intAddr[8])
            fwerr("LOAD_RESOURCES with internal buffers %u/%u/%u", fw.intSize[6], fw.intSize[7], fw.intSize[5]);
        if (fw.out2Fmt != HFI_COLOR_FORMAT_NV12 || fw.outFmt != HFI_COLOR_FORMAT_NV12_UBWC)
            fwerr("formats");
        fw.loaded = 1;
        done(HFI_MSG_SESSION_LOAD_RESOURCES, 0, 0, 0);
        break;
    case HFI_CMD_SESSION_START:
        if (!fw.loaded)
            fwerr("START before LOAD");
        fw.started = 1;
        done(HFI_MSG_SESSION_START, 0, 0, 0);
        break;
    case HFI_CMD_SESSION_EMPTY_BUFFER: {
        if (size != 60) {
            fwerr("ETB size %u", size);
            break;
        }
        uint32_t flags = p[5], alloc = p[9], filled = p[10], tag = p[11], addr = p[12];
        if (flags)
            fwerr("unexpected ETB flags %#x", flags);
        uint32_t want = (uint32_t)(fw.decoded + fw.nin);
        if (!in_arena(addr, alloc) || tag != want || tag >= g_ivf.frames || filled != g_pktSize[tag] ||
            filled > alloc || memcmp(fw.bva + (addr - fw.bdev), g_pkt[tag], filled)) {
            fwerr("ETB payload tag %u want %u", tag, want);
            break;
        }
        for (int i = 0; i < fw.nin; ++i)
            if (fw.in[i].dev == addr)
                fwerr("input buffer %#x reused while the firmware has it", addr);
        if (fw.nin >= 16) {
            fwerr("too many inputs");
            break;
        }
        fw.in[fw.nin++] = (FWBUF){addr, filled, tag};
        if (fw.nin > fw.maxIn)
            fw.maxIn = fw.nin;
        if (tag || fw.sc == SC_SILENT)
            break;
        if (fw.sc == SC_SYSERR) {
            uint32_t s[6] = {24, HFI_MSG_EVENT_NOTIFY, 0, HFI_EVENT_SYS_ERROR, 0xdead, 0};
            post(s);
        } else if (fw.sc == SC_REAL) {
            event_seq(HFI_EVENT_DATA_SEQ_SUFFICIENT);
        } else if (fw.sc != SC_NOEVENT) {
            event_seq(HFI_EVENT_DATA_SEQ_INSUFFICIENT);
        }
        break;
    }
    case HFI_CMD_SESSION_FILL_BUFFER: {
        if (size != 44 || p[3] > 1) {
            fwerr("FTB size %u stream %u", size, p[3]);
            break;
        }
        FWBUF b = {p[8], p[5], p[7]};
        uint32_t need = p[3] ? v6_nv12_bytes(SW, V6_ALIGN(SH, 32)) : v6_nv12_ubwc_bytes(SW, V6_ALIGN(SH, 32));
        if (b.alloc < need || !in_arena(b.dev, b.alloc))
            fwerr("FTB stream %u alloc %u", p[3], b.alloc);
        if (p[3]) {
            for (int i = 0; i < fw.nopb; ++i)
                if (fw.opb[i].dev == b.dev)
                    fwerr("output buffer %u queued twice", b.tag);
            if (fw.heldFor && fw.held.dev == b.dev)
                fwerr("output buffer %u returned while still a reference", b.tag);
            if (fw.nopb >= 64) {
                fwerr("too many outputs");
                break;
            }
            fw.opb[fw.nopb++] = b;
        } else if (fw.ndpb < 64) {
            fw.dpb[fw.ndpb++] = b;
        }
        break;
    }
    case HFI_CMD_SESSION_CONTINUE:
        if (!fw.paused)
            fwerr("CONTINUE while not paused");
        fw.paused = 0;
        fw.conts++;
        break;
    case HFI_CMD_SESSION_FLUSH:
        if (size != 16 || p[3] != HFI_FLUSH_ALL)
            fwerr("FLUSH");
        for (int i = 0; i < fw.nopb; ++i)
            fbd(fw.opb[i], 1, 0, 0);
        for (int i = 0; i < fw.ndpb; ++i)
            fbd(fw.dpb[i], 0, 0, 0);
        fw.nopb = fw.ndpb = 0;
        fw.flushes++;
        done(HFI_MSG_SESSION_FLUSH, 1, p[3], 0);
        break;
    case HFI_CMD_SESSION_STOP:
        fw.stops++;
        fw.started = 0;
        done(HFI_MSG_SESSION_STOP, 0, 0, 0);
        break;
    case HFI_CMD_SESSION_RELEASE_RESOURCES:
        fw.relres++;
        fw.loaded = 0;
        done(HFI_MSG_SESSION_RELEASE_RESOURCES, 0, 0, 0);
        break;
    case HFI_CMD_SYS_SESSION_END:
        for (int t = 4; t <= 8; ++t)
            if (fw.intAddr[t])
                fwerr("SESSION_END with buffer type %d still set", t);
        fw.ends++;
        fw.sessionUp = 0;
        done(HFI_MSG_SYS_SESSION_END, 0, 0, 0);
        break;
    case HFI_CMD_SYS_SESSION_ABORT:
        fw.aborts++;
        done(HFI_MSG_SYS_SESSION_ABORT, 0, 0, 0);
        break;
    default:
        fwerr("unknown command %#x size %u", type, size);
        break;
    }
}

static void input_back(void)
{
    uint32_t e[EBD_WORDS + 9] = {EBD_WORDS * 4, HFI_MSG_SESSION_EMPTY_BUFFER, fw.sid};
    e[EBD_FILLED_LEN] = fw.in[0].alloc;
    e[EBD_INPUT_TAG] = fw.in[0].tag;
    e[EBD_PACKET_BUFFER] = fw.in[0].dev;
    if (fw.sc == SC_BAD_INPUT && fw.in[0].tag == 15)
        e[EBD_PACKET_BUFFER] += 4096;
    memset(fw.bva + (fw.in[0].dev - fw.bdev), 0xEE, fw.in[0].alloc); /* the host must not count on it any more */
    memmove(fw.in, fw.in + 1, sizeof(FWBUF) * (size_t)--fw.nin);
    post(e);
}

static FWBUF take_opb(void)
{
    FWBUF b = fw.opb[0];
    memmove(fw.opb, fw.opb + 1, sizeof(FWBUF) * (size_t)--fw.nopb);
    return b;
}

static void decode(void)
{
    if (!fw.started || fw.paused || fw.sc == SC_SILENT || fw.sc == SC_SYSERR)
        return;
    if (fw.sc == SC_STALL && fw.decoded == 20)
        return;
    if (!fw.nopb || fw.ndpb < PICS)
        return;
    if (!fw.nin)
        return;
    if (fw.sc == SC_MIDSEQ && fw.decoded == 25) {
        event_seq(HFI_EVENT_DATA_SEQ_INSUFFICIENT);
        return;
    }
    FWBUF b = take_opb();
    if ((uint32_t)fw.decoded + 1 < g_ivf.frames &&
        g_pktSize[fw.decoded + 1] == 1) { /* a hidden frame: an empty, dropped output */
        fw.decoded++;
        input_back();
        fbd(b, 1, 0, HFI_BUFFERFLAG_DROP_FRAME);
        return;
    }
    uint32_t n = (uint32_t)fw.decoded++, stride = V6_ALIGN(SW, 128), lines = V6_ALIGN(V6_ALIGN(SH, 32), 32), flags = 0;
    uint8_t *dst = fw.bva + (b.dev - fw.bdev);
    for (uint32_t y = 0; y < SH; ++y)
        for (uint32_t x = 0; x < SW; ++x)
            dst[y * stride + x] = Pixel(n, x, y);
    for (uint32_t y = 0; y < SH / 2; ++y)
        for (uint32_t x = 0; x < SW; ++x)
            dst[(lines + y) * stride + x] = Pixel(n, x, SH + y);
    if (fw.sc == SC_CORRUPT && n == 7)
        dst[(lines + SH / 2 - 1) * stride + SW - 1] ^= 1; /* the very last visible byte */
    if (fw.sc == SC_DAMAGED && n == 7)
        flags |= HFI_BUFFERFLAG_DATACORRUPT;
    if (fw.sc == SC_MISSING && n == 7)
        flags |= HFI_BUFFERFLAG_DROP_FRAME;
    input_back();
    if (fw.heldFor && !--fw.heldFor) {
        uint32_t e[9] = {36, HFI_MSG_EVENT_NOTIFY, fw.sid, HFI_EVENT_RELEASE_BUFFER_REFERENCE, 0, 0, fw.held.dev,
                         0,  fw.held.tag};
        post(e);
    } else if (fw.sc == SC_READONLY && !fw.heldFor && n % 5 == 1) {
        fw.held = b;
        fw.heldFor = 3;
        flags |= HFI_BUFFERFLAG_READONLY;
    }
    if (fw.sc == SC_BAD_TAG && n == 30)
        b.tag = (b.tag + 1) % 11; /* names a buffer the firmware still has */
    fbd(b, 1, v6_nv12_bytes(SW, V6_ALIGN(SH, 32)), flags);
}

static void fw_step(void)
{
    if (!fw.q)
        return;
    if (fw.tornArmed && !fw.stuck) {
        Ring(1)[fw.tornIndex] = fw.tornSize;
        fw.tornArmed = 0;
    }
    volatile VENUS_QUEUE_HEADER *h = Hdr(0);
    static uint32_t p[VenusPacketMax / 4];
    while (h->Read != h->Write) {
        uint32_t rd = h->Read, qs = h->Words, size = Ring(0)[rd], words = size / 4;
        if (!words || size > VenusPacketMax || (size & 3)) {
            fwerr("bad command size %u", size);
            h->Read = h->Write;
            break;
        }
        for (uint32_t i = 0; i < words; ++i)
            p[i] = Ring(0)[(rd + i) % qs];
        h->Read = (rd + words) % qs;
        cmd(p, size);
    }
    decode();
}

static void Save(const char *path, const void *p, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (f) {
        fwrite(p, 1, n, f);
        fclose(f);
    }
}

/* Each case runs the driver's session code against the simulated firmware; not every case reaches SrvNext and
 * SrvDone. */
enum {
    SRV_NORMAL,
    SRV_READONLY,
    SRV_CLOSE_FIRST,
    SRV_STALL,
    SRV_MIDSEQ,
    SRV_CORRUPT,
    SRV_IDLE,
    SRV_INTERLACED,
    SRV_NOEVENT,
    SRV_TORN,
    SRV_STUCK,
    SRV_SILENT,
    SRV_SYSERR,
    SRV_RESIZE,
    SRV_BAD_TAG,
    SRV_BAD_INPUT,
    SRV_DAMAGED,
    SRV_MISSING,
    SRV_COUNT
};

static const char *const SrvName[SRV_COUNT] = {
    "srv-normal",  "srv-readonly",   "srv-close-first", "srv-stall", "srv-mid-seq", "srv-corrupt",
    "srv-idle-2h", "srv-interlaced", "noevent",         "torn",      "stuck",       "silent",
    "syserr",      "resize",         "bad-tag",         "bad-input", "damaged",     "missing"};
static const int SrvFw[SRV_COUNT] = {SC_REAL,   SC_READONLY,   SC_REAL,    SC_STALL,     SC_MIDSEQ,  SC_CORRUPT,
                                     SC_REAL,   SC_INTERLACED, SC_NOEVENT, SC_TORN,      SC_STUCK,   SC_SILENT,
                                     SC_SYSERR, SC_RESIZE,     SC_BAD_TAG, SC_BAD_INPUT, SC_DAMAGED, SC_MISSING};

static struct {
    int sc;
    uint32_t next, last, asked, good, bad, failed, after;
    uint8_t *out;
    uint32_t pitch;
    SRV_REQ q;
#ifdef OP8_VP9_BATCH
    unsigned batches;
#endif
} srv;

SRV_REQ *SrvNext(CTX *c)
{
    (void)c;
    CHECK(!srv.out);
    if (srv.failed) {
        srv.after++;
        return NULL;
    } /* the session must not ask again after an error */
    if (srv.sc == SRV_CLOSE_FIRST || srv.next >= g_ivf.frames)
        return NULL;
    if (srv.sc == SRV_IDLE && srv.asked % 10 == 5)
        g_vt += 7200ull * 1000000;
    memset(&srv.q, 0, sizeof(srv.q));
    srv.q.data = g_pkt[srv.next];
    srv.q.size = g_pktSize[srv.next];
    srv.q.packets = srv.next + 1 < g_ivf.frames && g_pktSize[srv.next + 1] == 1 ? 2 : 1;
    if (srv.q.packets == 2)
        srv.q.showByte = g_pkt[srv.next + 1][0];
#ifdef OP8_VP9_BATCH
    /* Test the real send/pump/copy code against the
     * original firmware peer, preserving the source's inserted show byte. */
    if(srv.asked && g_codec==HFI_VIDEO_CODEC_VP9 && SW>=3840 && SH>=2160 &&
       (srv.sc==SRV_NORMAL || srv.sc==SRV_READONLY || srv.sc==SRV_IDLE ||
        srv.sc==SRV_NOEVENT || srv.sc==SRV_TORN) &&
       srv.q.packets==2 && srv.next+2<g_ivf.frames && g_pktSize[srv.next+2]>=2 &&
       (g_pkt[srv.next+2][0]&0xfeu)==0x86u) {
        srv.q.nextData=g_pkt[srv.next+2];
        srv.q.nextSize=g_pktSize[srv.next+2];
        srv.q.packets=3;
        ++srv.batches;
    }
#endif
    srv.next += srv.q.packets;
    srv.last = srv.next - 1;
    srv.pitch = SW + (srv.asked % 3) * 32;
#ifdef OP8_VP9_BATCH
    if (srv.q.nextData) {
        srv.pitch=SW;
        size_t image=(size_t)srv.pitch*(SH+SH/2);
        srv.out=malloc(2*image);
        srv.q.nextOut=srv.out+image;
        memset(srv.q.nextOut,0xCD,image);
    } else
#endif
    srv.out = malloc((size_t)srv.pitch * (SH + SH / 2));
    memset(srv.out, 0xEE, (size_t)srv.pitch * (SH + SH / 2));
    srv.q.out = srv.out;
    srv.q.pitch = srv.pitch;
    srv.q.status = STATUS_UNSUCCESSFUL;
    srv.asked++;
    return &srv.q;
}

void SrvDone(CTX *c, SRV_REQ *q, NTSTATUS status)
{
    (void)c;
    CHECK(q == &srv.q && srv.out);
    NTSTATUS expected = srv.last == 7 && srv.sc == SRV_DAMAGED   ? STATUS_DATA_ERROR
                        : srv.last == 7 && srv.sc == SRV_MISSING ? STATUS_NO_DATA_DETECTED
                                                                 : STATUS_SUCCESS;
    if (status != STATUS_UNSUCCESSFUL)
        CHECK(status == expected);
#ifdef OP8_VP9_BATCH
    if(q->nextData && status==STATUS_SUCCESS) {
        CHECK(q->seen==7 && q->picture && q->nextPicture && !q->corrupt && !q->nextCorrupt);
        for (unsigned part=0;part<2;part++) {
            uint64_t h=PIC_HASH_SEED;
            uint8_t *pixels=part?q->nextOut:srv.out;
            for(uint32_t y=0;y<SH+SH/2;y++)
                h=pic_hash_row(h,pixels+(size_t)y*srv.pitch,SW);
            if (h==g_refs[srv.last-1+part])srv.good++;
            else srv.bad++;
        }
    } else
#endif
    if (status == STATUS_SUCCESS || status == STATUS_DATA_ERROR) {
        uint64_t h = PIC_HASH_SEED;
        int pad = 1;
        for (uint32_t y = 0; y < SH + SH / 2; ++y) {
            h = pic_hash_row(h, srv.out + (size_t)y * srv.pitch, SW);
            for (uint32_t x = SW; x < srv.pitch; ++x)
                pad &= srv.out[(size_t)y * srv.pitch + x] == 0xEE;
        }
        CHECK(pad);
        if (h == g_refs[srv.last])
            srv.good++;
        else
            srv.bad++;
    } else if (status == STATUS_NO_DATA_DETECTED) {
        CHECK(!q->picture);
    } else {
        srv.failed++;
    }
    free(srv.out); /* a later write into it is an ASan error */
    srv.out = NULL;
}

static void Service(int sc)
{
    static uint8_t qmem[VenusArenaBytes] __attribute__((aligned(4096)));
    const ULONG64 pics = PlanPictures(g_codec, SW, SH), arena = PlanBytes(g_codec, SW, SH) - pics + 0x10000;
    uint8_t *bmem = aligned_alloc(4096, arena + pics);
    VENUS_HFI_QUEUES q;
    VCM_STATE v;
    static CTX c;
    VD4_RESULT *r = calloc(1, sizeof(*r));
    int before = g_fail;
    uint32_t requests = 0;
    memset(&fw, 0, sizeof(fw));
    memset(&q, 0, sizeof(q));
    memset(&v, 0, sizeof(v));
    memset(&c, 0, sizeof(c));
    memset(&srv, 0, sizeof(srv));
    memset(bmem, 0, arena + pics);
    memset(g_pages, 0, sizeof(g_pages));
    g_intr = 0;
    g_doorbells = 0;
    for (uint32_t i = 0; i < g_ivf.frames; ++i)
        requests += g_pktSize[i] != 1;
    srv.sc = sc;
    if (!venus_queue_initialize(&q, qmem, VenusArenaBytes) || !venus_queue_stage_rings(&q, 0x25800000u)) {
        CHECK(!"queue init");
        return;
    }
    v.Q.Va = qmem;
    v.Q.Dev = 0x25800000u;
    v.Q.Bytes = QUEUE_BYTES;
    v.B.Va = bmem;
    v.B.Dev = 0x25B00000u;
    v.B.Bytes = arena;
    v.P.Va = bmem + arena;
    v.P.Dev = v.B.Dev + arena;
    v.P.Bytes = pics;
    r->Magic = VD4_MAGIC;
    r->Version = VD4_VERSION;
    r->Bytes = sizeof(*r);
    r->FwDebugMask = DEFAULT_FW_DEBUG;
    r->DrainAddr = 0xdeadb000u;
    r->Flags = F_GATE_OK | F_VCM_OK | F_QUEUE_STAGED | F_PIL_OPEN | F_LOADED | F_AUTHED | F_CTRL_OK | F_MMIO_MAPPED;
    r->Flags2 = F2_BUF_ARENA;
    r->GateOk = 1;
    for (int i = 0; i < 3; ++i)
        c.io.Page[i] = g_pages[i];
    c.r = r;
    c.v = &v;
    c.q = &q;
    c.rx = calloc(1, VenusPacketMax);
    c.tx = calloc(1, 4096);
    c.t0 = NowUs();
    c.deadline = MAIN_DEADLINE_US;
    c.cacheLine = 64;
    c.codec = g_codec;
    c.codedWidth = SW;
    c.codedHeight = SH;
    c.arenaBytes = arena;
    fw.q = &q;
    fw.bva = bmem;
    fw.bdev = (uint32_t)v.B.Dev;
    fw.bbytes = (uint32_t)(arena + pics);
    fw.sc = SrvFw[sc];
    SysInit(&c);
    if ((r->Flags & F_INIT_DONE_OK) && !c.fatal) {
        SysProps(&c);
        if (!c.fatal)
            Session(&c);
    }
    const uint32_t f2 = r->Flags2, down = F2_SESSION | F2_LOADED | F2_STARTED | F2_FLUSHED | F2_STOPPED | F2_RELEASED |
                                          F2_BUFS_RELEASED | F2_ENDED;
    CHECK(g_doorbells == r->SoftInts && !fw.errors && !srv.out && !srv.after);
    CHECK(!r->DrainSent && c.pbump <= pics && c.bump <= arena);
    CHECK(r->BadReturns == (sc == SRV_BAD_TAG || sc == SRV_BAD_INPUT));
    CHECK((r->Flags & F_INIT_DONE_OK) && r->InitDoneBytes == 3192);
    CHECK(r->StepCount <= VD4_STEP_MAX && r->PktCount <= VD4_PKT_MAX);
    if (sc == SRV_STUCK) {
        CHECK((r->Flags & F_QUEUE_BAD) && !(r->Flags & F_VERSION) && !(f2 & F2_SESSION) && !fw.sessionUp);
    } else {
        CHECK(r->Flags & F_VERSION);
        CHECK(f2 & F2_VERSION_PARSED);
        CHECK(r->FwRev == ((1u << 24) | 113u));
        CHECK(r->DrainAddr == 0xdeadb000u);
        CHECK(!memcmp(r->FwVersion, "14:VIDEO.VPU.1.0-00113-PROD-1", 30));
        CHECK(fw.dbgMode == HFI_DEBUG_MODE_QUEUE && fw.dbgConfig == DEFAULT_FW_DEBUG && fw.power == 1);
        CHECK(fw.inW == SW && fw.inH == SH);
        CHECK((fw.out2W == SW || (g_round && fw.out2W == V6_ALIGN(SW, g_round))) &&
              fw.out2H == V6_ALIGN(SH, 32)); /* HEVC: the size of the event, once it is there */
        CHECK(fw.out2Size == v6_nv12_bytes(SW, V6_ALIGN(SH, 32)) &&
              fw.outSize == v6_nv12_ubwc_bytes(SW, V6_ALIGN(SH, 32)));
        CHECK(fw.cnt[1] == 32 && fw.cnt[2] == 32 && fw.cnt[3] == 32);
        CHECK(fw.ms[2] == 1 && fw.ms[3] == 2); /* OUTPUT disabled, OUTPUT2 enabled (+1 encoded) */
        CHECK(fw.workMode == (((SW + 15) / 16) * (V6_ALIGN(SH, 32) / 16) > 3600 ? 2u : 1u) && fw.workRoute == 4 &&
              fw.core == 1);
        CHECK(fw.constraints[0] == HFI_BUFFER_OUTPUT2 && fw.constraints[1] == 2 && fw.constraints[2] == 128 &&
              fw.constraints[4] == 32 && fw.constraints[8] == 16 && fw.constraints[9] == 256);
        CHECK(fw.concealSeen == 1 && fw.conceal8 == 0x808010u && fw.conceal10 == 0x08020010u);
        if (sc == SRV_SYSERR) {
            CHECK((r->Flags & F_SYS_ERROR) && !r->Outputs && !fw.ends && !fw.stops && srv.failed == 1);
        } else {
            CHECK((f2 & down) == down && !(f2 & (F2_ABORTED | F2_DEADLINE)));
            CHECK(!!(f2 & F2_ALLOC_FAIL) == (sc == SRV_INTERLACED || sc == SRV_RESIZE));
            CHECK(fw.ends == 1 && fw.stops == 1 && fw.relres == 1 && fw.flushes == 1 && !fw.aborts);
        }
    }
    switch (sc) {
    case SRV_SILENT:
        CHECK(srv.failed == 1 && !(f2 & (F2_FBD_OPB | F2_EBD)) && !r->Outputs);
        break;
    case SRV_BAD_TAG:
        CHECK(srv.failed == 1 && r->StreamExit == 40);
        break;
    case SRV_BAD_INPUT:
        CHECK(srv.failed == 1 && r->StreamExit == 54);
        break;
    case SRV_DAMAGED:
        CHECK(srv.good == requests && r->CorruptOutputs == 1 && !srv.failed);
        break;
    case SRV_MISSING:
        CHECK(srv.good == requests - 1 && r->ServeNoPicture == 1 && !srv.failed);
        break;
    case SRV_TORN:
    case SRV_NOEVENT:
        if (sc == SRV_TORN)
            CHECK((f2 & F2_NOT_READY_SEEN) && r->BadRecvCount == 1 && r->BadRecvResolved == 1);
        if (sc == SRV_NOEVENT)
            CHECK(!(f2 & F2_SEQ_EVENT) && !r->ContinueSent);
        /* fall through */
    case SRV_NORMAL:
    case SRV_READONLY:
    case SRV_IDLE:
        CHECK(srv.good == requests && !srv.bad && !srv.failed && r->Served == requests && !r->ServeFail &&
              !r->ServeNoPicture && !r->StreamExit);
#ifdef OP8_VP9_BATCH
        if(srv.batches){
            CHECK(r->LatCount+srv.batches==requests-1 && fw.maxIn==3 &&
                  r->InputsSent==g_ivf.frames && r->DroppedOutputs==g_ivf.frames-requests);
            printf("  dual-input batches %u, pending %d, matched %u\n",srv.batches,fw.maxIn,srv.good);
        } else
#endif
        CHECK(r->LatCount == requests - 1 && fw.maxIn <= 2 && r->InputsSent == g_ivf.frames &&
              r->DroppedOutputs == g_ivf.frames - requests);
        if (sc == SRV_READONLY)
            CHECK(r->HeldOutputs >= 5);
        if (sc == SRV_NORMAL)
            CHECK(r->SeqDpbFwMin == 32 && r->SeqBufCountMin == 0 && r->SeqParseEnd == 172);
        break;
    case SRV_CLOSE_FIRST:
        CHECK(!srv.asked && !r->InputsSent && !r->Served && !r->ServeFail);
        break;
    case SRV_STALL:
        CHECK(srv.failed == 1 && r->ServeFail == 1 && r->StreamExit == 52 && !srv.bad && srv.good == r->Served);
        break;
    case SRV_MIDSEQ:
        CHECK(srv.failed == 1 && r->ServeFail == 1 && r->StreamExit == 53 && !srv.bad && srv.good == r->Served);
        break;
    case SRV_RESIZE:
    case SRV_INTERLACED:
        CHECK(srv.failed == 1 && !srv.good && !r->Outputs && !fw.conts && (f2 & F2_ALLOC_FAIL));
        break;
    case SRV_CORRUPT:
        CHECK(srv.bad == 1 && srv.good == requests - 1 && !srv.failed);
        break;
    }
    printf("  %-15s %s  requests %3u good %3u bad %u failed %u  served %3u  exit %u  virtual %.1f s\n", SrvName[sc],
           g_fail == before ? "ok  " : "FAIL", srv.asked, srv.good, srv.bad, srv.failed, r->Served, r->StreamExit,
           (double)(NowUs() - c.t0) / 1e6);
    char path[256];
    snprintf(path, sizeof(path), "sim/%s-result.bin", SrvName[sc]);
    Save(path, r, sizeof(*r));
    free(r);
    free(bmem);
    free(c.rx);
    free(c.tx);
    fw.q = NULL;
}

/* ---- hfi_queue.c receive cases (venus_read_queue semantics) ------------------------------------------------- */
static void QueueCases(void)
{
    static uint8_t mem[VenusArenaBytes] __attribute__((aligned(4096)));
    VENUS_HFI_QUEUES q;
    uint32_t pkt[VenusPacketMax / 4];
    size_t bytes;
    int notify;
    VENUS_RECV_DIAG d;
    CHECK(venus_queue_initialize(&q, mem, sizeof(mem)) && venus_queue_stage_rings(&q, 0x25800000u));
    volatile VENUS_QUEUE_HEADER *h = &q.Table->Header[1];
    uint32_t *ring = (uint32_t *)q.Ring[1], qs = h->Words;
    CHECK(venus_queue_receive(&q, 1, pkt, sizeof(pkt), &bytes, &notify, &d) == VenusQueueEmpty && h->RxRequested == 1);
    CHECK(venus_queue_receive(&q, 2, pkt, sizeof(pkt), &bytes, &notify, &d) == VenusQueueEmpty &&
          q.Table->Header[2].RxRequested == 0); /* debug queue: no rx_req (:268-276) */
    CHECK(venus_queue_receive(&q, 1, pkt, 64, &bytes, &notify, &d) == VenusQueueShortBuffer);
    /* Version reply: read 798, write 834, the 36-word version reply in between */
    h->Read = 798;
    h->Write = 834;
    ring[798] = 0; /* index visible, size word not yet */
    CHECK(venus_queue_receive(&q, 1, pkt, sizeof(pkt), &bytes, &notify, &d) == VenusQueueNotReady && h->Read == 798);
    ring[798] = 144;
    ring[799] = HFI_MSG_SYS_PROPERTY_INFO;
    CHECK(venus_queue_receive(&q, 1, pkt, sizeof(pkt), &bytes, &notify, &d) == VenusQueueOk && bytes == 144 &&
          h->Read == 834 && h->RxRequested == 1);
    /* a size that runs past the published write index is not consumed */
    h->Read = 100;
    h->Write = 104;
    ring[100] = 64;
    CHECK(venus_queue_receive(&q, 1, pkt, sizeof(pkt), &bytes, &notify, &d) == VenusQueueNotReady && h->Read == 100);
    /* wrap-around copy */
    h->Read = qs - 3;
    h->Write = 5;
    ring[qs - 3] = 32;
    ring[qs - 2] = 0xA1;
    ring[qs - 1] = 0xA2;
    ring[0] = 0xA3;
    ring[1] = 0xA4;
    ring[2] = 0xA5;
    ring[3] = 0xA6;
    ring[4] = 0xA7;
    CHECK(venus_queue_receive(&q, 1, pkt, sizeof(pkt), &bytes, &notify, &d) == VenusQueueOk && bytes == 32 &&
          pkt[1] == 0xA1 && pkt[3] == 0xA3 && pkt[7] == 0xA7 && h->Read == 5);
    /* oversized packet: dropped, read = write (:311-315) */
    h->Read = 10;
    h->Write = 20;
    ring[10] = 0x10000;
    CHECK(venus_queue_receive(&q, 1, pkt, sizeof(pkt), &bytes, &notify, &d) == VenusQueueDropped && h->Read == 20);
    /* tx_req reported back to the caller */
    h->Read = 30;
    h->Write = 33;
    ring[30] = 12;
    h->TxRequested = 1;
    CHECK(venus_queue_receive(&q, 1, pkt, sizeof(pkt), &bytes, &notify, &d) == VenusQueueOk && notify == 1);
    /* q_size above the ring: invalid before touching anything */
    h->Words = VenusRingWords + 1;
    h->Read = 0;
    h->Write = 1;
    CHECK(venus_queue_receive(&q, 1, pkt, sizeof(pkt), &bytes, &notify, &d) == VenusQueueInvalid);
    h->Words = VenusRingWords;
    /* send: sync sets the message queue rx_req, notify mirrors the command queue rx_req */
    uint32_t init[3] = {12, HFI_CMD_SYS_INIT, 1};
    h->RxRequested = 0;
    CHECK(venus_queue_send(&q, init, 12, 1, &notify) == VenusQueueOk && notify == 1 && h->RxRequested == 1 &&
          q.Table->Header[0].Write == 3);
    CHECK(venus_queue_send(&q, init, 16, 0, &notify) == VenusQueueInvalid); /* size word must match */
    printf("  queue      %s\n", g_fail ? "FAIL" : "ok");
}

static void SizeCases(void)
{
    uint32_t p[64];
    CHECK(v6_vp9_scratch(176, 160) == 5652480u && v6_vp9_scratch(176, 144) == 5652480u);
    CHECK(v6_vp9_persist1() == 9068288u);
    CHECK(v6_nv12_bytes(176, 160) == 61440u && v6_nv12_bytes(176, 144) == 61440u);
    CHECK(v6_nv12_ubwc_bytes(176, 160) == 90112u && v6_nv12_ubwc_bytes(176, 144) == 90112u);
    CHECK(v6_compressed_v4l2(176, 144) == 184320u && v6_vp9_input_linux(176, 160) == 17694720u);
    CHECK(pkt_sys_init(p) == 12 && pkt_sys_get_property(p, 6) == 16 && pkt_sys_debug_config(p, 1, 0x1c) == 24 &&
          pkt_sys_power_control(p, 0) == 20 && pkt_session_init(p, 1, 2, 0x4000) == 20 &&
          pkt_session_cmd(p, HFI_CMD_SESSION_START, 1) == 12 &&
          pkt_session_set_buffers(p, 1, 6, 4096, 0x25b00000) == 36 &&
          pkt_session_release_buffers(p, 1, 6, 4096, 0x25b00000, 1) == 36 &&
          pkt_session_etb(p, 1, 0, 4096, 100, 0, 0x25b00000) == 60 && pkt_session_ftb(p, 1, 1, 4096, 0, 1) == 44 &&
          pkt_session_flush(p, 1, HFI_FLUSH_ALL) == 16);
    uint32_t fs[3] = {1, 176, 144};
    CHECK(pkt_session_set_property(p, 1, HFI_PROPERTY_PARAM_FRAME_SIZE, fs, 3) == 32 && p[3] == 1 && p[5] == 1);
    printf("  sizes      %s  scratch1(176x160) %u  scratch1(176x144) %u  result %zu bytes\n", g_fail ? "FAIL" : "ok",
           v6_vp9_scratch1(176, 160, 1, 4), v6_vp9_scratch1(176, 144, 1, 4), sizeof(VD4_RESULT));
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: test_sim STREAM.ivf ...\n");
        return 2;
    }
    printf("op8venus offline tests\n");
    { /* superframe index, VP9 Annex B */
        const uint8_t one[4] = {0x82, 1, 2, 3}, sup[8] = {1, 2, 3, 0xC1, 1, 2, 0xC1, 0}, fake[4] = {1, 2, 3, 0xC1},
                      tiny[1] = {0xC7};
        CHECK(!vp9_is_superframe(one, 4) && vp9_is_superframe(sup, 7) && !vp9_is_superframe(fake, 4) &&
              !vp9_is_superframe(tiny, 1));
    }
    QueueCases();
    SizeCases();
    for (int a = 1; a < argc; ++a) {
        FILE *f = fopen(argv[a], "rb");
        static uint8_t data[64u << 20];
        size_t n = f ? fread(data, 1, sizeof(data), f) : 0;
        if (f)
            fclose(f);
        int e = ivf_open(&g_ivf, data, (uint32_t)n);
        if (e || g_ivf.frames < 40 || g_ivf.frames > 4096) {
            fprintf(stderr, "%s: need 40..4096 VP9 packets (ivf_open %d)\n", argv[a], e);
            return 2;
        }
        for (uint32_t cut = 0; cut < 200 && cut < n; ++cut) {
            IVF t;
            CHECK(ivf_open(&t, data, (uint32_t)n - 1 - cut) != 0 || t.frames < g_ivf.frames);
        } /* cut files: refused, or fewer whole packets */
        uint32_t pos = 32;
        for (uint32_t i = 0; i < g_ivf.frames; ++i) {
            ivf_next(&g_ivf, &pos, &g_pkt[i], &g_pktSize[i]);
            uint64_t h = PIC_HASH_SEED; /* the reference, without any stride or plane offset */
            static uint8_t row[4096];
            for (uint32_t y = 0; y < SH + SH / 2; ++y) {
                for (uint32_t x = 0; x < SW; ++x)
                    row[x] = Pixel(i, x, y);
                h = pic_hash_row(h, row, SW);
            }
            g_refs[i] = h;
        }
        printf(" %s %ux%u %u frames, arena %.1f MiB\n", argv[a], SW, SH, g_ivf.frames,
               PlanBytes(g_codec, SW, SH) / 1048576.0);
        for (int sc = 0; sc < SRV_COUNT; ++sc)
            if (sc != SRV_INTERLACED)
                Service(sc);
    }

    /* H.264 and HEVC access units are opaque to the session. Use synthetic payloads.
       The last number is how far the firmware rounds the size in its event. */
    static const struct {
        uint32_t codec;
        uint16_t w, h, round;
    } made[] = {{HFI_VIDEO_CODEC_H264, 176, 144, 0},   {HFI_VIDEO_CODEC_H264, 1280, 720, 0},
                {HFI_VIDEO_CODEC_H264, 1920, 1088, 0}, {HFI_VIDEO_CODEC_H264, 3840, 2160, 0},
                {HFI_VIDEO_CODEC_HEVC, 176, 144, 0},   {HFI_VIDEO_CODEC_HEVC, 1280, 720, 0},
                {HFI_VIDEO_CODEC_HEVC, 1920, 1080, 0}, {HFI_VIDEO_CODEC_HEVC, 1920, 1080, 16},
                {HFI_VIDEO_CODEC_HEVC, 1000, 568, 16}, {HFI_VIDEO_CODEC_HEVC, 3840, 2160, 0},
                {HFI_VIDEO_CODEC_HEVC, 4096, 2304, 0}};

    for (unsigned k = 0; k < sizeof(made) / sizeof(made[0]); ++k) {
        static uint8_t pool[65536];
        g_codec = made[k].codec;
        g_round = made[k].round;
        memset(&g_ivf, 0, sizeof(g_ivf));
        g_ivf.width = made[k].w;
        g_ivf.height = made[k].h;
        g_ivf.frames = made[k].w >= 3840 ? 40 : 60;
        for (uint32_t i = 0; i < sizeof(pool); ++i)
            pool[i] = (uint8_t)(i * 2654435761u >> 24);
        for (uint32_t i = 0; i < g_ivf.frames; ++i) {
            g_pkt[i] = pool + i * 97;
            g_pktSize[i] = 50 + (i * 7919) % 40000;
            uint64_t h = PIC_HASH_SEED;
            static uint8_t row[4096];
            for (uint32_t y = 0; y < SH + SH / 2; ++y) {
                for (uint32_t x = 0; x < SW; ++x)
                    row[x] = Pixel(i, x, y);
                h = pic_hash_row(h, row, SW);
            }
            g_refs[i] = h;
        }
        printf(" %s %ux%u (event rounded to %u) %u access units, arena %.1f MiB\n",
               g_codec == HFI_VIDEO_CODEC_H264 ? "H.264" : "HEVC", SW, SH, g_round, g_ivf.frames,
               PlanBytes(g_codec, SW, SH) / 1048576.0);
        for (int sc = 0; sc <= SRV_INTERLACED; ++sc)
            if (sc != SRV_INTERLACED || g_codec == HFI_VIDEO_CODEC_H264)
                Service(sc);
    }
    g_round = 0;
    {
        const uint8_t a[6] = {0, 0, 0, 1, 0x40, 1}, b[5] = {0, 0, 1, 0x26, 1}, c[5] = {0, 0, 1, 0xA6, 1},
                      d[5] = {0, 0, 1, 0x26, 9}, e[5] = {0, 0, 1, 0x26, 0}, f[5] = {0, 0, 1, 0x27, 1};
        CHECK(hevc_starts_with_nal(a, 6) && hevc_starts_with_nal(b, 5) && !hevc_starts_with_nal(c, 5) &&
              !hevc_starts_with_nal(d, 5) && !hevc_starts_with_nal(e, 5) && !hevc_starts_with_nal(f, 5) &&
              !hevc_starts_with_nal(a, 5));
    }
    {
        const uint8_t a[5] = {0, 0, 0, 1, 0x67}, b[4] = {0, 0, 1, 0x65}, c[4] = {0, 1, 0x65, 0}, d[4] = {0, 0, 1, 0xE5},
                      e[3] = {0, 0, 1};
        CHECK(h264_starts_with_nal(a, 5) && h264_starts_with_nal(b, 4) && !h264_starts_with_nal(c, 4) &&
              !h264_starts_with_nal(d, 4) && !h264_starts_with_nal(e, 3) && !h264_starts_with_nal(a, 4));
    }
    /* the offsets of the field table, as the compiler sees them */
    FILE *f = fopen("sim/layout.txt", "w");
    if (f) {
#define VD4_F(t, n)    fprintf(f, "%s %zu %zu\n", #n, offsetof(VD4_RESULT, n), sizeof(((VD4_RESULT *)0)->n));
#define VD4_A(t, n, c) VD4_F(t, n)
        VD4_FIELDS(VD4_F, VD4_A)
#undef VD4_F
#undef VD4_A
        fprintf(f, "sizeof %zu\n", sizeof(VD4_RESULT));
        fclose(f);
    }
    printf("%s (%d failed checks)\n", g_fail ? "FAILED" : "ALL PASSED", g_fail);
    return g_fail ? 1 : 0;
}
