/* SPDX-License-Identifier: MIT
 *  One owner, one bounded METHOD_OUT_DIRECT
 * request. Compressed payloads follow the input header. The output is
 * two tightly packed NV12 images followed by OP8V_PAIR_DONE. Images are
 * never valid until the complete call succeeds and their status permits
 * reading. No kernel/user pointers or private firmware layouts on the wire.
 */
#pragma once
#include "venus_ioctl.h"
#define IOCTL_OP8V_PAIR_CAPS OP8V_CTL(3,0)
#define IOCTL_OP8V_PAIR      OP8V_CTL(4,2)
#define OP8V_PAIR_ABI 0x31525056u
enum { Op8vGood, Op8vCorrupt, Op8vAbsent };
typedef struct {
    uint32_t Abi,Width,Height,ShowSlot,HiddenBytes,VisibleBytes,Reserved[2];
} OP8V_PAIR_IN;
typedef struct {
    uint32_t Abi,Result[2],Reserved;
} OP8V_PAIR_DONE;

/* The ordinary entry still handles every other size, pitch or profile.
 * These bounds keep both output offsets and their sum in 32 bits. */
static inline uint32_t op8v_pair_image(uint32_t w,uint32_t h)
{
    return (w>=3840 && w<=4096 && h>=2160 && h<=2304 && !((w|h)&1u)) ? w*(h+h/2) : 0;
}
static inline uint32_t op8v_pair_output(uint32_t image)
{
    return image && image<=4096u*3456u ? image*2u+(uint32_t)sizeof(OP8V_PAIR_DONE) : 0;
}
static inline int op8v_pair_lengths(const OP8V_PAIR_IN *p,uint32_t bytes,
                                    uint32_t w,uint32_t h,uint32_t maxInput)
{
    if (!p || bytes<sizeof(*p) || p->Abi!=OP8V_PAIR_ABI || p->ShowSlot>7 ||
        p->Reserved[0] || p->Reserved[1] || p->Width!=w || p->Height!=h ||
        !op8v_pair_image(w,h)) return 0;
    bytes-=(uint32_t)sizeof(*p);
    return p->HiddenBytes>=3 && p->HiddenBytes<=maxInput && p->HiddenBytes<bytes &&
           p->VisibleBytes==bytes-p->HiddenBytes && p->VisibleBytes>=2 && p->VisibleBytes<=maxInput;
}
/* Profile 0 inter frames only. Key, show-existing, intra-only and
 * sequence boundaries continue through the original single-frame API. */
static inline int op8v_pair_headers(const uint8_t *hidden,const uint8_t *visible)
{
    return (hidden[0]&0xfeu)==0x84u && !(hidden[1]&0x80u) && (visible[0]&0xfeu)==0x86u;
}

/* Verify that the synthetic show really refers to
 * a refreshed slot. Header validation has excluded intra-only frames. */
static inline int op8v_pair_refresh(const uint8_t *hidden,uint32_t slot)
{
    unsigned bits=((unsigned)hidden[1]<<8)|hidden[2];
    return slot<8 && ((bits>>((hidden[0]&1)?7:5))&(1u<<slot));
}
