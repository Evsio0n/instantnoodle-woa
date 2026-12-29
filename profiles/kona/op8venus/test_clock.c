/* SPDX-License-Identifier: GPL-2.0-only */
/* Use captured controller words. Unobserved
 * PLL control/alpha, command and MVS0C divider are fixtures, not measurements. */
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
typedef unsigned char *PUCHAR;
typedef uint32_t ULONG;
typedef uint64_t ULONG64;
typedef int32_t NTSTATUS,LONG;
typedef int BOOLEAN;
typedef void* PCALLBACK_OBJECT;
#define TRUE 1
#define FALSE 0
#define MAXULONG 0xffffffffu
#define RTL_NUMBER_OF(a) (sizeof(a)/sizeof(*(a)))
#define CBCR_CLK_OFF (1u<<31)
#define CBCR_ARES 4
#define GDSC_PWR_ON (1u<<31)
#define OP8_VCM_RATE_V2 1
#define PAGE_SIZE 4096
#define GCC_VIDEO_PAGE 1
#define VIDEOCC_BASE 2
static ULONG gcc[1024],cc[1024],liveClock[4],writes;
static PUCHAR MapPage(ULONG pa){return (PUCHAR)(pa==1?gcc:cc);}
static void MmUnmapIoSpace(PUCHAR page,ULONG bytes){assert(page && bytes==4096);}
static ULONG RegRead(PUCHAR page,ULONG offset){assert(offset<4096 && offset%4==0);return ((ULONG*)page)[offset/4];}
static void KeMemoryBarrier(void){}
static void KeStallExecutionProcessor(int n){(void)n;}
static void WRITE_REGISTER_ULONG(volatile ULONG *r, ULONG v){
 assert(r==cc+0x430/4||r==cc+0x46c/4||r==cc+0x42c/4);
 ++writes;*r=v&~(1u<<22);
}
#include "VideoRate.inc"
int main(void){
 gcc[1]=1;gcc[0x24/4]=0x4221;gcc[0x3c/4]=0x80000000;
 cc[0xe58/4]=0;cc[0xeec/4]=1;cc[0xbf8/4]=0xf8226000;
 cc[0xc34/4]=0x221;cc[0xd18/4]=0xf8226002;cc[0xd34/4]=0x221;
 cc[MvsCfg/4]=0x101;cc[MvsL/4]=37;cc[MvsCodecDiv/4]=2;
 cc[MvsCoreDiv/4]=1;cc[MvsAlpha/4]=0x8000;cc[MvsPll/4]=0x80000005;
 sessionPower.rate=240;
 assert(MvsSlew(240)&&!writes);
 unsigned *bad[]={gcc+1,gcc+0x24/4,cc+0xe58/4,cc+0xeec/4,cc+0xbf8/4,cc+0xc34/4,cc+0xd18/4,cc+0xd34/4,cc+MvsPll/4};
 for(unsigned i=0;i<RTL_NUMBER_OF(bad);i++){
   *bad[i]^=CBCR_CLK_OFF;assert(!MvsSlew(338)&&!writes);*bad[i]^=CBCR_CLK_OFF;
 }
 cc[0xeec/4]=0;assert(!MvsSlew(338)&&!writes);cc[0xeec/4]=1;
 assert(MvsSlew(338)&&sessionPower.rate==338&&writes==3);
 assert(MvsSlew(240)&&sessionPower.rate==240&&writes==6);
 /* Verify the same full clock guard for the two
  * remaining board frequencies under the known /3 MVS0C divider. */
 assert(!MvsSlew(445) && !MvsSlew(587) && writes==6);
 assert(MvsSlew(366) && sessionPower.rate==366 && liveClock[1]==57 && liveClock[2]==0x3000);
 assert(MvsSlew(240) && sessionPower.rate==240);
 assert(MvsSlew(444) && sessionPower.rate==444 && liveClock[1]==69 && liveClock[2]==0x6000);
 assert(MvsSlew(338) && sessionPower.rate==338 && liveClock[1]==52 && liveClock[2]==0xd000);
 assert(MvsSlew(240) && sessionPower.rate==240 && writes==21 && !sessionPower.uncertain);
 puts("PASS: gate words and 240/338/366/444 with return to 240");
}
