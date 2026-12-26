/* SPDX-License-Identifier: MIT */
/* Exercise VP9 header parsing on short and random inputs. */
#include "core/vp9_head.h"
#include <stdio.h>
#include <stdlib.h>

/* No external request files. Check a 176x144 key frame, a hidden inter
   frame refreshing slot 2, and a show_existing_frame packet. */
int main(void)
{
    static const uint8_t key[] = {0x82, 0x49, 0x83, 0x42, 0x00, 0x0a, 0xf0, 0x08, 0xf6};
    static const uint8_t hidden[] = {0x85, 0x02, 0x00}, show[] = {0x8a};
    VP9_HEAD h;
    int bad = !vp9_head(key, sizeof key, &h) || !h.Key || !h.Show || h.Width != 176 || h.Height != 144;
    for (uint32_t k = 0; k < sizeof key; ++k)
        bad += vp9_head(key, k, &h);
    bad += !vp9_head(hidden, sizeof hidden, &h) || h.Show || h.Key || vp9_slot(&h) != 2;
    bad += !vp9_head(show, sizeof show, &h) || !h.ShowExisting || !h.Show || vp9_slot(&h) != 0xffffffffu;
    srand(1);
    for (int i = 0; i < 3000000; ++i) {
        uint8_t k = rand() % 20, *t = malloc(k ? k : 1);
        VP9_HEAD x;
        for (int j = 0; j < k; ++j)
            t[j] = rand();
        if (k)
            t[0] = 0x80 | (t[0] & 0x0f);
        if (k > 3 && (i & 1)) {
            t[1] = 0x49;
            t[2] = 0x83;
            t[3] = 0x42;
        }
        vp9_head(t, k, &x);
        free(t);
    }
    printf(bad ? "FAILED\n" : "ALL PASSED\n");
    return bad != 0;
}
