/* SPDX-License-Identifier: MIT */
/* D3D11 video decoding for WDDM 2.4. Only H.264, HEVC Main and VP9 profile 0, NV12 output.
   OpenAdapter10_2 wraps Qualcomm's CreateDevice. If the process can open Op8Venus,
   HSub installs the video callbacks. Rendering and video processing stay with Qualcomm.
   BeginFrame selects the texture. Submit gathers slices. EndFrame queues one DECODE
   and normally uploads the picture immediately. Async defers eligible uploads until use.
   EndFrame cannot return an error, so BeginFrame reports a failed decoder.
   RealDriver, Log and Async come only from HKLM\SOFTWARE\OP8\Dxv. */
#define COBJMACROS
#include <windows.h>
#include <initguid.h>
#include <d3d11_4.h>
#include <d3d10umddi.h>
#include <dxva.h>
#include "vp9_head.h"
#include "../op8venus/op8venus_ioctl.h"
#include "h264_head.h"
#include "hevc_head.h"
#include "defer.h"
#include "fit.h"

__declspec(dllimport) int __cdecl _vsnprintf(char *, size_t, const char *, va_list);   /* ntdll */
static HANDLE RtOut=INVALID_HANDLE_VALUE;
static void Say(const char *f,...) {
 char b[900];va_list a;int n;DWORD w;
 if(RtOut==INVALID_HANDLE_VALUE)return;
 va_start(a,f);n=_vsnprintf(b,sizeof b-2,f,a);va_end(a);
 if(n<0||n>(int)sizeof b-2)n=sizeof b-2;
 b[n++]='\n';WriteFile(RtOut,b,(DWORD)n,&w,NULL);
}

enum { VProfileCount=0,VProfile=1,VFormat=2,VConfigCount=3,VConfig=4,VBufTypeCount=5,VBufInfo=6,VDecSize=7,VCreateDec=8,VDestroyDec=9,VExt=10,VBegin=11,VEnd=12,
 VSubmit=13,VViewSize=48,VCreateView=49,VDestroyView=50,VGetHandle=77,VSubmit2=83,VQuery=84,VDownEnable=86,VDownUpdate=87,
 VBlt=47,VCreateIn=52,VDestroyIn=53,
 DUpdateUP=39,DStageMap=24,DStageUnmap=25,DRelocate=55,DCreateRes=58,DDestroyRes=60,DDestroyDev=99,
 DPs=2,DVs=26,DGs=28,DHs=106,DDs=110,DCs=133,DCopyRegion=38,DCopy=50,DConvert=101,DConvertRegion=102,DFlush=48,DQueryEnd=36,DCmdList=105,DCreateSrv=62,DDestroySrv=63,DDiscard=150,DClearView=154,DKeep=155 };
#define SAME(t,f,i) _Static_assert(__builtin_offsetof(t,f)==(i)*8,#t "." #f)
typedef D3DWDDM2_4DDI_VIDEODEVICEFUNCS VT;
SAME(VT,pfnGetVideoDecoderProfileCount,VProfileCount);SAME(VT,pfnGetVideoDecoderProfile,VProfile);SAME(VT,pfnCheckVideoDecoderFormat,VFormat);SAME(VT,pfnGetVideoDecoderConfigCount,VConfigCount);
SAME(VT,pfnGetVideoDecoderConfig,VConfig);SAME(VT,pfnGetVideoDecoderBufferTypeCount,VBufTypeCount);SAME(VT,pfnGetVideoDecoderBufferInfo,VBufInfo);SAME(VT,pfnCalcPrivateVideoDecoderSize,VDecSize);
SAME(VT,pfnCreateVideoDecoder,VCreateDec);SAME(VT,pfnDestroyVideoDecoder,VDestroyDec);SAME(VT,pfnVideoDecoderExtension,VExt);SAME(VT,pfnVideoDecoderBeginFrame,VBegin);
SAME(VT,pfnVideoDecoderEndFrame,VEnd);SAME(VT,pfnVideoDecoderSubmitBuffers,VSubmit);SAME(VT,pfnCalcPrivateVideoDecoderOutputViewSize,VViewSize);SAME(VT,pfnCreateVideoDecoderOutputView,VCreateView);
SAME(VT,pfnDestroyVideoDecoderOutputView,VDestroyView);SAME(VT,pfnVideoDecoderGetHandle,VGetHandle);SAME(VT,pfnVideoDecoderSubmitBuffers2,VSubmit2);SAME(VT,pfnQueryVideoCapabilities,VQuery);
SAME(VT,pfnVideoProcessorBlt,VBlt);SAME(VT,pfnCreateVideoProcessorInputView,VCreateIn);SAME(VT,pfnDestroyVideoProcessorInputView,VDestroyIn);SAME(VT,pfnVideoDecoderEnableDownsampling,VDownEnable);SAME(VT,pfnVideoDecoderUpdateDownsampling,VDownUpdate);
#define DSAME(t) SAME(t,pfnResourceUpdateSubresourceUP,DUpdateUP);SAME(t,pfnStagingResourceMap,DStageMap);SAME(t,pfnStagingResourceUnmap,DStageUnmap);SAME(t,pfnRelocateDeviceFuncs,DRelocate);\
 SAME(t,pfnCreateResource,DCreateRes);SAME(t,pfnDestroyResource,DDestroyRes);SAME(t,pfnDestroyDevice,DDestroyDev);SAME(t,pfnPsSetShaderResources,DPs);SAME(t,pfnVsSetShaderResources,DVs);\
 SAME(t,pfnGsSetShaderResources,DGs);SAME(t,pfnHsSetShaderResources,DHs);SAME(t,pfnDsSetShaderResources,DDs);SAME(t,pfnCsSetShaderResources,DCs);SAME(t,pfnResourceCopyRegion,DCopyRegion);\
 SAME(t,pfnResourceCopy,DCopy);SAME(t,pfnResourceConvert,DConvert);SAME(t,pfnResourceConvertRegion,DConvertRegion);SAME(t,pfnFlush,DFlush);SAME(t,pfnQueryEnd,DQueryEnd);\
 SAME(t,pfnCommandListExecute,DCmdList);SAME(t,pfnCreateShaderResourceView,DCreateSrv);SAME(t,pfnDestroyShaderResourceView,DDestroySrv);SAME(t,pfnDiscard,DDiscard);SAME(t,pfnClearView,DClearView)
DSAME(D3D11_1DDI_DEVICEFUNCS);DSAME(D3DWDDM2_0DDI_DEVICEFUNCS);DSAME(D3DWDDM2_6DDI_DEVICEFUNCS);

static const GUID H264={0x1b81be68,0xa0c7,0x11d3,{0xb9,0x84,0x00,0xc0,0x4f,0x2e,0x73,0xc5}},Vp9={0x463707f8,0xa1d0,0x4585,{0x87,0x6d,0x83,0xaa,0x6d,0x60,0xb8,0x9e}},NoEncrypt={0x1b81bed0,0xa0c7,0x11d3,{0xb9,0x84,0x00,0xc0,0x4f,0x2e,0x73,0xc5}},
 Hevc={0x5b11d51b,0x2f4c,0x4452,{0xbc,0xc3,0x09,0xf2,0xa1,0x16,0x0c,0xc0}};
enum { CNone,CH264,CVp9,CHevc };static const char *const Name[]={"none","h264","vp9","hevc"};         /* also the order of the profile list */
enum { WNow,WFull,WSample,WCopy,WBlt,WFlush,WQuery,WPresent,WList,WCount };                          /* reason for collecting a picture */
typedef struct TEX { struct TEX *Next;void *Res;UINT W,H,Slices,Mips;BOOL Shared,Now; } TEX;           /* NV12 decoder textures, from CreateResource. Now = cannot be collected later */
typedef struct VIEW { struct VIEW *Next;D3D10DDI_HRESOURCE Res;UINT Sub,W,H;BOOL Shared,Now; } VIEW;   /* lives in the runtime's private storage */
typedef struct READ { struct READ *Next;void *View,*Res; } READ;                                       /* shader and video processor views of those textures */
typedef struct LATE { struct LATE *Next;void *Tex;UINT Sub,Pitch;SIZE_T Size;BYTE *Pix;BOOL Shared; } LATE;   /* pictures whose decoder is gone */
typedef struct DEC { struct DEC *Next;HANDLE Dev;UINT Codec,W,H,MaxFrame,StartUs,BufBytes;BOOL Open;volatile LONG Failed,Busy;BYTE *Raw;UINT RawCap,Bytes;D3D10DDI_HRESOURCE Res;UINT Sub,TexW,TexH;BOOL Target,Shared,Now;
 DXVA_Slice_H264_Short *Slices;UINT SliceCount;H264_STATE Head;DXVA_PicParams_H264 Pp;DXVA_Qmatrix_H264 Qm;HEVC_STATE Head5;DXVA_PicParams_HEVC Pp5;DXVA_Qmatrix_HEVC Qm5;BOOL HavePp,HaveQm,Fresh,PrevRef;                /* PrevRef: after the last picture the program still had references */
 QUEUE Q;UINT Frames,Hidden,Reopens,Done,Damaged,Missing,InARow,WaitN[WCount];LONG64 SumUs,MaxUs,UpSumUs,UpMaxUs,WaitUs[WCount]; } DEC;
typedef struct DEV { struct DEV *Next;void *Drv;PFND3D10DDI_RETRIEVESUBOBJECT Sub;void **Table;void *Dev[DKeep];void *Vid[sizeof(VT)/8];void *Dx[24];BOOL Offer;TEX *Tex;VIEW *Views;READ *Reads;LATE *Lates;DEC *Decs;
 void *Bound[6][128];UINT Flushes;BOOL Broken;SRWLOCK Lock; } DEV;
static SRWLOCK DevLock=SRWLOCK_INIT;static DEV *Devs;static PFND3D10DDI_OPENADAPTER RealOpen;static D3D10_2DDI_ADAPTERFUNCS RealAdapter;static BOOL WantAsync;static LONG64 Freq;
static DEV *Find(void *drv){DEV *d;AcquireSRWLockShared(&DevLock);d=Devs;while(d&&d->Drv!=drv)d=d->Next;ReleaseSRWLockShared(&DevLock);return d;}
#define V(d,i,T) ((T)(d)->Vid[i])
#define R(d,i,T) ((T)(d)->Dev[i])
static void *Alloc(SIZE_T n){return HeapAlloc(GetProcessHeap(),HEAP_ZERO_MEMORY,n);}
static void Free(void *p){if(p)HeapFree(GetProcessHeap(),0,p);}
static LONG64 Now(void){LARGE_INTEGER a;QueryPerformanceCounter(&a);return a.QuadPart;}
#define US(t) ((t)*1000000/Freq)

/* --- op8venus.sys --- */
static HANDLE VenusHandle(void){return CreateFileW(L"\\\\.\\Op8Venus",GENERIC_READ|GENERIC_WRITE,0,NULL,OPEN_EXISTING,0,NULL);}
static BOOL VenusThere(void){HANDLE h=VenusHandle();if(h==INVALID_HANDLE_VALUE)return FALSE;CloseHandle(h);return TRUE;}
static void VenusClose(DEC *c){DWORD n;if(c->Dev){if(c->Open&&!DeviceIoControl(c->Dev,IOCTL_OP8V_CLOSE,NULL,0,NULL,0,&n,NULL))Say("venus close error %lu",GetLastError());CloseHandle(c->Dev);}c->Dev=NULL;c->Open=FALSE;}
static HRESULT VenusOpen(DEC *c,UINT w,UINT h){OP8V_OPEN q={OP8V_VERSION,c->Codec==CH264?OP8V_CODEC_H264:c->Codec==CHevc?OP8V_CODEC_HEVC:OP8V_CODEC_VP9,w,h,{0}};OP8V_OPENED a;DWORD n=0,e;HANDLE d=VenusHandle();
 if(d==INVALID_HANDLE_VALUE){Say("venus device error %lu",GetLastError());return E_FAIL;}
 if(!DeviceIoControl(d,IOCTL_OP8V_OPEN,&q,sizeof q,&a,sizeof a,&n,NULL)||n!=sizeof a){e=GetLastError();CloseHandle(d);Say("venus open %ux%u error %lu",w,h,e);return E_FAIL;}
 c->Dev=d;c->W=w;c->H=h;c->MaxFrame=a.MaxFrameBytes;c->StartUs=a.StartUs;c->Open=TRUE;return S_OK;}
static DWORD VenusDecode(DEC *c,PIC *p,UINT size){DWORD n=0;
 if(!DeviceIoControl(c->Dev,IOCTL_OP8V_DECODE,p->Req,sizeof(OP8V_DECODE)+((const OP8V_DECODE*)p->Req)->FrameBytes,p->Pix,size,&n,NULL))return GetLastError();return n==size?0:ERROR_INVALID_DATA;}

/* --- collecting pictures --- */
static void Write(DEV *d,D3D10DDI_HDEVICE h,void *tex,UINT sub,const BYTE *pix,UINT pitch,SIZE_T size){D3D10DDI_HRESOURCE r={tex};
 R(d,DUpdateUP,PFND3D11_1DDI_RESOURCEUPDATESUBRESOURCEUP)(h,r,sub,NULL,pix,pitch,(UINT)size,0);}
static void Collect(DEV *d,D3D10DDI_HDEVICE h,DEC *c,PIC *p,UINT why){uint32_t sub;LONG64 t0=Now(),t1,t2;void *tex=q_wait(&c->Q,p,&sub);
 t1=Now();if(tex)Write(d,h,tex,sub,p->Pix,p->Pitch,(SIZE_T)p->Pitch*p->TexH*3/2);t2=Now();q_free(&c->Q,p);
 ++c->WaitN[why];c->WaitUs[why]+=US(t1-t0);t2=US(t2-t1);c->UpSumUs+=t2;if(t2>c->UpMaxUs)c->UpMaxUs=t2;}
/* something is about to use tex (NULL: something that others synchronise with) */
static void Use(DEV *d,D3D10DDI_HDEVICE h,void *tex,UINT why){struct{DEC *c;PIC *p;}w[8];UINT i,n;LATE *l,**q;
 if(!d->Decs&&!d->Lates)return;
 while(d->Lates){AcquireSRWLockExclusive(&d->Lock);q=&d->Lates;while(*q&&!(tex==Q_ANY||(tex?(*q)->Tex==tex:(*q)->Shared)))q=&(*q)->Next;l=*q;if(l)*q=l->Next;ReleaseSRWLockExclusive(&d->Lock);      /* older than anything below */
  if(!l)break;Write(d,h,l->Tex,l->Sub,l->Pix,l->Pitch,l->Size);VirtualFree(l->Pix,0,MEM_RELEASE);Free(l);}
 do{DEC *c;n=0;AcquireSRWLockShared(&d->Lock);
  for(c=d->Decs;c;c=c->Next)for(i=0;i<PICS&&n<ARRAYSIZE(w);++i)if(q_wanted(&c->Q,&c->Q.Pic[i],tex)){InterlockedIncrement(&c->Busy);w[n].c=c;w[n++].p=&c->Q.Pic[i];}
  ReleaseSRWLockShared(&d->Lock);
  for(i=0;i<n;++i){Collect(d,h,w[i].c,w[i].p,why);InterlockedDecrement(&w[i].c->Busy);}}while(n==ARRAYSIZE(w));}
static void DropLate(DEV *d,void *tex,UINT sub){LATE **l,*x;if(!d->Lates)return;AcquireSRWLockExclusive(&d->Lock);l=&d->Lates;      /* sub ~0: all of the texture */
 while((x=*l)!=NULL)if(x->Tex==tex&&(sub==~0u||x->Sub==sub)){*l=x->Next;VirtualFree(x->Pix,0,MEM_RELEASE);Free(x);}else l=&x->Next;ReleaseSRWLockExclusive(&d->Lock);}
static BOOL Pending(DEV *d){BOOL r;DEC *c;UINT i;if(!d->Decs&&!d->Lates)return FALSE;AcquireSRWLockShared(&d->Lock);r=d->Lates!=NULL;for(c=d->Decs;c;c=c->Next)for(i=0;i<PICS;++i)r|=q_wanted(&c->Q,&c->Q.Pic[i],NULL);ReleaseSRWLockShared(&d->Lock);return r;}
/* the texture a shader or video processor view reads, NULL if it is none of ours */
static void *Reads(DEV *d,void *view){READ *r;void *t;if(!view||!d->Reads)return NULL;AcquireSRWLockShared(&d->Lock);r=d->Reads;while(r&&r->View!=view)r=r->Next;t=r?r->Res:NULL;ReleaseSRWLockShared(&d->Lock);return t;}
static void NewRead(DEV *d,void *view,void *res){TEX *t;READ *r;if(!d->Tex)return;AcquireSRWLockExclusive(&d->Lock);t=d->Tex;while(t&&t->Res!=res)t=t->Next;
 if(t){r=Alloc(sizeof *r);if(r){r->View=view;r->Res=res;r->Next=d->Reads;d->Reads=r;}else t->Now=TRUE;}ReleaseSRWLockExclusive(&d->Lock);}
static void OldRead(DEV *d,void *view){READ **q,*r;if(!d->Reads)return;AcquireSRWLockExclusive(&d->Lock);q=&d->Reads;while(*q&&(*q)->View!=view)q=&(*q)->Next;r=*q;if(r)*q=r->Next;ReleaseSRWLockExclusive(&d->Lock);Free(r);}
static BOOL IsBound(DEV *d,void *tex){UINT s,i;for(s=0;s<6;++s)for(i=0;i<128;++i)if(d->Bound[s][i]&&Reads(d,d->Bound[s][i])==tex)return TRUE;return FALSE;}

/* --- our decoder --- */
static DEC *Ours(DEV *d,D3D11_1DDI_HDECODE x){DEC *c;AcquireSRWLockShared(&d->Lock);c=d->Decs;while(c&&c!=x.pDrvPrivate)c=c->Next;ReleaseSRWLockShared(&d->Lock);return c;}
static UINT Which(const GUID *g){return IsEqualGUID(g,&H264)?CH264:IsEqualGUID(g,&Vp9)?CVp9:IsEqualGUID(g,&Hevc)?CHevc:CNone;}
static BOOL DescOk(const D3D11_1DDI_VIDEO_DECODER_DESC *p){return p->OutputFormat==DXGI_FORMAT_NV12&&p->SampleWidth>=128&&p->SampleWidth<=4096&&p->SampleHeight>=128&&p->SampleHeight<=2304&&!((p->SampleWidth|p->SampleHeight)&1)&&Which(&p->Guid);}
static VOID APIENTRY HProfileCount(D3D10DDI_HDEVICE h,UINT *n){(void)h;*n=3;}
static VOID APIENTRY HProfile(D3D10DDI_HDEVICE h,UINT i,GUID *g){static const GUID none;(void)h;*g=i==0?H264:i==1?Vp9:i==2?Hevc:none;}
static VOID APIENTRY HFormat(D3D10DDI_HDEVICE h,CONST GUID *g,DXGI_FORMAT f,BOOL *ok){(void)h;*ok=Which(g)&&f==DXGI_FORMAT_NV12;}
static VOID APIENTRY HConfigCount(D3D10DDI_HDEVICE h,CONST D3D11_1DDI_VIDEO_DECODER_DESC *p,UINT *n){(void)h;*n=DescOk(p)?1:0;}
static UINT RawMode(UINT codec){return codec==CH264?2:1;}                                            /* H.264: 2 = short slices; VP9 has only 1; HEVC: 1 = short slices */
static VOID APIENTRY HConfig(D3D10DDI_HDEVICE h,CONST D3D11_1DDI_VIDEO_DECODER_DESC *p,UINT i,D3D11_1DDI_VIDEO_DECODER_CONFIG *c){(void)h;(void)i;
 memset(c,0,sizeof *c);c->guidConfigBitstreamEncryption=c->guidConfigMBcontrolEncryption=c->guidConfigResidDiffEncryption=NoEncrypt;
 c->ConfigBitstreamRaw=RawMode(Which(&p->Guid));c->ConfigMinRenderTargetBuffCount=10;c->ConfigDecoderSpecific=0x4000;}   /* whole frames, short slices; 0x4000 = separate textures, as the real driver says */
static UINT StreamBytes(const D3D11_1DDI_VIDEO_DECODER_DESC *p){return max(p->SampleWidth*p->SampleHeight*3/2,0x10000u);}
#define SLICES 8192
static const struct{D3D11_1DDI_VIDEO_DECODER_BUFFER_TYPE Type;UINT Size[4];}Bufs[]={   /* the program writes these; sizes by codec, 0 in the last = from the picture size */
 {D3D11_1DDI_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS,{0,sizeof(DXVA_PicParams_H264),sizeof(DXVA_PicParams_VP9),sizeof(DXVA_PicParams_HEVC)}},{D3D11_1DDI_VIDEO_DECODER_BUFFER_SLICE_CONTROL,{0,SLICES*sizeof(DXVA_Slice_H264_Short),64*sizeof(DXVA_Slice_VPx_Short),SLICES*sizeof(DXVA_Slice_HEVC_Short)}},
 {D3D11_1DDI_VIDEO_DECODER_BUFFER_BITSTREAM,{0,0,0,0}},{D3D11_1DDI_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX,{0,sizeof(DXVA_Qmatrix_H264),0,sizeof(DXVA_Qmatrix_HEVC)}}};
static VOID APIENTRY HBufTypeCount(D3D10DDI_HDEVICE h,CONST D3D11_1DDI_VIDEO_DECODER_DESC *p,UINT *n){(void)h;UINT k=Which(&p->Guid);*n=k==CVp9?3:k?4:0;}
static VOID APIENTRY HBufInfo(D3D10DDI_HDEVICE h,CONST D3D11_1DDI_VIDEO_DECODER_DESC *p,UINT i,D3D11_1DDI_VIDEO_DECODER_BUFFER_INFO *b){UINT k=Which(&p->Guid);(void)h;
 memset(b,0,sizeof *b);if(!k||i>=ARRAYSIZE(Bufs))return;b->Type=Bufs[i].Type;b->Usage=D3D10_DDI_USAGE_STAGING;b->Size=Bufs[i].Size[k]?Bufs[i].Size[k]:StreamBytes(p);}
static SIZE_T APIENTRY HDecSize(D3D10DDI_HDEVICE h,CONST D3D11_1DDIARG_CREATEVIDEODECODER *p){(void)h;(void)p;return sizeof(DEC);}
static int Decode(void *a,PIC *p);
static BOOL Start(DEC *c,UINT w,UINT h){   /* a session for this size, and room for its largest frame */
 if(c->Open){q_idle(&c->Q);VenusClose(c);++c->Reopens;}
 if(FAILED(VenusOpen(c,w,h)))return FALSE;
 if(c->MaxFrame>c->RawCap){BYTE *r=Alloc(c->MaxFrame);if(!r)return FALSE;if(c->Bytes)memcpy(r,c->Raw,c->Bytes);Free(c->Raw);c->Raw=r;c->RawCap=c->MaxFrame;}
 c->Fresh=TRUE;Say("%s session %ux%u maxFrame %u startUs %u",Name[c->Codec],w,h,c->MaxFrame,c->StartUs);return TRUE;}
static void DecFree(DEC *c){UINT i;q_stop(&c->Q);VenusClose(c);Free(c->Raw);Free(c->Slices);for(i=0;i<PICS;++i){Free(c->Q.Pic[i].Req);if(c->Q.Pic[i].Pix)VirtualFree(c->Q.Pic[i].Pix,0,MEM_RELEASE);}}
static HRESULT APIENTRY HCreateDec(D3D10DDI_HDEVICE h,CONST D3D11_1DDIARG_CREATEVIDEODECODER *p,D3D11_1DDI_HDECODE x,D3D11_1DDI_HRTDECODE r){DEV *d=Find(h.pDrvPrivate);DEC *c=x.pDrvPrivate;UINT k=Which(&p->Desc.Guid),w=p->Desc.SampleWidth,v=p->Desc.SampleHeight;(void)r;
 if(!DescOk(&p->Desc)||p->Config.ConfigBitstreamRaw!=RawMode(k)||!IsEqualGUID(&p->Config.guidConfigBitstreamEncryption,&NoEncrypt))return E_INVALIDARG;
 if(k==CH264){w=(w+15)&~15u;v=(v+15)&~15u;}                                                            /* Venus gets the coded size: whole macroblocks */
 if(k==CHevc){w=(w+7)&~7u;v=(v+7)&~7u;}                                                                /* or smallest coding blocks; the first picture tells if they are larger */
 memset(c,0,sizeof *c);c->Codec=k;c->BufBytes=StreamBytes(&p->Desc);q_init(&c->Q,WantAsync,Decode,c);
 if(k!=CVp9&&!(c->Slices=Alloc(SLICES*sizeof *c->Slices))){DecFree(c);return E_OUTOFMEMORY;}
 if(!Start(c,w,v)){Say("%s decoder %ux%u refused",Name[k],w,v);DecFree(c);return E_FAIL;}
 Say("%s decoder %ux%u async %d",Name[k],p->Desc.SampleWidth,p->Desc.SampleHeight,c->Q.Threaded);
 AcquireSRWLockExclusive(&d->Lock);c->Next=d->Decs;d->Decs=c;ReleaseSRWLockExclusive(&d->Lock);return S_OK;}
static VOID APIENTRY HDestroyDec(D3D10DDI_HDEVICE h,D3D11_1DDI_HDECODE x){DEV *d=Find(h.pDrvPrivate);DEC *c=Ours(d,x),**q;UINT i,n=0;uint32_t sub;
 if(!c)return;
 AcquireSRWLockExclusive(&d->Lock);q=&d->Decs;while(*q!=c)q=&(*q)->Next;*q=c->Next;ReleaseSRWLockExclusive(&d->Lock);
 while(c->Busy)Sleep(0);q_idle(&c->Q);
 for(i=0;i<PICS;++i){PIC *p=&c->Q.Pic[i];void *t=p->State?q_wait(&c->Q,p,&sub):NULL;LATE *l=t?Alloc(sizeof *l):NULL;if(!l)continue;      /* the program may still show these */
  l->Tex=t;l->Sub=sub;l->Pitch=p->Pitch;l->Size=(SIZE_T)p->Pitch*p->TexH*3/2;l->Pix=p->Pix;l->Shared=p->Shared;p->Pix=NULL;p->PixCap=0;++n;AcquireSRWLockExclusive(&d->Lock);l->Next=d->Lates;d->Lates=l;ReleaseSRWLockExclusive(&d->Lock);}
 q_stop(&c->Q);
 Say("%s decoder done: frames %u hidden %u reopens %u failed %ld damaged %u missing %u late %u decodeUs mean %I64d max %I64d uploadUs mean %I64d max %I64d",Name[c->Codec],c->Frames,c->Hidden,c->Reopens,c->Failed,c->Damaged,c->Missing,n,c->Done?c->SumUs/c->Done:0,c->MaxUs,
  c->Frames?c->UpSumUs/c->Frames:0,c->UpMaxUs);
 Say("%s collected (times/waitUs): now %u/%I64d full %u/%I64d sample %u/%I64d copy %u/%I64d blt %u/%I64d flush %u/%I64d query %u/%I64d present %u/%I64d list %u/%I64d",Name[c->Codec],c->WaitN[0],c->WaitUs[0],c->WaitN[1],c->WaitUs[1],c->WaitN[2],c->WaitUs[2],
  c->WaitN[3],c->WaitUs[3],c->WaitN[4],c->WaitUs[4],c->WaitN[5],c->WaitUs[5],c->WaitN[6],c->WaitUs[6],c->WaitN[7],c->WaitUs[7],c->WaitN[8],c->WaitUs[8]);DecFree(c);}
/* only our profiles are offered, so the decoder entries never go to the real driver */
static HRESULT APIENTRY HExt(D3D10DDI_HDEVICE h,D3D11_1DDI_HDECODE x,CONST D3D11_1DDIARG_VIDEODECODEREXTENSION *p){(void)h;(void)x;(void)p;return E_INVALIDARG;}
static HRESULT APIENTRY HGetHandle(D3D10DDI_HDEVICE h,D3D11_1DDI_HDECODE x,HANDLE *p){(void)h;(void)x;(void)p;return E_NOTIMPL;}
static HRESULT APIENTRY HDown(D3D10DDI_HDEVICE h,D3D11_1DDI_HDECODE x,void *a,void *b,void *e,void *f){(void)h;(void)x;(void)a;(void)b;(void)e;(void)f;return E_INVALIDARG;}   /* downsampling: never offered */
static VOID APIENTRY HQuery(D3D10DDI_HDEVICE h,D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY t,UINT n,VOID *p){DEV *d=Find(h.pDrvPrivate);
 if(d->Offer&&p)switch((int)t){
  case D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_CAPS:{D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_CAPS *q=p;if(n<sizeof *q)break;
   D3D11_1DDI_VIDEO_DECODER_DESC desc={q->DecodeProfile,q->SampleWidth,q->SampleHeight,DXGI_FORMAT_NV12};
   q->Caps=q->pCryptoType||!DescOk(&desc)?D3DWDDM2_0DDI_VIDEO_DECODER_CAP_UNSUPPORTED:0;return;}
  case D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_DOWNSAMPLING:{D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLING *q=p;if(n<sizeof *q)break;q->Supported=q->RealTime=FALSE;return;}
  case D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_RECOMMEND_DECODER_DOWNSAMPLING:{D3DWDDM2_0DDI_VIDEO_CAPABILITY_RECOMMEND_DECODER_DOWNSAMPLING *q=p;if(n<sizeof *q)break;
   *q->pOutputDesc=*q->pInputDesc;q->OutputColorSpace=q->InputColorSpace;return;}
  case D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_DOWNSAMPLE_OUTPUT_FORMAT:{D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLE_OUTPUT_FORMAT *q=p;if(n<sizeof *q)break;q->Supported=FALSE;return;}
  case D3DWDDM2_4DDI_VIDEO_CAPABILITY_QUERY_DECODER_HISTOGRAM:{D3DWDDM2_4DDI_VIDEO_CAPABILITY_DECODER_HISTOGRAM *q=p;if(n<sizeof *q)break;q->Components=0;q->BinCount=q->CounterBitDepth=0;return;}
 }
 V(d,VQuery,PFND3DWDDM2_0DDI_QUERYVIDEOCAPABILITIES)(h,t,n,p);}

/* --- output views --- */
static SIZE_T APIENTRY HViewSize(D3D10DDI_HDEVICE h,CONST D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW *p){(void)h;(void)p;return sizeof(VIEW);}
static HRESULT APIENTRY HCreateView(D3D10DDI_HDEVICE h,CONST D3D11_1DDIARG_CREATEVIDEODECODEROUTPUTVIEW *p,D3D11_1DDI_HVIDEODECODEROUTPUTVIEW v,D3D11_1DDI_HRTVIDEODECODEROUTPUTVIEW r){
 DEV *d=Find(h.pDrvPrivate);VIEW *w=v.pDrvPrivate;TEX *t;HRESULT hr=E_INVALIDARG;(void)r;
 AcquireSRWLockExclusive(&d->Lock);t=d->Tex;while(t&&t->Res!=p->hDrvResource.pDrvPrivate)t=t->Next;
 if(t&&Which(&p->DecodeProfile)&&p->FirstArraySlice<t->Slices&&!p->MipSlice){w->Res=p->hDrvResource;w->Sub=p->FirstArraySlice*t->Mips;w->W=t->W;w->H=t->H;w->Shared=t->Shared;w->Now=t->Now;w->Next=d->Views;d->Views=w;hr=S_OK;}
 ReleaseSRWLockExclusive(&d->Lock);if(FAILED(hr))Say("view refused: texture %d mip %u slice %u",t!=NULL,p->MipSlice,p->FirstArraySlice);return hr;}
static VOID APIENTRY HDestroyView(D3D10DDI_HDEVICE h,D3D11_1DDI_HVIDEODECODEROUTPUTVIEW v){DEV *d=Find(h.pDrvPrivate);VIEW **q;
 AcquireSRWLockExclusive(&d->Lock);q=&d->Views;while(*q&&*q!=v.pDrvPrivate)q=&(*q)->Next;if(*q)*q=(*q)->Next;ReleaseSRWLockExclusive(&d->Lock);}
static HRESULT APIENTRY HCreateIn(D3D10DDI_HDEVICE h,CONST D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW *p,D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW v,D3D11_1DDI_HRTVIDEOPROCESSORINPUTVIEW r){DEV *d=Find(h.pDrvPrivate);
 HRESULT hr=V(d,VCreateIn,PFND3D11_1DDI_CREATEVIDEOPROCESSORINPUTVIEW)(h,p,v,r);if(SUCCEEDED(hr))NewRead(d,v.pDrvPrivate,p->hDrvResource.pDrvPrivate);return hr;}
static VOID APIENTRY HDestroyIn(D3D10DDI_HDEVICE h,D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW v){DEV *d=Find(h.pDrvPrivate);OldRead(d,v.pDrvPrivate);V(d,VDestroyIn,PFND3D11_1DDI_DESTROYVIDEOPROCESSORINPUTVIEW)(h,v);}
static void UseIn(DEV *d,D3D10DDI_HDEVICE h,CONST D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW *v,UINT n){void *t;for(;v&&n--;++v)if((t=Reads(d,v->pDrvPrivate))!=NULL)Use(d,h,t,WBlt);}
static HRESULT APIENTRY HBlt(D3D10DDI_HDEVICE h,D3D11_1DDI_HVIDEOPROCESSOR x,D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW o,UINT frame,UINT n,CONST D3D11_1DDI_VIDEO_PROCESSOR_STREAM *s){DEV *d=Find(h.pDrvPrivate);UINT i;
 if(d->Reads)for(i=0;i<n;++i){if(!s[i].Enable)continue;
  UseIn(d,h,&s[i].hInputSurface,1);UseIn(d,h,&s[i].hInputSurfaceRight,1);UseIn(d,h,s[i].pPastSurfaces,s[i].PastFrames);UseIn(d,h,s[i].pFutureSurfaces,s[i].FutureFrames);UseIn(d,h,s[i].pPastSurfacesRight,s[i].PastFrames);UseIn(d,h,s[i].pFutureSurfacesRight,s[i].FutureFrames);}
 return V(d,VBlt,PFND3D11_1DDI_VIDEOPROCESSORBLT)(h,x,o,frame,n,s);}

/* --- a frame --- */
static HRESULT APIENTRY HBegin(D3D10DDI_HDEVICE h,D3D11_1DDI_HDECODE x,CONST D3DWDDM2_4DDIARG_VIDEODECODERBEGINFRAME *p){DEV *d=Find(h.pDrvPrivate);DEC *c=Ours(d,x);VIEW *w;
 if(!c||c->Failed)return E_FAIL;
 AcquireSRWLockShared(&d->Lock);w=d->Views;while(w&&w!=p->hOutputView.pDrvPrivate)w=w->Next;if(w){c->Res=w->Res;c->Sub=w->Sub;c->TexW=w->W;c->TexH=w->H;c->Shared=w->Shared;c->Now=w->Now;}ReleaseSRWLockShared(&d->Lock);
 c->Target=w!=NULL;c->Bytes=c->SliceCount=0;c->HavePp=c->HaveQm=FALSE;return w&&!p->ContentKeySize?S_OK:E_INVALIDARG;}
/* Remap the decoder staging buffer through the real driver to read submitted data. */
static const BYTE *MapBuffer(DEV *d,D3D10DDI_HDEVICE h,D3D10DDI_HRESOURCE r){D3D10DDI_MAPPED_SUBRESOURCE m={0};R(d,DStageMap,PFND3D10DDI_RESOURCEMAP)(h,r,0,D3D10_DDI_MAP_READ,0,&m);return m.pData;}
static void UnmapBuffer(DEV *d,D3D10DDI_HDEVICE h,D3D10DDI_HRESOURCE r){R(d,DStageUnmap,PFND3D10DDI_RESOURCEUNMAP)(h,r,0);}
typedef struct PART { D3D10DDI_HRESOURCE R;UINT O,N;BOOL Have; } PART;
static BOOL Fetch(DEV *d,D3D10DDI_HDEVICE h,const PART *a,void *to,UINT n,UINT cap){const BYTE *p;if(a->N<n||a->O>cap||n>cap-a->O)return FALSE;p=MapBuffer(d,h,a->R);if(!p)return FALSE;memcpy(to,p+a->O,n);UnmapBuffer(d,h,a->R);return TRUE;}
_Static_assert(sizeof(DXVA_Slice_VPx_Short)==10&&sizeof(DXVA_Slice_H264_Short)==10&&sizeof(DXVA_PicParams_H264)==1040&&sizeof(DXVA_Qmatrix_H264)==224,"dxva");   /* all slice records: offset, bytes, chopping */
_Static_assert(sizeof(DXVA_Slice_HEVC_Short)==10&&sizeof(DXVA_PicParams_HEVC)==232&&sizeof(DXVA_Qmatrix_HEVC)==1000,"dxva hevc");
static HRESULT Gather(DEV *d,D3D10DDI_HDEVICE h,DEC *c,const PART *a,const PART *b){DXVA_Slice_H264_Short few[64],*s=few;const UINT z=sizeof *s,k=a->N/z,most=c->Codec!=CVp9?SLICES:64;const BYTE *p;UINT i;HRESULT hr=S_OK;
 if(!k||a->N%z||k>most-c->SliceCount||b->O>c->BufBytes||b->N>c->BufBytes-b->O)return E_INVALIDARG;
 if(c->Codec!=CVp9)s=c->Slices+c->SliceCount;                     /* kept for the rebuilt access unit, with their place in Raw */
 if(!Fetch(d,h,a,s,a->N,most*z))return E_INVALIDARG;p=MapBuffer(d,h,b->R);if(!p)return E_FAIL;
 for(i=0;i<k&&SUCCEEDED(hr);++i){UINT at=s[i].BSNALunitDataLocation,n=s[i].SliceBytesInBuffer;
  if(at>b->N||n>b->N-at||n>c->RawCap-c->Bytes){Say("%s slice %u at %u bytes %u: buffer %u, frame so far %u, limit %u",Name[c->Codec],i,at,n,b->N,c->Bytes,c->RawCap);hr=E_INVALIDARG;}
  else{memcpy(c->Raw+c->Bytes,p+b->O+at,n);s[i].BSNALunitDataLocation=c->Bytes;c->Bytes+=n;}}
 UnmapBuffer(d,h,b->R);if(c->Codec!=CVp9)c->SliceCount+=k;return hr;}
static HRESULT Submit(DEV *d,D3D10DDI_HDEVICE h,DEC *c,const PART *a){HRESULT hr=S_OK;                 /* a: in the order of Bufs[] */
 if(c->Codec==CH264){if(a[0].Have&&!(c->HavePp=Fetch(d,h,&a[0],&c->Pp,sizeof c->Pp,sizeof c->Pp)))hr=E_INVALIDARG;if(a[3].Have&&!(c->HaveQm=Fetch(d,h,&a[3],&c->Qm,sizeof c->Qm,sizeof c->Qm)))hr=E_INVALIDARG;}
 if(c->Codec==CHevc){if(a[0].Have&&!(c->HavePp=Fetch(d,h,&a[0],&c->Pp5,sizeof c->Pp5,sizeof c->Pp5)))hr=E_INVALIDARG;if(a[3].Have&&!(c->HaveQm=Fetch(d,h,&a[3],&c->Qm5,sizeof c->Qm5,sizeof c->Qm5)))hr=E_INVALIDARG;}
 if(SUCCEEDED(hr)&&(a[1].Have||a[2].Have))hr=a[1].Have&&a[2].Have?Gather(d,h,c,&a[1],&a[2]):E_INVALIDARG;
 if(FAILED(hr)){Say("%s submit refused 0x%lx",Name[c->Codec],hr);c->Failed=TRUE;}return hr;}
#define SUBMIT(name,T) static HRESULT APIENTRY name(D3D10DDI_HDEVICE h,D3D11_1DDI_HDECODE x,UINT n,CONST T *b){DEV *d=Find(h.pDrvPrivate);DEC *c=Ours(d,x);PART a[4]={{{0}}};UINT i,k;\
 if(!c||c->Failed||!c->Target)return E_FAIL;\
 for(i=0;i<n;++i)for(k=0;k<ARRAYSIZE(Bufs);++k)if(b[i].BufferType==Bufs[k].Type){a[k].R=b[i].hResource;a[k].O=b[i].DataOffset;a[k].N=b[i].DataSize;a[k].Have=TRUE;}\
 return Submit(d,h,c,a);}
SUBMIT(HSubmit,D3D11_1DDI_VIDEO_DECODER_BUFFER_DESC)
SUBMIT(HSubmit2,D3DWDDM2_4DDI_VIDEO_DECODER_BUFFER_DESC)
/* Run inline or on the worker. Fit the decoded picture to the target texture. */
static int Decode(void *a,PIC *p){DEC *c=a;LONG64 t=Now();DWORD e;
 if(c->Failed)return 0;
 e=VenusDecode(c,p,p->Pitch*(p->H+p->H/2));t=US(Now()-t);
 /* After an open-GOP seek, missing references can damage or suppress pictures.
    Upload damaged pictures and tolerate up to 119 consecutive recoverable errors. */
 if(e==ERROR_CRC||e==ERROR_NO_DATA_DETECTED){++*(e==ERROR_CRC?&c->Damaged:&c->Missing);if(c->Damaged+c->Missing<=8)Say("%s picture %u is %s",Name[c->Codec],c->Done,e==ERROR_CRC?"damaged":"missing");
  if(++c->InARow>=120){Say("%s: %u bad pictures in a row",Name[c->Codec],c->InARow);c->Failed=TRUE;return 0;}if(e!=ERROR_CRC){++c->Done;return 0;}}
 else if(e){Say("%s decode error %lu, %u bytes, picture %u",Name[c->Codec],e,((const OP8V_DECODE*)p->Req)->FrameBytes,c->Done);c->Failed=TRUE;return 0;}
 else c->InARow=0;
 fit(p->Pix,p->Pitch,p->W,p->H,p->TexW,p->TexH);++c->Done;c->SumUs+=t;if(t>c->MaxUs)c->MaxUs=t;return 1;}
static BOOL Grow(BYTE **b,SIZE_T *cap,SIZE_T n,BOOL pages){if(n<=*cap)return TRUE;if(pages){if(*b)VirtualFree(*b,0,MEM_RELEASE);*b=VirtualAlloc(NULL,n,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);}else{Free(*b);*b=Alloc(n);}*cap=*b?n:0;return *b!=NULL;}
static BOOL Intact(DEV *d);
#define BAD(...) do{Say(__VA_ARGS__);return FALSE;}while(0)
static BOOL Frame(DEV *d,D3D10DDI_HDEVICE h,DEC *c){const char *N=Name[c->Codec];UINT slot=OP8V_NO_SLOT,n=c->Bytes,slack=0,pitch;PIC *p;OP8V_DECODE *q;BYTE *data;BOOL hidden=FALSE;void *tex=c->Res.pDrvPrivate;
 if(!n)BAD("%s frame %u: no data",N,c->Frames);
 /* what size, and does the session have to start again? */
 if(c->Codec==CVp9){VP9_HEAD f;if(!vp9_head(c->Raw,n,&f))BAD("vp9 frame %u: bad header, %u bytes",c->Frames,n);
  if(f.Key&&(f.Width!=c->W||f.Height!=c->H)&&((f.Width|f.Height)&1||!Start(c,f.Width,f.Height)))BAD("vp9 frame %u: no session for %ux%u",c->Frames,f.Width,f.Height);
  hidden=!f.Show;if(hidden&&(slot=vp9_slot(&f))==OP8V_NO_SLOT){Say("vp9 frame %u: hidden and kept nowhere, skipped",c->Frames);++c->Frames;return TRUE;}}   /* no refreshed reference slot to display */
 else if(c->Codec==CHevc){const DXVA_PicParams_HEVC *a=&c->Pp5;const UINT s=a->log2_min_luma_coding_block_size_minus3+3u,w=s<=6?(UINT)a->PicWidthInMinCbsY<<s:0,v=s<=6?(UINT)a->PicHeightInMinCbsY<<s:0;
  if(!c->HavePp||!c->SliceCount)BAD("hevc frame %u: parameters %d slices %u",c->Frames,c->HavePp,c->SliceCount);slack=63;
  /* no new session after a jump, unlike H.264: every picture names its references, so Venus drops the others by itself */
  if((w!=c->W||v!=c->H)&&!Start(c,w,v))BAD("hevc frame %u: no session for %ux%u",c->Frames,w,v);}
 else{const DXVA_PicParams_H264 *a=&c->Pp;const UINT w=(a->wFrameWidthInMbsMinus1+1u)*16,v=(a->wFrameHeightInMbsMinus1+1u)*16;BOOL idr;
  if(!c->HavePp||!c->SliceCount||c->Slices[0].SliceBytesInBuffer<5)BAD("h264 frame %u: parameters %d slices %u",c->Frames,c->HavePp,c->SliceCount);
  idr=(c->Raw[c->Slices[0].BSNALunitDataLocation+3]&31)==5;slack=15;
  /* a non-IDR picture that marks no reference after a reference picture (as after a seek in an open-GOP file): the program
     keeps no references any more, Venus would still, so start a new session */
  if((w!=c->W||v!=c->H||(!c->Fresh&&!idr&&c->PrevRef&&a->num_ref_frames&&!a->UsedForReferenceFlags))&&!Start(c,w,v))BAD("h264 frame %u: no session for %ux%u",c->Frames,w,v);}
 if(n>c->MaxFrame||c->TexW+slack<c->W||c->TexH+slack<c->H||(c->TexW|c->TexH)&1)BAD("%s frame %u: %u of %u bytes, texture %ux%u for %ux%u",N,c->Frames,n,c->MaxFrame,c->TexW,c->TexH,c->W,c->H);
 p=q_get(&c->Q);if(!p){Collect(d,h,c,q_oldest(&c->Q),WFull);p=q_get(&c->Q);}
 pitch=max(c->TexW,c->W);if(!Grow(&p->Req,&p->ReqCap,sizeof *q+c->MaxFrame,FALSE)||!Grow(&p->Pix,&p->PixCap,(SIZE_T)pitch*max(c->TexH,c->H)*3/2,TRUE))BAD("%s frame %u: no memory",N,c->Frames);
 q=(OP8V_DECODE*)p->Req;data=p->Req+sizeof *q;
 if(c->Codec==CVp9)memcpy(data,c->Raw,n);
 else if(c->Codec==CHevc){uint32_t out=0;int other=0,e=hevc_unit(&c->Head5,&c->Pp5,c->HaveQm?&c->Qm5:NULL,c->Raw,n,c->Slices,c->SliceCount,c->Fresh,data,c->MaxFrame,&out,&other);
  if(!e&&other)e=Start(c,c->W,c->H)?hevc_unit(&c->Head5,&c->Pp5,c->HaveQm?&c->Qm5:NULL,c->Raw,n,c->Slices,c->SliceCount,1,data,c->MaxFrame,&out,&other):H264_E_START;
  if(e)BAD("hevc frame %u: cannot be decoded, reason %d",c->Frames,e);n=out;}
 else{uint32_t out=0;int other=0,e=h264_unit(&c->Head,&c->Pp,c->HaveQm?&c->Qm:NULL,c->Raw,n,c->Slices,c->SliceCount,c->Fresh,data,c->MaxFrame,&out,&other);
  if(!e&&other)e=Start(c,c->W,c->H)?h264_unit(&c->Head,&c->Pp,c->HaveQm?&c->Qm:NULL,c->Raw,n,c->Slices,c->SliceCount,1,data,c->MaxFrame,&out,&other):H264_E_START;
  if(e)BAD("h264 frame %u: cannot be decoded, reason %d",c->Frames,e);n=out;c->PrevRef=c->Pp.RefPicFlag||c->Pp.UsedForReferenceFlags;}
 c->Fresh=FALSE;memset(q,0,sizeof *q);q->Version=OP8V_VERSION;q->FrameBytes=n;q->OutPitch=pitch;q->ShowSlot=slot;
 p->Pitch=pitch;p->W=c->W;p->H=c->H;p->TexW=c->TexW;p->TexH=c->TexH;p->Shared=c->Shared;
 DropLate(d,tex,c->Sub);q_push(&c->Q,p,tex,c->Sub);++c->Frames;c->Hidden+=hidden;
 if(!c->Q.Threaded||c->Now||!Intact(d)||IsBound(d,tex))Use(d,h,tex,WNow);
 return !c->Failed;}
static VOID APIENTRY HEnd(D3D10DDI_HDEVICE h,D3D11_1DDI_HDECODE x){DEV *d=Find(h.pDrvPrivate);DEC *c=Ours(d,x);if(!c)return;
 if(!c->Failed&&(!c->Target||!Frame(d,h,c)))c->Failed=TRUE;
 c->Target=FALSE;c->Bytes=c->SliceCount=0;}

/* --- device --- */
static void ForgetTexture(DEV *d,void *res){TEX **q,*t;DEC *c;DropLate(d,res,~0u);AcquireSRWLockExclusive(&d->Lock);q=&d->Tex;while(*q&&(*q)->Res!=res)q=&(*q)->Next;t=*q;if(t)*q=t->Next;
 if(t)for(c=d->Decs;c;c=c->Next)q_drop(&c->Q,res);
 ReleaseSRWLockExclusive(&d->Lock);Free(t);}
static LONG Told;
static VOID APIENTRY HCreateRes(D3D10DDI_HDEVICE h,CONST D3D11DDIARG_CREATERESOURCE *p,D3D10DDI_HRESOURCE x,D3D10DDI_HRTRESOURCE r){DEV *d=Find(h.pDrvPrivate);
 if(d->Offer&&(p->BindFlags&D3D11_DDI_BIND_DECODER)&&p->ResourceDimension==D3D10DDIRESOURCE_TEXTURE2D&&p->Format==DXGI_FORMAT_NV12){TEX *t=Alloc(sizeof *t);
  ForgetTexture(d,x.pDrvPrivate);if(t){t->Res=x.pDrvPrivate;t->W=p->pMipInfoList->TexelWidth;t->H=p->pMipInfoList->TexelHeight;t->Slices=p->ArraySize;t->Mips=p->MipLevels;t->Shared=p->MiscFlags!=0;
   t->Now=(p->BindFlags&~(UINT)(D3D11_DDI_BIND_DECODER|D3D10_DDI_BIND_SHADER_RESOURCE))||p->MapFlags||p->pPrimaryDesc;
   if(InterlockedIncrement(&Told)<=8)Say("texture %ux%u x%u bind 0x%x misc 0x%x map 0x%x: shared %d now %d",t->W,t->H,t->Slices,p->BindFlags,p->MiscFlags,p->MapFlags,t->Shared,t->Now);
   AcquireSRWLockExclusive(&d->Lock);t->Next=d->Tex;d->Tex=t;ReleaseSRWLockExclusive(&d->Lock);}}
 R(d,DCreateRes,PFND3D11DDI_CREATERESOURCE)(h,p,x,r);}
static VOID APIENTRY HDestroyRes(D3D10DDI_HDEVICE h,D3D10DDI_HRESOURCE x){DEV *d=Find(h.pDrvPrivate);if(d->Tex)ForgetTexture(d,x.pDrvPrivate);R(d,DDestroyRes,PFND3D10DDI_DESTROYRESOURCE)(h,x);}
static void HookDevice(DEV *d,void **t);
static void Views(DEV *d,D3D10DDI_HDEVICE h,UINT s,UINT o,UINT n,CONST D3D10DDI_HSHADERRESOURCEVIEW *v){UINT i;void *t;if(!d->Reads)return;
 for(i=0;i<n;++i){t=Reads(d,v[i].pDrvPrivate);if(o+i<128)d->Bound[s][o+i]=t?v[i].pDrvPrivate:NULL;if(t)Use(d,h,t,WSample);}}
#define SRV(name,s,idx) static VOID APIENTRY name(D3D10DDI_HDEVICE h,UINT o,UINT n,CONST D3D10DDI_HSHADERRESOURCEVIEW *v){DEV *d=Find(h.pDrvPrivate);Views(d,h,s,o,n,v);R(d,idx,PFND3D10DDI_SETSHADERRESOURCES)(h,o,n,v);}
SRV(HPs,0,DPs) SRV(HVs,1,DVs) SRV(HGs,2,DGs) SRV(HHs,3,DHs) SRV(HDs,4,DDs) SRV(HCs,5,DCs)
static void Touch(DEV *d,D3D10DDI_HDEVICE h,D3D10DDI_HRESOURCE r){if(r.pDrvPrivate)Use(d,h,r.pDrvPrivate,WCopy);}
#define COPY(name,idx) static VOID APIENTRY name(D3D10DDI_HDEVICE h,D3D10DDI_HRESOURCE a,D3D10DDI_HRESOURCE b){DEV *d=Find(h.pDrvPrivate);Touch(d,h,a);Touch(d,h,b);R(d,idx,PFND3D10DDI_RESOURCECOPY)(h,a,b);}
COPY(HCopy,DCopy) COPY(HConvert,DConvert)
#define REGION(name,idx) static VOID APIENTRY name(D3D10DDI_HDEVICE h,D3D10DDI_HRESOURCE a,UINT as,UINT x,UINT y,UINT z,D3D10DDI_HRESOURCE b,UINT bs,CONST D3D10_DDI_BOX *q,UINT f){DEV *d=Find(h.pDrvPrivate);\
 Touch(d,h,a);Touch(d,h,b);R(d,idx,PFND3D11_1DDI_RESOURCECOPYREGION)(h,a,as,x,y,z,b,bs,q,f);}
REGION(HCopyRegion,DCopyRegion) REGION(HConvertRegion,DConvertRegion)
static VOID APIENTRY HUpdate(D3D10DDI_HDEVICE h,D3D10DDI_HRESOURCE a,UINT s,CONST D3D10_DDI_BOX *q,CONST VOID *p,UINT r,UINT e,UINT f){DEV *d=Find(h.pDrvPrivate);Touch(d,h,a);R(d,DUpdateUP,PFND3D11_1DDI_RESOURCEUPDATESUBRESOURCEUP)(h,a,s,q,p,r,e,f);}
static BOOL APIENTRY HFlush(D3D10DDI_HDEVICE h,UINT type,UINT flags){DEV *d=Find(h.pDrvPrivate);if(Pending(d)){if(++d->Flushes<=24)Say("flush type 0x%x flags 0x%x with pictures pending",type,flags);Use(d,h,NULL,WFlush);}return R(d,DFlush,PFND3DWDDM2_0DDI_FLUSH)(h,type,flags);}
static VOID APIENTRY HQueryEnd(D3D10DDI_HDEVICE h,D3D10DDI_HQUERY q){DEV *d=Find(h.pDrvPrivate);Use(d,h,NULL,WQuery);R(d,DQueryEnd,PFND3D10DDI_QUERYEND)(h,q);}
static VOID APIENTRY HCmdList(D3D10DDI_HDEVICE h,D3D11DDI_HCOMMANDLIST x){DEV *d=Find(h.pDrvPrivate);Use(d,h,Q_ANY,WList);R(d,DCmdList,PFND3D11DDI_COMMANDLISTEXECUTE)(h,x);}   /* the recording context selects the resources */
static VOID APIENTRY HCreateSrv(D3D10DDI_HDEVICE h,CONST D3DWDDM2_0DDIARG_CREATESHADERRESOURCEVIEW *p,D3D10DDI_HSHADERRESOURCEVIEW v,D3D10DDI_HRTSHADERRESOURCEVIEW r){DEV *d=Find(h.pDrvPrivate);
 R(d,DCreateSrv,PFND3DWDDM2_0DDI_CREATESHADERRESOURCEVIEW)(h,p,v,r);NewRead(d,v.pDrvPrivate,p->hDrvResource.pDrvPrivate);}
static VOID APIENTRY HDestroySrv(D3D10DDI_HDEVICE h,D3D10DDI_HSHADERRESOURCEVIEW v){DEV *d=Find(h.pDrvPrivate);OldRead(d,v.pDrvPrivate);R(d,DDestroySrv,PFND3D10DDI_DESTROYSHADERRESOURCEVIEW)(h,v);}
/* our decoder output views mean nothing to the real driver */
static VOID APIENTRY HDiscard(D3D10DDI_HDEVICE h,D3D11DDI_HANDLETYPE t,VOID *v,CONST D3D10_DDI_RECT *q,UINT n){DEV *d=Find(h.pDrvPrivate);if(d->Offer&&t==D3D11_1DDI_HT_VIDEODECODEROUTPUTVIEW)return;R(d,DDiscard,PFND3D11_1DDI_DISCARD)(h,t,v,q,n);}
static VOID APIENTRY HClearView(D3D10DDI_HDEVICE h,D3D11DDI_HANDLETYPE t,VOID *v,CONST FLOAT c[4],CONST D3D10_DDI_RECT *q,UINT n){DEV *d=Find(h.pDrvPrivate);if(d->Offer&&t==D3D11_1DDI_HT_VIDEODECODEROUTPUTVIEW)return;R(d,DClearView,PFND3D11_1DDI_CLEARVIEW)(h,t,v,c,q,n);}
/* DXGI: every argument block starts with the device */
static const BYTE DxAt[]={0,6,7,8,14,16,20};
#define DX(i) static HRESULT __stdcall HDx##i(void *a){DEV *d=Find(*(void**)a);D3D10DDI_HDEVICE h={*(void**)a};Use(d,h,NULL,WPresent);return ((HRESULT (__stdcall*)(void*))d->Dx[i])(a);}
DX(0) DX(6) DX(7) DX(8) DX(14) DX(16) DX(20)
#define DXSAME(f,i) _Static_assert(__builtin_offsetof(DXGI1_6_1_DDI_BASE_FUNCTIONS,f)==(i)*8,#f)
DXSAME(pfnPresent,0);DXSAME(pfnBlt,6);DXSAME(pfnResolveSharedResource,7);DXSAME(pfnBlt1,8);DXSAME(pfnPresentMultiplaneOverlay,14);DXSAME(pfnPresent1,16);DXSAME(pfnPresentMultiplaneOverlay1,20);
static void HookDxgi(DEV *d,void **t){static void *const f[]={(void*)HDx0,(void*)HDx6,(void*)HDx7,(void*)HDx8,(void*)HDx14,(void*)HDx16,(void*)HDx20};UINT i;
 for(i=0;i<ARRAYSIZE(DxAt);++i)if(t[DxAt[i]]){d->Dx[DxAt[i]]=t[DxAt[i]];t[DxAt[i]]=f[i];}}
static VOID APIENTRY HRelocate(D3D10DDI_HDEVICE h,void *t);static VOID APIENTRY HDestroyDev(D3D10DDI_HDEVICE h);
static const struct{BYTE i;void *f;}Hooked[]={{DCreateRes,(void*)HCreateRes},{DDestroyRes,(void*)HDestroyRes},{DRelocate,(void*)HRelocate},{DDestroyDev,(void*)HDestroyDev},{DDiscard,(void*)HDiscard},{DClearView,(void*)HClearView},
 /* from here on only with Async */
 {DPs,(void*)HPs},{DVs,(void*)HVs},{DGs,(void*)HGs},{DHs,(void*)HHs},{DDs,(void*)HDs},{DCs,(void*)HCs},{DCopy,(void*)HCopy},{DConvert,(void*)HConvert},{DCopyRegion,(void*)HCopyRegion},{DConvertRegion,(void*)HConvertRegion},
 {DUpdateUP,(void*)HUpdate},{DFlush,(void*)HFlush},{DQueryEnd,(void*)HQueryEnd},{DCmdList,(void*)HCmdList},{DCreateSrv,(void*)HCreateSrv},{DDestroySrv,(void*)HDestroySrv}};
#define HOOKS (WantAsync?ARRAYSIZE(Hooked):6)
/* a driver may put other functions into the table while it runs; then we would miss a use: collect at once from now on */
static BOOL Intact(DEV *d){UINT i;if(!WantAsync)return TRUE;for(i=0;i<ARRAYSIZE(Hooked);++i)if(d->Dev[Hooked[i].i]&&d->Table[Hooked[i].i]!=Hooked[i].f){if(!d->Broken)Say("table entry %u changed by the driver: no late collecting",Hooked[i].i);d->Broken=TRUE;}return !d->Broken;}
static VOID APIENTRY HRelocate(D3D10DDI_HDEVICE h,void *t){DEV *d=Find(h.pDrvPrivate);void **n=(void**)t;UINT i;
 for(i=0;i<HOOKS;++i)n[Hooked[i].i]=d->Dev[Hooked[i].i];            /* the driver sees its own table, then the hooks go back in */
 ((VOID (APIENTRY*)(D3D10DDI_HDEVICE,void*))d->Dev[DRelocate])(h,t);HookDevice(d,n);}
static VOID APIENTRY HDestroyDev(D3D10DDI_HDEVICE h){DEV *d=Find(h.pDrvPrivate),**q;TEX *t;READ *r;LATE *l;PFND3D10DDI_DESTROYDEVICE f=R(d,DDestroyDev,PFND3D10DDI_DESTROYDEVICE);
 f(h);AcquireSRWLockExclusive(&DevLock);q=&Devs;while(*q!=d)q=&(*q)->Next;*q=d->Next;ReleaseSRWLockExclusive(&DevLock);
 while((t=d->Tex)!=NULL){d->Tex=t->Next;Free(t);}while((r=d->Reads)!=NULL){d->Reads=r->Next;Free(r);}while((l=d->Lates)!=NULL){d->Lates=l->Next;VirtualFree(l->Pix,0,MEM_RELEASE);Free(l);}Free(d);}
static void HookDevice(DEV *d,void **t){UINT i;d->Table=t;for(i=0;i<DKeep;++i)d->Dev[i]=t[i];for(i=0;i<HOOKS;++i)if(t[Hooked[i].i])t[Hooked[i].i]=Hooked[i].f;}
static HRESULT APIENTRY HSub(D3D10DDI_HDEVICE h,UINT32 id,SIZE_T inSize,void *in,SIZE_T outSize,void *out){DEV *d=Find(h.pDrvPrivate);HRESULT hr;void **t;UINT i,nh;
 static const struct{BYTE i;void *f;}H[]={{VProfileCount,(void*)HProfileCount},{VProfile,(void*)HProfile},{VFormat,(void*)HFormat},{VConfigCount,(void*)HConfigCount},{VConfig,(void*)HConfig},{VBufTypeCount,(void*)HBufTypeCount},
  {VBufInfo,(void*)HBufInfo},{VDecSize,(void*)HDecSize},{VCreateDec,(void*)HCreateDec},{VDestroyDec,(void*)HDestroyDec},{VExt,(void*)HExt},{VBegin,(void*)HBegin},{VEnd,(void*)HEnd},{VSubmit,(void*)HSubmit},{VSubmit2,(void*)HSubmit2},
  {VViewSize,(void*)HViewSize},{VCreateView,(void*)HCreateView},{VDestroyView,(void*)HDestroyView},{VGetHandle,(void*)HGetHandle},{VQuery,(void*)HQuery},{VDownEnable,(void*)HDown},{VDownUpdate,(void*)HDown},
  {VBlt,(void*)HBlt},{VCreateIn,(void*)HCreateIn},{VDestroyIn,(void*)HDestroyIn}};
 nh=ARRAYSIZE(H)-(WantAsync?0:3);                                           /* the last three: video processor reads */
 if(id==D3DWDDM2_4DDI_VIDEO_FUNCTIONS&&in&&inSize>=sizeof(D3DWDDM2_4DDI_VIDEO_INPUT)){t=(void**)((D3DWDDM2_4DDI_VIDEO_INPUT*)in)->pWDDM2_4VideoDeviceFuncs;
  if(d->Offer&&t[VProfileCount]==(void*)HProfileCount)for(i=0;i<nh;++i)t[H[i].i]=d->Vid[H[i].i];   /* a table we hooked before: the driver sees its own entries */
  hr=d->Sub(h,id,inSize,in,outSize,out);if(FAILED(hr))return hr;
  d->Offer=d->Offer||(t[VSubmit]&&t[VCreateDec]&&t[VProfileCount]);Say("video table: h264 vp9 hevc %s",d->Offer?"offered":"not offered");
  if(d->Offer){for(i=0;i<ARRAYSIZE(d->Vid);++i)d->Vid[i]=t[i];for(i=0;i<nh;++i)if(t[H[i].i])t[H[i].i]=H[i].f;}
  return hr;}
 return d->Sub(h,id,inSize,in,outSize,out);}
static HRESULT APIENTRY HCreateDevice(D3D10DDI_HADAPTER a,D3D10DDIARG_CREATEDEVICE *c){
 HRESULT hr;DEV *d=(c->Interface>>16)==D3D11_DDI_MAJOR_VERSION&&(c->Interface&0xFFFF)>=D3DWDDM2_4_DDI_MINOR_VERSION&&VenusThere()?Alloc(sizeof *d):NULL;
 hr=RealAdapter.pfnCreateDevice(a,c);Say("device interface 0x%x -> 0x%lx, vp9 %s",c->Interface,hr,d?"possible":"not possible: untouched");
 if(!d||FAILED(hr)||!c->ppfnRetrieveSubObject||!*c->ppfnRetrieveSubObject){Free(d);return hr;}       /* leave the device table alone without a subobject callback or decoder access */
 InitializeSRWLock(&d->Lock);d->Drv=c->hDrvDevice.pDrvPrivate;d->Sub=*c->ppfnRetrieveSubObject;*c->ppfnRetrieveSubObject=HSub;HookDevice(d,(void**)c->p11_1DeviceFuncs);
 if(WantAsync)HookDxgi(d,(void**)c->DXGIBaseDDI.pDXGIDDIBaseFunctions6_1);
 AcquireSRWLockExclusive(&DevLock);d->Next=Devs;Devs=d;ReleaseSRWLockExclusive(&DevLock);return hr;}
/* --- settings --- */
static HINSTANCE Me;
static BOOL Setting(const WCHAR *name,WCHAR *p,DWORD n){DWORD k=n*sizeof *p;return RegGetValueW(HKEY_LOCAL_MACHINE,L"SOFTWARE\\OP8\\Dxv",name,RRF_RT_REG_SZ,NULL,p,&k)==ERROR_SUCCESS&&p[0];}
static BOOL AsyncWanted(void){DWORD v=0,k=sizeof v;return RegGetValueW(HKEY_LOCAL_MACHINE,L"SOFTWARE\\OP8\\Dxv",L"Async",RRF_RT_REG_DWORD,NULL,&v,&k)==ERROR_SUCCESS&&v==1;}
static BOOL BesideUs(WCHAR *p,DWORD n){static const WCHAR f[]=L"qcdx11arm64xum8250.dll";DWORD k=GetModuleFileNameW(Me,p,n);if(!k||k>=n)return FALSE;
 while(k&&p[k-1]!=L'\\')--k;if(k+ARRAYSIZE(f)>n)return FALSE;memcpy(p+k,f,sizeof f);return TRUE;}
__declspec(dllexport) HRESULT APIENTRY OpenAdapter10_2(D3D10DDIARG_OPENADAPTER *o){
 static INIT_ONCE once=INIT_ONCE_STATIC_INIT;BOOL pending;HRESULT hr;
 if(InitOnceBeginInitialize(&once,0,&pending,NULL)&&pending){
  static WCHAR p[1024];LARGE_INTEGER f;HMODULE m=NULL;QueryPerformanceFrequency(&f);Freq=f.QuadPart;
  if(Setting(L"Log",p,1024))RtOut=CreateFileW(p,FILE_APPEND_DATA,FILE_SHARE_READ|FILE_SHARE_WRITE,NULL,OPEN_ALWAYS,0,NULL);
  WantAsync=AsyncWanted();
  if(Setting(L"RealDriver",p,1024)||BesideUs(p,1024))m=LoadLibraryExW(p,NULL,LOAD_WITH_ALTERED_SEARCH_PATH);
  Say("pid %lu real driver %p error %lu",GetCurrentProcessId(),m,m?0:GetLastError());if(m)RealOpen=(PFND3D10DDI_OPENADAPTER)GetProcAddress(m,"OpenAdapter10_2");
  InitOnceComplete(&once,0,NULL);
 }
 if(!RealOpen)return E_FAIL;
 hr=RealOpen(o);if(SUCCEEDED(hr)){if(o->pAdapterFuncs_2->pfnCreateDevice!=HCreateDevice)RealAdapter=*o->pAdapterFuncs_2;o->pAdapterFuncs_2->pfnCreateDevice=HCreateDevice;}
 return hr;}
BOOL WINAPI DllMain(HINSTANCE i,DWORD r,LPVOID x){(void)x;if(r==DLL_PROCESS_ATTACH){Me=i;DisableThreadLibraryCalls(i);}return TRUE;}
