/* SPDX-License-Identifier: GPL-2.0-only
 *  HFI produces three returns for the two
 * requested images. Route by the submitted input tag, never arrival order.
 */
#pragma once
#include <stdint.h>
enum { Op8VRefOnly, Op8VShowRef, Op8VShowNext, Op8VBadReturn };
static inline unsigned op8v_match_tag(uint32_t base,uint32_t tag,uint32_t sent,unsigned emptyDrop,uint32_t *seen)
{
    /* The existing HFI peer leaves an empty DROP
     * untagged. With no wrap, only the hidden reference may consume
     * this one placeholder. Never infer a destination for filled data. */
    uint32_t slot=(!tag && base && base<=UINT32_MAX-2u && emptyDrop)?0u:tag-base;
    if (sent>3 || slot>=sent || (*seen&(1u<<slot))) return Op8VBadReturn;
    *seen|=1u<<slot;
    return slot;
}
