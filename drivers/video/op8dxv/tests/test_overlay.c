/* SPDX-License-Identifier: MIT */
/* Validate the NV12-only exception requested for Edge. */
#include <assert.h>
#include "core/overlay.h"
int main(void)
{
    for (unsigned f=0; f<256; ++f) {
        assert(op8_overlay_flags(f, ~0u) == (f == 103 ? ~0x8000u : ~0u));
        assert(op8_overlay_flags(f, 0x4321) == 0x4321);
        for (int ok=0; ok<2; ++ok) {
            assert(op8_overlay_color(0,f,ok) == (f == 103 ? 0 : ok));
            assert(op8_overlay_color(1,f,ok) == ok);
        }
    }
}
