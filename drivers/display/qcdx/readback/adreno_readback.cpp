// SPDX-License-Identifier: MIT
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <stdio.h>
#include <wchar.h>
#include <string.h>

using Microsoft::WRL::ComPtr;

static constexpr unsigned size = 64;
static constexpr char shader[] = R"(
float4 VS(uint id : SV_VertexID) : SV_Position {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
float4 PS() : SV_Target { return float4(1, 0, 0, 1); }
)";

static HRESULT compile(const char *entry, const char *target, ID3DBlob **code)
{
    ComPtr<ID3DBlob> errors;
    HRESULT hr = D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, entry, target,
                            D3DCOMPILE_ENABLE_STRICTNESS, 0, code, &errors);
    if (errors)
        fwrite(errors->GetBufferPointer(), 1, errors->GetBufferSize(), stderr);
    return hr;
}

#define CHECK(call)                                                                           \
    do {                                                                                      \
        HRESULT hr_ = (call);                                                                 \
        if (FAILED(hr_)) {                                                                    \
            fprintf(stderr, "%s: HRESULT 0x%08lx\n", #call, static_cast<unsigned long>(hr_)); \
            return 1;                                                                         \
        }                                                                                     \
    } while (false)

int main()
{
    ComPtr<IDXGIFactory1> factory;
    CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> candidate;
        HRESULT hr = factory->EnumAdapters1(i, &candidate);
        if (hr == DXGI_ERROR_NOT_FOUND)
            break;
        CHECK(hr);
        DXGI_ADAPTER_DESC1 info{};
        CHECK(candidate->GetDesc1(&info));
        if (!(info.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && wcsstr(info.Description, L"Adreno") &&
            wcsstr(info.Description, L"650")) {
            adapter = candidate;
            printf("Adapter: %ls (vendor %08x device %08x)\n", info.Description, info.VendorId, info.DeviceId);
            break;
        }
    }
    if (!adapter) {
        fputs("Adreno 650 hardware adapter not found.\n", stderr);
        return 1;
    }

    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    D3D_FEATURE_LEVEL level{};
    CHECK(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev,
                            &level, &ctx));
    ComPtr<ID3DBlob> vsCode, psCode;
    CHECK(compile("VS", "vs_4_0", &vsCode));
    CHECK(compile("PS", "ps_4_0", &psCode));
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    CHECK(dev->CreateVertexShader(vsCode->GetBufferPointer(), vsCode->GetBufferSize(), nullptr, &vs));
    CHECK(dev->CreatePixelShader(psCode->GetBufferPointer(), psCode->GetBufferSize(), nullptr, &ps));

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = size;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> target, readback;
    CHECK(dev->CreateTexture2D(&desc, nullptr, &target));
    ComPtr<ID3D11RenderTargetView> view;
    CHECK(dev->CreateRenderTargetView(target.Get(), nullptr, &view));
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(dev->CreateTexture2D(&desc, nullptr, &readback));

    float blue[] = {0, 0, 1, 1};
    ctx->ClearRenderTargetView(view.Get(), blue);
    D3D11_VIEWPORT left{0, 0, size / 2.0f, static_cast<float>(size), 0, 1};
    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    ComPtr<ID3D11RasterizerState> state;
    CHECK(dev->CreateRasterizerState(&raster, &state));
    ctx->RSSetState(state.Get());
    ctx->RSSetViewports(1, &left);
    ctx->OMSetRenderTargets(1, view.GetAddressOf(), nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs.Get(), nullptr, 0);
    ctx->PSSetShader(ps.Get(), nullptr, 0);
    ctx->Draw(3, 0);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    ctx->CopyResource(readback.Get(), target.Get());

    D3D11_MAPPED_SUBRESOURCE mapped{};
    CHECK(ctx->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped));
    unsigned errors = 0;
    const BYTE redBytes[] = {255, 0, 0, 255};
    const BYTE blueBytes[] = {0, 0, 255, 255};
    for (unsigned y = 0; y < size; ++y) {
        const BYTE *row = static_cast<const BYTE *>(mapped.pData) + y * mapped.RowPitch;
        for (unsigned x = 0; x < size; ++x)
            errors += memcmp(row + x * 4, x < size / 2 ? redBytes : blueBytes, 4) != 0;
    }
    ctx->Unmap(readback.Get(), 0);
    printf("Feature level %04x, incorrect pixels %u/%u\n", static_cast<unsigned>(level), errors, size * size);
    return errors ? 1 : 0;
}
