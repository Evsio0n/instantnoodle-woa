/* SPDX-License-Identifier: GPL-2.0-only */
/* test_sim.c: offline test of op8venus on a development host. Builds the shared part of op8venus.c (SysInit, SysProps, Session:
   every HFI packet, wait, event parse, buffer plan, picture save and teardown) with -DVD4_HOST against a mock Venus
   firmware that lives in the same queue memory, on virtual time. The mock checks each command against the Linux
   layouts in hfi_pkt.h/hfi_cmds.h and answers like the firmware would. It also covers the hfi_queue.c receive
   cases (empty, torn write, wrap, overrun, drop) and the host buffer sizes.

     clang -O1 -Wall -Wextra -Wno-multichar -I. test_sim.c hfi_queue.c -o sim/test_sim && sim/test_sim stream.ivf
   stream.ivf: any VP9 profile 0 stream with one frame per packet (no superframes). Writes sim/<scenario>-result.bin. Exit status 0 = all passed. */
#define VD4_HOST 1
#include <stdio.h>
#include <stdarg.h>
#include "op8venus.c"

/* ---- virtual time, registers, registry ---------------------------------------------------------------------- */
static uint64_t g_vt = 1000000;
static uint8_t g_pages[3][4096] __attribute__((aligned(4096)));
static uint32_t g_intr;
static unsigned g_doorbells, g_flushes, g_partials;
static IVF g_ivf;                   /* the stream under test; the mock "decodes" it to a synthetic picture per frame */
static uint64_t g_refs[4096];
static const uint8_t *g_pkt[4096];
static uint32_t g_pktSize[4096];
static VD6_FRAME g_frames[4096];
static uint32_t g_codec = HFI_VIDEO_CODEC_VP9;
#define PICS (g_codec == HFI_VIDEO_CODEC_H264 ? 18 : 11)
#define SW g_ivf.width
#define SH g_ivf.height
static uint8_t Pixel(uint32_t frame, uint32_t x, uint32_t y) { return (uint8_t)((x * 7 + y * 13 + frame * 31) ^ (x >> 4) ^ (y * frame)); }
static void fw_step(void);

ULONG64 KeQueryInterruptTimePrecise(ULONG64 *qpc) { g_vt += 1; if (qpc) *qpc = 0; return g_vt * 10; }
NTSTATUS KeDelayExecutionThread(int mode, BOOLEAN alertable, LARGE_INTEGER *delay)
{
    (void)mode; (void)alertable;
    g_vt += (uint64_t)(-delay->QuadPart) / 10;
    return 0;
}
NTSTATUS ZwFlushKey(HANDLE key) { (void)key; g_flushes++; return 0; }
NTSTATUS WriteValue(PCWSTR name, ULONG type, const VOID *data, ULONG bytes)
{
    (void)type;
    (void)data; (void)bytes;
    if (!wcscmp(name, L"Partial")) g_partials++;
    return 0;
}
ULONG READ_REGISTER_ULONG(volatile ULONG *reg)
{
    if ((uintptr_t)reg == (uintptr_t)&g_pages[2][WRAPPER_INTR_STATUS & 0xFFF]) { fw_step(); return g_intr; }
    return *reg;
}
void WRITE_REGISTER_ULONG(volatile ULONG *reg, ULONG value)
{
    if ((uintptr_t)reg == (uintptr_t)&g_pages[1][CPU_CS_A2HSOFTINTCLR & 0xFFF]) { g_intr = 0; return; }
    if ((uintptr_t)reg == (uintptr_t)&g_pages[1][CPU_IC_SOFTINT & 0xFFF]) { g_doorbells++; return; }
    *reg = value;
}

/* ---- mock firmware ------------------------------------------------------------------------------------------- */
enum { SC_NORMAL, SC_REAL, SC_NOEVENT, SC_TORN, SC_STUCK, SC_SILENT, SC_SYSERR, SC_OPTIONS, SC_NOHASH, SC_RESIZE,
       SC_READONLY, SC_CORRUPT, SC_STALL, SC_MIDSEQ, SC_BAD_TAG, SC_BAD_INPUT, SC_EOS_PICTURE, SC_ONE, SC_COUNT, SC_INTERLACED };
static const char *const ScName[SC_COUNT] = {"normal", "real-event", "noevent", "torn", "stuck", "silent", "syserr", "options",
    "nohash", "resize", "readonly", "corrupt", "stall", "mid-seq", "bad-tag", "bad-input", "eos-picture", "one-by-one"};
typedef struct { uint32_t dev, alloc, tag; } FWBUF;
static struct {
    int sc;
    VENUS_HFI_QUEUES *q;
    uint8_t *bva;
    uint32_t bdev, bbytes, sid;
    int sessionUp, loaded, started, paused, keyPending, eos, decoded, eventDue, tornArmed, stuck;
    uint32_t tornIndex, tornSize;
    uint32_t inW, inH, out2W, out2H, out2Fmt, outFmt, ms[4], out2Size, outSize, cnt[4], workMode, workRoute, core;
    uint32_t order, conceal8, conceal10, dbgConfig, dbgMode, power, concealSeen;
    uint32_t intSize[9], intAddr[9], intSets, constraints[10];
    FWBUF opb[64], dpb[64];
    FWBUF in[16], held;
    int nin, heldFor, eosDone, maxIn, reuse[64], srv;
    uint32_t eosAddr;
    int nopb, ndpb, errors, cmds, conts, flushes, stops, relres, relbufs, aborts, ends, getprops;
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
    for (uint32_t i = 0; i < words; ++i) { Ring(qi)[wr] = (torn && i == 0) ? 0 : p[i]; wr = (wr + 1) % qs; }
    h->Write = wr;                 /* torn: the index is visible before the size word (the D3 hypothesis) */
    if (torn) { fw.tornArmed = 1; fw.tornIndex = start; fw.tornSize = p[0]; }
    if (qi == 1) g_intr |= INTR_A2HCPU;
}
static void post(const uint32_t *p) { post_q(1, p, p[0] / 4, 0); }
static void dbg(const char *text)
{
    uint32_t p[64] = {0};
    size_t n = strlen(text) + 1;
    uint32_t words = 6 + (uint32_t)((n + 3) / 4);
    p[0] = words * 4; p[1] = HFI_MSG_SYS_DEBUG; p[2] = HFI_DEBUG_MSG_HIGH; p[3] = (uint32_t)n;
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
    p[1] = HFI_MSG_EVENT_NOTIFY; p[2] = fw.sid; p[3] = HFI_EVENT_SESSION_SEQUENCE_CHANGED; p[4] = data1; p[5] = 8;
    uint32_t props[] = {
        HFI_PROPERTY_PARAM_FRAME_SIZE, HFI_BUFFER_OUTPUT, SW, SH,
        HFI_PROPERTY_PARAM_PROFILE_LEVEL_CURRENT, 1, 0x200,
        HFI_PROPERTY_PARAM_VDEC_PIXEL_BITDEPTH, HFI_BUFFER_OUTPUT, 0,
        HFI_PROPERTY_PARAM_VDEC_PIC_STRUCT, 1,
        HFI_PROPERTY_PARAM_VDEC_COLOUR_SPACE, 0,
        HFI_PROPERTY_CONFIG_BUFFER_REQUIREMENTS, HFI_BUFFER_OUTPUT, 90112, 0, 1, 11, 11, 1, 256,
        HFI_INDEX_EXTRADATA_INPUT_CROP, 28, 1, 0, 0, 0, SW, SH,
        HFI_PROPERTY_PARAM_VDEC_DPB_COUNTS, 8, 8, 8, 0, 11,
    };
    if (fw.sc == SC_RESIZE) props[2] = SW == 1920 ? 1280 : 1920;
    if (g_codec == HFI_VIDEO_CODEC_H264) { props[16] = props[17] = PICS; props[34] = PICS; }
    if (fw.sc == SC_INTERLACED) props[11] = 0;
    /* 2026-12-16: the property words the real 00113 firmware sent on the phone (#1681 and #106, identical). fw_min_cnt is 32:
       the count NumBufs() gave it. #106 stopped here because SequenceFits() compared 32 with our 11 DPBs. */
    uint32_t real[] = {
        0x00001001u, 0x00000000u, 0x000000b0u, 0x00000090u, 0x00001005u, 0x00000001u, 0x00000800u, 0x01003007u,
        0x00000002u, 0x00000000u, 0x01003009u, 0x00000001u, 0x01204004u, 0x00000002u, 0x00202001u, 0x00000000u,
        0x00000000u, 0x00000000u, 0x00000020u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x0700000eu,
        0x0000001cu, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x000000b0u, 0x00000090u, 0x0120300eu,
        0x00000008u, 0x00000008u, 0x00000008u, 0x00000000u, 0x00000020u,
    };
    real[2] = real[29] = SW; real[3] = real[30] = SH;
    if (fw.sc == SC_REAL) {
        for (uint32_t i = 0; i < sizeof(real) / 4; ++i) p[n++] = real[i];
        p[0] = n * 4;
        post(p);
        fw.paused = 1;
        return;
    }
    for (uint32_t i = 0; i < sizeof(props) / 4; ++i) p[n++] = props[i];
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
    case HFI_PROPERTY_PARAM_FRAME_SIZE: want = 3;
        if (d[0] == HFI_BUFFER_INPUT) { fw.inW = d[1]; fw.inH = d[2]; }
        else if (d[0] == HFI_BUFFER_OUTPUT2) { fw.out2W = d[1]; fw.out2H = d[2]; }
        else fwerr("frame size type %u", d[0]);
        break;
    case HFI_PROPERTY_CONFIG_VIDEOCORES_USAGE: want = 1; fw.core = d[0]; break;
    case HFI_PROPERTY_PARAM_VDEC_CONCEAL_COLOR: want = 2; fw.conceal8 = d[0]; fw.conceal10 = d[1]; fw.concealSeen++; break;
    case HFI_PROPERTY_PARAM_VDEC_OUTPUT_ORDER: want = 1; fw.order = d[0]; if (fw.started) fwerr("output order after START"); break;
    case HFI_PROPERTY_PARAM_WORK_ROUTE: want = 1; fw.workRoute = d[0]; break;
    case HFI_PROPERTY_PARAM_WORK_MODE: want = 1; fw.workMode = d[0]; break;
    case HFI_PROPERTY_PARAM_UNCOMPRESSED_FORMAT_SELECT: want = 2;
        if (d[0] == HFI_BUFFER_OUTPUT2) fw.out2Fmt = d[1]; else if (d[0] == HFI_BUFFER_OUTPUT) fw.outFmt = d[1];
        else fwerr("format type %u", d[0]);
        break;
    case HFI_PROPERTY_PARAM_UNCOMPRESSED_PLANE_ACTUAL_CONSTRAINTS_INFO: want = 10;
        memcpy(fw.constraints, d, 40);
        break;
    case HFI_PROPERTY_PARAM_VDEC_MULTI_STREAM: want = 2; if (d[0] < 4) fw.ms[d[0]] = d[1] + 1; break;
    case HFI_PROPERTY_PARAM_BUFFER_SIZE_ACTUAL: want = 2;
        if (d[0] == HFI_BUFFER_OUTPUT2) fw.out2Size = d[1]; else if (d[0] == HFI_BUFFER_OUTPUT) fw.outSize = d[1];
        else fwerr("bufsize type %u", d[0]);
        break;
    case HFI_PROPERTY_PARAM_BUFFER_COUNT_ACTUAL: want = 3;
        if (d[0] < 4) fw.cnt[d[0]] = d[1]; if (d[2] != d[1]) fwerr("count_min_host %u != %u", d[2], d[1]);
        break;
    default: fwerr("unexpected session property %#x", t); return;
    }
    if (p[3] != 1 || words != want) fwerr("property %#x: num %u, %u payload words (want %u)", t, p[3], words, want);
}

static void fbd(FWBUF b, uint32_t stream, uint32_t filled, uint32_t flags)
{
    uint32_t p[FBD_WORDS] = {0};
    p[0] = FBD_WORDS * 4; p[1] = HFI_MSG_SESSION_FILL_BUFFER; p[2] = fw.sid; p[FBD_STREAM_ID] = stream;
    p[FBD_FLAGS] = flags; p[FBD_ALLOC_LEN] = b.alloc; p[FBD_FILLED_LEN] = filled; p[FBD_OFFSET] = 0;
    p[FBD_FRAME_WIDTH] = filled ? SW : 0; p[FBD_FRAME_HEIGHT] = filled ? SH : 0; p[FBD_OUTPUT_TAG] = b.tag;
    if (filled) p[FBD_INPUT_TAG] = (unsigned)fw.decoded-1;
    p[FBD_PICTURE_TYPE] = filled ? 1 : 0; p[FBD_PACKET_BUFFER] = b.dev;
    post(p);
}

static void cmd(const uint32_t *p, uint32_t size)
{
    uint32_t type = p[1];
    fw.cmds++;
    if (type != HFI_CMD_SYS_INIT && type != HFI_CMD_SYS_GET_PROPERTY && type != HFI_CMD_SYS_SET_PROPERTY &&
        type != HFI_CMD_SYS_SESSION_INIT && p[2] != fw.sid) { fwerr("cmd %#x for session %#x", type, p[2]); return; }
    switch (type) {
    case HFI_CMD_SYS_INIT: {
        if (size != 12 || p[2] != HFI_VIDEO_ARCH_OX) fwerr("SYS_INIT %u %u", size, p[2]);
        static uint32_t big[798];             /* D3 saw a 798-word SYS_INIT_DONE */
        big[0] = sizeof(big); big[1] = HFI_MSG_SYS_INIT; big[2] = HFI_ERR_NONE; big[3] = 1;
        for (uint32_t i = 4; i < 798; ++i) big[i] = 0x11110000u + i;
        post(big);
        dbg("VIDC_HIGH: sys init done\n");
        break;
    }
    case HFI_CMD_SYS_GET_PROPERTY: {
        if (size != 16 || p[2] != 1 || p[3] != HFI_PROPERTY_SYS_IMAGE_VERSION) fwerr("SYS_GET_PROPERTY");
        uint32_t v[36] = {144, HFI_MSG_SYS_PROPERTY_INFO, 1, HFI_PROPERTY_SYS_IMAGE_VERSION};
        memcpy(v + 4, "14:VIDEO.VPU.1.0-00113-PROD-1", 30);
        post_q(1, v, 36, fw.sc == SC_TORN || fw.sc == SC_STUCK);
        if (fw.sc == SC_STUCK) fw.stuck = 1;
        break;
    }
    case HFI_CMD_SYS_SET_PROPERTY:
        if (p[3] == HFI_PROPERTY_SYS_DEBUG_CONFIG && size == 24 && p[2] == 1) { fw.dbgConfig = p[4]; fw.dbgMode = p[5]; }
        else if (p[3] == HFI_PROPERTY_SYS_CODEC_POWER_PLANE_CTRL && size == 20 && p[2] == 1) fw.power = p[4] + 1;
        else fwerr("SYS_SET_PROPERTY %#x size %u", p[3], size);
        break;
    case HFI_CMD_SYS_SESSION_INIT:
        if (size != 20 || p[3] != VIDC_SESSION_TYPE_DEC || p[4] != g_codec) fwerr("SESSION_INIT");
        fw.sid = p[2];
        fw.sessionUp = 1;
        { uint32_t d[5] = {20, HFI_MSG_SYS_SESSION_INIT, fw.sid, HFI_ERR_NONE, 0}; post(d); }
        break;
    case HFI_CMD_SESSION_SET_PROPERTY:
        if (fw.started && !fw.paused) fwerr("property while running");
        sess_prop(p, size);
        break;
    case HFI_CMD_SESSION_GET_PROPERTY: {
        fw.getprops++;
        if (size != 20 || p[3] != 1 || p[4] != HFI_PROPERTY_CONFIG_BUFFER_REQUIREMENTS) fwerr("GET_PROPERTY");
        uint32_t d[5 + 3 * 8] = {20 + 3 * 32, HFI_MSG_SESSION_PROPERTY_INFO, fw.sid, 1,
                                 HFI_PROPERTY_CONFIG_BUFFER_REQUIREMENTS,
                                 HFI_BUFFER_INTERNAL_SCRATCH, 6000000, 0, 1, 1, 1, 1, 256,
                                 HFI_BUFFER_OUTPUT, 90112, 0, 1, 11, 11, 1, 256,
                                 HFI_BUFFER_INTERNAL_PERSIST_1, 9068288, 0, 1, 1, 1, 1, 256};
        post(d);
        break;
    }
    case HFI_CMD_SESSION_SET_BUFFERS:
        if (size != 36 || p[3] < 4 || p[3] > 8 || p[6] != p[4] || p[5] != 0 || p[7] != 1 || !in_arena(p[8], p[4]))
            fwerr("SET_BUFFERS type %u size %u addr %#x", p[3], p[4], p[8]);
        else { fw.intSize[p[3]] = p[4]; fw.intAddr[p[3]] = p[8]; fw.intSets++; }
        break;
    case HFI_CMD_SESSION_RELEASE_BUFFERS:
        if (size != 36 || p[6] != 1 || p[7] != 1 || p[3] < 4 || p[3] > 8 || fw.intAddr[p[3]] != p[8])
            fwerr("RELEASE_BUFFERS type %u addr %#x", p[3], p[8]);
        else fw.intAddr[p[3]] = 0;
        fw.relbufs++;
        done(HFI_MSG_SESSION_RELEASE_BUFFERS, 1, 0, 0);
        break;
    case HFI_CMD_SESSION_LOAD_RESOURCES:
        if (fw.order != (g_codec == HFI_VIDEO_CODEC_H264 ? HFI_OUTPUT_ORDER_DECODE : 0)) fwerr("output order %#x", fw.order);
        if (g_codec == HFI_VIDEO_CODEC_H264 && fw.intSize[7] < v6_h264_scratch1(SW, V6_ALIGN(SH, 32), 1, 4)) fwerr("scratch1 %u", fw.intSize[7]);
        if (fw.intSize[6] < 5652480 || fw.intSize[5] < (g_codec == HFI_VIDEO_CODEC_H264 ? 278528u : 9068288u) || !fw.intAddr[7] || fw.intAddr[4] || fw.intAddr[8])
            fwerr("LOAD_RESOURCES with internal buffers %u/%u/%u", fw.intSize[6], fw.intSize[7], fw.intSize[5]);
        if (fw.out2Fmt != HFI_COLOR_FORMAT_NV12 || fw.outFmt != HFI_COLOR_FORMAT_NV12_UBWC) fwerr("formats");
        fw.loaded = 1;
        done(HFI_MSG_SESSION_LOAD_RESOURCES, 0, 0, 0);
        break;
    case HFI_CMD_SESSION_START:
        if (!fw.loaded) fwerr("START before LOAD");
        fw.started = 1;
        done(HFI_MSG_SESSION_START, 0, 0, 0);
        break;
    case HFI_CMD_SESSION_EMPTY_BUFFER: {
        if (size != 60) { fwerr("ETB size %u", size); break; }
        uint32_t flags = p[5], alloc = p[9], filled = p[10], tag = p[11], addr = p[12];
        if (flags & HFI_BUFFERFLAG_EOS) {
            if (addr != 0xdeadb000u || filled || fw.eos) fwerr("drain addr %#x filled %u", addr, filled);
            fw.eos = 1; fw.eosAddr = addr;
            break;
        }
        uint32_t want = (uint32_t)(fw.decoded + fw.nin);
        if (fw.eos || !in_arena(addr, alloc) || tag != want || tag >= g_ivf.frames || filled != g_pktSize[tag] || filled > alloc ||
            memcmp(fw.bva + (addr - fw.bdev), g_pkt[tag], filled)) { fwerr("ETB payload tag %u want %u", tag, want); break; }
        for (int i = 0; i < fw.nin; ++i) if (fw.in[i].dev == addr) fwerr("input buffer %#x reused while the firmware has it", addr);
        if (fw.nin >= 16) { fwerr("too many inputs"); break; }
        fw.in[fw.nin++] = (FWBUF){addr, filled, tag};
        if (fw.nin > fw.maxIn) fw.maxIn = fw.nin;
        if (tag || fw.sc == SC_SILENT) break;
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
        if (size != 44 || p[3] > 1) { fwerr("FTB size %u stream %u", size, p[3]); break; }
        FWBUF b = {p[8], p[5], p[7]};
        uint32_t need = p[3] ? v6_nv12_bytes(SW, V6_ALIGN(SH, 32)) : v6_nv12_ubwc_bytes(SW, V6_ALIGN(SH, 32));
        if (b.alloc < need || !in_arena(b.dev, b.alloc)) fwerr("FTB stream %u alloc %u", p[3], b.alloc);
        if (p[3]) {
            for (int i = 0; i < fw.nopb; ++i) if (fw.opb[i].dev == b.dev) fwerr("output buffer %u queued twice", b.tag);
            if (fw.heldFor && fw.held.dev == b.dev) fwerr("output buffer %u returned while still a reference", b.tag);
            if (fw.nopb >= 64) { fwerr("too many outputs"); break; }
            fw.opb[fw.nopb++] = b;
            if (b.tag < 64) fw.reuse[b.tag]++;
        } else if (fw.ndpb < 64) {
            fw.dpb[fw.ndpb++] = b;
        }
        break;
    }
    case HFI_CMD_SESSION_CONTINUE:
        if (!fw.paused) fwerr("CONTINUE while not paused");
        fw.paused = 0;
        fw.conts++;
        break;
    case HFI_CMD_SESSION_FLUSH:
        if (size != 16 || p[3] != HFI_FLUSH_ALL) fwerr("FLUSH");
        for (int i = 0; i < fw.nopb; ++i) fbd(fw.opb[i], 1, 0, 0);
        for (int i = 0; i < fw.ndpb; ++i) fbd(fw.dpb[i], 0, 0, 0);
        fw.nopb = fw.ndpb = 0;
        fw.flushes++;
        done(HFI_MSG_SESSION_FLUSH, 1, p[3], 0);
        break;
    case HFI_CMD_SESSION_STOP: fw.stops++; fw.started = 0; done(HFI_MSG_SESSION_STOP, 0, 0, 0); break;
    case HFI_CMD_SESSION_RELEASE_RESOURCES:
        fw.relres++; fw.loaded = 0; done(HFI_MSG_SESSION_RELEASE_RESOURCES, 0, 0, 0); break;
    case HFI_CMD_SYS_SESSION_END:
        for (int t = 4; t <= 8; ++t) if (fw.intAddr[t]) fwerr("SESSION_END with buffer type %d still set", t);
        fw.ends++; fw.sessionUp = 0; done(HFI_MSG_SYS_SESSION_END, 0, 0, 0); break;
    case HFI_CMD_SYS_SESSION_ABORT: fw.aborts++; done(HFI_MSG_SYS_SESSION_ABORT, 0, 0, 0); break;
    default: fwerr("unknown command %#x size %u", type, size); break;
    }
}

static void input_back(void)
{
    uint32_t e[EBD_WORDS + 9] = {EBD_WORDS * 4, HFI_MSG_SESSION_EMPTY_BUFFER, fw.sid};
    e[EBD_FILLED_LEN] = fw.in[0].alloc; e[EBD_INPUT_TAG] = fw.in[0].tag; e[EBD_PACKET_BUFFER] = fw.in[0].dev;
    if (fw.sc == SC_BAD_INPUT && fw.in[0].tag == 15) e[EBD_PACKET_BUFFER] += 4096;
    memset(fw.bva + (fw.in[0].dev - fw.bdev), 0xEE, fw.in[0].alloc);      /* the host must not count on it any more */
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
    if (!fw.started || fw.paused || fw.sc == SC_SILENT || fw.sc == SC_SYSERR) return;
    if (fw.sc == SC_STALL && fw.decoded == 20) return;
    if (!fw.nopb || fw.ndpb < PICS) return;
    if (!fw.nin) {
        if (fw.eos && !fw.eosDone) {
            uint32_t e[EBD_WORDS + 9] = {EBD_WORDS * 4, HFI_MSG_SESSION_EMPTY_BUFFER, fw.sid};
            e[EBD_PACKET_BUFFER] = fw.eosAddr;
            fw.eosDone = 1;
            post(e);
            if (fw.sc != SC_EOS_PICTURE) fbd(take_opb(), 1, 0, HFI_BUFFERFLAG_EOS | HFI_BUFFERFLAG_DROP_FRAME);   /* as the real one, #111 */
        }
        return;
    }
    if (fw.sc == SC_EOS_PICTURE && fw.nin == 1 && fw.decoded == (int)g_ivf.frames - 1 && !fw.eos) return;
    if (fw.sc == SC_MIDSEQ && fw.decoded == 25) { event_seq(HFI_EVENT_DATA_SEQ_INSUFFICIENT); return; }
    FWBUF b = take_opb();
    if (fw.srv && (uint32_t)fw.decoded + 1 < g_ivf.frames && g_pktSize[fw.decoded + 1] == 1) {   /* a hidden frame: an empty, dropped output (#112) */
        fw.decoded++;
        input_back();
        fbd(b, 1, 0, HFI_BUFFERFLAG_DROP_FRAME);
        return;
    }
    uint32_t n = (uint32_t)fw.decoded++, stride = V6_ALIGN(SW, 128), lines = V6_ALIGN(V6_ALIGN(SH, 32), 32), flags = 0;
    uint8_t *dst = fw.bva + (b.dev - fw.bdev);
    for (uint32_t y = 0; y < SH; ++y) for (uint32_t x = 0; x < SW; ++x) dst[y * stride + x] = Pixel(n, x, y);
    for (uint32_t y = 0; y < SH / 2; ++y) for (uint32_t x = 0; x < SW; ++x) dst[(lines + y) * stride + x] = Pixel(n, x, SH + y);
    if (fw.sc == SC_CORRUPT && n == 7) dst[(lines + SH / 2 - 1) * stride + SW - 1] ^= 1;      /* the very last visible byte */
    input_back();
    if (fw.heldFor && !--fw.heldFor) {
        uint32_t e[9] = {36, HFI_MSG_EVENT_NOTIFY, fw.sid, HFI_EVENT_RELEASE_BUFFER_REFERENCE, 0, 0, fw.held.dev, 0, fw.held.tag};
        post(e);
    } else if (fw.sc == SC_READONLY && !fw.heldFor && n % 5 == 1) {
        fw.held = b; fw.heldFor = 3; flags |= HFI_BUFFERFLAG_READONLY;
    }
    if (fw.sc == SC_EOS_PICTURE && n == g_ivf.frames - 1) { flags |= HFI_BUFFERFLAG_EOS; fw.eosDone = 1; }
    if (fw.sc == SC_BAD_TAG && n == 30) b.tag = (b.tag + 1) % 11;                  /* names a buffer the firmware still has */
    fbd(b, 1, v6_nv12_bytes(SW, V6_ALIGN(SH, 32)), flags);
}

static void fw_step(void)
{
    if (!fw.q) return;
    if (fw.tornArmed && !fw.stuck) { Ring(1)[fw.tornIndex] = fw.tornSize; fw.tornArmed = 0; }
    volatile VENUS_QUEUE_HEADER *h = Hdr(0);
    static uint32_t p[VenusPacketMax / 4];
    while (h->Read != h->Write) {
        uint32_t rd = h->Read, qs = h->Words, size = Ring(0)[rd], words = size / 4;
        if (!words || size > VenusPacketMax || (size & 3)) { fwerr("bad command size %u", size); h->Read = h->Write; break; }
        for (uint32_t i = 0; i < words; ++i) p[i] = Ring(0)[(rd + i) % qs];
        h->Read = (rd + words) % qs;
        cmd(p, size);
    }
    decode();
}

/* ---- checks -------------------------------------------------------------------------------------------------- */
static int g_fail;
#define CHECK(cond) do { if (!(cond)) { g_fail++; fprintf(stderr, "    FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static void Save(const char *path, const void *p, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (f) { fwrite(p, 1, n, f); fclose(f); }
}

static void Scenario(int sc)
{
    static uint8_t qmem[VenusArenaBytes] __attribute__((aligned(4096)));
    const ULONG64 arena = PlanBytes(g_codec, SW, SH);
    uint8_t *bmem = aligned_alloc(4096, arena);
    VENUS_HFI_QUEUES q;
    VCM_STATE v;
    CTX c;
    VD4_RESULT *r = calloc(1, sizeof(*r));
    int before = g_fail;
    memset(&fw, 0, sizeof(fw));
    memset(&q, 0, sizeof(q));
    memset(&v, 0, sizeof(v));
    memset(&c, 0, sizeof(c));
    memset(bmem, 0, arena);
    memset(g_frames, 0, sizeof(g_frames));
    memset(g_pages, 0, sizeof(g_pages));
    g_intr = 0; g_doorbells = g_flushes = g_partials = 0;
    if (!venus_queue_initialize(&q, qmem, VenusArenaBytes) || !venus_queue_stage_rings(&q, 0x25800000u)) {
        CHECK(!"queue init"); return;
    }
    v.Q.Va = qmem; v.Q.Dev = 0x25800000u; v.Q.Bytes = QUEUE_BYTES;
    v.B.Va = bmem; v.B.Dev = 0x25B00000u; v.B.Bytes = arena;
    r->Magic = VD4_MAGIC; r->Version = VD4_VERSION; r->Bytes = sizeof(*r);
    r->Options = sc == SC_OPTIONS ? (OPT_FW_BUFREQ | OPT_NO_CONCEAL | OPT_MIN_INPUT) : sc == SC_NOHASH ? OPT_NO_HASH : sc == SC_ONE ? OPT_ONE_BY_ONE : 0;
    r->FwDebugMask = DEFAULT_FW_DEBUG;
    r->DrainAddr = 0xdeadb000u;
    r->Flags = F_GATE_OK | F_VCM_OK | F_QUEUE_STAGED | F_PIL_OPEN | F_LOADED | F_AUTHED | F_CTRL_OK | F_MMIO_MAPPED;
    r->Flags2 = F2_BUF_ARENA;
    r->GateOk = 1;
    r->DevAddr = v.Q.Dev; r->BufDevAddr = v.B.Dev; r->BufBytes = (uint32_t)arena;
    for (int i = 0; i < 3; ++i) c.io.Page[i] = g_pages[i];
    c.r = r; c.v = &v; c.q = &q;
    c.rx = calloc(1, VenusPacketMax);       /* BootVenus allocates these in the driver */
    c.tx = calloc(1, 4096);
    c.t0 = NowUs();
    c.deadline = MAIN_DEADLINE_US;
    c.codec = g_codec; c.ivf = g_ivf; c.ref = g_refs; c.refCount = g_ivf.frames; c.frames = g_frames; c.row = malloc(SW); c.arenaBytes = arena;
    fw.q = &q; fw.bva = bmem; fw.bdev = (uint32_t)v.B.Dev; fw.bbytes = (uint32_t)arena; fw.sc = sc;

    SysInit(&c);                              /* the shared op8vd4.c code from here on */
    if ((r->Flags & F_INIT_DONE_OK) && !c.fatal) {
        SysProps(&c);
        if (!c.fatal) Session(&c);
    }
    for (ULONG i = 0; i < 3; ++i) {           /* the BootVenus snapshot part */
        volatile VENUS_QUEUE_HEADER *h = &q.Table->Header[i];
        r->QueueRead[i] = h->Read; r->QueueWrite[i] = h->Write;
        r->QueueRxReq[i] = h->RxRequested; r->QueueTxReq[i] = h->TxRequested;
        for (ULONG j = 0; j < VenusHeaderWords; ++j) r->QueueHeaderEnd[i * VenusHeaderWords + j] = ((volatile uint32_t *)h)[j];
    }
    r->Flags |= F_UNLOADED | F_REGS_RESTORED;
    r->WorkerUs = Since(&c);
    r->Stage = VD4_STEP_DONE;

    char path[256];
    snprintf(path, sizeof(path), "sim/%s-result.bin", ScName[sc]);
    Save(path, r, sizeof(*r));

    const uint32_t f2 = r->Flags2;
    const uint32_t okSession = F2_SYS_PROPS | F2_SESSION | F2_CONFIGURED | F2_BUFS_SET | F2_LOADED | F2_STARTED |
                               F2_ETB | F2_OUTPUTS_QUEUED | F2_FLUSHED | F2_STOPPED | F2_RELEASED |
                               F2_BUFS_RELEASED | F2_ENDED;
    CHECK(r->Flags & F_INIT_DONE_OK);
    CHECK(r->InitDoneBytes == 3192);
    CHECK(r->StepCount <= VD4_STEP_MAX && r->PktCount <= VD4_PKT_MAX);
    CHECK(r->WorkerUs < MAIN_DEADLINE_US);
    if (sc != SC_STUCK) {
        CHECK(r->Flags & F_VERSION);
        CHECK(f2 & F2_VERSION_PARSED);
        CHECK(r->FwRev == ((1u << 24) | 113u));
        CHECK(r->DrainAddr == 0xdeadb000u);
        CHECK(!memcmp(r->FwVersion, "14:VIDEO.VPU.1.0-00113-PROD-1", 30));
        CHECK(fw.dbgMode == HFI_DEBUG_MODE_QUEUE && fw.dbgConfig == DEFAULT_FW_DEBUG && fw.power == 1);
        CHECK(fw.inW == (sc == SC_OPTIONS ? 128u : SW) && fw.inH == (sc == SC_OPTIONS ? 128u : SH));
        CHECK(fw.out2W == SW && fw.out2H == V6_ALIGN(SH, 32));
        CHECK(fw.out2Size == v6_nv12_bytes(SW, V6_ALIGN(SH, 32)) && fw.outSize == v6_nv12_ubwc_bytes(SW, V6_ALIGN(SH, 32)));
        CHECK(fw.cnt[1] == 32 && fw.cnt[2] == 32 && fw.cnt[3] == 32);
        CHECK(fw.ms[2] == 1 && fw.ms[3] == 2);             /* OUTPUT disabled, OUTPUT2 enabled (+1 encoded) */
        CHECK(fw.workMode == (SH > 704 ? 2u : 1u) && fw.workRoute == 4 && fw.core == 1);
        CHECK(fw.constraints[0] == HFI_BUFFER_OUTPUT2 && fw.constraints[1] == 2 && fw.constraints[2] == 128 &&
              fw.constraints[4] == 32 && fw.constraints[8] == 16 && fw.constraints[9] == 256);
        if (sc == SC_OPTIONS) CHECK(!fw.concealSeen && fw.getprops == 1 && (f2 & F2_FWREQ) && r->FwReqCount == 3);
        else CHECK(fw.concealSeen == 1 && fw.conceal8 == 0x808010u && fw.conceal10 == 0x08020010u && !fw.getprops);
        if (SW == 176) CHECK(fw.intSize[6] == (sc == SC_OPTIONS ? 6000000u : 5652480u) && fw.intSize[5] == 9068288u);
        if (SW == 176) CHECK(r->LinuxSize[0] == 5652480u && r->LinuxSize[2] == 9068288u && r->LinuxSize[3] == 61440u &&
              r->LinuxSize[4] == 90112u && r->LinuxSize[5] == 184320u);
    }
    const uint32_t N = g_ivf.frames;
    switch (sc) {
    case SC_NORMAL: case SC_REAL: case SC_NOEVENT: case SC_TORN: case SC_OPTIONS: case SC_NOHASH: case SC_READONLY: case SC_CORRUPT:
    case SC_EOS_PICTURE: case SC_ONE:
        CHECK((f2 & okSession) == okSession);
        CHECK(!(f2 & (F2_SESSION_ERROR | F2_ABORTED | F2_DEADLINE | F2_ALLOC_FAIL)));
        CHECK(!(r->Flags & (F_QUEUE_BAD | F_SYS_ERROR | F_WATCHDOG)));
        CHECK(fw.ends == 1 && fw.stops == 1 && fw.relres == 1 && fw.flushes == 1 && !fw.aborts);
        CHECK(r->StreamExit == 0 && r->InputsSent == N && r->InputsReturned == N && r->Outputs == N && fw.decoded == (int)N);
        CHECK(r->EosSeen == 1 && r->DrainSent == 1 && !r->BadReturns && !r->InputErrors && !r->CorruptOutputs && !r->DroppedOutputs);
        CHECK(r->EmptyOutputs == (sc == SC_EOS_PICTURE ? 0u : 1u) && (r->EosFlags & HFI_BUFFERFLAG_EOS));
        if (sc == SC_ONE) CHECK(fw.maxIn == 1 && r->MaxInputs == 1 && r->LatCount == N - 1 && r->LatMinUs <= r->LatMaxUs && r->LatSumUs);
        else CHECK(fw.maxIn == (int)INPUT_BUFS && r->MaxInputs == INPUT_BUFS && !r->LatCount);
        CHECK(r->InputBytes == g_ivf.bytes - 32 - 12 * N);
        if (sc == SC_NOHASH) CHECK(!r->HashMatch && !r->HashBad);
        else if (sc == SC_CORRUPT) CHECK(r->HashMatch == N - 1 && r->HashBad == 1 && r->HashFirstBad == 7);
        else CHECK(r->HashMatch == N && !r->HashBad);
        for (uint32_t i = 0; i < N; ++i) CHECK(g_frames[i].Input == i && g_frames[i].Width == SW && g_frames[i].Height == SH);
        for (int i = 0; i < 11; ++i) CHECK(fw.reuse[i] >= 2);                  /* every output buffer was recycled */
        if (sc == SC_READONLY) CHECK(r->HeldOutputs >= 5 && r->ReleaseRefCount >= r->HeldOutputs - 1); else CHECK(!r->HeldOutputs);
        if (sc == SC_NOEVENT) CHECK(!(f2 & F2_SEQ_EVENT) && !r->ContinueSent);
        else CHECK((f2 & F2_SEQ_EVENT) && (f2 & F2_RECONFIG) && r->ReallocCount == 1 && fw.conts == 1 && r->ContinueSent == 1);
        if (sc == SC_REAL) CHECK(r->SeqDpbFwMin == 32 && r->SeqBufCountMin == 0 && r->SeqParseEnd == 172 && !(f2 & F2_INSUFFICIENT));
        if (sc == SC_TORN) CHECK((f2 & F2_NOT_READY_SEEN) && r->BadRecvCount == 1 && r->BadRecvResolved == 1);
        break;
    case SC_STUCK:
        CHECK(r->Flags & F_QUEUE_BAD);
        CHECK(!(r->Flags & F_VERSION) && !(f2 & F2_SESSION) && !fw.sessionUp);
        break;
    case SC_SILENT:
        CHECK((f2 & (F2_SESSION | F2_STARTED | F2_ETB | F2_OUTPUTS_QUEUED | F2_DRAIN | F2_ENDED)) ==
              (F2_SESSION | F2_STARTED | F2_ETB | F2_OUTPUTS_QUEUED | F2_DRAIN | F2_ENDED));
        CHECK(!(f2 & (F2_FBD_OPB | F2_EBD)) && !r->Outputs && fw.ends == 1 && fw.flushes == 1);
        break;
    case SC_RESIZE:
        CHECK(!r->Outputs && !fw.conts && !fw.decoded && (f2 & F2_ALLOC_FAIL) && fw.ends == 1);
        break;
    case SC_STALL:
        CHECK(r->StreamExit == 52 && r->Outputs == 20 && r->HashMatch == 20 && fw.ends == 1 && fw.flushes == 1 && fw.stops == 1);
        break;
    case SC_MIDSEQ:
        CHECK(r->StreamExit == 53 && r->Outputs >= 20 && !r->HashBad && fw.ends == 1 && fw.flushes == 1);
        break;
    case SC_BAD_TAG:
        CHECK(r->StreamExit == 40 && r->Outputs == 30 && fw.ends == 1 && fw.flushes == 1);
        break;
    case SC_BAD_INPUT:
        CHECK(r->StreamExit == 54 && r->BadReturns == 1 && fw.ends == 1 && fw.flushes == 1);
        break;
    case SC_SYSERR:
        CHECK((r->Flags & F_SYS_ERROR) && !r->Outputs && !fw.ends && !fw.stops);
        break;
    default: break;
    }
    CHECK(r->BufUsed <= arena);
    CHECK(fw.errors == 0);
    printf("  %-11s %s  steps %2u pkts %3u/%3u  virtual %5.2f s  flags %08x flags2 %08x  partial %u out %u exit %u\n",
           ScName[sc], g_fail == before ? "ok  " : "FAIL", r->StepCount, r->PktCount, r->PktTotal,
           r->WorkerUs / 1e6, r->Flags, f2, g_partials, r->Outputs, r->StreamExit);
    free(r);
    free(bmem);
    free(c.row);
    free(c.rx);
    free(c.tx);
    fw.q = NULL;
}

/* ---- op8venus: DECODE requests instead of a file --------------------------------------------------------------- */
enum { SRV_NORMAL, SRV_READONLY, SRV_CLOSE_FIRST, SRV_STALL, SRV_MIDSEQ, SRV_CORRUPT, SRV_IDLE, SRV_INTERLACED, SRV_COUNT };
static const char *const SrvName[SRV_COUNT] = {"srv-normal", "srv-readonly", "srv-close-first", "srv-stall", "srv-mid-seq", "srv-corrupt", "srv-idle-2h", "srv-interlaced"};
static const int SrvFw[SRV_COUNT] = {SC_REAL, SC_READONLY, SC_REAL, SC_STALL, SC_MIDSEQ, SC_CORRUPT, SC_REAL, SC_INTERLACED};
static struct { int sc; uint32_t next, last, asked, good, bad, failed, after; uint8_t *out; uint32_t pitch; SRV_REQ q; } srv;

static SRV_REQ *SrvNext(CTX *c)
{
    (void)c;
    CHECK(!srv.out);
    if (srv.failed) { srv.after++; return NULL; }                       /* the session must not ask again after an error */
    if (srv.sc == SRV_CLOSE_FIRST || srv.next >= g_ivf.frames) return NULL;
    if (srv.sc == SRV_IDLE && srv.asked % 10 == 5) g_vt += 7200ull * 1000000;
    memset(&srv.q, 0, sizeof(srv.q));
    srv.q.data = g_pkt[srv.next]; srv.q.size = g_pktSize[srv.next];
    srv.q.packets = srv.next + 1 < g_ivf.frames && g_pktSize[srv.next + 1] == 1 ? 2 : 1;
    if (srv.q.packets == 2) srv.q.showByte = g_pkt[srv.next + 1][0];
    srv.next += srv.q.packets;
    srv.last = srv.next - 1;
    srv.pitch = SW + (srv.asked % 3) * 32;
    srv.out = malloc((size_t)srv.pitch * (SH + SH / 2));
    memset(srv.out, 0xEE, (size_t)srv.pitch * (SH + SH / 2));
    srv.q.out = srv.out; srv.q.pitch = srv.pitch; srv.q.status = STATUS_UNSUCCESSFUL;
    srv.asked++;
    return &srv.q;
}
static void SrvDone(CTX *c, SRV_REQ *q, NTSTATUS status)
{
    (void)c;
    CHECK(q == &srv.q && srv.out);
    if (status == STATUS_SUCCESS) {
        uint64_t h = PIC_HASH_SEED;
        int pad = 1;
        for (uint32_t y = 0; y < SH + SH / 2; ++y) {
            h = pic_hash_row(h, srv.out + (size_t)y * srv.pitch, SW);
            for (uint32_t x = SW; x < srv.pitch; ++x) pad &= srv.out[(size_t)y * srv.pitch + x] == 0xEE;
        }
        CHECK(pad);
        if (h == g_refs[srv.last]) srv.good++; else srv.bad++;
    } else {
        srv.failed++;
    }
    free(srv.out);                      /* a later write into it is an ASan error */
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
    memset(&fw, 0, sizeof(fw)); memset(&q, 0, sizeof(q)); memset(&v, 0, sizeof(v)); memset(&c, 0, sizeof(c)); memset(&srv, 0, sizeof(srv));
    memset(bmem, 0, arena + pics); memset(g_pages, 0, sizeof(g_pages));
    g_intr = 0; g_doorbells = g_flushes = g_partials = 0;
    for (uint32_t i = 0; i < g_ivf.frames; ++i) requests += g_pktSize[i] != 1;
    srv.sc = sc;
    if (!venus_queue_initialize(&q, qmem, VenusArenaBytes) || !venus_queue_stage_rings(&q, 0x25800000u)) { CHECK(!"queue init"); return; }
    v.Q.Va = qmem; v.Q.Dev = 0x25800000u; v.Q.Bytes = QUEUE_BYTES;
    v.B.Va = bmem; v.B.Dev = 0x25B00000u; v.B.Bytes = arena;
    v.P.Va = bmem + arena; v.P.Dev = v.B.Dev + arena; v.P.Bytes = pics;
    r->Magic = VD4_MAGIC; r->Version = VD4_VERSION; r->Bytes = sizeof(*r);
    r->FwDebugMask = DEFAULT_FW_DEBUG; r->DrainAddr = 0xdeadb000u;
    r->Flags = F_GATE_OK | F_VCM_OK | F_QUEUE_STAGED | F_PIL_OPEN | F_LOADED | F_AUTHED | F_CTRL_OK | F_MMIO_MAPPED;
    r->Flags2 = F2_BUF_ARENA; r->GateOk = 1;
    for (int i = 0; i < 3; ++i) c.io.Page[i] = g_pages[i];
    c.r = r; c.v = &v; c.q = &q; c.rx = calloc(1, VenusPacketMax); c.tx = calloc(1, 4096);
    c.t0 = NowUs(); c.deadline = MAIN_DEADLINE_US; c.service = TRUE; c.cacheLine = 64;
    c.codec = g_codec; c.ivf.width = SW; c.ivf.height = SH; c.arenaBytes = arena;
    fw.q = &q; fw.bva = bmem; fw.bdev = (uint32_t)v.B.Dev; fw.bbytes = (uint32_t)(arena + pics); fw.sc = SrvFw[sc]; fw.srv = 1;
    SysInit(&c);
    if ((r->Flags & F_INIT_DONE_OK) && !c.fatal) { SysProps(&c); if (!c.fatal) Session(&c); }
    const uint32_t f2 = r->Flags2, down = F2_SESSION | F2_LOADED | F2_STARTED | F2_FLUSHED | F2_STOPPED | F2_RELEASED | F2_BUFS_RELEASED | F2_ENDED;
    CHECK((f2 & down) == down && !(f2 & (F2_ABORTED | F2_DEADLINE | (sc == SRV_INTERLACED ? 0 : F2_ALLOC_FAIL))));          /* every case ends the session cleanly */
    CHECK(fw.ends == 1 && fw.stops == 1 && fw.relres == 1 && fw.flushes == 1 && !fw.aborts && !fw.errors);
    CHECK(!srv.out && !srv.after && !r->DrainSent && !r->BadReturns && c.pbump <= pics && c.bump <= arena);
    switch (sc) {
    case SRV_NORMAL: case SRV_READONLY: case SRV_IDLE:
        CHECK(srv.good == requests && !srv.bad && !srv.failed && r->Served == requests && !r->ServeFail && !r->ServeNoPicture && !r->StreamExit);
        CHECK(r->LatCount == requests - 1 && fw.maxIn <= 2 && r->InputsSent == g_ivf.frames && r->DroppedOutputs == g_ivf.frames - requests);
        if (sc == SRV_READONLY) CHECK(r->HeldOutputs >= 5);
        break;
    case SRV_CLOSE_FIRST: CHECK(!srv.asked && !r->InputsSent && !r->Served && !r->ServeFail); break;
    case SRV_STALL: CHECK(srv.failed == 1 && r->ServeFail == 1 && r->StreamExit == 52 && !srv.bad && srv.good == r->Served); break;
    case SRV_MIDSEQ: CHECK(srv.failed == 1 && r->ServeFail == 1 && r->StreamExit == 53 && !srv.bad && srv.good == r->Served); break;
    case SRV_INTERLACED: CHECK(srv.failed == 1 && !srv.good && !r->Outputs && !fw.conts && (f2 & F2_ALLOC_FAIL)); break;
    case SRV_CORRUPT: CHECK(srv.bad == 1 && srv.good == requests - 1 && !srv.failed); break;
    }
    printf("  %-15s %s  requests %3u good %3u bad %u failed %u  served %3u  exit %u  virtual %.1f s\n", SrvName[sc], g_fail == before ? "ok  " : "FAIL",
           srv.asked, srv.good, srv.bad, srv.failed, r->Served, r->StreamExit, (double)(NowUs() - c.t0) / 1e6);
    char path[256];
    snprintf(path, sizeof(path), "sim/%s-result.bin", SrvName[sc]);
    Save(path, r, sizeof(*r));
    free(r); free(bmem); free(c.rx); free(c.tx);
    fw.q = NULL;
}

/* ---- hfi_queue.c receive cases (venus_read_queue semantics) ------------------------------------------------- */
static void QueueCases(void)
{
    static uint8_t mem[VenusArenaBytes] __attribute__((aligned(4096)));
    VENUS_HFI_QUEUES q;
    uint32_t pkt[VenusPacketMax / 4];
    size_t bytes; int notify;
    VENUS_RECV_DIAG d;
    CHECK(venus_queue_initialize(&q, mem, sizeof(mem)) && venus_queue_stage_rings(&q, 0x25800000u));
    volatile VENUS_QUEUE_HEADER *h = &q.Table->Header[1];
    uint32_t *ring = (uint32_t *)q.Ring[1], qs = h->Words;
    CHECK(venus_queue_receive(&q, 1, pkt, sizeof(pkt), &bytes, &notify, &d) == VenusQueueEmpty && h->RxRequested == 1);
    CHECK(venus_queue_receive(&q, 2, pkt, sizeof(pkt), &bytes, &notify, &d) == VenusQueueEmpty &&
          q.Table->Header[2].RxRequested == 0);                       /* debug queue: no rx_req (:268-276) */
    CHECK(venus_queue_receive(&q, 1, pkt, 64, &bytes, &notify, &d) == VenusQueueShortBuffer);
    /* D3 end state: read 798, write 834, the 36-word version reply in between */
    h->Read = 798; h->Write = 834;
    ring[798] = 0;                                                      /* index visible, size word not yet */
    CHECK(venus_queue_receive(&q, 1, pkt, sizeof(pkt), &bytes, &notify, &d) == VenusQueueNotReady && h->Read == 798);
    ring[798] = 144; ring[799] = HFI_MSG_SYS_PROPERTY_INFO;
    CHECK(venus_queue_receive(&q, 1, pkt, sizeof(pkt), &bytes, &notify, &d) == VenusQueueOk && bytes == 144 &&
          h->Read == 834 && h->RxRequested == 1);
    /* a size that runs past the published write index is not consumed */
    h->Read = 100; h->Write = 104; ring[100] = 64;
    CHECK(venus_queue_receive(&q, 1, pkt, sizeof(pkt), &bytes, &notify, &d) == VenusQueueNotReady && h->Read == 100);
    /* wrap-around copy */
    h->Read = qs - 3; h->Write = 5;
    ring[qs - 3] = 32; ring[qs - 2] = 0xA1; ring[qs - 1] = 0xA2; ring[0] = 0xA3; ring[1] = 0xA4; ring[2] = 0xA5;
    ring[3] = 0xA6; ring[4] = 0xA7;
    CHECK(venus_queue_receive(&q, 1, pkt, sizeof(pkt), &bytes, &notify, &d) == VenusQueueOk && bytes == 32 &&
          pkt[1] == 0xA1 && pkt[3] == 0xA3 && pkt[7] == 0xA7 && h->Read == 5);
    /* oversized packet: dropped, read = write (:311-315) */
    h->Read = 10; h->Write = 20; ring[10] = 0x10000;
    CHECK(venus_queue_receive(&q, 1, pkt, sizeof(pkt), &bytes, &notify, &d) == VenusQueueDropped && h->Read == 20);
    /* tx_req reported back to the caller */
    h->Read = 30; h->Write = 33; ring[30] = 12; h->TxRequested = 1;
    CHECK(venus_queue_receive(&q, 1, pkt, sizeof(pkt), &bytes, &notify, &d) == VenusQueueOk && notify == 1);
    /* q_size above the ring: invalid before touching anything */
    h->Words = VenusRingWords + 1; h->Read = 0; h->Write = 1;
    CHECK(venus_queue_receive(&q, 1, pkt, sizeof(pkt), &bytes, &notify, &d) == VenusQueueInvalid);
    h->Words = VenusRingWords;
    /* send: sync sets the message queue rx_req, notify mirrors the command queue rx_req */
    uint32_t init[3] = {12, HFI_CMD_SYS_INIT, 1};
    h->RxRequested = 0;
    CHECK(venus_queue_send(&q, init, 12, 1, &notify) == VenusQueueOk && notify == 1 && h->RxRequested == 1 &&
          q.Table->Header[0].Write == 3);
    CHECK(venus_queue_send(&q, init, 16, 0, &notify) == VenusQueueInvalid);   /* size word must match */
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
          pkt_session_cmd(p, HFI_CMD_SESSION_START, 1) == 12 && pkt_session_get_property(p, 1, 0x202001) == 20 &&
          pkt_session_set_buffers(p, 1, 6, 4096, 0x25b00000) == 36 &&
          pkt_session_release_buffers(p, 1, 6, 4096, 0x25b00000, 1) == 36 &&
          pkt_session_etb(p, 1, 0, 4096, 100, 0, 0x25b00000) == 60 && pkt_session_ftb(p, 1, 1, 4096, 0, 1) == 44 &&
          pkt_session_flush(p, 1, HFI_FLUSH_ALL) == 16);
    uint32_t fs[3] = {1, 176, 144};
    CHECK(pkt_session_set_property(p, 1, HFI_PROPERTY_PARAM_FRAME_SIZE, fs, 3) == 32 && p[3] == 1 && p[5] == 1);
    printf("  sizes      %s  scratch1(176x160) %u  scratch1(176x144) %u  result %zu bytes\n",
           g_fail ? "FAIL" : "ok", v6_vp9_scratch1(176, 160, 1, 4), v6_vp9_scratch1(176, 144, 1, 4),
           sizeof(VD4_RESULT));
}

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: test_sim STREAM.ivf ...\n"); return 2; }
    printf("op8venus offline tests\n");
    {   /* superframe index, VP9 Annex B */
        const uint8_t one[4] = {0x82, 1, 2, 3}, sup[8] = {1, 2, 3, 0xC1, 1, 2, 0xC1, 0}, fake[4] = {1, 2, 3, 0xC1}, tiny[1] = {0xC7};
        CHECK(!vp9_is_superframe(one, 4) && vp9_is_superframe(sup, 7) && !vp9_is_superframe(fake, 4) && !vp9_is_superframe(tiny, 1));
    }
    QueueCases();
    SizeCases();
    for (int a = 1; a < argc; ++a) {
        FILE *f = fopen(argv[a], "rb");
        static uint8_t data[64u << 20];
        size_t n = f ? fread(data, 1, sizeof(data), f) : 0;
        if (f) fclose(f);
        int e = ivf_open(&g_ivf, data, (uint32_t)n);
        CHECK(!e && g_ivf.frames <= 4096);
        if (e) { fprintf(stderr, "%s: ivf_open %d\n", argv[a], e); return 2; }
        for (uint32_t cut = 0; cut < 200; ++cut) { IVF t; CHECK(ivf_open(&t, data, (uint32_t)n - 1 - cut) != 0 || t.frames < g_ivf.frames); }   /* cut files: refused, or fewer whole packets */
        uint32_t pos = 32;
        for (uint32_t i = 0; i < g_ivf.frames; ++i) {
            ivf_next(&g_ivf, &pos, &g_pkt[i], &g_pktSize[i]);
            uint64_t h = PIC_HASH_SEED;                    /* the reference, without any stride or plane offset */
            static uint8_t row[4096];
            for (uint32_t y = 0; y < SH + SH / 2; ++y) {
                for (uint32_t x = 0; x < SW; ++x) row[x] = Pixel(i, x, y);
                h = pic_hash_row(h, row, SW);
            }
            g_refs[i] = h;
        }
        printf(" %s %ux%u %u frames, arena %.1f MiB\n", argv[a], SW, SH, g_ivf.frames, PlanBytes(g_codec, SW, SH) / 1048576.0);
        for (int sc = 0; sc < SC_COUNT; ++sc) Scenario(sc);
        for (int sc = 0; sc < SRV_COUNT; ++sc) if (sc != SRV_INTERLACED) Service(sc);
    }
    /* v3, H.264: the session does not look into the packets, so made-up ones do. What is inside them is h264_head.h's business (op8dxv). */
    static const uint16_t size264[][2] = {{176, 144}, {1280, 720}, {1920, 1088}, {3840, 2160}};
    g_codec = HFI_VIDEO_CODEC_H264;
    for (unsigned k = 0; k < sizeof(size264) / 4; ++k) {
        static uint8_t pool[65536];
        memset(&g_ivf, 0, sizeof(g_ivf));
        g_ivf.width = size264[k][0]; g_ivf.height = size264[k][1]; g_ivf.frames = k == 3 ? 40 : 60;
        for (uint32_t i = 0; i < sizeof(pool); ++i) pool[i] = (uint8_t)(i * 2654435761u >> 24);
        for (uint32_t i = 0; i < g_ivf.frames; ++i) {
            g_pkt[i] = pool + i * 97; g_pktSize[i] = 50 + (i * 7919) % 40000;
            uint64_t h = PIC_HASH_SEED;
            static uint8_t row[4096];
            for (uint32_t y = 0; y < SH + SH / 2; ++y) { for (uint32_t x = 0; x < SW; ++x) row[x] = Pixel(i, x, y); h = pic_hash_row(h, row, SW); }
            g_refs[i] = h;
        }
        printf(" H.264 %ux%u %u access units, arena %.1f MiB\n", SW, SH, g_ivf.frames, PlanBytes(g_codec, SW, SH) / 1048576.0);
        for (int sc = 0; sc < SRV_COUNT; ++sc) Service(sc);
    }
    {
        const uint8_t a[5] = {0, 0, 0, 1, 0x67}, b[4] = {0, 0, 1, 0x65}, c[4] = {0, 1, 0x65, 0}, d[4] = {0, 0, 1, 0xE5}, e[3] = {0, 0, 1};
        CHECK(h264_starts_with_nal(a, 5) && h264_starts_with_nal(b, 4) && !h264_starts_with_nal(c, 4) && !h264_starts_with_nal(d, 4) && !h264_starts_with_nal(e, 3) && !h264_starts_with_nal(a, 4));
    }
    /* the offsets of the field table, as the compiler sees them */
    FILE *f = fopen("sim/layout.txt", "w");
    if (f) {
#define VD4_F(t, n) fprintf(f, "%s %zu %zu\n", #n, offsetof(VD4_RESULT, n), sizeof(((VD4_RESULT *)0)->n));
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
