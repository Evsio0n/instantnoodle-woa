/* SPDX-License-Identifier: MIT */
#pragma once
/* In-place NV12 crop or edge extension. All dimensions must be even. */
#include <stdint.h>

void fit_picture(uint8_t *p, uint32_t pitch, uint32_t w, uint32_t h, uint32_t tw, uint32_t th);
