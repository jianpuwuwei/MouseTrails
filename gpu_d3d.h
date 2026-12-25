// ============================================================================
// gpu_d3d.h —— D3D11 / DirectComposition 公共辅助（设备、着色器、合成交换链）
// ============================================================================
#pragma once
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dcomp.h>
#include <d3dcompiler.h>

struct GpuSwapChain {
    IDXGISwapChain1* sc = nullptr;
    IDCompositionDevice* dcomp = nullptr;
    IDCompositionTarget* target = nullptr;
    IDCompositionVisual* visual = nullptr;
    int w = 0, h = 0;
};

// 创建 D3D11 设备（优先硬件，失败自动回落 WARP）
bool GpuCreateDevice(ID3D11Device** dev, ID3D11DeviceContext** ctx);

// 编译 HLSL（返回的 Blob 需调用方 Release）
ID3DBlob* GpuCompileShader(const char* src, const char* entry, const char* target);

// 为 HWND 创建 DirectComposition 透明交换链（预乘 alpha，B8G8R8A8）
bool GpuCreateSwapChain(ID3D11Device* dev, HWND hwnd, int w, int h, GpuSwapChain& out);
void GpuDestroySwapChain(GpuSwapChain& sc);
