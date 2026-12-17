/* SPDX-License-Identifier: MIT */
#pragma once
/* 2026-12-16: a DXVA H.264 picture -> one Annex B access unit for Venus.
   DXVA gives the slices as they were in the file, but SPS and PPS only as fields (DXVA_PicParams_H264, DXVA_Qmatrix_H264). Venus wants a
   stream, so both are written again here (ITU-T H.264 7.3.2.1.1, 7.3.2.2, E.1.1). What DXVA does not say and what is done about it:
     pic_parameter_set_id    read from the slice headers (7.3.3); every id used by the picture gets the same PPS
     profile / level         High, and the lowest of 4.0/4.2/5.0/5.1 that holds the size and num_ref_frames
     gaps_in_frame_num       1: a stream without gaps is not affected; with gaps (dropped temporal layers) it is what the stream said
     POC type 1 offsets      not in DXVA: refused
     cropping, colour        none: the caller gets the coded size
     scaling matrices        as PPS lists when they are not flat
   Refused (the program then decodes in software): interlaced, not 4:2:0 8 bit, slice groups, data partitioning. */
#include <stdint.h>
#include <string.h>
enum { H264_OK = 0, H264_E_FORMAT = 1, H264_E_INTERLACED, H264_E_POC1, H264_E_GROUPS, H264_E_SLICE, H264_E_SPACE, H264_E_START };
typedef struct { uint8_t sps[64]; uint32_t spsBytes; uint8_t pps[600]; uint32_t ppsBytes, ids[8]; } H264_STATE;      /* what Venus was told last: SPS, the PPS written with id 0, the ids sent */
typedef struct { uint8_t *p; uint32_t cap, at, bits, acc, zeros, full; } H264_BITS;

static void h264_byte(H264_BITS *b, uint8_t v)
{
    if (b->zeros >= 2 && v <= 3) { if (b->at < b->cap) b->p[b->at++] = 3; else b->full = 1; b->zeros = 0; }      /* emulation prevention, 7.4.1 */
    if (b->at < b->cap) b->p[b->at++] = v; else b->full = 1;
    b->zeros = v ? 0 : b->zeros + 1;
}
static void h264_u(H264_BITS *b, uint32_t n, uint32_t v)
{
    while (n--) { b->acc = b->acc << 1 | (v >> n & 1); if (++b->bits == 8) { h264_byte(b, (uint8_t)b->acc); b->bits = b->acc = 0; } }
}
static void h264_ue(H264_BITS *b, uint32_t v)
{
    uint32_t n = 0;
    for (++v; v >> (n + 1); ++n) {}
    h264_u(b, n, 0); h264_u(b, n + 1, v);
}
static void h264_se(H264_BITS *b, int32_t v) { h264_ue(b, v > 0 ? 2u * (uint32_t)v - 1 : 2u * (uint32_t)-v); }
static uint32_t h264_start(H264_BITS *b, uint8_t *p, uint32_t cap, uint8_t header)
{
    static const uint8_t code[4] = {0, 0, 0, 1};
    memset(b, 0, sizeof(*b));
    b->p = p; b->cap = cap;
    if (cap < 5) { b->full = 1; return 0; }
    memcpy(p, code, 4); p[4] = header; b->at = 5;
    return 1;
}
static uint32_t h264_end(H264_BITS *b)                                   /* rbsp_trailing_bits; bytes written, 0 = did not fit */
{
    h264_u(b, 1, 1);
    while (b->bits) h264_u(b, 1, 0);
    return b->full ? 0 : b->at;
}

static uint32_t h264_sps(const DXVA_PicParams_H264 *p, uint8_t *out, uint32_t cap)
{
    static const uint32_t level[4][3] = {{40, 8192, 32768}, {42, 8704, 34816}, {50, 22080, 110400}, {51, 36864, 184320}};      /* Table A-1: MaxFS, MaxDpbMbs */
    uint32_t mbs = (p->wFrameWidthInMbsMinus1 + 1u) * (p->wFrameHeightInMbsMinus1 + 1u), k = 0, refs = p->num_ref_frames;
    while (k < 3 && (mbs > level[k][1] || mbs * refs > level[k][2])) ++k;
    H264_BITS b;
    if (!h264_start(&b, out, cap, 0x67)) return 0;
    h264_u(&b, 8, 100); h264_u(&b, 8, 0); h264_u(&b, 8, level[k][0]);
    h264_ue(&b, 0);                                                     /* seq_parameter_set_id */
    h264_ue(&b, 1); h264_ue(&b, 0); h264_ue(&b, 0); h264_u(&b, 2, 0);   /* 4:2:0, 8 + 8 bit, no transform bypass, no SPS scaling matrix */
    h264_ue(&b, p->log2_max_frame_num_minus4);
    h264_ue(&b, p->pic_order_cnt_type);
    if (!p->pic_order_cnt_type) h264_ue(&b, p->log2_max_pic_order_cnt_lsb_minus4);
    h264_ue(&b, refs);
    h264_u(&b, 1, 1);                                                   /* gaps_in_frame_num_value_allowed_flag */
    h264_ue(&b, p->wFrameWidthInMbsMinus1);
    h264_ue(&b, p->wFrameHeightInMbsMinus1);
    h264_u(&b, 1, 1);                                                   /* frame_mbs_only_flag */
    h264_u(&b, 1, p->direct_8x8_inference_flag);
    h264_u(&b, 1, 0);                                                   /* frame_cropping_flag */
    h264_u(&b, 1, 1);                                                   /* vui_parameters_present_flag: only bitstream_restriction */
    h264_u(&b, 8, 0);                                                   /* aspect, overscan, video signal, chroma loc, timing, NAL HRD, VCL HRD, pic_struct */
    h264_u(&b, 1, 1);
    h264_u(&b, 1, 1); h264_ue(&b, 0); h264_ue(&b, 0); h264_ue(&b, 15); h264_ue(&b, 15);
    h264_ue(&b, refs ? refs : 1); h264_ue(&b, refs ? refs : 1);         /* max_num_reorder_frames, max_dec_frame_buffering */
    return h264_end(&b);
}

static void h264_list(H264_BITS *b, const uint8_t *list, uint32_t n)    /* 7.3.2.1.1.1; DXVA lists are in bitstream (zig-zag) order */
{
    int32_t last = 8;
    h264_u(b, 1, 1);
    for (uint32_t i = 0; i < n; ++i) {
        int32_t d = list[i] - last;
        if (d > 127) d -= 256;
        if (d < -128) d += 256;
        h264_se(b, d);
        last = list[i];
    }
}

static uint32_t h264_pps(const DXVA_PicParams_H264 *p, const DXVA_Qmatrix_H264 *q, uint32_t id, uint8_t *out, uint32_t cap)
{
    H264_BITS b;
    uint32_t flat = 1;
    if (q) for (uint32_t i = 0; i < sizeof(*q); ++i) flat &= ((const uint8_t *)q)[i] == 16 || (i >= sizeof(q->bScalingLists4x4) && !p->transform_8x8_mode_flag);
    if (!h264_start(&b, out, cap, 0x68)) return 0;
    h264_ue(&b, id); h264_ue(&b, 0);
    h264_u(&b, 1, p->entropy_coding_mode_flag);
    h264_u(&b, 1, p->pic_order_present_flag);
    h264_ue(&b, 0);                                                     /* num_slice_groups_minus1 */
    h264_ue(&b, p->num_ref_idx_l0_active_minus1); h264_ue(&b, p->num_ref_idx_l1_active_minus1);
    h264_u(&b, 1, p->weighted_pred_flag); h264_u(&b, 2, p->weighted_bipred_idc);
    h264_se(&b, p->pic_init_qp_minus26); h264_se(&b, p->pic_init_qs_minus26); h264_se(&b, p->chroma_qp_index_offset);
    h264_u(&b, 1, p->deblocking_filter_control_present_flag);
    h264_u(&b, 1, p->constrained_intra_pred_flag);
    h264_u(&b, 1, p->redundant_pic_cnt_present_flag);
    h264_u(&b, 1, p->transform_8x8_mode_flag);
    h264_u(&b, 1, !flat);
    if (!flat) {
        for (uint32_t i = 0; i < 6; ++i) h264_list(&b, q->bScalingLists4x4[i], 16);
        if (p->transform_8x8_mode_flag) for (uint32_t i = 0; i < 2; ++i) h264_list(&b, q->bScalingLists8x8[i], 64);
    }
    h264_se(&b, p->second_chroma_qp_index_offset);
    return h264_end(&b);
}

/* pic_parameter_set_id of a slice NAL (at its header byte): third ue(v) of the slice header. 256 = cannot be read. */
static uint32_t h264_slice_pps(const uint8_t *nal, uint32_t bytes)
{
    uint32_t at = 1, zeros = 0, bits = 0, acc = 0, v = 0;
    for (uint32_t field = 0; field < 3; ++field) {
        uint32_t lead = 0, left = 0, got = 0;
        v = 0;
        for (;;) {
            if (!bits) {
                if (at < bytes && zeros >= 2 && nal[at] == 3) { ++at; zeros = 0; }
                if (at >= bytes) return 256;
                acc = nal[at++]; bits = 8; zeros = acc ? 0 : zeros + 1;
            }
            uint32_t bit = acc >> --bits & 1;
            if (!got) { if (bit) { got = 1; left = lead; v = 1; } else if (++lead > 20) return 256; }
            else { v = v << 1 | bit; --left; }
            if (got && !left) break;
        }
        --v;
    }
    return v < 256 ? v : 256;
}

/* fresh: the decoder has seen nothing yet. On H264_OK *newSize tells that the SPS differs from the last one (the caller then opens a new
   decoder and calls again with fresh = 1). */
static int h264_unit(H264_STATE *s, const DXVA_PicParams_H264 *p, const DXVA_Qmatrix_H264 *q, const uint8_t *data, uint32_t dataBytes,
                     const DXVA_Slice_H264_Short *slice, uint32_t slices, int fresh, uint8_t *out, uint32_t cap, uint32_t *outBytes, int *newSps)
{
    uint8_t sps[64], pps[600];
    uint32_t ns, np, at = 0, seen[8] = {0}, idr = 0;
    *newSps = 0;
    if (p->chroma_format_idc != 1 || p->bit_depth_luma_minus8 || p->bit_depth_chroma_minus8 || p->residual_colour_transform_flag) return H264_E_FORMAT;
    if (!p->frame_mbs_only_flag || p->field_pic_flag || p->MbaffFrameFlag) return H264_E_INTERLACED;
    if (p->pic_order_cnt_type == 1 || p->pic_order_cnt_type > 2) return H264_E_POC1;
    if (p->num_slice_groups_minus1) return H264_E_GROUPS;
    if (p->num_ref_frames > 16 || p->log2_max_frame_num_minus4 > 12 || p->log2_max_pic_order_cnt_lsb_minus4 > 12 ||
        p->num_ref_idx_l0_active_minus1 > 31 || p->num_ref_idx_l1_active_minus1 > 31 || !slices) return H264_E_FORMAT;
    ns = h264_sps(p, sps, sizeof(sps));
    np = h264_pps(p, q, 0, pps, sizeof(pps));
    if (!ns || !np) return H264_E_SPACE;
    for (uint32_t i = 0; i < slices; ++i) {                             /* every slice: 00 00 01, NAL type 1 or 5, all bytes there */
        uint32_t o = slice[i].BSNALunitDataLocation, n = slice[i].SliceBytesInBuffer;
        if (slice[i].wBadSliceChopping || n < 5 || o > dataBytes || n > dataBytes - o) return H264_E_SLICE;
        const uint8_t *d = data + o;
        if (d[0] || d[1] || d[2] != 1 || (d[3] & 0x80) || ((d[3] & 31) != 1 && (d[3] & 31) != 5)) return H264_E_SLICE;
        uint32_t id = h264_slice_pps(d + 3, n - 3);
        if (id > 255) return H264_E_SLICE;
        seen[id >> 5] |= 1u << (id & 31);
        idr |= (d[3] & 31) == 5;
    }
    if (!fresh && (ns != s->spsBytes || memcmp(sps, s->sps, ns))) { *newSps = 1; return H264_OK; }
    if (fresh || idr || np != s->ppsBytes || memcmp(pps, s->pps, np)) {
        if (cap < ns) return H264_E_SPACE;
        if (fresh || idr) { memcpy(out, sps, ns); at = ns; }
        memcpy(s->sps, sps, ns); s->spsBytes = ns; memcpy(s->pps, pps, np); s->ppsBytes = np;
        memset(s->ids, 0, sizeof(s->ids));
    }
    for (uint32_t id = 0; id < 256; ++id) if ((seen[id >> 5] & ~s->ids[id >> 5]) >> (id & 31) & 1) {
        uint32_t n = h264_pps(p, q, id, out + at, cap - at);
        if (!n) return H264_E_SPACE;
        at += n;
        s->ids[id >> 5] |= 1u << (id & 31);
    }
    if (fresh && !idr) {                                                /* started at an open-GOP I picture: recovery_point SEI (D.1.8), recovery_frame_cnt 0, exact */
        static const uint8_t sei[9] = {0, 0, 0, 1, 6, 6, 1, 0xC4, 0x80};
        if (!p->IntraPicFlag) return H264_E_START;
        if (cap - at < sizeof(sei)) return H264_E_SPACE;
        memcpy(out + at, sei, sizeof(sei)); at += sizeof(sei);
    }
    for (uint32_t i = 0; i < slices; ++i) {
        uint32_t n = slice[i].SliceBytesInBuffer;
        if (cap - at < n + 1) return H264_E_SPACE;
        out[at++] = 0;                                                  /* 4-byte start code */
        memcpy(out + at, data + slice[i].BSNALunitDataLocation, n); at += n;
    }
    *outBytes = at;
    return H264_OK;
}
