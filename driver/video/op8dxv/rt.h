/* SPDX-License-Identifier: MIT */
/* The small runtime shared by op8dxv and dxvtest. There is no CRT: only kernel32 and ntdll functions are used. */
#pragma once
#define COBJMACROS
#include <windows.h>
#include <initguid.h>
#include <d3d11_4.h>
#include <d3d10umddi.h>
__declspec(dllimport) int __cdecl _vsnprintf(char *, size_t, const char *, va_list);   /* ntdll */
static HANDLE RtOut=INVALID_HANDLE_VALUE;
static void Say(const char *f,...) {
 char b[900];va_list a;int n;DWORD w;
 if(RtOut==INVALID_HANDLE_VALUE)return;
 va_start(a,f);n=_vsnprintf(b,sizeof b-2,f,a);va_end(a);
 if(n<0||n>(int)sizeof b-2)n=sizeof b-2;
 b[n++]='\n';WriteFile(RtOut,b,(DWORD)n,&w,NULL);
}
#define GUIDF "%08lx-%04x-%04x-%02x%02x%02x%02x%02x%02x%02x%02x"
#define GUIDA(g) (g).Data1,(g).Data2,(g).Data3,(g).Data4[0],(g).Data4[1],(g).Data4[2],(g).Data4[3],(g).Data4[4],(g).Data4[5],(g).Data4[6],(g).Data4[7]
