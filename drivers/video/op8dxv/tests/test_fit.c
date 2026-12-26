/* SPDX-License-Identifier: MIT */
/* Check visible NV12 bytes after cropping and extending at the right and bottom edges. */
#include <stdio.h>
#include <stdlib.h>
#include "core/fit.h"

static uint8_t Y(uint32_t x, uint32_t y) { return (uint8_t)(x * 7 + y * 13 + x * y); }

static uint8_t C(uint32_t x, uint32_t y) { return (uint8_t)(x * 5 + y * 29 + (x & 1) * 100 + x * y); }

static uint32_t m(uint32_t a, uint32_t b) { return a < b ? a : b; }

int main(void)
{
    static const uint32_t S[][4] = {{176, 144, 176, 144},     {176, 144, 192, 192}, {1920, 1088, 1920, 1080},
                                    {1920, 1080, 1920, 1088}, {640, 368, 640, 360}, {640, 368, 632, 360},
                                    {854, 480, 896, 512},     {864, 480, 854, 480}, {130, 130, 192, 192},
                                    {1280, 720, 1280, 768},   {144, 144, 130, 142}, {144, 144, 130, 160}};
    uint32_t k, x, y, n = 0;
    for (k = 0; k < sizeof S / sizeof S[0]; ++k) {
        uint32_t w = S[k][0], h = S[k][1], tw = S[k][2], th = S[k][3], p = w > tw ? w : tw, r = h > th ? h : th;
        uint8_t *b = malloc((size_t)p * r * 3 / 2);
        for (y = 0; y < h; ++y)
            for (x = 0; x < w; ++x)
                b[y * p + x] = Y(x, y);
        for (y = 0; y < h / 2; ++y)
            for (x = 0; x < w; ++x)
                b[(h + y) * p + x] = C(x, y);
        fit_picture(b, p, w, h, tw, th);
        for (y = 0; y < th; ++y)
            for (x = 0; x < tw; ++x)
                n += b[y * p + x] != Y(m(x, w - 1), m(y, h - 1));
        for (y = 0; y < th / 2; ++y)
            for (x = 0; x < tw; ++x)
                n += b[(th + y) * p + x] != C(x < w ? x : w - 2 + (x & 1), m(y, h / 2 - 1));
        if (n) {
            printf("%ux%u -> %ux%u: %u wrong\n", w, h, tw, th, n);
            return 1;
        }
        free(b);
    }
    printf("fit ok\n");
    return 0;
}
