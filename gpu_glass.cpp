// ============================================================================
// gpu_glass.cpp —— 液态玻璃设置面板 GPU 渲染器（D3D11 + DirectComposition）
// 完整管线：背景降采样+鲜艳度 → 半分辨率模糊 → 卡片玻璃（折射/色散/高光/内阴影/外阴影）
//           → 场景快照 → 小玻璃控件 → 文字图集覆盖率混合 → 提交合成
// ============================================================================
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <vector>
#include "gpu_d3d.h"
#include "gpu_glass.h"

namespace {

// ------------------------------ 着色器 ------------------------------
const char* kHlsl = R"HLSL(
cbuffer CB : register(b0) {
    float4 rect;      // x, y, w, h（像素）
    float4 p0;        // radius, height/blur, alpha/highlight, refractionAmount
    float4 p1;        // ambientIntensity, innerR, innerA, chromatic
    float4 surface;   // r, g, b, a
    float4 screen;    // W, H, 1/W, 1/H
    float4 misc;      // type, useSnap, outerShadowAlpha, expand
    float4 outer;     // outerShadowBlur
    float4 blurP;     // blur 步进 uv
};
Texture2D tex0 : register(t0);
Texture2D atlas : register(t1);
SamplerState samp0 : register(s0);
SamplerState samp1 : register(s1);

// ---- 全屏三角形 ----
struct FSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
FSOut VSFull(uint id : SV_VertexID) {
    float2 p = float2((id == 1) ? 3.0 : -1.0, (id == 2) ? 3.0 : -1.0);
    FSOut o;
    o.pos = float4(p, 0.0, 1.0);
    o.uv = float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5);
    return o;
}

// ---- 降采样 + 鲜艳度（饱和度 1.5）----
float4 PSDown(FSOut i) : SV_Target {
    float2 off = screen.zw * 0.5;
    float3 c = tex0.Sample(samp0, i.uv + float2( off.x,  off.y)).rgb;
    c += tex0.Sample(samp0, i.uv + float2(-off.x,  off.y)).rgb;
    c += tex0.Sample(samp0, i.uv + float2( off.x, -off.y)).rgb;
    c += tex0.Sample(samp0, i.uv + float2(-off.x, -off.y)).rgb;
    c *= 0.25;
    float invSat = -0.5;
    float m = 0.213 * invSat, n = 0.715 * invSat, o = 0.072 * invSat;
    float3 r;
    r.r = (m + 1.5) * c.r + n * c.g + o * c.b;
    r.g = m * c.r + (n + 1.5) * c.g + o * c.b;
    r.b = m * c.r + n * c.g + (o + 1.5) * c.b;
    return float4(saturate(r), 1.0);
}

// ---- 可分离盒式模糊（半径 9 → 10 次双线性采样覆盖 19 抽头）----
float4 PSBlur(FSOut i) : SV_Target {
    float2 d = blurP.xy;
    float3 s = tex0.Sample(samp0, i.uv).rgb;
    for (int k = 0; k < 9; ++k) {
        float f = (float)k + 0.5;
        s += tex0.Sample(samp0, i.uv + d * f).rgb;
        s += tex0.Sample(samp0, i.uv - d * f).rgb;
    }
    return float4(s / 19.0, 1.0);
}

// ---- 形状（SDF 圆角矩形 / 阴影 / 玻璃）----
float2 GradSd(float2 c, float hx, float hy, float r) {
    float2 q = abs(c) - float2(hx - r, hy - r);
    if (q.x >= 0.0 || q.y >= 0.0) {
        float2 a = max(q, float2(0.0, 0.0));
        float len = length(a);
        if (len < 1e-6) { a = float2(0.0, 1.0); len = 1.0; }
        a /= len;
        float sx = c.x > 0.0 ? 1.0 : (c.x < 0.0 ? -1.0 : 0.0);
        float sy = c.y > 0.0 ? 1.0 : (c.y < 0.0 ? -1.0 : 0.0);
        return float2(sx * a.x, sy * a.y);
    }
    // 内部平面区域无边界法线（避免对角线方向的伪分界）
    return float2(0.0, 0.0);
}

float3 SampleSrc(float2 px, bool useSnap) {
    float2 uv = px * screen.zw;
    if (!useSnap) {
        return tex0.Sample(samp0, uv).rgb;
    }
    // 局部模糊（近似 sigma 4 的 9 抽头高斯）
    float2 o = float2(4.0, 4.0) * screen.zw;
    float3 c = tex0.Sample(samp0, uv).rgb * 0.20;
    c += (tex0.Sample(samp0, uv + float2( o.x, 0.0)).rgb +
          tex0.Sample(samp0, uv + float2(-o.x, 0.0)).rgb +
          tex0.Sample(samp0, uv + float2(0.0,  o.y)).rgb +
          tex0.Sample(samp0, uv + float2(0.0, -o.y)).rgb) * 0.15;
    c += (tex0.Sample(samp0, uv + float2( o.x,  o.y)).rgb +
          tex0.Sample(samp0, uv + float2(-o.x,  o.y)).rgb +
          tex0.Sample(samp0, uv + float2( o.x, -o.y)).rgb +
          tex0.Sample(samp0, uv + float2(-o.x, -o.y)).rgb) * 0.05;
    return c;
}

struct SOut { float4 pos : SV_POSITION; };
SOut VSShape(uint id : SV_VertexID) {
    float2 corner = float2((id & 1) ? 1.0 : 0.0, (id & 2) ? 1.0 : 0.0);
    float e = misc.w;
    float2 p = rect.xy - e + corner * (rect.zw + 2.0 * e);
    SOut o;
    o.pos = float4(p.x * screen.z * 2.0 - 1.0, 1.0 - p.y * screen.w * 2.0, 0.0, 1.0);
    return o;
}

float4 PSShape(float4 pos : SV_POSITION) : SV_Target {
    float type = misc.x;
    float2 p = pos.xy;                       // 像素中心坐标
    float2 c = rect.xy + rect.zw * 0.5;
    float2 l = p - c;
    float hx = rect.z * 0.5, hy = rect.w * 0.5;
    float r = min(p0.x, min(hx, hy));
    float2 q = abs(l) - float2(hx - r, hy - r);
    float sd = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;

    if (type < 0.5) {                        // 纯色填充
        float aa = saturate(0.5 - sd);
        float4 col = surface;
        return float4(col.rgb * col.a * aa, col.a * aa);
    }
    if (type < 1.5) {                        // 外阴影
        float blur = p0.y;
        if (sd <= 0.0 || sd >= blur || blur <= 0.0) return float4(0, 0, 0, 0);
        float t = 1.0 - sd / blur;
        return float4(0, 0, 0, p0.z * t * t);
    }

    // ---- 玻璃 ----
    float outerA = 0.0;
    if (misc.z > 0.0 && sd > 0.0) {
        float ob = outer.x;
        if (ob > 0.0 && sd < ob) {
            float t = 1.0 - sd / ob;
            outerA = misc.z * t * t;
        }
    }
    if (sd >= 0.5) return float4(0.0, 0.0, 0.0, outerA);
    float aa = (sd <= -0.5) ? 1.0 : (0.5 - sd);

    float refractH = p0.y, refractA = p0.w, hlAlpha = p0.z;
    float ambI = p1.x, innerR = p1.y, innerA = p1.z;
    bool chromatic = p1.w > 0.5;
    bool useSnap = misc.y > 0.5;

    float3 rgb;
    if (refractH > 0.0 && refractA > 0.0 && -sd < refractH) {
        float inside = max(-sd, 0.0);
        float t = 1.0 - inside / refractH;
        float circleMap = 1.0 - sqrt(max(1.0 - t * t, 0.0));
        float d = circleMap * (-refractA);
        float gradR = min(r * 1.5, min(hx, hy));
        float2 grad = GradSd(l, hx, hy, gradR);
        if (!chromatic) {
            rgb = SampleSrc(p + d * grad, useSnap);
        } else {
            float dispI = (l.x * l.y) / (hx * hy);
            float2 dd = d * grad * dispI;
            rgb = float3(0.0, 0.0, 0.0);
            float3 tmp;
            tmp = SampleSrc(p + d * grad + dd, useSnap); rgb.r += tmp.r / 3.5;
            tmp = SampleSrc(p + (2.0/3.0) * d * grad + (2.0/3.0) * dd, useSnap);
            rgb.r += tmp.r / 3.5; rgb.g += tmp.g / 7.0;
            tmp = SampleSrc(p + (1.0/3.0) * d * grad + (1.0/3.0) * dd, useSnap);
            rgb.r += tmp.r / 3.5; rgb.g += tmp.g / 3.5;
            tmp = SampleSrc(p, useSnap); rgb.g += tmp.g / 3.5;
            tmp = SampleSrc(p - (1.0/3.0) * d * grad - (1.0/3.0) * dd, useSnap);
            rgb.g += tmp.g / 3.5; rgb.b += tmp.b / 3.0;
            tmp = SampleSrc(p - (2.0/3.0) * d * grad - (2.0/3.0) * dd, useSnap);
            rgb.b += tmp.b / 3.0;
            tmp = SampleSrc(p - d * grad - dd, useSnap);
            rgb.r += tmp.r / 7.0; rgb.b += tmp.b / 3.0;
        }
    } else {
        rgb = SampleSrc(p, useSnap);
    }

    // surface 覆盖
    if (surface.a > 0.0) rgb = lerp(rgb, surface.rgb, surface.a);

    // 高光 / 环境光：左上亮面 → 右下暗面的平滑对角体积光 + 内缘倒角高光（无硬分界）
    if (hlAlpha > 0.0 || ambI > 0.0) {
        float u = clamp(-(l.x / max(hx, 1.0) + l.y / max(hy, 1.0)) * 0.5, -1.0, 1.0);
        float pos = saturate(u);
        float neg = saturate(-u);
        float pos3 = pos * pos * pos;
        float neg3 = neg * neg * neg;
        if (ambI > 0.0) {
            rgb = lerp(rgb, float3(1.0, 1.0, 1.0), ambI * 0.55 * pos3);
            rgb *= (1.0 - ambI * 0.45 * neg3);
        }
        if (hlAlpha > 0.0) {
            float rimW = max(innerR, 2.0);
            float edge = saturate(1.0 + sd / rimW);
            edge *= edge;
            float light = saturate(0.5 + 0.5 * u);
            rgb += hlAlpha * (0.40 * pos3 + 0.52 * edge * light);
        }
    }
    // 内阴影
    if (innerA > 0.0 && innerR > 0.0) {
        float f = saturate(1.0 + sd / innerR);
        rgb *= (1.0 - innerA * f * f);
    }
    rgb = saturate(rgb);

    float outA = aa + outerA * (1.0 - aa);
    return float4(rgb * aa, outA);
}

// ---- 文字（图集覆盖率混合）----
struct TxtIn  { float2 pos : POSITION; float2 uv : TEXCOORD0; float4 col : COLOR0; };
struct TxtOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; float4 col : COLOR0; };
TxtOut VSTxt(TxtIn i) {
    TxtOut o;
    o.pos = float4(i.pos.x * screen.z * 2.0 - 1.0, 1.0 - i.pos.y * screen.w * 2.0, 0.0, 1.0);
    o.uv = i.uv;
    o.col = i.col;
    return o;
}
float4 PSTxt(TxtOut i) : SV_Target {
    float cov = atlas.Sample(samp1, i.uv).r;
    float a = cov * i.col.a;
    return float4(i.col.rgb * a, a);
}
)HLSL";

// ------------------------------ 常量与状态 ------------------------------
struct CbData {
    float rect[4];
    float p0[4];
    float p1[4];
    float surface[4];
    float screen[4];
    float misc[4];
    float outer[4];
    float blurP[4];
};

struct TxtVert {
    float x, y, u, v;
    float r, g, b, a;
};

const int kAtlasW = 2048;
const int kAtlasH = 2048;

struct GState {
    bool inited = false;
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    ID3D11VertexShader* vsFull = nullptr;
    ID3D11PixelShader* psDown = nullptr;
    ID3D11PixelShader* psBlur = nullptr;
    ID3D11VertexShader* vsShape = nullptr;
    ID3D11PixelShader* psShape = nullptr;
    ID3D11VertexShader* vsTxt = nullptr;
    ID3D11PixelShader* psTxt = nullptr;
    ID3D11InputLayout* txtLayout = nullptr;
    ID3D11Buffer* cb = nullptr;
    ID3D11Buffer* txtVb = nullptr;
    ID3D11BlendState* blend = nullptr;
    ID3D11RasterizerState* rs = nullptr;
    ID3D11SamplerState* samp = nullptr;

    // 交换链与目标
    HWND hwnd = nullptr;
    int W = 0, H = 0;
    int hw = 0, hh = 0;
    GpuSwapChain sc;
    ID3D11Texture2D* backTex = nullptr;
    ID3D11RenderTargetView* backRtv = nullptr;
    ID3D11Texture2D* sceneTex = nullptr;
    ID3D11ShaderResourceView* sceneSrv = nullptr;
    ID3D11Texture2D* bgRaw = nullptr;
    ID3D11ShaderResourceView* bgRawSrv = nullptr;
    ID3D11Texture2D* halfA = nullptr;
    ID3D11RenderTargetView* halfRtvA = nullptr;
    ID3D11ShaderResourceView* halfSrvA = nullptr;
    ID3D11Texture2D* halfB = nullptr;
    ID3D11RenderTargetView* halfRtvB = nullptr;
    ID3D11ShaderResourceView* halfSrvB = nullptr;

    // 文字图集
    ID3D11Texture2D* atlasTex = nullptr;
    ID3D11ShaderResourceView* atlasSrv = nullptr;
    int atlasGen = 0;
    int atlasX = 0, atlasY = 0, atlasRowH = 0;
    std::vector<uint8_t> atlasStaging;

    bool attached = false;
    bool bgReady = false;
    bool snapValid = false;
};

static GState G;

template <typename T>
void SafeRelease(T*& p) { if (p) { p->Release(); p = nullptr; } }

void ReleaseAttached() {
    SafeRelease(G.backRtv);
    SafeRelease(G.backTex);
    SafeRelease(G.sceneSrv);
    SafeRelease(G.sceneTex);
    SafeRelease(G.bgRawSrv);
    SafeRelease(G.bgRaw);
    SafeRelease(G.halfRtvA); SafeRelease(G.halfSrvA); SafeRelease(G.halfA);
    SafeRelease(G.halfRtvB); SafeRelease(G.halfSrvB); SafeRelease(G.halfB);
    GpuDestroySwapChain(G.sc);
    G.attached = false;
    G.bgReady = false;
    G.snapValid = false;
}

void SetScissorFull() {
    D3D11_RECT rc = { 0, 0, G.W, G.H };
    G.ctx->RSSetScissorRects(1, &rc);
}

void UploadCB(const CbData& cb) {
    D3D11_MAPPED_SUBRESOURCE ms = {};
    if (SUCCEEDED(G.ctx->Map(G.cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        std::memcpy(ms.pData, &cb, sizeof(cb));
        G.ctx->Unmap(G.cb, 0);
    }
}

void DrawFullscreen(ID3D11RenderTargetView* rtv, ID3D11PixelShader* ps, ID3D11ShaderResourceView* srv) {
    G.ctx->OMSetRenderTargets(1, &rtv, nullptr);
    D3D11_VIEWPORT vp = { 0, 0, (float)(G.W), (float)(G.H), 0, 1 };
    if (rtv == G.halfRtvA || rtv == G.halfRtvB) vp.Width = (float)G.hw, vp.Height = (float)G.hh;
    G.ctx->RSSetViewports(1, &vp);
    G.ctx->RSSetState(G.rs);
    G.ctx->IASetInputLayout(nullptr);
    G.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    G.ctx->VSSetShader(G.vsFull, nullptr, 0);
    G.ctx->PSSetShader(ps, nullptr, 0);
    ID3D11ShaderResourceView* srvs[1] = { srv };
    G.ctx->PSSetShaderResources(0, 1, srvs);
    ID3D11SamplerState* sm[1] = { G.samp };
    G.ctx->PSSetSamplers(0, 1, sm);
    ID3D11Buffer* cb = G.cb;
    G.ctx->PSSetConstantBuffers(0, 1, &cb);
    G.ctx->Draw(3, 0);
}

void ArgbfToRgba(uint32_t argb, float out[4]) {
    out[0] = ((argb >> 16) & 0xFF) / 255.0f;
    out[1] = ((argb >> 8) & 0xFF) / 255.0f;
    out[2] = (argb & 0xFF) / 255.0f;
    out[3] = ((argb >> 24) & 0xFF) / 255.0f;
}

void DrawOneShape(const GpuShape& s, bool card) {
    CbData cb = {};
    cb.rect[0] = s.x; cb.rect[1] = s.y; cb.rect[2] = s.w; cb.rect[3] = s.h;
    cb.p0[0] = s.radius;
    cb.screen[0] = (float)G.W; cb.screen[1] = (float)G.H;
    cb.screen[2] = 1.0f / (float)G.W; cb.screen[3] = 1.0f / (float)G.H;

    if (s.type == 0) {
        cb.misc[0] = 0.0f;
        cb.misc[3] = 1.0f;                       // expand 1px 抗锯齿
        ArgbfToRgba(s.argb, cb.surface);
    } else if (s.type == 1) {
        cb.misc[0] = 1.0f;
        cb.p0[1] = s.blur;
        cb.p0[2] = s.alpha;                      // 阴影强度
        cb.misc[3] = s.blur + 1.0f;
    } else {
        cb.misc[0] = 2.0f;
        cb.misc[1] = card ? 0.0f : 1.0f;         // 卡片采样 bgBlur，其余采样 sceneSnap
        cb.misc[2] = card ? s.outerShadowAlpha : 0.0f;
        cb.misc[3] = card ? (s.outerShadowBlur + 1.0f) : 1.0f;
        cb.outer[0] = s.outerShadowBlur;
        cb.p0[1] = s.blur;
        cb.p0[2] = s.alpha;
        cb.p0[3] = s.refractionAmount;
        cb.p1[0] = s.ambientIntensity;
        cb.p1[1] = s.innerShadowRadius;
        cb.p1[2] = s.innerShadowAlpha;
        cb.p1[3] = s.chromatic ? 1.0f : 0.0f;
        ArgbfToRgba(s.argb, cb.surface);
    }

    // 绑定源纹理
    ID3D11ShaderResourceView* src = (s.type == 2 && card) ? G.halfSrvA : G.sceneSrv;
    ID3D11ShaderResourceView* srvs[2] = { src, G.atlasSrv };
    G.ctx->PSSetShaderResources(0, 2, srvs);
    UploadCB(cb);
    ID3D11Buffer* cbs = G.cb;
    G.ctx->VSSetConstantBuffers(0, 1, &cbs);
    G.ctx->PSSetConstantBuffers(0, 1, &cbs);
    G.ctx->VSSetShader(G.vsShape, nullptr, 0);
    G.ctx->PSSetShader(G.psShape, nullptr, 0);
    G.ctx->IASetInputLayout(nullptr);
    G.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    G.ctx->Draw(4, 0);
}

bool CreateAtlas() {
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = kAtlasW; td.Height = kAtlasH;
    td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(G.dev->CreateTexture2D(&td, nullptr, &G.atlasTex))) return false;
    if (FAILED(G.dev->CreateShaderResourceView(G.atlasTex, nullptr, &G.atlasSrv))) return false;
    G.atlasGen = 0; G.atlasX = 0; G.atlasY = 0; G.atlasRowH = 0;
    return true;
}

} // namespace

// ============================== 对外接口 ==============================
bool GpuGlassAvailable() { return G.inited; }

bool GpuGlassInit() {
    if (G.inited) return true;
    if (!GpuCreateDevice(&G.dev, &G.ctx)) return false;

    ID3DBlob* b = nullptr;
#define MAKE_VS(entry, target, field) \
    b = GpuCompileShader(kHlsl, entry, target); \
    if (!b) return false; \
    G.dev->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &G.field); \
    if (strcmp(entry, "VSTxt") == 0) { \
        D3D11_INPUT_ELEMENT_DESC il[] = { \
            { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 }, \
            { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0 }, \
            { "COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 }, \
        }; \
        G.dev->CreateInputLayout(il, 3, b->GetBufferPointer(), b->GetBufferSize(), &G.txtLayout); \
    } \
    b->Release(); b = nullptr;
#define MAKE_PS(entry, target, field) \
    b = GpuCompileShader(kHlsl, entry, target); \
    if (!b) return false; \
    G.dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &G.field); \
    b->Release(); b = nullptr;

    MAKE_VS("VSFull", "vs_4_0", vsFull);
    MAKE_PS("PSDown", "ps_4_0", psDown);
    MAKE_PS("PSBlur", "ps_4_0", psBlur);
    MAKE_VS("VSShape", "vs_4_0", vsShape);
    MAKE_PS("PSShape", "ps_4_0", psShape);
    MAKE_VS("VSTxt", "vs_4_0", vsTxt);
    MAKE_PS("PSTxt", "ps_4_0", psTxt);
#undef MAKE_VS
#undef MAKE_PS
    if (!G.vsFull || !G.psDown || !G.psBlur || !G.vsShape || !G.psShape ||
        !G.vsTxt || !G.psTxt || !G.txtLayout) return false;

    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = (sizeof(CbData) + 15) & ~15u;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(G.dev->CreateBuffer(&bd, nullptr, &G.cb))) return false;

    bd.ByteWidth = 6 * sizeof(TxtVert);
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    if (FAILED(G.dev->CreateBuffer(&bd, nullptr, &G.txtVb))) return false;

    D3D11_BLEND_DESC bdesc = {};
    bdesc.RenderTarget[0].BlendEnable = TRUE;
    bdesc.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bdesc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bdesc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bdesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bdesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bdesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bdesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(G.dev->CreateBlendState(&bdesc, &G.blend))) return false;

    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.ScissorEnable = TRUE;
    rd.DepthClipEnable = TRUE;
    if (FAILED(G.dev->CreateRasterizerState(&rd, &G.rs))) return false;

    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(G.dev->CreateSamplerState(&sd, &G.samp))) return false;

    if (!CreateAtlas()) return false;
    G.inited = true;
    return true;
}

void GpuGlassShutdown() {
    ReleaseAttached();
    SafeRelease(G.atlasSrv);
    SafeRelease(G.atlasTex);
    SafeRelease(G.samp);
    SafeRelease(G.rs);
    SafeRelease(G.blend);
    SafeRelease(G.txtVb);
    SafeRelease(G.cb);
    SafeRelease(G.txtLayout);
    SafeRelease(G.psTxt); SafeRelease(G.vsTxt);
    SafeRelease(G.psShape); SafeRelease(G.vsShape);
    SafeRelease(G.psBlur); SafeRelease(G.psDown); SafeRelease(G.vsFull);
    SafeRelease(G.ctx);
    SafeRelease(G.dev);
    G.inited = false;
}

bool GpuGlassAttach(HWND hwnd, int w, int h) {
    if (!GpuGlassInit()) return false;
    GpuGlassDetach();
    if (w < 2) w = 2;
    if (h < 2) h = 2;
    G.hwnd = hwnd;
    G.W = w; G.H = h;
    G.hw = std::max(1, w / 2);
    G.hh = std::max(1, h / 2);

    if (!GpuCreateSwapChain(G.dev, hwnd, w, h, G.sc)) return false;
    if (FAILED(G.sc.sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&G.backTex))) { ReleaseAttached(); return false; }
    if (FAILED(G.dev->CreateRenderTargetView(G.backTex, nullptr, &G.backRtv))) { ReleaseAttached(); return false; }

    auto makeTex = [&](int tw, int th, DXGI_FORMAT fmt, UINT bind, ID3D11Texture2D** tex,
                       ID3D11ShaderResourceView** srv, ID3D11RenderTargetView** rtv) -> bool {
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = (UINT)tw; td.Height = (UINT)th;
        td.MipLevels = 1; td.ArraySize = 1;
        td.Format = fmt;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = bind;
        if (FAILED(G.dev->CreateTexture2D(&td, nullptr, tex))) return false;
        if ((bind & D3D11_BIND_SHADER_RESOURCE) && srv)
            if (FAILED(G.dev->CreateShaderResourceView(*tex, nullptr, srv))) return false;
        if ((bind & D3D11_BIND_RENDER_TARGET) && rtv)
            if (FAILED(G.dev->CreateRenderTargetView(*tex, nullptr, rtv))) return false;
        return true;
    };

    bool ok = true;
    ok = ok && makeTex(w, h, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_SHADER_RESOURCE,
                       &G.sceneTex, &G.sceneSrv, nullptr);
    ok = ok && makeTex(w, h, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_SHADER_RESOURCE,
                       &G.bgRaw, &G.bgRawSrv, nullptr);
    ok = ok && makeTex(G.hw, G.hh, DXGI_FORMAT_B8G8R8A8_UNORM,
                       D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET,
                       &G.halfA, &G.halfSrvA, &G.halfRtvA);
    ok = ok && makeTex(G.hw, G.hh, DXGI_FORMAT_B8G8R8A8_UNORM,
                       D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET,
                       &G.halfB, &G.halfSrvB, &G.halfRtvB);
    if (!ok) { ReleaseAttached(); return false; }
    G.attached = true;
    return true;
}

void GpuGlassDetach() {
    ReleaseAttached();
    G.hwnd = nullptr;
    G.W = G.H = 0;
}

bool GpuGlassBeginFrame() {
    if (!G.inited || !G.attached) return false;
    const float clear[4] = { 0, 0, 0, 0 };
    G.ctx->ClearRenderTargetView(G.backRtv, clear);
    G.ctx->OMSetRenderTargets(1, &G.backRtv, nullptr);
    D3D11_VIEWPORT vp = { 0, 0, (float)G.W, (float)G.H, 0, 1 };
    G.ctx->RSSetViewports(1, &vp);
    G.ctx->RSSetState(G.rs);
    SetScissorFull();
    const float bf[4] = { 0, 0, 0, 0 };
    G.ctx->OMSetBlendState(G.blend, bf, 0xFFFFFFFF);
    ID3D11SamplerState* sm[2] = { G.samp, G.samp };
    G.ctx->PSSetSamplers(0, 2, sm);
    G.snapValid = false;
    return true;
}

bool GpuGlassUploadBackdrop(const uint8_t* bgra, int w, int h) {
    if (!G.inited || !G.attached || !bgra) return false;
    if (w != G.W || h != G.H) return false;
    G.ctx->UpdateSubresource(G.bgRaw, 0, nullptr, bgra, (UINT)w * 4, 0);

    // 1) 降采样 + 鲜艳度 → halfA（半分辨率）
    CbData cb = {};
    cb.screen[0] = (float)G.W; cb.screen[1] = (float)G.H;
    cb.screen[2] = 1.0f / (float)G.W; cb.screen[3] = 1.0f / (float)G.H;
    UploadCB(cb);
    DrawFullscreen(G.halfRtvA, G.psDown, G.bgRawSrv);

    // 2) 盒式模糊 2×(H,V)，半径 9（与 CPU BackdropPrepare 一致）
    const float su = 1.0f / (float)G.hw, sv = 1.0f / (float)G.hh;
    for (int pass = 0; pass < 2; ++pass) {
        cb = {};
        cb.screen[0] = (float)G.W; cb.screen[1] = (float)G.H;
        cb.screen[2] = 1.0f / (float)G.W; cb.screen[3] = 1.0f / (float)G.H;
        cb.blurP[0] = su; cb.blurP[1] = 0.0f;
        UploadCB(cb);
        DrawFullscreen(G.halfRtvB, G.psBlur, G.halfSrvA);

        cb.blurP[0] = 0.0f; cb.blurP[1] = sv;
        UploadCB(cb);
        DrawFullscreen(G.halfRtvA, G.psBlur, G.halfSrvB);
    }
    // 恢复主渲染目标（BeginFrame 已清屏，这里重新绑定并再次清屏）
    const float clear[4] = { 0, 0, 0, 0 };
    G.ctx->ClearRenderTargetView(G.backRtv, clear);
    G.ctx->OMSetRenderTargets(1, &G.backRtv, nullptr);
    D3D11_VIEWPORT vp = { 0, 0, (float)G.W, (float)G.H, 0, 1 };
    G.ctx->RSSetViewports(1, &vp);
    G.ctx->RSSetState(G.rs);
    SetScissorFull();
    G.bgReady = true;
    return true;
}

void GpuGlassDrawCard(const GpuShape& card) {
    if (!G.inited || !G.attached || !G.bgReady) return;
    G.ctx->OMSetRenderTargets(1, &G.backRtv, nullptr);
    D3D11_VIEWPORT vp = { 0, 0, (float)G.W, (float)G.H, 0, 1 };
    G.ctx->RSSetViewports(1, &vp);
    DrawOneShape(card, true);
}

void GpuGlassSubmit(const GpuShape* shapes, int count) {
    if (!G.inited || !G.attached || !shapes || count <= 0) return;
    G.ctx->OMSetRenderTargets(1, &G.backRtv, nullptr);
    D3D11_VIEWPORT vp = { 0, 0, (float)G.W, (float)G.H, 0, 1 };
    G.ctx->RSSetViewports(1, &vp);
    G.ctx->RSSetState(G.rs);
    SetScissorFull();
    for (int i = 0; i < count; ++i) DrawOneShape(shapes[i], false);
}

void GpuGlassSnapshot() {
    if (!G.inited || !G.attached || !G.backTex || !G.sceneTex) return;
    G.ctx->CopyResource(G.sceneTex, G.backTex);
    G.snapValid = true;
}

void GpuGlassDrawText(GpuTextCache* cache, const uint8_t* cov, int cw, int ch,
                      int x, int y, uint32_t argb, const RECT* clip) {
    if (!G.inited || !G.attached || !cache || !cov || cw <= 0 || ch <= 0) return;
    if (!G.atlasTex || !G.atlasSrv) return;

    if (cache->gen != G.atlasGen || cache->ax < 0 || cache->ay < 0) {
        // 分配图集区域
        if (cw > kAtlasW || ch > kAtlasH) return;
        if (G.atlasX + cw > kAtlasW) {
            G.atlasX = 0;
            G.atlasY += G.atlasRowH + 1;
            G.atlasRowH = 0;
        }
        if (G.atlasY + ch > kAtlasH) {
            G.atlasGen++;
            G.atlasX = 0; G.atlasY = 0; G.atlasRowH = 0;
        }
        const int ax = G.atlasX, ay = G.atlasY;
        G.atlasX += cw + 1;
        if (ch > G.atlasRowH) G.atlasRowH = ch;

        // 上传子区域（行跨度 256 字节对齐）
        const int stride = (cw + 255) & ~255;
        G.atlasStaging.resize((size_t)stride * ch);
        for (int j = 0; j < ch; ++j)
            std::memcpy(&G.atlasStaging[(size_t)j * stride], cov + (size_t)j * cw, (size_t)cw);
        D3D11_BOX box = { (UINT)ax, (UINT)ay, 0, (UINT)(ax + cw), (UINT)(ay + ch), 1 };
        G.ctx->UpdateSubresource(G.atlasTex, 0, &box, G.atlasStaging.data(), (UINT)stride, 0);
        cache->gen = G.atlasGen;
        cache->ax = ax;
        cache->ay = ay;
    }

    G.ctx->OMSetRenderTargets(1, &G.backRtv, nullptr);
    D3D11_VIEWPORT vp = { 0, 0, (float)G.W, (float)G.H, 0, 1 };
    G.ctx->RSSetViewports(1, &vp);
    G.ctx->RSSetState(G.rs);
    if (clip) {
        D3D11_RECT rc = { clip->left, clip->top, clip->right, clip->bottom };
        rc.left = std::max(0L, rc.left); rc.top = std::max(0L, rc.top);
        rc.right = std::min((LONG)G.W, rc.right); rc.bottom = std::min((LONG)G.H, rc.bottom);
        if (rc.right <= rc.left || rc.bottom <= rc.top) { SetScissorFull(); return; }
        G.ctx->RSSetScissorRects(1, &rc);
    } else {
        SetScissorFull();
    }

    CbData cb = {};
    cb.screen[0] = (float)G.W; cb.screen[1] = (float)G.H;
    cb.screen[2] = 1.0f / (float)G.W; cb.screen[3] = 1.0f / (float)G.H;
    UploadCB(cb);
    ID3D11Buffer* cbs = G.cb;
    G.ctx->VSSetConstantBuffers(0, 1, &cbs);

    const float r = ((argb >> 16) & 0xFF) / 255.0f;
    const float g = ((argb >> 8) & 0xFF) / 255.0f;
    const float b = (argb & 0xFF) / 255.0f;
    const float a = ((argb >> 24) & 0xFF) / 255.0f;
    const float u0 = (float)cache->ax / (float)kAtlasW;
    const float v0 = (float)cache->ay / (float)kAtlasH;
    const float u1 = (float)(cache->ax + cw) / (float)kAtlasW;
    const float v1 = (float)(cache->ay + ch) / (float)kAtlasH;
    const float x0 = (float)x, y0 = (float)y;
    const float x1 = x0 + cw, y1 = y0 + ch;
    TxtVert v[6] = {
        { x0, y0, u0, v0, r, g, b, a },
        { x1, y0, u1, v0, r, g, b, a },
        { x0, y1, u0, v1, r, g, b, a },
        { x1, y0, u1, v0, r, g, b, a },
        { x1, y1, u1, v1, r, g, b, a },
        { x0, y1, u0, v1, r, g, b, a },
    };
    D3D11_MAPPED_SUBRESOURCE ms = {};
    if (FAILED(G.ctx->Map(G.txtVb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) { SetScissorFull(); return; }
    std::memcpy(ms.pData, v, sizeof(v));
    G.ctx->Unmap(G.txtVb, 0);

    G.ctx->IASetInputLayout(G.txtLayout);
    G.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    UINT stride = sizeof(TxtVert), offset = 0;
    ID3D11Buffer* vb = G.txtVb;
    G.ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
    G.ctx->VSSetShader(G.vsTxt, nullptr, 0);
    G.ctx->PSSetShader(G.psTxt, nullptr, 0);
    ID3D11ShaderResourceView* srvs[2] = { G.sceneSrv, G.atlasSrv };
    G.ctx->PSSetShaderResources(0, 2, srvs);
    G.ctx->Draw(6, 0);
    if (clip) SetScissorFull();
}

void GpuGlassPresent() {
    if (!G.inited || !G.attached || !G.sc.sc) return;
    G.sc.sc->Present(0, 0);
}
