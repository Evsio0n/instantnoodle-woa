/* SPDX-License-Identifier: MIT */
/* Keep the pitch and move chroma to follow th luma rows. The caller provides
   room for max(h,th)*3/2 rows and a pitch of at least max(w,tw). */
#include "fit.h"
#include <string.h>

void fit_picture(uint8_t *p, uint32_t pitch, uint32_t w, uint32_t h, uint32_t tw, uint32_t th)
{
    uint8_t *to = p + (size_t)pitch * th, *from = p + (size_t)pitch * h;
    uint32_t y, i;
    if (th > h) {
        for (y = h / 2; y-- > 0;)
            memmove(to + (size_t)y * pitch, from + (size_t)y * pitch, w);
        for (y = h; y < th; ++y)
            memcpy(p + (size_t)y * pitch, p + (size_t)(h - 1) * pitch, w);
        for (y = h / 2; y < th / 2; ++y)
            memcpy(to + (size_t)y * pitch, to + (size_t)(h / 2 - 1) * pitch, w);
    }
    if (th < h)
        for (y = 0; y < th / 2; ++y)
            memmove(to + (size_t)y * pitch, from + (size_t)y * pitch, w);
    if (tw > w) {
        for (y = 0; y < th; ++y)
            memset(p + (size_t)y * pitch + w, p[(size_t)y * pitch + w - 1], tw - w);
        for (y = 0; y < th / 2; ++y) {
            uint8_t *r = to + (size_t)y * pitch;
            for (i = w; i + 1 < tw; i += 2) {
                r[i] = r[w - 2];
                r[i + 1] = r[w - 1];
            }
        }
    }
}
