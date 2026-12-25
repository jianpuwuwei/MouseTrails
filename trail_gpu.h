// ============================================================================
// trail_gpu.h —— 鼠标轨迹 GPU 绘制（D3D11 + DirectComposition 透明覆盖层）
//
// 输入为 trail_sim 生成的图元列表（虚拟屏物理像素坐标），本模块负责：
//   图元 → 三角形顶点（预乘 alpha）→ MSAA 渲染 → Resolve 到合成交换链呈现出透明层
// 轨迹效果本身（两遍描边/圆头/粒子的颜色、宽度、混合顺序）完全在 trail_sim 中按 jc 还原。
// ============================================================================
#pragma once
#include <windows.h>
#include <vector>
#include "trail_sim.h"
#include "gpu_d3d.h"

class TrailGpu {
public:
    bool Init(HWND hwnd, int w, int h);
    bool Resize(int w, int h);
    void Shutdown();
    // 提交一帧；prims 为空且上一帧也为空时不重绘/不呈现（空闲零开销）。
    void Render(const std::vector<TrailPrim>& prims, float vsX, float vsY, int vsW, int vsH);
    // 已呈现过一帧全透明内容：渲染线程可据此进入空闲休眠
    bool IsIdle() const { return !prevContent_ && presentedOnce_; }
private:
    void ReleaseTargets();
    bool CreateTargets();

    HWND hwnd_ = nullptr;
    int  w_ = 0, h_ = 0;
    ID3D11Device* dev_ = nullptr;
    ID3D11DeviceContext* ctx_ = nullptr;
    ID3D11VertexShader* vs_ = nullptr;
    ID3D11PixelShader* ps_ = nullptr;
    ID3D11InputLayout* layout_ = nullptr;
    ID3D11Buffer* cb_ = nullptr;
    ID3D11Buffer* vb_ = nullptr;
    size_t vbCap_ = 0;
    ID3D11BlendState* blend_ = nullptr;
    ID3D11RasterizerState* rs_ = nullptr;
    GpuSwapChain sc_;
    ID3D11Texture2D* backTex_ = nullptr;
    ID3D11RenderTargetView* backRtv_ = nullptr;
    ID3D11Texture2D* msaaTex_ = nullptr;
    ID3D11RenderTargetView* msaaRtv_ = nullptr;
    bool msaa_ = false;
    bool prevContent_ = false;      // 上一帧是否有图元
    bool presentedOnce_ = false;    // 是否已呈现过至少一帧（保证初始透明）
};
