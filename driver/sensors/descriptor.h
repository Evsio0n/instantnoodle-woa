// SPDX-License-Identifier: MIT
/* HID Usage Tables, Sensor page 0x20. Field order follows the packed structures
   in op8sens.c. This descriptor is authored here; no vendor header is needed. */
#pragma once
#define LOW16(x) ((unsigned)(x) & 255), (((unsigned)(x) >> 8) & 255)
#define USAGE(u) 0x0a, LOW16(u)
#define END 0xc0
#define PHYSICAL(id, type) USAGE(type), 0xa1, 0x00, 0x85, id
#define FEATURE_VALUE 0xb1, 0x02
#define INPUT_VALUE 0x81, 0x02
#define INPUT_ARRAY 0x81, 0x00
#define FEATURE_ARRAY 0xb1, 0x00

/* One-based enumeration values used in feature / input structures. */
#define SELECTOR(usage, first, count, main_item) \
    USAGE(usage), 0xa1, 0x02, 0x1a, LOW16(first), 0x2a, LOW16(first + count - 1), \
    0x15, 1, 0x25, count, 0x55, 0, 0x75, 8, 0x95, 1, main_item, END
#define U16_FIELD(u, max, exp, main_item) \
    USAGE(u), 0x15, 0, 0x26, LOW16(max), 0x55, exp, 0x75, 16, 0x95, 1, main_item
#define I16_FIELD(u, exp, main_item) \
    USAGE(u), 0x16, LOW16(-32767), 0x26, LOW16(32767), 0x55, exp, 0x75, 16, 0x95, 1, main_item
#define BOOL_FIELD(u) USAGE(u), 0x15, 0, 0x25, 1, 0x55, 0, 0x75, 8, 0x95, 1, INPUT_VALUE
#define BOOL_FEATURE(u) USAGE(u), 0x15, 0, 0x25, 1, 0x55, 0, 0x75, 8, 0x95, 1, FEATURE_VALUE
#define INTERVAL USAGE(0x30e), 0x15, 0, 0x27, 255, 255, 255, 255, 0x55, 0, 0x75, 32, 0x95, 1, FEATURE_VALUE
#define COMMON_FEATURES \
    SELECTOR(0x309, 0x830, 3, FEATURE_ARRAY), /* Connection */ \
    SELECTOR(0x316, 0x840, 6, FEATURE_ARRAY), /* Event subscription */ \
    SELECTOR(0x319, 0x850, 6, FEATURE_ARRAY), /* Power */ \
    SELECTOR(0x201, 0x800, 7, FEATURE_ARRAY), /* Sensor state */ \
    INTERVAL
#define STATE_EVENT SELECTOR(0x201, 0x800, 7, INPUT_ARRAY), SELECTOR(0x202, 0x810, 6, INPUT_ARRAY)
#define SIGNED_FEATURES(base, exp) \
    U16_FIELD((base) | 0x1000, 65535, exp, FEATURE_VALUE), \
    I16_FIELD((base) | 0x2000, exp, FEATURE_VALUE), I16_FIELD((base) | 0x3000, exp, FEATURE_VALUE)

static const UCHAR Desc[] = {
    0x05, 0x20, USAGE(1), 0xa1, 1, /* Sensor collection */
    PHYSICAL(1, 0x73), COMMON_FEATURES, SIGNED_FEATURES(0x452, 14),
        STATE_EVENT, I16_FIELD(0x453, 14, INPUT_VALUE), I16_FIELD(0x454, 14, INPUT_VALUE),
        I16_FIELD(0x455, 14, INPUT_VALUE), BOOL_FIELD(0x451), END,
    /* Ambient light. 0x4E2 (auto-brightness preferred, always 1) closes the feature report: Microsoft's ALS guidelines
       require it on the sensor that drives display auto-brightness. The input is illuminance only; colour
       temperature and chromaticity are not declared because the producer has none, and a light sensor that declares
       them is treated as colour-capable. Windows auto-brightness only followed the light once both held (2026-12-11). */
    PHYSICAL(2, 0x41), COMMON_FEATURES, U16_FIELD(0xe4d1, 10000, 14, FEATURE_VALUE),
        U16_FIELD(0x24d1, 65535, 15, FEATURE_VALUE), U16_FIELD(0x34d1, 65535, 15, FEATURE_VALUE), BOOL_FEATURE(0x4e2),
        STATE_EVENT, U16_FIELD(0x4d1, 65535, 15, INPUT_VALUE), END,
    PHYSICAL(3, 0x76), COMMON_FEATURES, SIGNED_FEATURES(0x456, 14),
        STATE_EVENT, I16_FIELD(0x457, 14, INPUT_VALUE), I16_FIELD(0x458, 14, INPUT_VALUE),
        I16_FIELD(0x459, 14, INPUT_VALUE), END,
    PHYSICAL(4, 0x12), COMMON_FEATURES, SIGNED_FEATURES(0x4b2, 13), STATE_EVENT,
        BOOL_FIELD(0x4b3), I16_FIELD(0x4b2, 13, INPUT_VALUE), END,
    END
};
