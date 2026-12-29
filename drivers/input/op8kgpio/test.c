//  Exercise the same bank logic over a local PMIC register model.
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "pins.h"
static unsigned g[3],irqbits[3],ops,writes,drop,ndrop;
static unsigned char regfile[3][256];
static unsigned rd(BANK *b,unsigned k,unsigned r){assert(k<3);return r==GATE?g[k]:irqbits[k];}
static void wr(BANK *b,unsigned k,unsigned r,unsigned val){
    assert(k<3&&val<=1);writes++;
    if(r==CLEAR)irqbits[k]&=~val;
    else{assert(r==GATE);g[k]=val;}
}
static int transaction(BANK *b,unsigned k,unsigned reg,int writing,unsigned char *v){
    assert(k<3&&reg<256);
    if(++ops>=drop&&ops-drop<ndrop)return 0;
    if(!writing){*v=regfile[k][reg];return 1;}
    writes++;
    if(reg==ENABLE||reg==DISABLE){assert(*v==1);regfile[k][ENABLE]=reg==ENABLE;}
    else if(reg==ACK){assert(*v==1);regfile[k][0x18]&=~1;}
    else{assert(reg>=TYPE&&reg<=LOW);assert(!((*v^regfile[k][reg])&254));regfile[k][reg]=*v;}
    return 1;
}
static BANK b;
static void init(void){
    memset(&b,0,sizeof b);memset(g,0,sizeof g);memset(irqbits,0,sizeof irqbits);
    memset(regfile,0,sizeof regfile);ops=drop=ndrop=writes=0;
    for(unsigned k=0;k<3;k++){
        assert(apid[k]==(k?24+k:13)&&ppid[k]==(k?196+k:8));
        regfile[k][4]=16;regfile[k][70]=128;regfile[k][RT]=k!=0;
        regfile[k][TYPE]=0x55;regfile[k][HIGH]=0xaa;regfile[k][LOW]=0x35;
    }
}
static void returned(unsigned k){
    assert(!g[k]&&!b.pins[k].owned&&!regfile[k][ENABLE]);
    assert(regfile[k][TYPE]==0x55&&regfile[k][HIGH]==0xaa&&regfile[k][LOW]==0x35);
}
int main(void){
    init();
    for(unsigned k=0;k<3;k++){
        assert(configure(&b,k,0,1));assert((regfile[k][HIGH]&1)==(k==0));
        assert((regfile[k][LOW]&1)==(k!=0));assert(!(regfile[k][TYPE]&1));
        assert(!configure(&b,k,0,1));
        unsigned line=0;assert(sample(&b,k,&line)&&line);
        regfile[k][RT]^=1;assert(sample(&b,k,&line)&&!line);
        assert(maskpin(&b,k,1)&&configure(&b,k,1,0)&&!g[k]);
        assert((regfile[k][HIGH]&1)==(k!=0));assert(maskpin(&b,k,0));
        for(unsigned t=0;t<100;t++)assert(sample(&b,k,&line)&&!line);
        regfile[k][RT]^=1;assert(sample(&b,k,&line)&&line);
        irqbits[k]=3;
    }
    assert(active(&b,7)==7&&active(&b,5)==5);
    for(unsigned k=0;k<3;k++){assert(clear(&b,k)&&irqbits[k]==2);assert(restore(&b,k));returned(k);}
    init();regfile[0][TYPE]=0;assert(!configure(&b,0,0,1)&&!writes);
    for(unsigned k=0;k<3;k++){
        init();g[k]=1;assert(!configure(&b,k,0,1)&&!writes);
        init();regfile[k][ENABLE]=2;assert(!configure(&b,k,0,1)&&!writes);
        init();irqbits[k]=4;assert(!configure(&b,k,0,1)&&!writes);
        for(unsigned d=1;d<=100;d++)for(unsigned count=1;count<=15;count++){
            init();drop=d;ndrop=count;
            if(configure(&b,k,0,1))configure(&b,k,1,0);
            ndrop=0;assert(restore(&b,k));returned(k);
        }
        init();assert(configure(&b,k,0,1));drop=ops+1;ndrop=1000;
        assert(!configure(&b,k,1,0)&&!g[k]&&b.pins[k].fault);
        ndrop=0;assert(restore(&b,k));returned(k);
    }
    puts("PASS 3 keys, holds, active/masked IRQ, foreign bits, initial ownership, 4500 loss windows, persistent fault + restore");
}
