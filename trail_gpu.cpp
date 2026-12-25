// ============================================================================
// trail_gpu.cpp —— 鼠标轨迹 GPU 绘制（D3D11 + DirectComposition）
// ============================================================================
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <cmath>
#include <cstring>
#include <algorithm>
#include "gpu_d3d.h"
#include "trail_gpu.h"

namespace {

struct TVert { float x, y, r, g, b, a; };   // 预乘 RGBA

const char* kHlsl = R"(
cbuffer CB : register(b0) {
    float4 xform;   // x: vsX, y: vsY, z: 2/vsW, w: 2/vsH
};
struct VSIn  { float2 pos : POSITION; float4 col : COLOR0; };
struct PSIn  { float4 pos : SV_POSITION; float4 col : COLOR0; };
PSIn VS(VSIn i) {
    PSIn o;
    o.pos = float4((i.pos.x - xform.x) * xform.z - 1.0,
                   1.0 - (i.pos.y - xform.y) * xform.w, 0.0, 1.0);
    o.col = i.col;
    return o;
}
float4 PS(PSIn i) : SV_Target { return i.col; }
)";

void AddTri(std::vector<TVert>& v, float x0, float y0, float x1, float y1, float x2, float y2,
            float r, float g, float b, float a) {
    const float pr = r * a, pg = g * a, pb = b * a;
    v.push_back({ x0, y0, pr, pg, pb, a });
    v.push_back({ x1, y1, pr, pg, pb, a });
    v.push_back({ x2, y2, pr, pg, pb, a });
}

} // namespace

bool TrailGpu::Init(HWND hwnd, int w, int h) {
    hwnd_ = hwnd;
    if (!GpuCreateDevice(&dev_, &ctx_)) return false;

    ID3DBlob* blob = GpuCompileShader(kHlsl, "VS", "vs_4_0");
    if (!blob) return false;
    dev_->CreateVertexShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &vs_);
    D3D11_INPUT_ELEMENT_DESC il[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    dev_->CreateInputLayout(il, 2, blob->GetBufferPointer(), blob->GetBufferSize(), &layout_);
    blob->Release();

    blob = GpuCompileShader(kHlsl, "PS", "ps_4_0");
    if (!blob) return false;
    dev_->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &ps_);
    blob->Release();

    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = 16;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    dev_->CreateBuffer(&bd, nullptr, &cb_);

    D3D11_BLEND_DESC bdesc = {};
    bdesc.RenderTarget[0].BlendEnable = TRUE;
    bdesc.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bdesc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bdesc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bdesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bdesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bdesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bdesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    dev_->CreateBlendState(&bdesc, &blend_);

    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    dev_->CreateRasterizerState(&rd, &rs_);

    return Resize(w, h);
}

void TrailGpu::ReleaseTargets() {
    if (msaaRtv_) { msaaRtv_->Release(); msaaRtv_ = nullptr; }
    if (msaaTex_) { msaaTex_->Release(); msaaTex_ = nullptr; }
    if (backRtv_) { backRtv_->Release(); backRtv_ = nullptr; }
    if (backTex_) { backTex_->Release(); backTex_ = nullptr; }
    GpuDestroySwapChain(sc_);
    msaa_ = false;
}

bool TrailGpu::CreateTargets() {
    if (!sc_.sc) return false;
    if (FAILED(sc_.sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&backTex_))) return false;
    if (FAILED(dev_->CreateRenderTargetView(backTex_, nullptr, &backRtv_))) return false;

    UINT q = 0;
    if (SUCCEEDED(dev_->CheckMultisampleQualityLevels(DXGI_FORMAT_B8G8R8A8_UNORM, 4, &q)) && q > 0) {
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = (UINT)w_;
        td.Height = (UINT)h_;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 4;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (SUCCEEDED(dev_->CreateTexture2D(&td, nullptr, &msaaTex_)) &&
            SUCCEEDED(dev_->CreateRenderTargetView(msaaTex_, nullptr, &msaaRtv_))) {
            msaa_ = true;
        } else {
            if (msaaRtv_) { msaaRtv_->Release(); msaaRtv_ = nullptr; }
            if (msaaTex_) { msaaTex_->Release(); msaaTex_ = nullptr; }
        }
    }
    return true;
}

bool TrailGpu::Resize(int w, int h) {
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    ReleaseTargets();
    w_ = w; h_ = h;
    if (!hwnd_) return false;
    if (!GpuCreateSwapChain(dev_, hwnd_, w_, h_, sc_)) return false;
    if (!CreateTargets()) { ReleaseTargets(); return false; }
    prevContent_ = false;
    presentedOnce_ = false;
    return true;
}

void TrailGpu::Shutdown() {
    ReleaseTargets();
    if (vb_) { vb_->Release(); vb_ = nullptr; }
    if (rs_) { rs_->Release(); rs_ = nullptr; }
    if (blend_) { blend_->Release(); blend_ = nullptr; }
    if (cb_) { cb_->Release(); cb_ = nullptr; }
    if (layout_) { layout_->Release(); layout_ = nullptr; }
    if (ps_) { ps_->Release(); ps_ = nullptr; }
    if (vs_) { vs_->Release(); vs_ = nullptr; }
    if (ctx_) { ctx_->Release(); ctx_ = nullptr; }
    if (dev_) { dev_->Release(); dev_ = nullptr; }
}

void TrailGpu::Render(const std::vector<TrailPrim>& prims, float vsX, float vsY, int vsW, int vsH) {
    if (!dev_ || !sc_.sc || !backRtv_ || vsW <= 0 || vsH <= 0) return;
    const bool hasContent = !prims.empty();
    if (!hasContent && !prevContent_ && presentedOnce_) return;   // 空闲跳过

    std::vector<TVert> verts;
    verts.reserve(prims.size() * 48);
    for (const auto& p : prims) {
        if (p.type == 0) {
            const float dx = p.x1 - p.x0, dy = p.y1 - p.y0;
            const float len = std::sqrt(dx * dx + dy * dy);
            if (len < 1e-4f) continue;
            const float hw = p.p0 * 0.5f;
            const float nx = -dy / len * hw, ny = dx / len * hw;
            const float ax = p.x0 + nx, ay = p.y0 + ny;
            const float bx = p.x0 - nx, by = p.y0 - ny;
            const float cx = p.x1 + nx, cy = p.y1 + ny;
            const float ex = p.x1 - nx, ey = p.y1 - ny;
            AddTri(verts, ax, ay, bx, by, ex, ey, p.r, p.g, p.b, p.a);
            AddTri(verts, ax, ay, ex, ey, cx, cy, p.r, p.g, p.b, p.a);
        } else if (p.type == 1) {
            const float r = p.p0;
            if (r <= 0.0f) continue;
            const int SEG = 36;
            float px = p.x0 + r, py = p.y0;
            for (int k = 1; k <= SEG; ++k) {
                const float ang = (float)k * (6.28318530718f / SEG);
                const float qx = p.x0 + r * std::cos(ang), qy = p.y0 + r * std::sin(ang);
                AddTri(verts, p.x0, p.y0, px, py, qx, qy, p.r, p.g, p.b, p.a);
                px = qx; py = qy;
            }
        } else {
            AddTri(verts, p.x0, p.y0, p.x1, p.y1, p.x2, p.y2, p.r, p.g, p.b, p.a);
        }
    }

    // 顶点缓冲按需扩容
    if (verts.size() > vbCap_) {
        if (vb_) { vb_->Release(); vb_ = nullptr; }
        vbCap_ = std::max<size_t>(verts.size() + 4096, vbCap_ * 2);
        D3D11_BUFFER_DESC bd = {};
        bd.ByteWidth = (UINT)(vbCap_ * sizeof(TVert));
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(dev_->CreateBuffer(&bd, nullptr, &vb_))) return;
    }

    // 写入常量（坐标映射）
    D3D11_MAPPED_SUBRESOURCE ms = {};
    if (SUCCEEDED(ctx_->Map(cb_, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        const float xf[4] = { vsX, vsY, 2.0f / (float)vsW, 2.0f / (float)vsH };
        std::memcpy(ms.pData, xf, sizeof(xf));
        ctx_->Unmap(cb_, 0);
    }
    // 写入顶点
    if (hasContent) {
        if (!vb_) return;
        if (SUCCEEDED(ctx_->Map(vb_, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            std::memcpy(ms.pData, verts.data(), verts.size() * sizeof(TVert));
            ctx_->Unmap(vb_, 0);
        }
    }

    ID3D11RenderTargetView* rtv = msaa_ ? msaaRtv_ : backRtv_;
    const float clear[4] = { 0, 0, 0, 0 };
    ctx_->ClearRenderTargetView(rtv, clear);

    ctx_->OMSetRenderTargets(1, &rtv, nullptr);
    D3D11_VIEWPORT vp = { 0, 0, (float)w_, (float)h_, 0, 1 };
    ctx_->RSSetViewports(1, &vp);
    ctx_->RSSetState(rs_);
    const float blendFactor[4] = { 0, 0, 0, 0 };
    ctx_->OMSetBlendState(blend_, blendFactor, 0xFFFFFFFF);

    if (hasContent && vb_ && layout_) {
        ctx_->IASetInputLayout(layout_);
        ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        UINT stride = sizeof(TVert), offset = 0;
        ID3D11Buffer* vb = vb_;
        ctx_->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
        ctx_->VSSetShader(vs_, nullptr, 0);
        ctx_->PSSetShader(ps_, nullptr, 0);
        ID3D11Buffer* cb = cb_;
        ctx_->VSSetConstantBuffers(0, 1, &cb);
        ctx_->Draw((UINT)verts.size(), 0);
    }

    if (msaa_ && msaaTex_) {
        ctx_->ResolveSubresource(backTex_, 0, msaaTex_, 0, DXGI_FORMAT_B8G8R8A8_UNORM);
    }
    sc_.sc->Present(0, 0);
    prevContent_ = hasContent;
    presentedOnce_ = true;
}
