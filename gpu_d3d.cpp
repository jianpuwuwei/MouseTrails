// ============================================================================
// gpu_d3d.cpp —— D3D11 / DirectComposition 公共辅助
// ============================================================================
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dcomp.h>
#include <d3dcompiler.h>
#include <cstdio>
#include <cstring>
#include "gpu_d3d.h"

bool GpuCreateDevice(ID3D11Device** dev, ID3D11DeviceContext** ctx) {
    *dev = nullptr;
    *ctx = nullptr;
    D3D_FEATURE_LEVEL want[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
                                 D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
    D3D_FEATURE_LEVEL got = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                   D3D11_CREATE_DEVICE_BGRA_SUPPORT, want, 4,
                                   D3D11_SDK_VERSION, dev, &got, ctx);
    if (FAILED(hr)) {
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
                               D3D11_CREATE_DEVICE_BGRA_SUPPORT, want, 4,
                               D3D11_SDK_VERSION, dev, &got, ctx);
    }
    if (FAILED(hr)) return false;
    return true;
}

ID3DBlob* GpuCompileShader(const char* src, const char* entry, const char* target) {
    ID3DBlob* blob = nullptr;
    ID3DBlob* err = nullptr;
    HRESULT hr = D3DCompile(src, std::strlen(src), nullptr, nullptr, nullptr,
                            entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &err);
    if (FAILED(hr)) {
        if (err) {
            char msg[1024] = {};
            const size_t n = err->GetBufferSize() < sizeof(msg) - 1 ? err->GetBufferSize() : sizeof(msg) - 1;
            std::memcpy(msg, err->GetBufferPointer(), n);
            OutputDebugStringA("[gpu shader] ");
            OutputDebugStringA(msg);
            OutputDebugStringA("\n");
            err->Release();
        }
        if (blob) { blob->Release(); blob = nullptr; }
        return nullptr;
    }
    if (err) err->Release();
    return blob;
}

bool GpuCreateSwapChain(ID3D11Device* dev, HWND hwnd, int w, int h, GpuSwapChain& out) {
    out = {};
    if (!dev || !hwnd || w <= 0 || h <= 0) return false;

    IDXGIDevice* dxgiDev = nullptr;
    IDXGIAdapter* adapter = nullptr;
    IDXGIFactory2* factory = nullptr;
    if (FAILED(dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgiDev))) return false;
    if (FAILED(dxgiDev->GetAdapter(&adapter))) { dxgiDev->Release(); return false; }
    if (FAILED(adapter->GetParent(__uuidof(IDXGIFactory2), (void**)&factory))) {
        adapter->Release(); dxgiDev->Release(); return false;
    }

    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Width = (UINT)w;
    desc.Height = (UINT)h;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Stereo = FALSE;
    desc.SampleDesc.Count = 1;
    desc.SampleDesc.Quality = 0;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

    HRESULT hr = factory->CreateSwapChainForComposition(dev, &desc, nullptr, &out.sc);
    factory->Release();
    adapter->Release();
    dxgiDev->Release();
    if (FAILED(hr) || !out.sc) { GpuDestroySwapChain(out); return false; }

    hr = DCompositionCreateDevice(nullptr, __uuidof(IDCompositionDevice), (void**)&out.dcomp);
    if (FAILED(hr) || !out.dcomp) { GpuDestroySwapChain(out); return false; }
    if (FAILED(out.dcomp->CreateTargetForHwnd(hwnd, TRUE, &out.target))) { GpuDestroySwapChain(out); return false; }
    if (FAILED(out.dcomp->CreateVisual(&out.visual))) { GpuDestroySwapChain(out); return false; }
    if (FAILED(out.visual->SetContent(out.sc))) { GpuDestroySwapChain(out); return false; }
    if (FAILED(out.target->SetRoot(out.visual))) { GpuDestroySwapChain(out); return false; }
    if (FAILED(out.dcomp->Commit())) { GpuDestroySwapChain(out); return false; }
    out.w = w;
    out.h = h;
    return true;
}

void GpuDestroySwapChain(GpuSwapChain& sc) {
    if (sc.visual) { sc.visual->Release(); sc.visual = nullptr; }
    if (sc.target) { sc.target->Release(); sc.target = nullptr; }
    if (sc.sc) { sc.sc->Release(); sc.sc = nullptr; }
    if (sc.dcomp) {
        sc.dcomp->Commit();
        sc.dcomp->Release();
        sc.dcomp = nullptr;
    }
    sc.w = sc.h = 0;
}
