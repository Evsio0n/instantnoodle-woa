/* SPDX-License-Identifier: GPL-2.0-only
 *  Validate request shapes and every HFI order. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "common/venus_pair.h"
#include "core/pair_tag.h"
int main(void) {
    OP8V_PAIR_IN p={OP8V_PAIR_ABI,3840,2160,2,3,2,{0}};
    unsigned n=sizeof p+5;
    assert(sizeof p==32 && sizeof(OP8V_PAIR_DONE)==16);
    assert(op8v_pair_lengths(&p,n,3840,2160,3));
    assert(op8v_pair_output(op8v_pair_image(3840,2160))==24883216);
    assert(!op8v_pair_lengths(&p,n,3840,2160,2));
    assert(!op8v_pair_lengths(&p,n-1,3840,2160,3));
    assert(!op8v_pair_lengths(&p,n+1,3840,2160,3));
    assert(!op8v_pair_lengths(&p,n,3840,2176,3));
    assert(!op8v_pair_image(4097,2160) && !op8v_pair_image(3840,2161));
    p.HiddenBytes=UINT32_MAX; assert(!op8v_pair_lengths(&p,n,3840,2160,UINT32_MAX));
    p.HiddenBytes=3;p.Reserved[1]=1;assert(!op8v_pair_lengths(&p,n,3840,2160,3));
    p.Reserved[1]=0;p.ShowSlot=8;assert(!op8v_pair_lengths(&p,n,3840,2160,3));
    uint8_t h[]={0x84,0x00,0x80},v[]={0x86,0};
    assert(op8v_pair_headers(h,v) && op8v_pair_refresh(h,2));
    assert(!op8v_pair_refresh(h,1) && !op8v_pair_refresh(h,32));
    h[0]=0x85;assert(op8v_pair_refresh(h,0));
    h[1]=0x80;assert(!op8v_pair_headers(h,v));
    for(unsigned k=0;k<3;k++) {
        uint32_t base=k==0?1:k==1?UINT32_MAX:0x853u;
        for(unsigned n=0;n<3;n++)for(unsigned j=0;j<3;j++)if(n!=j){
            unsigned z=3-n-j;
            uint32_t seen=0;
            assert(op8v_match_tag(base,base+n,3,0,&seen)==n);
            assert(op8v_match_tag(base,base+n,3,0,&seen)==Op8VBadReturn);
            assert(op8v_match_tag(base,base+j,3,0,&seen)==j);
            assert(op8v_match_tag(base,base+z,3,0,&seen)==z && seen==7);
        }
    }
    uint32_t bits=0;
    assert(op8v_match_tag(5,0,3,0,&bits)==Op8VBadReturn);
    assert(op8v_match_tag(5,0,3,1,&bits)==Op8VRefOnly);
    assert(op8v_match_tag(5,0,3,1,&bits)==Op8VBadReturn);
    assert(op8v_match_tag(5,7,2,0,&bits)==Op8VBadReturn && bits==1);
    puts("PASS paired ABI, refresh bits, empty ref, duplicate, unsent and reordered tags");
}
