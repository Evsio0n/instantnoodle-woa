/* SPDX-License-Identifier: MIT */
/* A DXVA HEVC picture as one Annex B access unit. 8-bit 4:2:0 only.
   VPS, SPS and PPS are written again from DXVA_PicParams_HEVC and DXVA_Qmatrix_HEVC (ITU-T H.265 7.3.2.1 - 7.3.2.3,
   7.3.4). One thing cannot be written again: the SPS holds candidate reference picture sets and a slice may name one by
   number, but DXVA gives only the set this picture uses, resolved to pictures. So the SPS here has no candidates, and
   every slice header that carries a set gets it spelled out (7.3.6.1, 7.3.7), made from RefPicList, PicOrderCntValList
   and RefPicSetStCurrBefore, -After, -LtCurr. Entries of RefPicList in none of the three are kept for later pictures
   ("Foll", 8.3.2). The rest of the header is copied bit by bit and the slice data byte by byte: it starts on a byte
   boundary and the byte before it is never 0, so its emulation prevention bytes stay right.
   What DXVA does not say:
     temporal layers     7, the most there can be; the order numbers are then the same for all
     profile and level   Main, the lowest of 4.1, 5.1 and 6.1 that holds the size and the picture buffer
     reordering          as much as the picture buffer allows (Venus gives pictures out in decoding order)
     pic_output_flag     1: the program gets every picture and decides itself what it shows
     cropping, colour    none: the caller gets the coded size */
#include "hevc_head.h"
#include "nal_bits.h"

enum { HEVC_LAYERS = 7 };

static uint32_t hevc_start(H264_BITS *b, uint8_t *p, uint32_t cap, uint32_t type)
{
    if (cap < 6 || !h264_start(b, p, cap, (uint8_t)(type << 1))) {
        memset(b, 0, sizeof(*b));
        b->full = 1;
        return 0;
    }
    p[5] = 1;
    b->at = 6; /* layer 0, temporal id 0 */
    return 1;
}

static uint32_t hevc_log2(uint32_t v)
{
    uint32_t n = 0;
    while (1u << n < v)
        ++n;
    return n;
} /* Ceil(Log2(v)), v > 0 */

static void hevc_layers(H264_BITS *b, const DXVA_PicParams_HEVC *p) /* sub_layer_ordering_info */
{
    h264_u(b, 1, 1);
    for (uint32_t i = 0; i < HEVC_LAYERS; ++i) {
        h264_ue(b, p->sps_max_dec_pic_buffering_minus1);
        h264_ue(b, p->sps_max_dec_pic_buffering_minus1);
        h264_ue(b, 0);
    }
}

static void hevc_profile(H264_BITS *b, const DXVA_PicParams_HEVC *p) /* profile_tier_level(1, HEVC_LAYERS - 1) */
{
    static const uint32_t level[3][2] = {{123, 2228224}, {153, 8912896}, {183, 35651584}}; /* Table A.8: MaxLumaPs */
    uint32_t s = p->log2_min_luma_coding_block_size_minus3 + 3u,
             ps = ((uint32_t)p->PicWidthInMinCbsY << s) * ((uint32_t)p->PicHeightInMinCbsY << s), k = 0;
    for (; k < 2; ++k) { /* A.4.2 */
        uint32_t most = level[k][1], dpb = ps <= most / 4 ? 16 : ps <= most / 2 ? 12 : ps <= most / 4 * 3 ? 8 : 6;
        if (ps <= most && p->sps_max_dec_pic_buffering_minus1 + 1u <= dpb)
            break;
    }
    h264_u(b, 8, 1);           /* profile_space 0, main tier, Main */
    h264_u(b, 32, 0x60000000); /* compatible with Main and Main 10 */
    h264_u(b, 4, 9);           /* progressive, not interlaced, may be packed, frames only */
    h264_u(b, 32, 0);
    h264_u(b, 12, 0);
    h264_u(b, 8, level[k][0]);
    h264_u(b, 2 * (HEVC_LAYERS - 1), 0); /* no values of their own for the layers */
    h264_u(b, 2 * (8 - (HEVC_LAYERS - 1)), 0);
}

static uint32_t hevc_sps(const DXVA_PicParams_HEVC *p, uint8_t *out, uint32_t cap) /* VPS + SPS */
{
    H264_BITS b;
    uint32_t n, s = p->log2_min_luma_coding_block_size_minus3 + 3u;
    if (!hevc_start(&b, out, cap, 32))
        return 0;
    h264_u(&b, 4, 0);
    h264_u(&b, 2, 3);
    h264_u(&b, 6, 0);
    h264_u(&b, 3, HEVC_LAYERS - 1);
    h264_u(&b, 1, 0);
    h264_u(&b, 16, 0xFFFF);
    hevc_profile(&b, p);
    hevc_layers(&b, p);
    h264_u(&b, 6, 0);
    h264_ue(&b, 0);
    h264_u(&b, 1, 0);
    h264_u(&b, 1, 0); /* vps_max_layer_id, one layer set, no timing, no extension */
    n = h264_end(&b);
    if (!n || !hevc_start(&b, out + n, cap - n, 33))
        return 0;
    h264_u(&b, 4, 0);
    h264_u(&b, 3, HEVC_LAYERS - 1);
    h264_u(&b, 1, 0);
    hevc_profile(&b, p);
    h264_ue(&b, 0);
    h264_ue(&b, 1); /* sps id, 4:2:0 */
    h264_ue(&b, (uint32_t)p->PicWidthInMinCbsY << s);
    h264_ue(&b, (uint32_t)p->PicHeightInMinCbsY << s);
    h264_u(&b, 1, 0);
    h264_ue(&b, 0);
    h264_ue(&b, 0); /* no conformance window, 8 + 8 bit */
    h264_ue(&b, p->log2_max_pic_order_cnt_lsb_minus4);
    hevc_layers(&b, p);
    h264_ue(&b, p->log2_min_luma_coding_block_size_minus3);
    h264_ue(&b, p->log2_diff_max_min_luma_coding_block_size);
    h264_ue(&b, p->log2_min_transform_block_size_minus2);
    h264_ue(&b, p->log2_diff_max_min_transform_block_size);
    h264_ue(&b, p->max_transform_hierarchy_depth_inter);
    h264_ue(&b, p->max_transform_hierarchy_depth_intra);
    h264_u(&b, 1, p->scaling_list_enabled_flag);
    if (p->scaling_list_enabled_flag)
        h264_u(&b, 1, 0); /* the lists are in the PPS */
    h264_u(&b, 1, p->amp_enabled_flag);
    h264_u(&b, 1, p->sample_adaptive_offset_enabled_flag);
    h264_u(&b, 1, p->pcm_enabled_flag);
    if (p->pcm_enabled_flag) {
        h264_u(&b, 4, p->pcm_sample_bit_depth_luma_minus1);
        h264_u(&b, 4, p->pcm_sample_bit_depth_chroma_minus1);
        h264_ue(&b, p->log2_min_pcm_luma_coding_block_size_minus3);
        h264_ue(&b, p->log2_diff_max_min_pcm_luma_coding_block_size);
        h264_u(&b, 1, p->pcm_loop_filter_disabled_flag);
    }
    h264_ue(&b, 0); /* num_short_term_ref_pic_sets */
    h264_u(&b, 1, p->long_term_ref_pics_present_flag);
    if (p->long_term_ref_pics_present_flag)
        h264_ue(&b, 0); /* num_long_term_ref_pics_sps */
    h264_u(&b, 1, p->sps_temporal_mvp_enabled_flag);
    h264_u(&b, 1, p->strong_intra_smoothing_enabled_flag);
    h264_u(&b, 1, 0);
    h264_u(&b, 1, 0); /* no VUI, no extension */
    s = h264_end(&b);
    return s ? n + s : 0;
}

static void hevc_list(H264_BITS *b, const uint8_t *list, uint32_t n,
                      int32_t dc) /* one list of 7.3.4; DXVA has them in bitstream (diagonal) order */
{
    int32_t last = 8;
    h264_u(b, 1, 1);
    if (dc >= 0) {
        h264_se(b, dc - 8);
        last = dc;
    }
    for (uint32_t i = 0; i < n; ++i) {
        int32_t d = list[i] - last;
        if (d > 127)
            d -= 256;
        if (d < -128)
            d += 256;
        h264_se(b, d);
        last = list[i];
    }
}

static uint32_t hevc_pps(const DXVA_PicParams_HEVC *p, const DXVA_Qmatrix_HEVC *q, uint32_t id, uint8_t *out,
                         uint32_t cap)
{
    H264_BITS b;
    const uint32_t lists = p->scaling_list_enabled_flag && q;
    if (!hevc_start(&b, out, cap, 34))
        return 0;
    h264_ue(&b, id);
    h264_ue(&b, 0);
    h264_u(&b, 1, p->dependent_slice_segments_enabled_flag);
    h264_u(&b, 1, p->output_flag_present_flag);
    h264_u(&b, 3, p->num_extra_slice_header_bits);
    h264_u(&b, 1, p->sign_data_hiding_enabled_flag);
    h264_u(&b, 1, p->cabac_init_present_flag);
    h264_ue(&b, p->num_ref_idx_l0_default_active_minus1);
    h264_ue(&b, p->num_ref_idx_l1_default_active_minus1);
    h264_se(&b, p->init_qp_minus26);
    h264_u(&b, 1, p->constrained_intra_pred_flag);
    h264_u(&b, 1, p->transform_skip_enabled_flag);
    h264_u(&b, 1, p->cu_qp_delta_enabled_flag);
    if (p->cu_qp_delta_enabled_flag)
        h264_ue(&b, p->diff_cu_qp_delta_depth);
    h264_se(&b, p->pps_cb_qp_offset);
    h264_se(&b, p->pps_cr_qp_offset);
    h264_u(&b, 1, p->pps_slice_chroma_qp_offsets_present_flag);
    h264_u(&b, 1, p->weighted_pred_flag);
    h264_u(&b, 1, p->weighted_bipred_flag);
    h264_u(&b, 1, p->transquant_bypass_enabled_flag);
    h264_u(&b, 1, p->tiles_enabled_flag);
    h264_u(&b, 1, p->entropy_coding_sync_enabled_flag);
    if (p->tiles_enabled_flag) {
        h264_ue(&b, p->num_tile_columns_minus1);
        h264_ue(&b, p->num_tile_rows_minus1);
        h264_u(&b, 1, p->uniform_spacing_flag);
        if (!p->uniform_spacing_flag) { /* the last one is what is left over */
            for (uint32_t i = 0; i < p->num_tile_columns_minus1; ++i)
                h264_ue(&b, p->column_width_minus1[i]);
            for (uint32_t i = 0; i < p->num_tile_rows_minus1; ++i)
                h264_ue(&b, p->row_height_minus1[i]);
        }
        h264_u(&b, 1, p->loop_filter_across_tiles_enabled_flag);
    }
    h264_u(&b, 1, p->pps_loop_filter_across_slices_enabled_flag);
    h264_u(&b, 1, 1); /* deblocking_filter_control_present_flag */
    h264_u(&b, 1, p->deblocking_filter_override_enabled_flag);
    h264_u(&b, 1, p->pps_deblocking_filter_disabled_flag);
    if (!p->pps_deblocking_filter_disabled_flag) {
        h264_se(&b, p->pps_beta_offset_div2);
        h264_se(&b, p->pps_tc_offset_div2);
    }
    h264_u(&b, 1, lists); /* without them: the default lists of the SPS */
    if (lists) {
        for (uint32_t i = 0; i < 6; ++i)
            hevc_list(&b, q->ucScalingLists0[i], 16, -1);
        for (uint32_t i = 0; i < 6; ++i)
            hevc_list(&b, q->ucScalingLists1[i], 64, -1);
        for (uint32_t i = 0; i < 6; ++i)
            hevc_list(&b, q->ucScalingLists2[i], 64, q->ucScalingListDCCoefSizeID2[i]);
        for (uint32_t i = 0; i < 2; ++i)
            hevc_list(&b, q->ucScalingLists3[i], 64, q->ucScalingListDCCoefSizeID3[i]);
    }
    h264_u(&b, 1, p->lists_modification_present_flag);
    h264_ue(&b, p->log2_parallel_merge_level_minus2);
    h264_u(&b, 1, p->slice_segment_header_extension_present_flag);
    h264_u(&b, 1, 0); /* pps_extension_present_flag */
    return h264_end(&b);
}

/* Reads a NAL behind its two header bytes, without the emulation prevention bytes. */
typedef struct {
    const uint8_t *p;
    uint32_t n, at, zeros, bits, acc, pos, bad;
} HEVC_READ;

static uint32_t hevc_u(HEVC_READ *r, uint32_t n)
{
    uint32_t v = 0;
    while (n--) {
        if (!r->bits) {
            if (r->at < r->n && r->zeros >= 2 && r->p[r->at] == 3) {
                ++r->at;
                r->zeros = 0;
            }
            if (r->at >= r->n) {
                r->bad = 1;
                return 0;
            }
            r->acc = r->p[r->at++];
            r->bits = 8;
            r->zeros = r->acc ? 0 : r->zeros + 1;
        }
        v = v << 1 | (r->acc >> --r->bits & 1);
        ++r->pos;
    }
    return v;
}

static uint32_t hevc_ue(HEVC_READ *r)
{
    uint32_t n = 0;
    while (!r->bad && !hevc_u(r, 1))
        if (++n > 31)
            r->bad = 1;
    return r->bad ? 0 : (1u << n) - 1 + hevc_u(r, n);
}

static void hevc_open(HEVC_READ *r, const uint8_t *nal, uint32_t bytes)
{
    memset(r, 0, sizeof(*r));
    r->p = nal;
    r->n = bytes;
    r->at = 2;
}

typedef struct {
    uint32_t Pps, Output, Rps, RpsEnd, End, Dependent, First;
} HEVC_SLICE; /* Pps: the id; the others: bit positions, 0 = not there */

static void hevc_weights(HEVC_READ *r, uint32_t n) /* one list of pred_weight_table() */
{
    uint32_t luma = hevc_u(r, n), chroma = hevc_u(r, n);
    for (uint32_t i = n; i--;) {
        if (luma >> i & 1) {
            hevc_ue(r);
            hevc_ue(r);
        }
        if (chroma >> i & 1)
            for (uint32_t k = 0; k < 4; ++k)
                hevc_ue(r);
    }
}

/* 7.3.6.1 slice_segment_header(). curr: NumPicTotalCurr, the pictures this one may refer to. The header must end in the alignment bits: that also
   shows that everything before was read right. */
static int hevc_slice(const DXVA_PicParams_HEVC *p, uint32_t curr, const uint8_t *nal, uint32_t bytes, HEVC_SLICE *s)
{
    HEVC_READ r;
    const uint32_t type = nal[0] >> 1 & 63, idr = type == 19 || type == 20;
    uint32_t kind, mvp = 0, sao = 0, off = p->pps_deblocking_filter_disabled_flag;
    memset(s, 0, sizeof(*s));
    hevc_open(&r, nal, bytes);
    s->First = hevc_u(&r, 1);
    if (type >= 16 && type <= 23)
        hevc_u(&r, 1); /* no_output_of_prior_pics_flag */
    s->Pps = hevc_ue(&r);
    if (!s->First) {
        const uint32_t ctb = p->log2_diff_max_min_luma_coding_block_size, round = (1u << ctb) - 1;
        if (p->dependent_slice_segments_enabled_flag)
            s->Dependent = hevc_u(&r, 1);
        hevc_u(&r, hevc_log2(((p->PicWidthInMinCbsY + round) >> ctb) *
                             ((p->PicHeightInMinCbsY + round) >> ctb))); /* slice_segment_address */
    }
    if (s->Pps > 63)
        return H264_E_SLICE;
    if (s->Dependent)
        return r.bad ? H264_E_SLICE : H264_OK;
    hevc_u(&r, p->num_extra_slice_header_bits);
    kind = hevc_ue(&r); /* 0 = B, 1 = P, 2 = I */
    if (p->output_flag_present_flag) {
        s->Output = r.pos;
        hevc_u(&r, 1);
    }
    if (!idr) {
        hevc_u(&r, p->log2_max_pic_order_cnt_lsb_minus4 + 4u);
        s->Rps = r.pos;
        if (!hevc_u(&r, 1)) { /* its own short-term set: it may build on one of the SPS, so only its length is of use */
            if (!p->wNumBitsForShortTermRPSInSlice)
                return H264_E_SLICE;
            for (uint32_t n = p->wNumBitsForShortTermRPSInSlice; n--;)
                hevc_u(&r, 1);
        } else if (p->num_short_term_ref_pic_sets > 1)
            hevc_u(&r, hevc_log2(p->num_short_term_ref_pic_sets));
        if (p->long_term_ref_pics_present_flag) {
            const uint32_t known = p->num_long_term_ref_pics_sps, a = known ? hevc_ue(&r) : 0, n = a + hevc_ue(&r);
            if (a > 32 || n > 64)
                return H264_E_SLICE;
            for (uint32_t i = 0; i < n; ++i) {
                if (i < a) {
                    if (known > 1)
                        hevc_u(&r, hevc_log2(known));
                } else
                    hevc_u(&r, p->log2_max_pic_order_cnt_lsb_minus4 + 5u); /* poc_lsb_lt, used_by_curr_pic_lt_flag */
                if (hevc_u(&r, 1))
                    hevc_ue(&r); /* delta_poc_msb_cycle_lt */
            }
        }
        s->RpsEnd = r.pos;
        if (p->sps_temporal_mvp_enabled_flag)
            mvp = hevc_u(&r, 1);
    }
    if (p->sample_adaptive_offset_enabled_flag)
        sao = hevc_u(&r, 2); /* luma, chroma */
    if (kind > 2)
        return H264_E_SLICE;
    if (kind < 2) {
        uint32_t n0 = p->num_ref_idx_l0_default_active_minus1 + 1u, n1 = p->num_ref_idx_l1_default_active_minus1 + 1u,
                 from0 = 1;
        if (hevc_u(&r, 1)) {
            n0 = hevc_ue(&r) + 1;
            if (!kind)
                n1 = hevc_ue(&r) + 1;
        }
        if (n0 > 15 || n1 > 15)
            return H264_E_SLICE;
        if (p->lists_modification_present_flag && curr > 1) { /* ref_pic_lists_modification() */
            const uint32_t w = hevc_log2(curr);
            if (hevc_u(&r, 1))
                for (uint32_t i = 0; i < n0; ++i)
                    hevc_u(&r, w);
            if (!kind && hevc_u(&r, 1))
                for (uint32_t i = 0; i < n1; ++i)
                    hevc_u(&r, w);
        }
        if (!kind)
            hevc_u(&r, 1); /* mvd_l1_zero_flag */
        if (p->cabac_init_present_flag)
            hevc_u(&r, 1);
        if (mvp) {
            if (!kind)
                from0 = hevc_u(&r, 1);
            if ((from0 ? n0 : n1) > 1)
                hevc_ue(&r); /* collocated_ref_idx */
        }
        if (kind ? p->weighted_pred_flag : p->weighted_bipred_flag) {
            hevc_ue(&r);
            hevc_ue(&r); /* the two denominators */
            hevc_weights(&r, n0);
            if (!kind)
                hevc_weights(&r, n1);
        }
        hevc_ue(&r); /* five_minus_max_num_merge_cand */
    }
    hevc_ue(&r); /* slice_qp_delta */
    if (p->pps_slice_chroma_qp_offsets_present_flag) {
        hevc_ue(&r);
        hevc_ue(&r);
    }
    if (p->deblocking_filter_override_enabled_flag && hevc_u(&r, 1)) {
        off = hevc_u(&r, 1);
        if (!off) {
            hevc_ue(&r);
            hevc_ue(&r);
        }
    }
    if (p->pps_loop_filter_across_slices_enabled_flag && (sao || !off))
        hevc_u(&r, 1);
    if (p->tiles_enabled_flag || p->entropy_coding_sync_enabled_flag) {
        uint32_t n = hevc_ue(&r), w = n ? hevc_ue(&r) + 1 : 0;
        if (w > 32 || n > 0x10000)
            return H264_E_SLICE;
        while (n-- && !r.bad)
            hevc_u(&r, w);
    }
    if (p->slice_segment_header_extension_present_flag) {
        uint32_t n = hevc_ue(&r);
        if (n > 256)
            return H264_E_SLICE;
        while (n--)
            hevc_u(&r, 8);
    }
    s->End = r.pos;
    if (!hevc_u(&r, 1))
        return H264_E_SLICE;
    while (r.bits)
        if (hevc_u(&r, 1))
            return H264_E_SLICE;
    return r.bad || r.at >= bytes ? H264_E_SLICE : H264_OK;
}

/* The reference picture set of this picture, spelled out: the bits between slice_pic_order_cnt_lsb and slice_temporal_mvp_enabled_flag. */
typedef struct {
    uint32_t Before, After, Long, Curr;

    struct {
        int32_t Poc, Turns;
        uint32_t Used;
    } Pic[3][16];
} HEVC_RPS; /* [0] before in falling, [1] after in rising order, [2] long-term; Turns: delta_poc_msb_cycle_lt, -1 = not given */

static int hevc_refs(const DXVA_PicParams_HEVC *p, HEVC_RPS *s)
{
    uint32_t used = 0, lt = 0, foll = 0, n[3] = {0};
    const int32_t size = 16 << p->log2_max_pic_order_cnt_lsb_minus4, cur = p->CurrPicOrderCntVal;
    memset(s, 0, sizeof(*s));
    for (uint32_t i = 0; i < 24; ++i) { /* which entries may be referred to now */
        const uint8_t k = i < 8    ? p->RefPicSetStCurrBefore[i]
                          : i < 16 ? p->RefPicSetStCurrAfter[i - 8]
                                   : p->RefPicSetLtCurr[i - 16];
        if (k == 0xFF)
            continue;
        if (k > 14 || p->RefPicList[k].bPicEntry == 0xFF || used >> k & 1)
            return H264_E_REFS;
        used |= 1u << k;
        ++s->Curr;
        if (i >= 16)
            lt |= 1u << k;
    }
    for (uint32_t i = 0; i < 15; ++i) {
        const int32_t poc = p->PicOrderCntValList[i];
        if (p->RefPicList[i].bPicEntry == 0xFF || poc == cur) {
            if (used >> i & 1)
                return H264_E_REFS;
            continue;
        }
        const int64_t apart =
            (int64_t)poc - cur; /* 7.4.8: short-term -2^15 .. 2^15 - 1; long-term: so that the sums below fit */
        const int64_t limit =
            (lt >> i & 1) || (!(used >> i & 1) && p->RefPicList[i].AssociatedFlag) ? 1 << 30 : 1 << 15;
        if (apart < -limit || apart >= limit)
            return H264_E_REFS;
        if (lt >> i & 1)
            continue;
        if (!(used >> i & 1) && p->RefPicList[i].AssociatedFlag) {
            foll |= 1u << i;
            continue;
        }
        const uint32_t a = poc > cur;
        uint32_t k = n[a]++;
        for (; k && (a ? s->Pic[a][k - 1].Poc > poc : s->Pic[a][k - 1].Poc < poc); --k)
            s->Pic[a][k] = s->Pic[a][k - 1];
        s->Pic[a][k].Poc = poc;
        s->Pic[a][k].Used = used >> i & 1;
    }
    /* Long-term: the pictures of RefPicSetLtCurr must stay in their order, and the upper part of the picture order count is coded as a distance that
       only grows along the list (7-52). So the kept ones go where they fit. */
    for (uint32_t i = 0; i < 9; ++i) {
        const uint8_t k = i < 8 ? p->RefPicSetLtCurr[i] : 0xFF;
        const int32_t stop = k != 0xFF ? (p->PicOrderCntValList[k] & -size) : INT32_MIN;
        if (k == 0xFF && i < 8)
            continue;
        for (;;) {
            int32_t best = INT32_MIN;
            uint32_t at = 16;
            for (uint32_t j = 0; j < 15; ++j)
                if (foll >> j & 1 && (at == 16 || p->PicOrderCntValList[j] > best)) {
                    best = p->PicOrderCntValList[j];
                    at = j;
                }
            if (at == 16 || (best & -size) < stop)
                break;
            foll &= ~(1u << at);
            s->Pic[2][n[2]].Poc = best;
            s->Pic[2][n[2]++].Used = 0;
        }
        if (k != 0xFF) {
            s->Pic[2][n[2]].Poc = p->PicOrderCntValList[k];
            s->Pic[2][n[2]++].Used = 1;
        }
    }
    if (n[2] && !p->long_term_ref_pics_present_flag)
        return H264_E_REFS;
    int32_t sum = 0;
    for (uint32_t i = 0; i < n[2];
         ++i) { /* a step back cannot be coded: then the lower part alone has to do, as it did in the file */
        const int32_t poc = s->Pic[2][i].Poc, turns = ((cur & -size) - (poc & -size)) / size;
        s->Pic[2][i].Turns = turns >= sum ? turns - sum : -1;
        if (turns >= sum) {
            sum = turns;
            continue;
        }
        for (uint32_t k = 0; k < 15; ++k)
            if (p->RefPicList[k].bPicEntry != 0xFF && p->PicOrderCntValList[k] != poc &&
                !((p->PicOrderCntValList[k] ^ poc) & (size - 1)))
                return H264_E_REFS; /* it would name two pictures */
    }
    s->Before = n[0];
    s->After = n[1];
    s->Long = n[2];
    return H264_OK;
}

static void hevc_put_refs(H264_BITS *b, const DXVA_PicParams_HEVC *p, const HEVC_RPS *s)
{
    const uint32_t lsb = p->log2_max_pic_order_cnt_lsb_minus4 + 4u, count[2] = {s->Before, s->After};
    h264_u(b, 1, 0); /* short_term_ref_pic_set_sps_flag */
    h264_ue(b, s->Before);
    h264_ue(b, s->After); /* set 0 of 0: it cannot build on another */
    for (uint32_t a = 0; a < 2; ++a) {
        int32_t last = p->CurrPicOrderCntVal;
        for (uint32_t i = 0; i < count[a]; ++i) {
            const int32_t poc = s->Pic[a][i].Poc;
            h264_ue(b, (uint32_t)(a ? poc - last : last - poc) - 1);
            h264_u(b, 1, s->Pic[a][i].Used);
            last = poc;
        }
    }
    if (!p->long_term_ref_pics_present_flag)
        return;
    h264_ue(b, s->Long);
    for (uint32_t i = 0; i < s->Long; ++i) {
        h264_u(b, lsb, (uint32_t)s->Pic[2][i].Poc & ((1u << lsb) - 1));
        h264_u(b, 1, s->Pic[2][i].Used);
        h264_u(b, 1, s->Pic[2][i].Turns >= 0);
        if (s->Pic[2][i].Turns >= 0)
            h264_ue(b, (uint32_t)s->Pic[2][i].Turns);
    }
}

int hevc_unit(HEVC_STATE *s, const DXVA_PicParams_HEVC *p, const DXVA_Qmatrix_HEVC *q, const uint8_t *data,
              uint32_t dataBytes, const DXVA_Slice_H264_Short *slice, uint32_t slices, int fresh, uint8_t *out,
              uint32_t cap, uint32_t *outBytes, int *newSps)
{
    uint8_t *const sps = s->nowSps, *const pps = s->nowPps;
    uint32_t ns, np, at = 0, id = 64, type = 0;
    HEVC_RPS refs;
    HEVC_SLICE h;
    int e;
    *newSps = 0;
    if (p->chroma_format_idc != 1 || p->separate_colour_plane_flag || p->bit_depth_luma_minus8 ||
        p->bit_depth_chroma_minus8)
        return H264_E_FORMAT;
    if (!p->PicWidthInMinCbsY || !p->PicHeightInMinCbsY || p->log2_min_luma_coding_block_size_minus3 > 3 ||
        p->log2_min_luma_coding_block_size_minus3 + p->log2_diff_max_min_luma_coding_block_size > 3 ||
        p->log2_max_pic_order_cnt_lsb_minus4 > 12 || p->sps_max_dec_pic_buffering_minus1 > 15 ||
        p->num_short_term_ref_pic_sets > 64 || p->num_long_term_ref_pics_sps > 32 ||
        p->num_ref_idx_l0_default_active_minus1 > 14 || p->num_ref_idx_l1_default_active_minus1 > 14 ||
        p->wNumBitsForShortTermRPSInSlice > 4096 ||
        (p->tiles_enabled_flag && (p->num_tile_columns_minus1 > 19 || p->num_tile_rows_minus1 > 21)) || !slices)
        return H264_E_FORMAT;
    if ((uint32_t)p->PicWidthInMinCbsY << p->log2_min_luma_coding_block_size_minus3 > 1024 ||
        (uint32_t)p->PicHeightInMinCbsY << p->log2_min_luma_coding_block_size_minus3 > 1024)
        return H264_E_FORMAT; /* 8192 */
    if ((e = hevc_refs(p, &refs)) != 0)
        return e;
    ns = hevc_sps(p, sps, sizeof(s->nowSps));
    np = hevc_pps(p, q, 0, pps, sizeof(s->nowPps));
    if (!ns || !np)
        return H264_E_SPACE;
    for (uint32_t i = 0; i < slices;
         ++i) { /* every slice: 00 00 01, a slice NAL of the base layer, all bytes there, one PPS */
        const uint32_t o = slice[i].BSNALunitDataLocation, n = slice[i].SliceBytesInBuffer;
        if (slice[i].wBadSliceChopping || n < 7 || o > dataBytes || n > dataBytes - o)
            return H264_E_SLICE;
        const uint8_t *d = data + o;
        const uint32_t t = d[3] >> 1 & 63;
        if (d[0] || d[1] || d[2] != 1 || (d[3] & 0x81) || (d[4] & 0xF8) || !(d[4] & 7) || t > 21 || (t > 9 && t < 16))
            return H264_E_SLICE;
        if ((e = hevc_slice(p, refs.Curr, d + 3, n - 3, &h)) != 0)
            return e;
        if (i && (t != type || h.Pps != id))
            return H264_E_SLICE;
        type = t;
        id = h.Pps;
    }
    if (!fresh && (ns != s->spsBytes || memcmp(sps, s->sps, ns))) {
        *newSps = 1;
        return H264_OK;
    }
    if (fresh && type < 16)
        return H264_E_START;
    if (fresh || type >= 16 || np != s->ppsBytes || memcmp(pps, s->pps, np)) {
        if (cap < ns)
            return H264_E_SPACE;
        if (fresh || type >= 16) {
            memcpy(out, sps, ns);
            at = ns;
        }
        memcpy(s->sps, sps, ns);
        s->spsBytes = ns;
        memcpy(s->pps, pps, np);
        s->ppsBytes = np;
        memset(s->ids, 0, sizeof(s->ids));
    }
    if (!(s->ids[id >> 5] >> (id & 31) & 1)) {
        const uint32_t n = hevc_pps(p, q, id, out + at, cap - at);
        if (!n)
            return H264_E_SPACE;
        at += n;
        s->ids[id >> 5] |= 1u << (id & 31);
    }
    for (uint32_t i = 0; i < slices; ++i) {
        const uint8_t *d = data + slice[i].BSNALunitDataLocation + 3;
        const uint32_t n = slice[i].SliceBytesInBuffer - 3;
        hevc_slice(p, refs.Curr, d, n, &h);
        if (h.Dependent || (!h.Rps && !h.Output)) { /* nothing to change */
            if (cap - at < n + 4)
                return H264_E_SPACE;
            memcpy(out + at, "\0\0\0\1", 4);
            memcpy(out + at + 4, d, n);
            at += n + 4;
            continue;
        }
        H264_BITS b;
        HEVC_READ r;
        if (!hevc_start(&b, out + at, cap - at, type))
            return H264_E_SPACE;
        out[at + 5] = d[1]; /* the temporal id */
        hevc_open(&r, d, n);
        while (r.pos < h.End) {
            if (h.Rps && r.pos == h.Rps) {
                hevc_put_refs(&b, p, &refs);
                while (r.pos < h.RpsEnd)
                    hevc_u(&r, 1);
                if (r.pos == h.End)
                    break;
            }
            const uint32_t show = h.Output && r.pos == h.Output, bit = hevc_u(&r, 1);
            h264_u(&b, 1, bit | show);
        }
        if (!h264_end(&b))
            return H264_E_SPACE; /* byte_alignment() looks like rbsp_trailing_bits() */
        while (r.bits || r.pos == h.End)
            hevc_u(&r, 1); /* the same in the source: r.at is then the first byte of the slice data */
        if (cap - at - b.at < n - r.at)
            return H264_E_SPACE;
        memcpy(out + at + b.at, d + r.at, n - r.at);
        at += b.at + n - r.at;
    }
    *outBytes = at;
    return H264_OK;
}
