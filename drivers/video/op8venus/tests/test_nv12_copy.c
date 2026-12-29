/* SPDX-License-Identifier: GPL-2.0-only
 *  Check exact chroma offset, padding preservation and
 * copy counts separately from the Venus operating point under test. */
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdio.h>

static unsigned calls;
static size_t transferred;
static void *counted(void *d,const void *s,size_t n)
{
    calls++; transferred+=n;
    return memcpy(d,s,n);
}
#define RtlCopyMemory counted
#include "core/copy_nv12.h"

static void exercise(unsigned w, unsigned h, unsigned pad)
{
    const unsigned stride=(w+127u)&~127u, pitch=w+pad;
    const size_t uv=(size_t)stride*((h+31u)&~31u);
    const size_t srcsize=uv+(size_t)stride*(h/2);
    const size_t dstsize=(size_t)pitch*(h+h/2);
    uint8_t *src=malloc(srcsize),*dst=malloc(dstsize);
    assert(src&&dst);
    for(size_t i=0;i<srcsize;i++)src[i]=(uint8_t)(i^(i>>15)^(i>>6));
    memset(dst,0xe7,dstsize);
    calls=0;transferred=0;
    op8_copy_nv12(dst,pitch,src,stride,uv,w,h);
    for(unsigned y=0;y<h+h/2;y++) {
        size_t at=y<h?(size_t)y*stride:uv+(size_t)(y-h)*stride;
        assert(!memcmp(dst+(size_t)y*pitch,src+at,w));
        for(unsigned x=w;x<pitch;x++)assert(dst[(size_t)y*pitch+x]==0xe7);
    }
    assert(transferred==(size_t)w*(h+h/2));
    assert(calls==((stride==w&&pitch==w)?2:h+h/2));
    free(dst);free(src);
}
int main(void)
{
    unsigned shapes[][2]={{128,128},{176,144},{1280,720},{1920,1080},{3840,2160},
        {3838,2158},{3840,2176},{4096,2304},{4094,2302},{1080,2400}};
    for(unsigned i=0;i<sizeof shapes/sizeof *shapes;i++){
        exercise(shapes[i][0],shapes[i][1],0);
        exercise(shapes[i][0],shapes[i][1],32);
        exercise(shapes[i][0],shapes[i][1],1);
    }
    puts("30 NV12 layouts: visible Y+UV exact, padding and copy counts correct");
}
