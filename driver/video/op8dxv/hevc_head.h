/* SPDX-License-Identifier: MIT */
#pragma once
/* DXVA short slices and HEVC picture parameters to an Annex B access unit. The slice records are those of H.264. */
#include "h264_head.h"
typedef struct { uint8_t sps[320]; uint32_t spsBytes; uint8_t pps[3000]; uint32_t ppsBytes, ids[2];      /* what Venus was told last: VPS + SPS, the PPS written with id 0, the ids sent */
                 uint8_t nowSps[320], nowPps[3000]; } HEVC_STATE;                                        /* for this picture; too big for the stack */

/* Arguments and results as h264_unit(). H264_E_REFS: the reference pictures cannot be written. */
int hevc_unit(HEVC_STATE *s, const DXVA_PicParams_HEVC *p, const DXVA_Qmatrix_HEVC *q, const uint8_t *data, uint32_t dataBytes,
              const DXVA_Slice_H264_Short *slice, uint32_t slices, int fresh, uint8_t *out, uint32_t cap, uint32_t *outBytes, int *newSps);
