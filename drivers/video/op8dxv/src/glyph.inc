/* SPDX-License-Identifier: MIT */
/* Driver-level workaround for The replacement
 * is compiled from our own glyph.hlsl. WDDM must see the same instruction
 * stream during private-size calculation and actual shader creation. */
#include "core/outline.h"
#include "glyph-program.inc"

enum {
    DShaderSize = __builtin_offsetof(D3D11_1DDI_DEVICEFUNCS, pfnCalcPrivateShaderSize) / sizeof(void *),
    DNewVertex = __builtin_offsetof(D3D11_1DDI_DEVICEFUNCS, pfnCreateVertexShader) / sizeof(void *)
};
CHECK_ENTRY(D3DWDDM2_0DDI_DEVICEFUNCS, pfnCalcPrivateShaderSize, DShaderSize);
CHECK_ENTRY(D3DWDDM2_6DDI_DEVICEFUNCS, pfnCalcPrivateShaderSize, DShaderSize);
CHECK_ENTRY(D3DWDDM2_0DDI_DEVICEFUNCS, pfnCreateVertexShader, DNewVertex);
CHECK_ENTRY(D3DWDDM2_6DDI_DEVICEFUNCS, pfnCreateVertexShader, DNewVertex);
_Static_assert(DShaderSize < DKeep && DNewVertex < DKeep, "R23 shader DDI slots");

static const UINT *SelectVertex(const UINT *code, const D3D11_1DDIARG_STAGE_IO_SIGNATURES *s)
{
    if (s && Op8IsOutline(code, s->NumInputSignatureEntries, s->NumOutputSignatureEntries))
        return Op8GlyphProgram;
    return code;
}

static SIZE_T APIENTRY BoardShaderSize(D3D10DDI_HDEVICE h, const UINT *code,
                                      const D3D11_1DDIARG_STAGE_IO_SIGNATURES *s)
{
    DEV *d = FindDevice(h.pDrvPrivate);
    return REAL_DEVICE(d,DShaderSize,PFND3D11_1DDI_CALCPRIVATESHADERSIZE)(h,SelectVertex(code,s),s);
}

static VOID APIENTRY BoardNewVertex(D3D10DDI_HDEVICE h, const UINT *code, D3D10DDI_HSHADER vs,
                                    D3D10DDI_HRTSHADER rt, const D3D11_1DDIARG_STAGE_IO_SIGNATURES *s)
{
    DEV *d = FindDevice(h.pDrvPrivate);
    REAL_DEVICE(d,DNewVertex,PFND3D11_1DDI_CREATEVERTEXSHADER)(h,SelectVertex(code,s),vs,rt,s);
}
