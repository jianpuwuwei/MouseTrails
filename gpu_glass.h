// ============================================================================
// gpu_glass.h —— 液态玻璃设置面板的 GPU 渲染器（D3D11 + DirectComposition）
//
// 管线（全部在 GPU 上完成）：
//   1. 上传 CPU 抓取到的窗口背后画面（bgRaw 纹理）
//   2. 半分辨率鲜艳度(vibrancy 1.5) + 可分离盒式模糊(≈sigma 9) → bgBlur
//   3. 卡片全屏着色器：圆角矩形 SDF + 外阴影 + 边缘折射/7 采样色散 + 高光/环境光/内阴影/表面色
//   4. 纯色填充/外阴影：SDF 抗锯齿圆角矩形四边（无顶点缓冲，SV_VertexID 生成）
//   5. CopyResource 快照 → 小玻璃控件着色器采样快照（含局部模糊）做玻璃效果
//   6. 文字：GDI 光栅覆盖率缓存图集纹理 + 四边形混合（GP U 合成）
//   7. 交换链 Present（预乘 alpha，DirectComposition 合成到窗口）
// ============================================================================
#pragma once
#include <windows.h>
#include <cstdint>
#include "gpu_d3d.h"

// 文字覆盖率缓存对应的图集记录（由调用方缓存的 TextCov 持有）
struct GpuTextCache {
    int gen = -1;      // 图集代次（满后重置时递增）
    int ax = 0, ay = 0;
};

// 形状（像素坐标，窗口左上角为原点）
struct GpuShape {
    int   type = 0;              // 0 = 纯色圆角矩形, 1 = 外阴影, 2 = 玻璃
    float x = 0, y = 0, w = 0, h = 0, radius = 0;
    uint32_t argb = 0;           // type0: 直通 ARGB 颜色; type2: surface 直通 ARGB；type1: 仅用 A 不用
    float blur = 0;              // type1: 阴影模糊半径; type2: 折射高度 refractionHeight
    float alpha = 0;             // type1: 阴影强度; type2: 高光强度 highlightAlpha
    float refractionAmount = 0;  // type2: 折射偏移量
    float ambientIntensity = 0;  // type2: 环境光强度
    float innerShadowRadius = 0; // type2: 内阴影半径
    float innerShadowAlpha = 0;  // type2: 内阴影强度
    int   chromatic = 0;         // type2: 是否 7 采样色散
    float outerShadowBlur = 0;   // type2: 外阴影模糊半径（卡片用）
    float outerShadowAlpha = 0;  // type2: 外阴影强度（卡片用）
};

bool GpuGlassInit();
void GpuGlassShutdown();
bool GpuGlassAvailable();

// 给玻璃面板窗口创建合成交换链（窗口须 WS_EX_NOREDIRECTIONBITMAP，且不透明分层）
bool GpuGlassAttach(HWND hwnd, int w, int h);
void GpuGlassDetach();

// 开始一帧：绑定交换链后备缓冲并清空为透明
bool GpuGlassBeginFrame();
// 上传原始背景（BGRA，w*h*4，alpha 忽略）并完成 GPU 鲜艳度 + 模糊
bool GpuGlassUploadBackdrop(const uint8_t* bgra, int w, int h);

// 绘制玻璃卡片（全屏 pass；采样 bgBlur，含外阴影）
void GpuGlassDrawCard(const GpuShape& card);
// 绘制一批形状（type 0/1 填充与阴影；type 2 为采样 sceneSnap 的小玻璃元素）
void GpuGlassSubmit(const GpuShape* shapes, int count);
// 把当前已绘制的画面拷贝到 sceneSnap（供后续小玻璃控件采样）
void GpuGlassSnapshot();

// 文字：cov 为 cw*ch 的 8 位覆盖率（GDI 光栅结果），按 argb 颜色在 (x,y) 绘制；clip 可为 nullptr
void GpuGlassDrawText(GpuTextCache* cache, const uint8_t* cov, int cw, int ch,
                      int x, int y, uint32_t argb, const RECT* clip);

void GpuGlassPresent();
