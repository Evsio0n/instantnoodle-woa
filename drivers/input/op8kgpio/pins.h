// SPDX-License-Identifier: MIT
//  native ACPI buttons. PM8150 interrupt bank.
// SPMI v5: parent 513, only bit 0 of the three verified APIDs belongs to us.
enum { RT=16, TYPE=17, HIGH=18, LOW=19, ACK=20, ENABLE=21, DISABLE=22,
       GATE=256, PENDING=260, CLEAR=264, NKEY=3 };
typedef struct { unsigned char saved[3], owned, masked, high, fault; } PIN;
typedef struct { PIN pins[NKEY]; unsigned resume, positive, masked; volatile unsigned char *base[NKEY]; } BANK;
static const unsigned apid[NKEY]={13,25,26}, ppid[NKEY]={8,197,198};
static unsigned rd(BANK*,unsigned,unsigned);
static void wr(BANK*,unsigned,unsigned,unsigned);
static int transaction(BANK*,unsigned,unsigned,int,unsigned char*);
static int read8(BANK *b,unsigned k,unsigned reg,unsigned char *v) {
    int ok=0; unsigned char prev=0;
    for(int i=0;i<6;i++) {
        if(!transaction(b,k,reg,0,v)){ok=0;continue;}
        if(ok && prev==*v)return 1;
        prev=*v;ok=1;
    }
    return 0;
}
static int write8(BANK *b,unsigned k,unsigned reg,unsigned char v) {
    for(int i=0;i<3;i++) if(transaction(b,k,reg,1,&v))return 1;
    return 0;
}
static int setbit(BANK *b,unsigned k,unsigned reg,int bit) {
    unsigned char v;
    if(!read8(b,k,reg,&v))return 0;
    unsigned char want=(v&~1u)|(bit&1);
    if(v==want)return 1;
    return write8(b,k,reg,want) && read8(b,k,reg,&v) && v==want;
}
static int gate(BANK *b,unsigned k,unsigned on) {
    wr(b,k,GATE,on);
    return rd(b,k,GATE)==on;
}
static int enable(BANK *b,unsigned k,int on) {
    unsigned char v;
    return write8(b,k,on?ENABLE:DISABLE,1) && read8(b,k,ENABLE,&v) && (v&1)==on;
}
static int clear(BANK *b,unsigned k) {
    wr(b,k,CLEAR,1);
    return write8(b,k,ACK,1);
}
static int restore(BANK *b,unsigned k) {
    PIN *p=&b->pins[k];
    if(!p->owned)return 1;
    p->fault=1;
    int quiet=gate(b,k,0);
    if(!enable(b,k,0))return 0;
    if(!quiet&&!gate(b,k,0))return 0;
    for(unsigned j=0;j<3;j++)if(!setbit(b,k,TYPE+j,p->saved[j]))return 0;
    if(!clear(b,k))return 0;
    *p=(PIN){0};
    return 1;
}
// Microsoft ActiveBoth emulation requests alternating level polarities.
// All logical lines are active-low. The PON real-time bit is active-high.
static int configure(BANK *b,unsigned k,int high,int first) {
    PIN *p=&b->pins[k];
    if(first) {
        unsigned char v;
        if(p->owned || rd(b,k,GATE) || rd(b,k,PENDING) ||
           !read8(b,k,ENABLE,&v) || v || !read8(b,k,0x18,&v) || v || !read8(b,k,0x19,&v) || v)return 0;
        if(k && (!read8(b,k,4,&v)||v!=16||!read8(b,k,64,&v)||(v&3)||
                 !read8(b,k,70,&v)||!(v&128)))return 0;
        for(unsigned j=0;j<3;j++)if(!read8(b,k,TYPE+j,&p->saved[j]))return 0;
        //  Same entry condition as WakeRoute.inc for the PON leaf.
        if(!k && (!(p->saved[0]&1)||(p->saved[1]&1)||!(p->saved[2]&1)))return 0;
        if(rd(b,k,GATE)||rd(b,k,PENDING))return 0;
        p->owned=1;
    } else if(!p->owned||p->fault)return 0;
    int physical=high^(k==0);
    if(!gate(b,k,0)||!enable(b,k,0)||!setbit(b,k,TYPE,0)||
       !setbit(b,k,HIGH,physical)||!setbit(b,k,LOW,!physical)||
       !clear(b,k)||!enable(b,k,1)||(!p->masked&&!gate(b,k,1))) {
        p->fault=1;
        restore(b,k);
        return 0;
    }
    p->high=(unsigned char)high;
    return 1;
}
static int maskpin(BANK *b,unsigned k,int mask) {
    PIN *p=&b->pins[k];
    if(!p->owned||p->fault||!gate(b,k,!mask))return 0;
    p->masked=(unsigned char)mask;
    return 1;
}
static unsigned enabled(BANK *b) {
    unsigned out=0;
    for(unsigned k=0;k<NKEY;k++){
        PIN *p=&b->pins[k];
        if(p->owned&&!p->masked&&!p->fault)out|=1u<<k;
    }
    return out;
}
static unsigned active(BANK *b,unsigned mask) {
    unsigned out=0;
    mask &=enabled(b);
    for(unsigned k=0;k<NKEY;k++)if((mask&(1u<<k))&&(rd(b,k,PENDING)&1))out|=1u<<k;
    return out;
}
static int sample(BANK *b,unsigned k,unsigned *high) {
    unsigned char v;
    if(!read8(b,k,RT,&v))return 0;
    *high=(v&1)^(k==0);return 1;
}
