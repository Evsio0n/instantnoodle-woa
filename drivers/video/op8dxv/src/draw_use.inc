/* SPDX-License-Identifier: MIT
 *  IN2010 Only a shader binding can be lazy.
 * Preserve the real flush, query, copy, resolve and first-use barriers.
 * Typed graphics/compute entry points from the WDK 26100 device tables. */
#define OP8_SHADER_CALLS(X) \
    X(Draw, PFND3D10DDI_DRAW, 1, (D3D10DDI_HDEVICE h,UINT a,UINT b), (h,a,b)) \
    X(DrawIndexed, PFND3D10DDI_DRAWINDEXED, 1, (D3D10DDI_HDEVICE h,UINT a,UINT b,INT c), (h,a,b,c)) \
    X(DrawInstanced, PFND3D10DDI_DRAWINSTANCED, 1, (D3D10DDI_HDEVICE h,UINT a,UINT b,UINT c,UINT x), (h,a,b,c,x)) \
    X(DrawIndexedInstanced, PFND3D10DDI_DRAWINDEXEDINSTANCED, 1, (D3D10DDI_HDEVICE h,UINT a,UINT b,UINT c,INT x,UINT y), (h,a,b,c,x,y)) \
    X(DrawAuto, PFND3D10DDI_DRAWAUTO, 1, (D3D10DDI_HDEVICE h), (h)) \
    X(DrawInstancedIndirect, PFND3D11DDI_DRAWINSTANCEDINDIRECT, 1, (D3D10DDI_HDEVICE h,D3D10DDI_HRESOURCE r,UINT a), (h,r,a)) \
    X(DrawIndexedInstancedIndirect, PFND3D11DDI_DRAWINDEXEDINSTANCEDINDIRECT, 1, (D3D10DDI_HDEVICE h,D3D10DDI_HRESOURCE r,UINT a), (h,r,a)) \
    X(Dispatch, PFND3D11DDI_DISPATCH, 2, (D3D10DDI_HDEVICE h,UINT a,UINT b,UINT c), (h,a,b,c)) \
    X(DispatchIndirect, PFND3D11DDI_DISPATCHINDIRECT, 2, (D3D10DDI_HDEVICE h,D3D10DDI_HRESOURCE r,UINT a), (h,r,a))

#define OP8_SLOT(n,T,stage,params,args) \
    enum { Op8Slot##n=__builtin_offsetof(D3D11_1DDI_DEVICEFUNCS,pfn##n)/sizeof(void *) }; \
    CHECK_ENTRY(D3DWDDM2_0DDI_DEVICEFUNCS,pfn##n,Op8Slot##n); \
    CHECK_ENTRY(D3DWDDM2_6DDI_DEVICEFUNCS,pfn##n,Op8Slot##n); \
    _Static_assert(Op8Slot##n<DKeep, "draw outside saved DDI table");
OP8_SHADER_CALLS(OP8_SLOT)
#undef OP8_SLOT
#define OP8_COUNT(n,T,stage,params,args) +1
enum { Op8ShaderSlots=0 OP8_SHADER_CALLS(OP8_COUNT) };
#undef OP8_COUNT

enum { Op8First=1, Op8Sync=2, Op8ImmediateTexture=4, Op8BrokenTable=8,
       Op8Bound=16, Op8ArmRead=32, Op8Geometry=64 };

static BOOL Op8ChromeProcess(void)
{
    WCHAR name[512];
    DWORD len=GetModuleFileNameW(NULL,name,ARRAYSIZE(name));
    return len>11 && len<ARRAYSIZE(name) && !lstrcmpiW(name+len-11,L"\\chrome.exe");
}

/* The remaining entries are reached only on
 * Chrome video devices. All nine consumers must be observable. */
static BOOL Op8TrackDraw(DEV *d, void **table)
{
    if (d->GlyphOnly || !WantAsync || !Op8ChromeProcess()) return FALSE;
#define OP8_REQUIRE(n,T,stage,params,args) if (!table[Op8Slot##n]) return FALSE;
    OP8_SHADER_CALLS(OP8_REQUIRE)
#undef OP8_REQUIRE
    return table[DPs] && table[DVs] && table[DGs] && table[DHs] && table[DDs] && table[DCs] &&
           table[DCreateSrv] && table[DDestroySrv] && table[DQueryEnd] && table[DFlush];
}

static BOOL Op8AllowBound(DEV *d, DEC *c)
{
    if (!d->TrackDraw || !c->ChromeUhd || !c->BatchAble || !c->Open || c->Failed ||
        c->W!=c->TexW || c->H!=c->TexH) return FALSE;
    AcquireSRWLockShared(&d->Lock);
    BOOL single=d->Decs==c && !c->Next && !d->Lates;
    ReleaseSRWLockShared(&d->Lock);
    return single;
}

/* The context serializes the D3D calls. Do not
 * keep private handles across calls. A rebind still goes through SetViews,
 * and a destroyed view is removed before its handle can be reused. */
static void Op8BeforeShader(DEV *d,D3D10DDI_HDEVICE h,UINT stage)
{
    if (!(d->CheckBound & stage)) return;
    d->CheckBound &= ~stage;
    void *last=NULL;
    for (UINT s=stage==2?5:0; s<(stage==2?6:5); ++s) {
        for (UINT i=0;i<128;++i) {
            void *v=d->Bound[s][i];
            if (!v) continue;
            void *t=TextureOfView(d,v);
            if (t && t!=last) {
                CollectBeforeUse(d,h,t,WDraw);
                last=t;
            }
        }
    }
}
#define OP8_CALL(n,T,stage,params,args) \
    static VOID APIENTRY Op8##n params { \
        DEV *d=FindDevice(h.pDrvPrivate); \
        Op8BeforeShader(d,h,stage); \
        REAL_DEVICE(d,Op8Slot##n,T) args; \
    } \
    _Static_assert(__builtin_types_compatible_p(__typeof__(&Op8##n),T),"draw DDI signature");
OP8_SHADER_CALLS(OP8_CALL)
#undef OP8_CALL
