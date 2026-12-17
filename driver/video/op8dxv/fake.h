/* SPDX-License-Identifier: MIT */
#pragma once
/* Shared by the fake decoder (OP8DXV_FAKE) and dxvtest, for tests only: the picture is computed from the input data, so one wrong byte, picture or row shows. */
#include <stdint.h>
static inline uint32_t fake_seed(const uint8_t *p, uint32_t n, uint32_t slot){uint32_t h=2166136261u^slot,i;for(i=0;i<n;++i)h=(h^p[i])*16777619u;return h;}
static inline void fake_row(uint8_t *r, uint32_t w, uint32_t y, uint32_t s){uint32_t x;for(x=0;x<w;++x)r[x]=(uint8_t)((s>>(x&3)*8)+x*7+(x>>8)*31+y*13+(y>>8)*57);}
