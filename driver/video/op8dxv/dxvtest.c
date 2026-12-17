/* SPDX-License-Identifier: MIT */
/* dxvtest.exe: replaces the D3D11 user-mode driver with op8dxv.dll inside its own process only; other programs and the registry stay as they are.
   How: it patches the entry of NtGdiDdDDIQueryAdapterInfo in this process's win32u.dll, catches D3DKMTQueryAdapterInfo(KMTQAITYPE_UMDRIVERNAME,
   DX11), puts the original path into OP8DXV_REAL and answers with our path.
   Usage: dxvtest.exe <full path of op8dxv.dll, or -> <log file, or -> trace|upload|access|vp9 NAME...|h264 NAME...|fake NAME...|fake264 NAME...
   ("-" = no interception, for comparison). trace: lists the profiles, creates an H.264 VLD decoder and output view, gets and releases the three
   decoder buffers; no video data is sent. */
#include "rt.h"
#include <d3dkmthk.h>
#include <dxva.h>
#include "fake.h"
typedef NTSTATUS (APIENTRY *QAI)(CONST D3DKMT_QUERYADAPTERINFO *);
static QAI RealQai;static WCHAR Shim[600];static LONG Redirected;
#ifdef _M_ARM64EC
/* 2026-12-16: the same program as an emulated x64 process (dxvtest-x64.exe, ARM64EC), to test the x64 half of op8dxv.dll.
   Real() jumps straight to the copied svc: a checked call would take that page for x64 code. */
static NTSTATUS Real(CONST D3DKMT_QUERYADAPTERINFO *q){register ULONG_PTR x0 __asm__("x0")=(ULONG_PTR)q,x9 __asm__("x9")=(ULONG_PTR)RealQai;
 __asm__ volatile("blr %1":"+r"(x0),"+r"(x9)::"x1","x2","x3","x4","x5","x6","x7","x8","x10","x11","x12","x15","x16","x17","x30","cc","memory");return (NTSTATUS)x0;}
/* GetProcAddress gives an x64 process the x64 entry; the image's redirection table leads from it to the ARM64EC function all callers end in. */
static UINT32 *Code(BYTE *f){BYTE *b=(BYTE*)GetModuleHandleW(L"win32u.dll");const IMAGE_NT_HEADERS64 *nt=(const IMAGE_NT_HEADERS64*)(b+((IMAGE_DOS_HEADER*)b)->e_lfanew);
 const IMAGE_LOAD_CONFIG_DIRECTORY64 *l=(const void*)(b+nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG].VirtualAddress);const ULONG *m=(const ULONG*)l->CHPEMetadataPointer,*t;ULONG i;
 if(!m){Say("win32u has no CHPE metadata");return NULL;}t=(const ULONG*)(b+m[4]);                  /* RedirectionMetadata: pairs of source, destination */
 for(i=0;i<m[13];++i)if(b+t[2*i]==f)return (UINT32*)(b+t[2*i+1]);Say("x64 entry %p is not redirected (%lu entries)",f,m[13]);return NULL;}
/* #138: the page has to be marked as ARM64EC code, or the kernel hands the thread to the x64 emulator when the svc returns. */
static void *Near(void *a){static PVOID (WINAPI *va2)(HANDLE,PVOID,SIZE_T,ULONG,ULONG,MEM_EXTENDED_PARAMETER*,ULONG);MEM_EXTENDED_PARAMETER p={0};
 if(!va2)va2=(void*)GetProcAddress(GetModuleHandleW(L"kernelbase.dll"),"VirtualAlloc2");if(!va2)return NULL;
 p.Type=MemExtendedParameterAttributeFlags;p.ULong64=MEM_EXTENDED_PARAMETER_EC_CODE;a=va2(GetCurrentProcess(),a,0x1000,MEM_RESERVE|MEM_COMMIT,PAGE_EXECUTE_READWRITE,&p,1);if(!a){static LONG n;if(InterlockedIncrement(&n)<=2)Say("VirtualAlloc2 error %lu",GetLastError());}return a;}
#else
#define Near(a) VirtualAlloc(a,0x1000,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE)
#define Real(q) RealQai(q)
#define Code(f) ((UINT32*)(f))
#endif
static NTSTATUS APIENTRY MyQai(CONST D3DKMT_QUERYADAPTERINFO *q){
 static LONG calls;NTSTATUS s=Real(q);
 if(InterlockedIncrement(&calls)<=40)Say("qai type %d size %u -> 0x%lx",q->Type,q->PrivateDriverDataSize,s);
 if(s>=0&&q->Type==KMTQAITYPE_UMDRIVERNAME&&q->PrivateDriverDataSize>=sizeof(D3DKMT_UMDFILENAMEINFO)){
  D3DKMT_UMDFILENAMEINFO *i=q->pPrivateDriverData;
  Say("umd name version %d %S",i->Version,i->UmdFileName);
  if(i->Version==KMTUMDVERSION_DX11&&Shim[0]){SetEnvironmentVariableW(L"OP8DXV_REAL",i->UmdFileName);lstrcpynW(i->UmdFileName,Shim,MAX_PATH);InterlockedIncrement(&Redirected);}
 }
 return s;}
/* #118: patching the import tables caught nothing (d3d11/dxgi find the thunk another way), so the one entry every caller ends in is
   changed instead: the first instruction of win32u!NtGdiDdDDIQueryAdapterInfo (svc #n) becomes a branch to a stub near it, in this
   process only (copy on write). The original svc/ret pair is copied next to the stub and is what MyQai calls. */
static int Patch(void){
 BYTE *x=(BYTE*)GetProcAddress(LoadLibraryA("win32u.dll"),"NtGdiDdDDIQueryAdapterInfo");UINT32 *f=x?Code(x):NULL,*m=NULL,svc;ULONG_PTR a;LONG64 d;DWORD old;
 if(!f){Say("no NtGdiDdDDIQueryAdapterInfo");return 0;}
 Say("win32u entry %p: %08x %08x %08x %08x",f,f[0],f[1],f[2],f[3]);
#ifdef _M_ARM64EC
 {UINT k;for(k=0;k<32&&(f[k]&0xFFE0001F)!=0xD4000001;++k);                              /* #135: the ARM64EC entry has some code in front of the svc */
  Say("ec entry %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x",f[0],f[1],f[2],f[3],f[4],f[5],f[6],f[7],f[8],f[9]);
  if(k==32){Say("no svc in %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x",f[4],f[5],f[6],f[7],f[8],f[9],f[10],f[11],f[12],f[13],f[14],f[15]);return 0;}svc=f[k];Say("svc at +%u: %08x",k,svc);}
#else
 if((f[0]&0xFFE0001F)!=0xD4000001||f[1]!=0xD65F03C0){Say("not svc/ret");return 0;}svc=f[0];
#endif
 for(a=((ULONG_PTR)f&~0xFFFFull)+0x100000;!m&&a<(ULONG_PTR)f+0x7000000;a+=0x10000)m=Near((void*)a);
 if(!m){Say("no memory near win32u");return 0;}
 m[0]=svc;m[1]=0xD65F03C0;
#ifdef _M_ARM64EC
 if((f[1]&0x9F00001F)==0x90000010&&(f[2]&0xFFC003FF)==0x91000210){INT64 page;UINT k;UINT32 *c=m+16;            /* sub sp / adrp x16 / add x16 / str x16,[sp] / svc … ret */
  page=((INT64)((UINT64)(((UINT64)(f[1]>>5&0x7FFFF)<<2)|(f[1]>>29&3))<<43))>>43;c[0]=f[0];c[1]=0x58000000u|((32-(16+1))<<5)|16;c[2]=0xD503201F;c[3]=f[3];c[4]=f[4];c[5]=f[9];c[6]=0xD65F03C0;(void)k;      /* without its cookie check after the svc (#137: that part is position dependent) */
  *(UINT64*)&m[32]=(((UINT64)&f[1]&~0xFFFull)+((UINT64)page<<12))+(f[2]>>10&0xFFF);RealQai=(QAI)c;Say("entry copied, x16 = %llx",*(UINT64*)&m[32]);}
#endif
 m[4]=0x58000051;m[5]=0xD61F0220;*(void**)&m[6]=(void*)MyQai;      /* [4] ldr x17,[pc,#8]; br x17; address */
 if(!VirtualProtect(m,0x1000,PAGE_EXECUTE_READ,&old))return 0;FlushInstructionCache(GetCurrentProcess(),m,256);if(!RealQai)RealQai=(QAI)m;
 d=((BYTE*)&m[4]-(BYTE*)f)>>2;
 if(!VirtualProtect(f,4,PAGE_EXECUTE_READWRITE,&old)){Say("protect %lu",GetLastError());return 0;}
 InterlockedExchange((LONG*)f,(LONG)(0x14000000u|((UINT32)d&0x03FFFFFF)));VirtualProtect(f,4,old,&old);FlushInstructionCache(GetCurrentProcess(),f,4);return 1;}
static const GUID H264={0x1b81be68,0xa0c7,0x11d3,{0xb9,0x84,0x00,0xc0,0x4f,0x2e,0x73,0xc5}};
static const GUID NoEnc={0x1b81bed0,0xa0c7,0x11d3,{0xb9,0x84,0x00,0xc0,0x4f,0x2e,0x73,0xc5}};
static int Trace(void){
 ID3D11Device *dev=NULL;ID3D11DeviceContext *ctx=NULL;ID3D11VideoDevice *vd=NULL;ID3D11VideoContext *vc=NULL;D3D_FEATURE_LEVEL fl=0;UINT i,n,c=0;HRESULT hr;
 D3D11_VIDEO_DECODER_DESC dd={H264,1280,720,DXGI_FORMAT_NV12};D3D11_VIDEO_DECODER_CONFIG cfg,use;ID3D11VideoDecoder *dec=NULL;ID3D11Texture2D *tex=NULL;ID3D11VideoDecoderOutputView *view=NULL;BOOL have=FALSE;
 D3D11_TEXTURE2D_DESC td={1280,720,1,4,DXGI_FORMAT_NV12,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_DECODER|D3D11_BIND_SHADER_RESOURCE,0,0};
 D3D11_VIDEO_DECODER_OUTPUT_VIEW_DESC ov;static const D3D11_VIDEO_DECODER_BUFFER_TYPE bt[]={D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS,D3D11_VIDEO_DECODER_BUFFER_SLICE_CONTROL,D3D11_VIDEO_DECODER_BUFFER_BITSTREAM};
 hr=D3D11CreateDevice(NULL,D3D_DRIVER_TYPE_HARDWARE,NULL,D3D11_CREATE_DEVICE_VIDEO_SUPPORT,NULL,0,D3D11_SDK_VERSION,&dev,&fl,&ctx);Say("test D3D11CreateDevice 0x%lx fl 0x%x redirected %ld",hr,fl,Redirected);if(FAILED(hr))return 2;
 hr=ID3D11Device_QueryInterface(dev,&IID_ID3D11VideoDevice,(void**)&vd);if(SUCCEEDED(hr))hr=ID3D11DeviceContext_QueryInterface(ctx,&IID_ID3D11VideoContext,(void**)&vc);if(FAILED(hr)){Say("test video interfaces 0x%lx",hr);return 3;}
 n=ID3D11VideoDevice_GetVideoDecoderProfileCount(vd);for(i=0;i<n;++i){GUID g;if(SUCCEEDED(ID3D11VideoDevice_GetVideoDecoderProfile(vd,i,&g)))Say("test profile %u " GUIDF,i,GUIDA(g));}
 hr=ID3D11VideoDevice_GetVideoDecoderConfigCount(vd,&dd,&c);Say("test configs 0x%lx %u",hr,c);
 for(i=0;i<c;++i)if(SUCCEEDED(ID3D11VideoDevice_GetVideoDecoderConfig(vd,&dd,i,&cfg))){Say("test config %u raw %u specific 0x%x",i,cfg.ConfigBitstreamRaw,cfg.ConfigDecoderSpecific);if(!have&&cfg.ConfigBitstreamRaw==2&&IsEqualGUID(&cfg.guidConfigBitstreamEncryption,&NoEnc)){use=cfg;have=TRUE;}}
 if(!have)return 4;
 hr=ID3D11Device_CreateTexture2D(dev,&td,NULL,&tex);Say("test texture 0x%lx",hr);if(FAILED(hr))return 5;
 hr=ID3D11VideoDevice_CreateVideoDecoder(vd,&dd,&use,&dec);Say("test decoder 0x%lx",hr);if(FAILED(hr))return 6;
 ov.DecodeProfile=H264;ov.ViewDimension=D3D11_VDOV_DIMENSION_TEXTURE2D;ov.Texture2D.ArraySlice=1;
 hr=ID3D11VideoDevice_CreateVideoDecoderOutputView(vd,(ID3D11Resource*)tex,&ov,&view);Say("test view 0x%lx",hr);
 for(i=0;i<ARRAYSIZE(bt);++i){UINT z=0;void *p=NULL;hr=ID3D11VideoContext_GetDecoderBuffer(vc,dec,bt[i],&z,&p);Say("test buffer %d 0x%lx %p %u",bt[i],hr,p,z);
  if(SUCCEEDED(hr)){hr=ID3D11VideoContext_ReleaseDecoderBuffer(vc,dec,bt[i]);Say("test release %d 0x%lx",bt[i],hr);}}
 if(view)ID3D11VideoDecoderOutputView_Release(view);ID3D11VideoDecoder_Release(dec);ID3D11Texture2D_Release(tex);ID3D11VideoContext_Release(vc);ID3D11VideoDevice_Release(vd);
 ID3D11DeviceContext_Release(ctx);n=ID3D11Device_Release(dev);Say("test done, device references %u",n);return 0;}
/* write an NV12 picture into one slice of a decoder texture with UpdateSubresource, copy it out through a staging texture, compare */
static int Upload(UINT w,UINT h,UINT slices,UINT slice,UINT bind){
 ID3D11Device *dev=NULL;ID3D11DeviceContext *ctx=NULL;ID3D11Texture2D *tex=NULL,*st=NULL;HRESULT hr;UINT x,y,bad=0,size=w*h*3/2;BYTE *p=NULL;D3D11_MAPPED_SUBRESOURCE m;LARGE_INTEGER a,b,c,f;
 D3D11_TEXTURE2D_DESC td={w,h,1,slices,DXGI_FORMAT_NV12,{1,0},D3D11_USAGE_DEFAULT,bind,0,0},sd={w,h,1,1,DXGI_FORMAT_NV12,{1,0},D3D11_USAGE_STAGING,0,D3D11_CPU_ACCESS_READ,0};
 hr=D3D11CreateDevice(NULL,D3D_DRIVER_TYPE_HARDWARE,NULL,D3D11_CREATE_DEVICE_VIDEO_SUPPORT,NULL,0,D3D11_SDK_VERSION,&dev,NULL,&ctx);if(FAILED(hr)){Say("test upload device 0x%lx",hr);return 2;}
 hr=ID3D11Device_CreateTexture2D(dev,&td,NULL,&tex);if(SUCCEEDED(hr))hr=ID3D11Device_CreateTexture2D(dev,&sd,NULL,&st);
 if(FAILED(hr)){Say("test upload %ux%u x%u bind 0x%x texture 0x%lx",w,h,slices,bind,hr);return 3;}
 p=VirtualAlloc(NULL,size,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);if(!p)return 4;
 for(y=0;y<h*3/2;++y)for(x=0;x<w;++x)p[y*w+x]=(BYTE)(x*7+y*13+(x>>8)*31+(y>>8)*57+(y>=h?99:0));
 QueryPerformanceFrequency(&f);QueryPerformanceCounter(&a);
 ID3D11DeviceContext_UpdateSubresource(ctx,(ID3D11Resource*)tex,slice,NULL,p,w,size);QueryPerformanceCounter(&b);
 ID3D11DeviceContext_CopySubresourceRegion(ctx,(ID3D11Resource*)st,0,0,0,0,(ID3D11Resource*)tex,slice,NULL);
 hr=ID3D11DeviceContext_Map(ctx,(ID3D11Resource*)st,0,D3D11_MAP_READ,0,&m);QueryPerformanceCounter(&c);
 if(SUCCEEDED(hr)){for(y=0;y<h*3/2;++y)for(x=0;x<w;++x)if(((BYTE*)m.pData)[y*m.RowPitch+x]!=p[y*w+x]){if(!bad)Say("test upload first difference x %u y %u got %u want %u",x,y,((BYTE*)m.pData)[y*m.RowPitch+x],p[y*w+x]);++bad;}
  ID3D11DeviceContext_Unmap(ctx,(ID3D11Resource*)st,0);}
 Say("test upload %ux%u slice %u/%u bind 0x%x map 0x%lx pitch %u wrong %u updateUs %I64d copyMapUs %I64d removed 0x%lx",w,h,slice,slices,bind,hr,SUCCEEDED(hr)?m.RowPitch:0,bad,
  (b.QuadPart-a.QuadPart)*1000000/f.QuadPart,(c.QuadPart-b.QuadPart)*1000000/f.QuadPart,ID3D11Device_GetDeviceRemovedReason(dev));
 VirtualFree(p,0,MEM_RELEASE);ID3D11Texture2D_Release(st);ID3D11Texture2D_Release(tex);ID3D11DeviceContext_Release(ctx);ID3D11Device_Release(dev);return FAILED(hr)?5:bad?6:0;}
/* H.264: venus-NAME.dxq holds what a program puts into the decoder buffers, .ref the pictures in decoding order (ffmpeg), .req the
   access units op8dxv should build (only fake needs it). lag: the picture is read that many pictures later, as a player does.
   play C:\op8\test\venus-NAME.req ('OP8R', width, height, count; per request u32 bytes, u32 slot or 0xffffffff, the frame) through ID3D11VideoContext the way Chromium does: one whole frame per BeginFrame, short slice
   control, the bitstream padded to 128 bytes; every picture is copied out of its texture and hashed against NAME.ref (libvpx), hidden frames too.
   slices 1 = ten separate textures, more = one array. fake = the picture fake.h makes out of the request. pad = decoder and textures aligned to 64. */
static BYTE *Load(const WCHAR *name,const WCHAR *ext,DWORD *size){WCHAR p[200];HANDLE h;BYTE *b;DWORD n=0;lstrcpyW(p,L"C:\\op8\\test\\venus-");lstrcatW(p,name);lstrcatW(p,ext);
 h=CreateFileW(p,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,0,NULL);if(h==INVALID_HANDLE_VALUE){Say("no file %S",p);return NULL;}
 *size=GetFileSize(h,NULL);b=VirtualAlloc(NULL,*size+64,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);if(!b||!ReadFile(h,b,*size,&n,NULL)||n!=*size)b=NULL;CloseHandle(h);return b;}
static ULONG64 HashRow(ULONG64 h,const BYTE *r,UINT w){UINT i;for(i=0;i<w;i+=8){h^=*(const ULONG64 UNALIGNED*)(r+i);h=(h<<29|h>>35)*0x9E3779B97F4A7C15ull;}return h;}
static void Sort(LONG64 *a,UINT n){UINT i,j;for(i=1;i<n;++i){LONG64 v=a[i];for(j=i;j&&a[j-1]>v;--j)a[j]=a[j-1];a[j]=v;}}
enum{OArray=1,OPad=2,OShared=4,ORecreate=8,OSandbox=16,OLag=32,OWait=64};
/* the token Chromium's GPU process has after LowerToken (sandbox/win/src/restricted_token_utils.cc, USER_LIMITED, low integrity): every SID deny-only
   except Users, Everyone, Interactive and the logon SID; restricted to Users, Everyone, RESTRICTED and the logon SID; no privileges. On this thread only. */
static PSID Sid(WELL_KNOWN_SID_TYPE t,BYTE *b){DWORD n=SECURITY_MAX_SID_SIZE;return CreateWellKnownSid(t,NULL,b,&n)?b:NULL;}
static BOOL Sandbox(void){
 static BYTE g[16384],u[512],bu[SECURITY_MAX_SID_SIZE],wd[SECURITY_MAX_SID_SIZE],iu[SECURITY_MAX_SID_SIZE],rc[SECURITY_MAX_SID_SIZE],lo[SECURITY_MAX_SID_SIZE];static SID_AND_ATTRIBUTES deny[256],only[4];
 TOKEN_GROUPS *tg=(TOKEN_GROUPS*)g;TOKEN_MANDATORY_LABEL l={{Sid(WinLowLabelSid,lo),SE_GROUP_INTEGRITY}};HANDLE t,r,m;DWORD n,i,d=0,o=0;
 if(!OpenProcessToken(GetCurrentProcess(),TOKEN_ALL_ACCESS,&t)||!GetTokenInformation(t,TokenGroups,g,sizeof g,&n)||!GetTokenInformation(t,TokenUser,u,sizeof u,&n))return FALSE;
 only[o++].Sid=Sid(WinBuiltinUsersSid,bu);only[o++].Sid=Sid(WinWorldSid,wd);only[o++].Sid=Sid(WinRestrictedCodeSid,rc);Sid(WinInteractiveSid,iu);deny[d++].Sid=((TOKEN_USER*)u)->User.Sid;
 for(i=0;i<tg->GroupCount&&d<256;++i){SID_AND_ATTRIBUTES *x=&tg->Groups[i];if((x->Attributes&SE_GROUP_LOGON_ID)==SE_GROUP_LOGON_ID){if(o<4)only[o++].Sid=x->Sid;continue;}
  if(x->Attributes&SE_GROUP_INTEGRITY||EqualSid(x->Sid,bu)||EqualSid(x->Sid,wd)||EqualSid(x->Sid,iu))continue;deny[d++].Sid=x->Sid;}
 if(!CreateRestrictedToken(t,DISABLE_MAX_PRIVILEGE,d,deny,0,NULL,o,only,&r)||!SetTokenInformation(r,TokenIntegrityLevel,&l,sizeof l+GetLengthSid(lo))||
  !DuplicateTokenEx(r,TOKEN_ALL_ACCESS,NULL,SecurityImpersonation,TokenImpersonation,&m)||!SetThreadToken(NULL,m)){Say("sandbox token error %lu",GetLastError());return FALSE;}
 CloseHandle(t);CloseHandle(r);CloseHandle(m);return TRUE;}
static DWORD TryOpen(const WCHAR *p,DWORD access,DWORD how){HANDLE h=CreateFileW(p,access,FILE_SHARE_READ|FILE_SHARE_WRITE,NULL,how,FILE_FLAG_DELETE_ON_CLOSE*(how==CREATE_ALWAYS),NULL);if(h==INVALID_HANDLE_VALUE)return GetLastError();CloseHandle(h);return 0;}
/* access check without touching Venus: opening the device starts nothing, only its OPEN request does */
static int Access(void){ID3D11Device *dev=NULL;ID3D11DeviceContext *ctx=NULL;ID3D11VideoDevice *vd=NULL;UINT i,n=0;BOOL found=FALSE;DWORD a,b,c,e;HRESULT hr;
 hr=D3D11CreateDevice(NULL,D3D_DRIVER_TYPE_HARDWARE,NULL,D3D11_CREATE_DEVICE_VIDEO_SUPPORT,NULL,0,D3D11_SDK_VERSION,&dev,NULL,&ctx);if(FAILED(hr)){Say("access device 0x%lx",hr);return 3;}
 ID3D11Device_QueryInterface(dev,&IID_ID3D11VideoDevice,(void**)&vd);if(vd){n=ID3D11VideoDevice_GetVideoDecoderProfileCount(vd);for(i=0;i<n;++i){GUID g;if(SUCCEEDED(ID3D11VideoDevice_GetVideoDecoderProfile(vd,i,&g))&&IsEqualGUID(&g,&D3D11_DECODER_PROFILE_VP9_VLD_PROFILE0))found=TRUE;}ID3D11VideoDevice_Release(vd);}
 Say("access profiles %u vp9 %d op8dxv loaded %d",n,found,GetModuleHandleW(L"op8dxv.dll")!=NULL);ID3D11DeviceContext_Release(ctx);ID3D11Device_Release(dev);
 a=TryOpen(L"\\\\.\\Op8Venus",GENERIC_READ|GENERIC_WRITE,OPEN_EXISTING);c=TryOpen(L"C:\\op8\\test\\dxv-access.tmp",GENERIC_WRITE,CREATE_ALWAYS);if(!Sandbox())return 4;
 b=TryOpen(L"\\\\.\\Op8Venus",GENERIC_READ|GENERIC_WRITE,OPEN_EXISTING);e=TryOpen(L"C:\\op8\\test\\dxv-access.tmp",GENERIC_WRITE,CREATE_ALWAYS);SetThreadToken(NULL,NULL);
 Say("access device: admin %lu sandbox %lu | control, a file only an administrator may write: admin %lu sandbox %lu",a,b,c,e);return a==0&&b==0&&c==0&&e==ERROR_ACCESS_DENIED?0:5;}
static int Play(const WCHAR *name,UINT opt,BOOL fake,BOOL avc){const UINT slices=opt&OArray?10:1,lag=opt&OLag?4:0;const BOOL pad=(opt&OPad)!=0;const GUID *prof=avc?&H264:&D3D11_DECODER_PROFILE_VP9_VLD_PROFILE0;const char *cn=avc?"h264":"vp9";
 static ULONG64 wants[4096];UINT any=0;BYTE *x=NULL;DWORD xz=0;UINT xq=16,r;LONG64 wait=0;LARGE_INTEGER t0,t1;
 ID3D11Device *dev2=NULL;ID3D11DeviceContext *ctx2=NULL;ID3D11DeviceContext4 *c4=NULL,*c24=NULL;ID3D11Fence *fence=NULL,*fence2=NULL;ID3D11Texture2D *tex2[10]={0};   /* /s: the pictures are read on a second device */
 enum{Pool=10};static LONG64 us[4096];
 ID3D11Device *dev=NULL;ID3D11DeviceContext *ctx=NULL;ID3D11VideoDevice *vd=NULL;ID3D11VideoContext *vc=NULL;ID3D11VideoDecoder *dec=NULL;ID3D11Texture2D *tex[Pool]={0},*st=NULL;ID3D11VideoDecoderOutputView *view[Pool]={0};
 D3D11_VIDEO_DECODER_CONFIG cfg;HRESULT hr;UINT i,n,w,h,tw,th,count,q=16,c=0,done=0,exact=0,y;int bad=-1;BOOL found=FALSE,ok=FALSE;DWORD z=0,rz=0;BYTE *d=!avc||fake?Load(name,L".req",&z):NULL,*ref=Load(name,L".ref",&rz),*row=NULL;LARGE_INTEGER f,a,b;LONG64 sum=0;
 if(avc)x=Load(name,L".dxq",&xz);if(avc&&!d)d=x;if(!d||!ref||(avc&&!x))return 2;w=*(UINT*)(d+4);h=*(UINT*)(d+8);count=*(UINT*)(d+12);tw=pad?(w+63)&~63u:w;th=pad?(h+63)&~63u:h;if(count>4096||rz!=count*8)return 2;
 row=VirtualAlloc(NULL,w,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);QueryPerformanceFrequency(&f);
 hr=D3D11CreateDevice(NULL,D3D_DRIVER_TYPE_HARDWARE,NULL,D3D11_CREATE_DEVICE_VIDEO_SUPPORT,NULL,0,D3D11_SDK_VERSION,&dev,NULL,&ctx);if(FAILED(hr)){Say("%s device 0x%lx",cn,hr);return 3;}
 if(opt&OSandbox&&!Sandbox())return 3;
 ID3D11Device_QueryInterface(dev,&IID_ID3D11VideoDevice,(void**)&vd);ID3D11DeviceContext_QueryInterface(ctx,&IID_ID3D11VideoContext,(void**)&vc);if(!vd||!vc)return 3;
 n=ID3D11VideoDevice_GetVideoDecoderProfileCount(vd);for(i=0;i<n;++i){GUID g;if(SUCCEEDED(ID3D11VideoDevice_GetVideoDecoderProfile(vd,i,&g))&&IsEqualGUID(&g,prof))found=TRUE;}
 hr=ID3D11VideoDevice_CheckVideoDecoderFormat(vd,prof,DXGI_FORMAT_NV12,&ok);Say("%s profiles %u found %d nv12 0x%lx %d",cn,n,found,hr,ok);if(!found||!ok)return 4;
 {D3D11_VIDEO_DECODER_DESC dd={*prof,tw,th,DXGI_FORMAT_NV12};
  hr=ID3D11VideoDevice_GetVideoDecoderConfigCount(vd,&dd,&c);if(FAILED(hr)||c!=1||FAILED(ID3D11VideoDevice_GetVideoDecoderConfig(vd,&dd,0,&cfg))||cfg.ConfigBitstreamRaw!=(avc?2u:1u)){Say("%s config 0x%lx count %u",cn,hr,c);return 5;}
  hr=ID3D11VideoDevice_CreateVideoDecoder(vd,&dd,&cfg,&dec);Say("%s decoder %ux%u 0x%lx",cn,tw,th,hr);if(FAILED(hr))return 6;
  if(opt&ORecreate){ID3D11VideoDecoder_Release(dec);dec=NULL;hr=ID3D11VideoDevice_CreateVideoDecoder(vd,&dd,&cfg,&dec);Say("%s decoder again on the same device 0x%lx",cn,hr);if(FAILED(hr))return 6;}}
 for(i=0;i<Pool;++i){D3D11_TEXTURE2D_DESC td={tw,th,1,slices>1?Pool:1,DXGI_FORMAT_NV12,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_DECODER|D3D11_BIND_SHADER_RESOURCE,0,opt&OShared?D3D11_RESOURCE_MISC_SHARED_NTHANDLE|D3D11_RESOURCE_MISC_SHARED:0};D3D11_VIDEO_DECODER_OUTPUT_VIEW_DESC ov;
  if(slices==1||!i)hr=ID3D11Device_CreateTexture2D(dev,&td,NULL,&tex[i]);if(FAILED(hr)){Say("%s texture %u 0x%lx",cn,i,hr);return 7;}
  ov.DecodeProfile=*prof;ov.ViewDimension=D3D11_VDOV_DIMENSION_TEXTURE2D;ov.Texture2D.ArraySlice=slices>1?i:0;
  hr=ID3D11VideoDevice_CreateVideoDecoderOutputView(vd,(ID3D11Resource*)tex[slices>1?0:i],&ov,&view[i]);if(FAILED(hr)){Say("%s view %u 0x%lx",cn,i,hr);return 8;}}
 if(opt&OShared){ID3D11Device5 *d5=NULL,*d25=NULL;ID3D11Device1 *d21=NULL;HANDLE sh;
  hr=D3D11CreateDevice(NULL,D3D_DRIVER_TYPE_HARDWARE,NULL,0,NULL,0,D3D11_SDK_VERSION,&dev2,NULL,&ctx2);if(SUCCEEDED(hr))hr=ID3D11Device_QueryInterface(dev2,&IID_ID3D11Device1,(void**)&d21);
  if(SUCCEEDED(hr))hr=ID3D11Device_QueryInterface(dev,&IID_ID3D11Device5,(void**)&d5);if(SUCCEEDED(hr))hr=ID3D11Device_QueryInterface(dev2,&IID_ID3D11Device5,(void**)&d25);
  if(SUCCEEDED(hr))hr=ID3D11DeviceContext_QueryInterface(ctx,&IID_ID3D11DeviceContext4,(void**)&c4);if(SUCCEEDED(hr))hr=ID3D11DeviceContext_QueryInterface(ctx2,&IID_ID3D11DeviceContext4,(void**)&c24);
  if(SUCCEEDED(hr))hr=ID3D11Device5_CreateFence(d5,0,D3D11_FENCE_FLAG_SHARED,&IID_ID3D11Fence,(void**)&fence);if(SUCCEEDED(hr))hr=ID3D11Fence_CreateSharedHandle(fence,NULL,GENERIC_ALL,NULL,&sh);
  if(SUCCEEDED(hr)){hr=ID3D11Device5_OpenSharedFence(d25,sh,&IID_ID3D11Fence,(void**)&fence2);CloseHandle(sh);}
  for(i=0;i<(slices>1?1:Pool)&&SUCCEEDED(hr);++i){IDXGIResource1 *x=NULL;hr=ID3D11Texture2D_QueryInterface(tex[i],&IID_IDXGIResource1,(void**)&x);
   if(SUCCEEDED(hr)){hr=IDXGIResource1_CreateSharedHandle(x,NULL,DXGI_SHARED_RESOURCE_READ,NULL,&sh);IDXGIResource1_Release(x);if(SUCCEEDED(hr)){hr=ID3D11Device1_OpenSharedResource1(d21,sh,&IID_ID3D11Texture2D,(void**)&tex2[i]);CloseHandle(sh);}}}
  if(d5)ID3D11Device5_Release(d5);if(d25)ID3D11Device5_Release(d25);if(d21)ID3D11Device1_Release(d21);Say("%s shared with a second device 0x%lx",cn,hr);if(FAILED(hr))return 9;}
 {D3D11_TEXTURE2D_DESC sd={tw,th,1,1,DXGI_FORMAT_NV12,{1,0},D3D11_USAGE_STAGING,0,D3D11_CPU_ACCESS_READ,0};hr=ID3D11Device_CreateTexture2D(dev2?dev2:dev,&sd,NULL,&st);if(FAILED(hr)){Say("%s staging 0x%lx",cn,hr);return 9;}}
 QueryPerformanceCounter(&t0);
 for(i=0;i<count+lag;++i){UINT k=i%Pool,size,parts=0,ns=1,nb,s,slot;void *p;D3D11_VIDEO_DECODER_BUFFER_DESC bd[4]={{0}};const void *src[4];UINT len[4];D3D11_MAPPED_SUBRESOURCE m;ULONG64 hash=0x6F70387664360001ull,want;
  DXVA_PicParams_VP9 pp={0};DXVA_Slice_VPx_Short sl={0};
  if(opt&OWait&&i==count/2){WCHAR v[16];DWORD g,sec=0,j;SYSTEMTIME st_;g=GetEnvironmentVariableW(L"OP8DXV_WAIT",v,16);for(j=0;j<g&&g<16;++j)sec=sec*10+(v[j]-L'0');         /* s172: an open decoder while the screen goes off */
   Say("%s half way at picture %u, waiting %lu s",cn,i,sec);Sleep(sec*1000);GetSystemTime(&st_);Say("%s goes on at %02u:%02u:%02u UTC",cn,st_.wHour,st_.wMinute,st_.wSecond);}
  if(i<count){BYTE *data=NULL;
   if(d!=x){s=*(UINT*)(d+q);slot=*(UINT*)(d+q+4);data=d+q+8;q+=8+s;}else s=0,slot=~0u;
   if(fake){uint32_t sd=fake_seed(data,s,slot);want=0x6F70387664360001ull;for(y=0;y<h*3/2;++y){fake_row(row,w,y,sd);want=HashRow(want,row,w);}}else want=((ULONG64*)ref)[i];wants[i]=want;
   if(avc){ns=*(UINT*)(x+xq);nb=*(UINT*)(x+xq+4);src[0]=x+xq+8;len[0]=sizeof(DXVA_PicParams_H264);bd[0].BufferType=D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS;src[1]=(BYTE*)src[0]+len[0];len[1]=sizeof(DXVA_Qmatrix_H264);bd[1].BufferType=D3D11_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX;
    src[2]=(BYTE*)src[1]+len[1];len[2]=ns*sizeof(DXVA_Slice_H264_Short);bd[2].BufferType=D3D11_VIDEO_DECODER_BUFFER_SLICE_CONTROL;src[3]=(BYTE*)src[2]+len[2];len[3]=nb;bd[3].BufferType=D3D11_VIDEO_DECODER_BUFFER_BITSTREAM;parts=4;xq+=8+len[0]+len[1]+len[2]+nb;}
   else{pp.width=w;pp.height=h;pp.CurrPic.Index7Bits=k;sl.SliceBytesInBuffer=s;src[0]=&pp;len[0]=sizeof pp;bd[0].BufferType=D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS;src[1]=&sl;len[1]=sizeof sl;bd[1].BufferType=D3D11_VIDEO_DECODER_BUFFER_SLICE_CONTROL;src[2]=data;len[2]=s;bd[2].BufferType=D3D11_VIDEO_DECODER_BUFFER_BITSTREAM;parts=3;}
   QueryPerformanceCounter(&a);
   hr=ID3D11VideoContext_DecoderBeginFrame(vc,dec,view[k],0,NULL);if(FAILED(hr)){Say("%s begin %u 0x%lx",cn,i,hr);break;}
   for(y=0;y<parts;++y){UINT pz=y+1==parts?(len[y]+127)&~127u:len[y];bd[y].DataSize=pz;hr=ID3D11VideoContext_GetDecoderBuffer(vc,dec,bd[y].BufferType,&size,&p);if(FAILED(hr)||size<pz){Say("%s buffer %u 0x%lx size %u",cn,y,hr,size);break;}
    memcpy(p,src[y],len[y]);memset((BYTE*)p+len[y],0,pz-len[y]);hr=ID3D11VideoContext_ReleaseDecoderBuffer(vc,dec,bd[y].BufferType);if(FAILED(hr))break;}
   if(y<parts)break;
   hr=ID3D11VideoContext_SubmitDecoderBuffers(vc,dec,parts,bd);if(FAILED(hr)){Say("%s submit %u 0x%lx",cn,i,hr);break;}
   hr=ID3D11VideoContext_DecoderEndFrame(vc,dec);if(FAILED(hr)){Say("%s end %u 0x%lx",cn,i,hr);break;}
   QueryPerformanceCounter(&b);us[i]=(b.QuadPart-a.QuadPart)*1000000/f.QuadPart;++done;
   if(fence){ID3D11DeviceContext4_Signal(c4,fence,i+1);ID3D11DeviceContext_Flush(ctx);ID3D11DeviceContext4_Wait(c24,fence2,i+1);}}
  if(i<lag)continue;
  r=i-lag;k=r%Pool;QueryPerformanceCounter(&a);
  ID3D11DeviceContext_CopySubresourceRegion(ctx2?ctx2:ctx,(ID3D11Resource*)st,0,0,0,0,(ID3D11Resource*)(tex2[0]?tex2:tex)[slices>1?0:k],slices>1?k:0,NULL);
  hr=ID3D11DeviceContext_Map(ctx2?ctx2:ctx,(ID3D11Resource*)st,0,D3D11_MAP_READ,0,&m);if(FAILED(hr)){Say("%s map %u 0x%lx",cn,r,hr);break;}QueryPerformanceCounter(&b);wait+=(b.QuadPart-a.QuadPart)*1000000/f.QuadPart;
  for(y=0;y<h*3/2;++y)hash=HashRow(hash,(BYTE*)m.pData+(SIZE_T)m.RowPitch*(y<h?y:th+y-h),w);ID3D11DeviceContext_Unmap(ctx2?ctx2:ctx,(ID3D11Resource*)st,0);
  if(!wants[r]){++any;++exact;}else if(hash==wants[r])++exact;else if(bad<0)bad=(int)r;}
 QueryPerformanceCounter(&t1);if(done)Say("%s pace %u pictures in %I64d ms, reading back mean us %I64d",cn,done,(t1.QuadPart-t0.QuadPart)*1000/f.QuadPart,wait/done);
 for(i=1;i<done;++i)sum+=us[i];if(done>2){LONG64 first=us[0];Sort(us+1,done-1);n=done-1;
  Say("%s time us first %I64d min %I64d mean %I64d p50 %I64d p90 %I64d p99 %I64d max %I64d",cn,first,us[1],sum/n,us[1+n/2],us[1+n*9/10],us[1+n*99/100],us[n]);}
 Say("%s result %S %ux%u texture %ux%u %s%s%s%s requests %u done %u exact %u firstBad %d removed 0x%lx notCompared %u",cn,name,w,h,tw,th,slices>1?"array":"single",opt&OShared?" shared":"",opt&ORecreate?" recreated":"",opt&OSandbox?" sandbox":lag?" lag":"",count,done,exact,bad,ID3D11Device_GetDeviceRemovedReason(dev),any);
 SetThreadToken(NULL,NULL);for(i=0;i<Pool;++i)if(tex2[i])ID3D11Texture2D_Release(tex2[i]);
 for(i=0;i<Pool;++i){if(view[i])ID3D11VideoDecoderOutputView_Release(view[i]);if(tex[i])ID3D11Texture2D_Release(tex[i]);}ID3D11Texture2D_Release(st);ID3D11VideoDecoder_Release(dec);
 ID3D11VideoContext_Release(vc);ID3D11VideoDevice_Release(vd);ID3D11DeviceContext_Release(ctx);if(dev2){ID3D11Fence_Release(fence);ID3D11Fence_Release(fence2);ID3D11DeviceContext4_Release(c4);ID3D11DeviceContext4_Release(c24);ID3D11DeviceContext_Release(ctx2);ID3D11Device_Release(dev2);}n=ID3D11Device_Release(dev);Say("%s device references %u",cn,n);VirtualFree(d,0,MEM_RELEASE);if(x&&x!=d)VirtualFree(x,0,MEM_RELEASE);VirtualFree(ref,0,MEM_RELEASE);VirtualFree(row,0,MEM_RELEASE);
 return exact==count?0:10;}
static WCHAR *Word(WCHAR **p){WCHAR *s=*p,*e;while(*s==L' ')++s;if(*s==L'"'){++s;for(e=s;*e&&*e!=L'"';++e);}else for(e=s;*e&&*e!=L' ';++e);if(*e)*e++=0;*p=e;return s;}
static LONG CALLBACK Oops(EXCEPTION_POINTERS *e){HMODULE h=NULL;WCHAR n[300]=L"?";const EXCEPTION_RECORD *x=e->ExceptionRecord;if((x->ExceptionCode>>30)!=3||x->ExceptionCode==0xE06D7363)return 0;
 if(GetModuleHandleExW(6,(LPCWSTR)x->ExceptionAddress,&h))GetModuleFileNameW(h,n,300);
 Say("EXCEPTION %08lx at %p = %S+%llx, access %llu %llx",x->ExceptionCode,x->ExceptionAddress,n,(UINT64)((BYTE*)x->ExceptionAddress-(BYTE*)h),(UINT64)x->ExceptionInformation[0],(UINT64)x->ExceptionInformation[1]);return 0;}
/* the rest of the command line again, in an app container without capabilities, like the built-in Media Player */
static int Box(const WCHAR *rest){typedef HRESULT (WINAPI *MAKE)(PCWSTR,PCWSTR,PCWSTR,PSID_AND_ATTRIBUTES,DWORD,PSID*);typedef HRESULT (WINAPI *GET)(PCWSTR,PSID*);typedef HRESULT (WINAPI *DROP)(PCWSTR);
 static const WCHAR name[]=L"op8dxvtest";static WCHAR line[2048];static BYTE at[256];STARTUPINFOEXW si={{sizeof si}};PROCESS_INFORMATION pi;SECURITY_CAPABILITIES sc={0};SIZE_T z=sizeof at;DWORD rc=20,n;HRESULT hr;BOOL ok;
 HMODULE u=LoadLibraryW(L"userenv.dll");MAKE make=(MAKE)GetProcAddress(u,"CreateAppContainerProfile");GET get=(GET)GetProcAddress(u,"DeriveAppContainerSidFromAppContainerName");DROP drop=(DROP)GetProcAddress(u,"DeleteAppContainerProfile");
 if(!make||!get||!drop)return 21;hr=make(name,name,name,NULL,0,&sc.AppContainerSid);if(hr==HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS))hr=get(name,&sc.AppContainerSid);if(FAILED(hr)){Say("app container profile 0x%lx",hr);return 22;}
 line[0]=L'"';n=GetModuleFileNameW(NULL,line+1,600);lstrcatW(line,L"\" - - ");lstrcatW(line,rest);
 si.lpAttributeList=(LPPROC_THREAD_ATTRIBUTE_LIST)at;si.StartupInfo.dwFlags=STARTF_USESTDHANDLES;si.StartupInfo.hStdOutput=si.StartupInfo.hStdError=RtOut;SetHandleInformation(RtOut,HANDLE_FLAG_INHERIT,HANDLE_FLAG_INHERIT);
 ok=n&&InitializeProcThreadAttributeList(si.lpAttributeList,1,0,&z)&&UpdateProcThreadAttribute(si.lpAttributeList,0,PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES,&sc,sizeof sc,NULL,NULL)&&CreateProcessW(NULL,line,NULL,NULL,TRUE,EXTENDED_STARTUPINFO_PRESENT,NULL,NULL,&si.StartupInfo,&pi);
 if(!ok)Say("app container process error %lu",GetLastError());else{if(WaitForSingleObject(pi.hProcess,120000))TerminateProcess(pi.hProcess,23);WaitForSingleObject(pi.hProcess,5000);GetExitCodeProcess(pi.hProcess,&rc);CloseHandle(pi.hThread);CloseHandle(pi.hProcess);}
 hr=drop(name);Say("app container run ended %lu, profile removed 0x%lx",rc,hr);return (int)rc;}
static DWORD InBox(void){HANDLE t;DWORD v=0,n=0;if(OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&t)){GetTokenInformation(t,TokenIsAppContainer,&v,sizeof v,&n);CloseHandle(t);}return v;}
void __stdcall Entry(void){
 WCHAR *c=GetCommandLineW(),*shim,*log,*mode;int rc=1;RtOut=GetStdHandle(STD_OUTPUT_HANDLE);AddVectoredExceptionHandler(1,Oops);
 Word(&c);shim=Word(&c);log=Word(&c);mode=Word(&c);
 if(!*mode){Say("usage: dxvtest <shim|-> <log|-> trace");ExitProcess(1);}
 if(lstrcmpW(log,L"-"))SetEnvironmentVariableW(L"OP8DXV_LOG",log);
 if(lstrcmpW(shim,L"-")){lstrcpynW(Shim,shim,600);if(!Patch())ExitProcess(7);}
 if(InBox())Say("this process runs in an app container");
 if(!lstrcmpW(mode,L"trace"))rc=Trace();
 if(!lstrcmpW(mode,L"box"))rc=Box(c);
 if(!lstrcmpW(mode,L"upload")){const UINT D=D3D11_BIND_DECODER|D3D11_BIND_SHADER_RESOURCE,S=D3D11_BIND_SHADER_RESOURCE;   /* sizes of the test streams; 1080 is not a multiple of 16 */
  rc=Upload(176,144,1,0,D);rc|=Upload(1280,720,1,0,D);rc|=Upload(1280,720,4,2,D);rc|=Upload(1920,1080,1,0,D);rc|=Upload(3840,2160,1,0,D);rc|=Upload(1280,720,1,0,S);rc|=Upload(1920,1080,1,0,S);rc|=Upload(1920,1080,4,3,D);}
 if(!lstrcmpW(mode,L"vp9")||!lstrcmpW(mode,L"fake")||!lstrcmpW(mode,L"h264")||!lstrcmpW(mode,L"fake264")){WCHAR *v;BOOL fk=mode[0]==L'f',avc=!lstrcmpW(mode,L"h264")||!lstrcmpW(mode,L"fake264");rc=0;SetEnvironmentVariableW(L"OP8DXV_VP9",L"1");   /* NAME/letters: a texture array, p sizes aligned to 64, s shared textures read on a second device, r decoder made twice, l sandbox token, d read four pictures later */
  for(v=Word(&c);*v&&!rc;v=Word(&c)){WCHAR *s=v;UINT o=0;while(*s&&*s!=L'/')++s;if(*s){WCHAR *q=s+1;*s=0;for(;*q;++q)o|=*q==L'a'?OArray:*q==L'p'?OPad:*q==L's'?OShared:*q==L'r'?ORecreate:*q==L'l'?OSandbox:*q==L'd'?OLag:*q==L'w'?OWait:0;}rc=Play(v,o,fk,avc);}}
 if(!lstrcmpW(mode,L"access"))rc=Access();
 Say("exit %d",rc);ExitProcess((UINT)rc);}
