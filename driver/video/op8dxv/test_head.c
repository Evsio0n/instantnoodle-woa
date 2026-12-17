/* SPDX-License-Identifier: MIT */
/* vp9_head.h against the request files given as arguments (venus-NAME.req, see dxvtest.c), then random and cut data under ASan */
#include "vp9_head.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint32_t u32(const uint8_t *p){return p[0]|p[1]<<8|p[2]<<16|(uint32_t)p[3]<<24;}
int main(int c,char **v){int bad=0;for(int a=1;a<c;++a){FILE *f=fopen(v[a],"rb");fseek(f,0,2);long z=ftell(f);rewind(f);uint8_t *d=malloc(z);if(fread(d,1,z,f)!=(size_t)z)return 2;fclose(f);
  uint32_t w=u32(d+4),h=u32(d+8),n=u32(d+12),q=16,keys=0,hidden=0;
  for(uint32_t i=0;i<n;++i){uint32_t s=u32(d+q),slot=u32(d+q+4);VP9_HEAD x;q+=8;uint8_t *e=malloc(s);memcpy(e,d+q,s);int ok=vp9_head(e,s,&x);
   if(!ok||x.ShowExisting||(x.Show?0xffffffffu:vp9_slot(&x))!=slot||(x.Key&&(x.Width!=w||x.Height!=h))||(i==0&&!x.Key)){printf("%s request %u wrong\n",v[a],i);bad++;}
   keys+=x.Key;hidden+=!x.Show;for(uint32_t k=0;k<24&&k<s;++k){uint8_t *t=malloc(k?k:1);memcpy(t,e,k);vp9_head(t,k,&x);free(t);}free(e);q+=s;}
  printf("%s %ux%u requests %u keys %u hidden %u\n",v[a],w,h,n,keys,hidden);free(d);}
 srand(1);for(int i=0;i<3000000;++i){uint8_t k=rand()%20,*t=malloc(k?k:1);VP9_HEAD x;for(int j=0;j<k;++j)t[j]=rand();if(k)t[0]=0x80|(t[0]&0x0f);if(k>3&&(i&1)){t[1]=0x49;t[2]=0x83;t[3]=0x42;}vp9_head(t,k,&x);free(t);}
 printf(bad?"FAILED\n":"ALL PASSED\n");return bad!=0;}
