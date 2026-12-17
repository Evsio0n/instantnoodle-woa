/* SPDX-License-Identifier: MIT */
#pragma once
/* 2026-12-16: NV12 in place, w x h with this pitch (chroma right behind h rows) -> tw x th with the same pitch. Larger: the border repeats
   the edge. Smaller (H.264 coded size 1088 -> texture 1080): the rows and columns outside are dropped. All sizes even; room for max(h,th)*3/2 rows. */
#include <stdint.h>
#include <string.h>
static void fit(uint8_t *p,uint32_t pitch,uint32_t w,uint32_t h,uint32_t tw,uint32_t th){uint8_t *to=p+(size_t)pitch*th,*from=p+(size_t)pitch*h;uint32_t y,i;
 if(th>h){for(y=h/2;y-->0;)memmove(to+(size_t)y*pitch,from+(size_t)y*pitch,w);for(y=h;y<th;++y)memcpy(p+(size_t)y*pitch,p+(size_t)(h-1)*pitch,w);for(y=h/2;y<th/2;++y)memcpy(to+(size_t)y*pitch,to+(size_t)(h/2-1)*pitch,w);}
 if(th<h)for(y=0;y<th/2;++y)memmove(to+(size_t)y*pitch,from+(size_t)y*pitch,w);
 if(tw>w){for(y=0;y<th;++y)memset(p+(size_t)y*pitch+w,p[(size_t)y*pitch+w-1],tw-w);for(y=0;y<th/2;++y){uint8_t *r=to+(size_t)y*pitch;for(i=w;i+1<tw;i+=2){r[i]=r[w-2];r[i+1]=r[w-1];}}}}
