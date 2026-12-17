/* SPDX-License-Identifier: MIT */
/*
 * GPU0's display components: sets, states and recorded requests.
 */
#pragma once
#include <stdint.h>

typedef struct {
    const char *name;
    unsigned unit, count;
    const uint64_t *value;
} DisplaySet;

typedef struct {
    unsigned sets;
    DisplaySet set[6];
} DisplayComponent;

typedef struct {
    unsigned set, index;
} DisplayChange;

typedef struct {
    unsigned valid, index[6];
} DisplayPerf;

const DisplayComponent *Op8DisplaySchema(unsigned c);
int Op8DisplayCapture(DisplayPerf *, unsigned, const DisplayChange *, unsigned);
int Op8DisplayValue(const DisplayPerf *, unsigned, unsigned, uint64_t *);
