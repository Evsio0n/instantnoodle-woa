/* SPDX-License-Identifier: MIT */
#pragma once
/* DXVA short slices and picture parameters to an Annex B access unit. */
#include <windows.h>
#include <d3d11_4.h>
#include <dxva.h>
#include <stdint.h>

enum {
    H264_OK = 0,
    H264_E_FORMAT = 1,
    H264_E_INTERLACED,
    H264_E_POC1,
    H264_E_GROUPS,
    H264_E_SLICE,
    H264_E_SPACE,
    H264_E_START,
    H264_E_REFS
};

typedef struct {
    uint8_t sps[64];
    uint32_t spsBytes;
    uint8_t pps[600];
    uint32_t ppsBytes, ids[8];
} H264_STATE; /* last parameter sets: SPS, the PPS written with id 0, the ids sent */

int h264_unit(H264_STATE *s, const DXVA_PicParams_H264 *p, const DXVA_Qmatrix_H264 *q, const uint8_t *data,
              uint32_t dataBytes, const DXVA_Slice_H264_Short *slice, uint32_t slices, int fresh, uint8_t *out,
              uint32_t cap, uint32_t *outBytes, int *newSps);
