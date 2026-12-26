/* SPDX-License-Identifier: MIT */
#pragma once
/* VP9 profile 0. Inter frames can omit dimensions. */
#include <stdint.h>

typedef struct {
    uint32_t Key, Show, ShowExisting, Refresh, Width, Height;
} VP9_HEAD; /* Width/Height 0 = not read (inter frames keep the size of the reference picture) */

int vp9_head(const uint8_t *p, uint32_t bytes, VP9_HEAD *h);
uint32_t vp9_slot(const VP9_HEAD *h);
