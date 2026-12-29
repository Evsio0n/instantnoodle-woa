/* SPDX-License-Identifier: MIT
 *  Only this profile was measured in the paired
 * 4K queue trial. Preserve the ordinary path across a resolution change.
 */
#pragma once
static inline int op8_pipe_size(int vp9,unsigned width,unsigned height)
{
    return vp9 && width>=3840 && width<=4096 && height>=2160 && height<=2304 &&
           !((width|height)&1);
}
