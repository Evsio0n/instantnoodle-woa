/* SPDX-License-Identifier: MIT */
/* op8dxv.h -- constants and types of op8dxv.c */
#pragma once
#include <windows.h>
#include <d3d11_4.h>
#include <d3d10umddi.h>
#include <dxva.h>
#include "core/h264_head.h"
#include "core/hevc_head.h"
#include "core/defer.h"

enum {
    VProfileCount = 0,
    VProfile = 1,
    VFormat = 2,
    VConfigCount = 3,
    VConfig = 4,
    VBufTypeCount = 5,
    VBufInfo = 6,
    VDecSize = 7,
    VCreateDec = 8,
    VDestroyDec = 9,
    VExt = 10,
    VBegin = 11,
    VEnd = 12,
    VSubmit = 13,
    VViewSize = 48,
    VCreateView = 49,
    VDestroyView = 50,
    VGetHandle = 77,
    VSubmit2 = 83,
    VQuery = 84,
    VDownEnable = 86,
    VDownUpdate = 87,
    VBlt = 47,
    VCreateIn = 52,
    VDestroyIn = 53,
    DUpdateUP = 39,
    DStageMap = 24,
    DStageUnmap = 25,
    DRelocate = 55,
    DCreateRes = 58,
    DDestroyRes = 60,
    DDestroyDev = 99,
    DPs = 2,
    DVs = 26,
    DGs = 28,
    DHs = 106,
    DDs = 110,
    DCs = 133,
    DCopyRegion = 38,
    DCopy = 50,
    DConvert = 101,
    DConvertRegion = 102,
    DFlush = 48,
    DQueryEnd = 36,
    DCmdList = 105,
    DCreateSrv = 62,
    DDestroySrv = 63,
    DDiscard = 150,
    DClearView = 154,
    /* QCDX NV12 scaled scanout fails on IN2010, */
    DFormatSupport = __builtin_offsetof(D3D11_1DDI_DEVICEFUNCS, pfnCheckFormatSupport) / sizeof(void *),
    DKeep = 155
};

#define CHECK_ENTRY(t, f, i) _Static_assert(__builtin_offsetof(t, f) == (i) * 8, #t "." #f)

typedef D3DWDDM2_4DDI_VIDEODEVICEFUNCS VT;

CHECK_ENTRY(VT, pfnGetVideoDecoderProfileCount, VProfileCount);

CHECK_ENTRY(VT, pfnGetVideoDecoderProfile, VProfile);

CHECK_ENTRY(VT, pfnCheckVideoDecoderFormat, VFormat);

CHECK_ENTRY(VT, pfnGetVideoDecoderConfigCount, VConfigCount);

CHECK_ENTRY(VT, pfnGetVideoDecoderConfig, VConfig);

CHECK_ENTRY(VT, pfnGetVideoDecoderBufferTypeCount, VBufTypeCount);

CHECK_ENTRY(VT, pfnGetVideoDecoderBufferInfo, VBufInfo);

CHECK_ENTRY(VT, pfnCalcPrivateVideoDecoderSize, VDecSize);

CHECK_ENTRY(VT, pfnCreateVideoDecoder, VCreateDec);

CHECK_ENTRY(VT, pfnDestroyVideoDecoder, VDestroyDec);

CHECK_ENTRY(VT, pfnVideoDecoderExtension, VExt);

CHECK_ENTRY(VT, pfnVideoDecoderBeginFrame, VBegin);

CHECK_ENTRY(VT, pfnVideoDecoderEndFrame, VEnd);

CHECK_ENTRY(VT, pfnVideoDecoderSubmitBuffers, VSubmit);

CHECK_ENTRY(VT, pfnCalcPrivateVideoDecoderOutputViewSize, VViewSize);

CHECK_ENTRY(VT, pfnCreateVideoDecoderOutputView, VCreateView);

CHECK_ENTRY(VT, pfnDestroyVideoDecoderOutputView, VDestroyView);

CHECK_ENTRY(VT, pfnVideoDecoderGetHandle, VGetHandle);

CHECK_ENTRY(VT, pfnVideoDecoderSubmitBuffers2, VSubmit2);

CHECK_ENTRY(VT, pfnQueryVideoCapabilities, VQuery);

CHECK_ENTRY(VT, pfnVideoProcessorBlt, VBlt);

CHECK_ENTRY(VT, pfnCreateVideoProcessorInputView, VCreateIn);

CHECK_ENTRY(VT, pfnDestroyVideoProcessorInputView, VDestroyIn);

CHECK_ENTRY(VT, pfnVideoDecoderEnableDownsampling, VDownEnable);

CHECK_ENTRY(VT, pfnVideoDecoderUpdateDownsampling, VDownUpdate);

#define DSAME(t)                                               \
    CHECK_ENTRY(t, pfnCheckFormatSupport, DFormatSupport);     \
    CHECK_ENTRY(t, pfnResourceUpdateSubresourceUP, DUpdateUP); \
    CHECK_ENTRY(t, pfnStagingResourceMap, DStageMap);          \
    CHECK_ENTRY(t, pfnStagingResourceUnmap, DStageUnmap);      \
    CHECK_ENTRY(t, pfnRelocateDeviceFuncs, DRelocate);         \
    CHECK_ENTRY(t, pfnCreateResource, DCreateRes);             \
    CHECK_ENTRY(t, pfnDestroyResource, DDestroyRes);           \
    CHECK_ENTRY(t, pfnDestroyDevice, DDestroyDev);             \
    CHECK_ENTRY(t, pfnPsSetShaderResources, DPs);              \
    CHECK_ENTRY(t, pfnVsSetShaderResources, DVs);              \
    CHECK_ENTRY(t, pfnGsSetShaderResources, DGs);              \
    CHECK_ENTRY(t, pfnHsSetShaderResources, DHs);              \
    CHECK_ENTRY(t, pfnDsSetShaderResources, DDs);              \
    CHECK_ENTRY(t, pfnCsSetShaderResources, DCs);              \
    CHECK_ENTRY(t, pfnResourceCopyRegion, DCopyRegion);        \
    CHECK_ENTRY(t, pfnResourceCopy, DCopy);                    \
    CHECK_ENTRY(t, pfnResourceConvert, DConvert);              \
    CHECK_ENTRY(t, pfnResourceConvertRegion, DConvertRegion);  \
    CHECK_ENTRY(t, pfnFlush, DFlush);                          \
    CHECK_ENTRY(t, pfnQueryEnd, DQueryEnd);                    \
    CHECK_ENTRY(t, pfnCommandListExecute, DCmdList);           \
    CHECK_ENTRY(t, pfnCreateShaderResourceView, DCreateSrv);   \
    CHECK_ENTRY(t, pfnDestroyShaderResourceView, DDestroySrv); \
    CHECK_ENTRY(t, pfnDiscard, DDiscard);                      \
    CHECK_ENTRY(t, pfnClearView, DClearView)

DSAME(D3D11_1DDI_DEVICEFUNCS);

DSAME(D3DWDDM2_0DDI_DEVICEFUNCS);

DSAME(D3DWDDM2_6DDI_DEVICEFUNCS);

enum { CNone, CH264, CVp9, CHevc };

enum {
    WNow,
    WFull,
    WSample,
    WCopy,
    WBlt,
    WFlush,
    WQuery,
    WPresent,
    WList,
    WOverlap, /* Previous picture collected during the next submission. */
#ifdef OP8_DXV_DRAW_USE
    WDraw, /* Actually used by Draw or Dispatch. */
    WGeometry, /* Old session drained before a size change. */
#endif
    WCount
}; /* reason for collecting a picture */

typedef struct TEX {
    struct TEX *Next;
    void *Res;
    UINT W, H, Slices, Mips;
    BOOL Shared, Now;
} TEX; /* NV12 decoder textures, from CreateResource. Now = cannot be collected later */

typedef struct VIEW {
    struct VIEW *Next;
    D3D10DDI_HRESOURCE Res;
    UINT Sub, W, H;
    BOOL Shared, Now;
} VIEW; /* lives in the runtime's private storage */

typedef struct READ {
    struct READ *Next;
    void *View, *Res;
} READ; /* shader and video processor views of those textures */

typedef struct LATE {
    struct LATE *Next;
    void *Tex;
    UINT Sub, Pitch;
    SIZE_T Size;
    BYTE *Pix;
    BOOL Shared;
} LATE; /* pictures whose decoder is gone */

typedef struct DEC {
    struct DEC *Next;
    HANDLE Dev;
    UINT Codec, W, H, MaxFrame, StartUs, BufBytes;
    BOOL Open;
    volatile LONG Failed, Busy;
    BYTE *Raw;
    UINT RawCap, Bytes;
    D3D10DDI_HRESOURCE Res;
    UINT Sub, TexW, TexH;
    BOOL Target, Shared, Now;
    DXVA_Slice_H264_Short *Slices;
    UINT SliceCount;
    H264_STATE Head;
    DXVA_PicParams_H264 Pp;
    DXVA_Qmatrix_H264 Qm;
    HEVC_STATE Head5;
    DXVA_PicParams_HEVC Pp5;
    DXVA_Qmatrix_HEVC Qm5;
    BOOL HavePp, HaveQm, Fresh, PrevRef; /* PrevRef: after the last picture the program still had references */
    QUEUE Q;
#ifdef OP8_VP9_BATCH
    /* Retain one paired slab per decoder.
     * Neither half is independently freed or exposed to another device. */
    BOOL BatchAble;
#ifdef OP8_DXV_SCOPED_PRESENT
    /* This session's client, independent of ETW. */
    BOOL ChromeUhd;
#endif
    BYTE *BatchIn,*BatchOut;
    SIZE_T BatchInCap,BatchOutCap;
    UINT Batches;
#ifdef OP8_VP9_TIMELINE
    UINT64 Timeline;
    UINT BaseSeq;
#endif
#endif
    UINT Frames, Hidden, Reopens, Done, Damaged, Missing, InARow, WaitN[WCount];
    LONG64 SumUs, MaxUs, UpSumUs, UpMaxUs, WaitUs[WCount];
} DEC;

typedef struct DEV {
    struct DEV *Next;
    void *Drv;
    PFND3D10DDI_RETRIEVESUBOBJECT Sub;
    void **Table;
    void *Dev[DKeep];
    void *Vid[sizeof(VT) / 8];
    void *Dx[24];
    BOOL Offer;
    /* UI clients do not require access to Venus. */
    BOOL GlyphOnly;
    TEX *Tex;
    VIEW *Views;
    READ *Reads;
    LATE *Lates;
    DEC *Decs;
    void *Bound[6][128];
#ifdef OP8_DXV_DRAW_USE
    /* Per-context graphics and compute reads. */
    BOOL TrackDraw;
    UINT CheckBound;
#endif
    UINT Flushes;
    BOOL Broken;
    SRWLOCK Lock;
} DEV;

#define REAL_VIDEO(d, i, T)  ((T)(d)->Vid[i])
#define REAL_DEVICE(d, i, T) ((T)(d)->Dev[i])
#define TICKS_TO_US(t)       ((t) * 1000000 / Freq)

/* --- our decoder --- */
#define SLICES 8192

/* --- a frame --- */
typedef struct PART {
    D3D10DDI_HRESOURCE R;
    UINT O, N;
    BOOL Have;
} PART;

_Static_assert(sizeof(DXVA_Slice_VPx_Short) == 10 && sizeof(DXVA_Slice_H264_Short) == 10 &&
                   sizeof(DXVA_PicParams_H264) == 1040 && sizeof(DXVA_Qmatrix_H264) == 224,
               "dxva"); /* all slice records: offset, bytes, chopping */

_Static_assert(sizeof(DXVA_Slice_HEVC_Short) == 10 && sizeof(DXVA_PicParams_HEVC) == 232 &&
                   sizeof(DXVA_Qmatrix_HEVC) == 1000,
               "dxva hevc");

#define SUBMIT(name, T)                                                                        \
    static HRESULT APIENTRY name(D3D10DDI_HDEVICE h, D3D11_1DDI_HDECODE x, UINT n, CONST T *b) \
    {                                                                                          \
        DEV *d = FindDevice(h.pDrvPrivate);                                                    \
        DEC *c = FindDecoder(d, x);                                                            \
        PART a[4] = {{{0}}};                                                                   \
        UINT i, k;                                                                             \
        if (!c || c->Failed || !c->Target)                                                     \
            return E_FAIL;                                                                     \
        for (i = 0; i < n; ++i)                                                                \
            for (k = 0; k < ARRAYSIZE(Bufs); ++k)                                              \
                if (b[i].BufferType == Bufs[k].Type) {                                         \
                    a[k].R = b[i].hResource;                                                   \
                    a[k].O = b[i].DataOffset;                                                  \
                    a[k].N = b[i].DataSize;                                                    \
                    a[k].Have = TRUE;                                                          \
                }                                                                              \
        return TakeBuffers(d, h, c, a);                                                        \
    }

#define FAIL_FRAME(...)        \
    do {                       \
        LogPrint(__VA_ARGS__); \
        return FALSE;          \
    } while (0)

/* --- device --- */
#define HOOK_SET_VIEWS(name, s, idx)                                                                     \
    static VOID APIENTRY name(D3D10DDI_HDEVICE h, UINT o, UINT n, CONST D3D10DDI_HSHADERRESOURCEVIEW *v) \
    {                                                                                                    \
        DEV *d = FindDevice(h.pDrvPrivate);                                                              \
        SetViews(d, h, s, o, n, v);                                                                      \
        REAL_DEVICE(d, idx, PFND3D10DDI_SETSHADERRESOURCES)(h, o, n, v);                                 \
    }

#define HOOK_COPY(name, idx)                                                                  \
    static VOID APIENTRY name(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE a, D3D10DDI_HRESOURCE b) \
    {                                                                                         \
        DEV *d = FindDevice(h.pDrvPrivate);                                                   \
        CollectCopyTarget(d, h, a);                                                           \
        CollectCopyTarget(d, h, b);                                                           \
        REAL_DEVICE(d, idx, PFND3D10DDI_RESOURCECOPY)(h, a, b);                               \
    }

#define HOOK_COPY_REGION(name, idx)                                                                      \
    static VOID APIENTRY name(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE a, UINT as, UINT x, UINT y, UINT z, \
                              D3D10DDI_HRESOURCE b, UINT bs, CONST D3D10_DDI_BOX *q, UINT f)             \
    {                                                                                                    \
        DEV *d = FindDevice(h.pDrvPrivate);                                                              \
        CollectCopyTarget(d, h, a);                                                                      \
        CollectCopyTarget(d, h, b);                                                                      \
        REAL_DEVICE(d, idx, PFND3D11_1DDI_RESOURCECOPYREGION)(h, a, as, x, y, z, b, bs, q, f);           \
    }

/* Keep both paths available for same-build comparison. */
#ifdef OP8_DXV_SCOPED_PRESENT
#define OP8_DXGI_COLLECT(d,h,i,arg) Op8CollectAtDxgi(d,h,i,arg)
#else
#define OP8_DXGI_COLLECT(d,h,i,arg) CollectBeforeUse(d,h,NULL,WPresent)
#endif
#define HOOK_DXGI(i)                                        \
    static HRESULT __stdcall HookDxgiCall##i(void *a)       \
    {                                                       \
        DEV *d = FindDevice(*(void **)a);                   \
        D3D10DDI_HDEVICE h = {*(void **)a};                 \
        OP8_DXGI_COLLECT(d,h,i,a);                          \
        return ((HRESULT(__stdcall *)(void *))d->Dx[i])(a); \
    }
#define CHECK_DXGI_ENTRY(f, i) _Static_assert(__builtin_offsetof(DXGI1_6_1_DDI_BASE_FUNCTIONS, f) == (i) * 8, #f)

CHECK_DXGI_ENTRY(pfnBlt, 6);

CHECK_DXGI_ENTRY(pfnResolveSharedResource, 7);

CHECK_DXGI_ENTRY(pfnBlt1, 8);

CHECK_DXGI_ENTRY(pfnPresentMultiplaneOverlay, 14);

CHECK_DXGI_ENTRY(pfnPresent1, 16);

CHECK_DXGI_ENTRY(pfnPresentMultiplaneOverlay1, 20);

/* Keep video isolation for non-decoder clients. */
#ifdef OP8_DXV_DRAW_USE
#define DEVICE_HOOK_COUNT(dev) ((dev)->GlyphOnly ? 4u : (!WantAsync ? 9u : ARRAYSIZE(Hooked) - ((dev)->TrackDraw ? 0u : Op8ShaderSlots)))
#else
#define DEVICE_HOOK_COUNT(dev) ((dev)->GlyphOnly ? 4u : (WantAsync ? ARRAYSIZE(Hooked) : 9u))
#endif
