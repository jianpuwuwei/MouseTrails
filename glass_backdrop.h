// ============================================================================
// glass_backdrop.h —— 抓取窗口背后的画面（CPU 抓屏，供 GPU 玻璃着色器采样）
// ============================================================================
#pragma once
#include <windows.h>
#include <cstdint>
#include <vector>

// 32 位 BGRA 画布（内存顺序 B,G,R,A）
struct GImage {
    int w = 0, h = 0;
    std::vector<uint8_t> px;
    void Resize(int nw, int nh) {
        w = nw; h = nh;
        px.assign((size_t)w * h * 4, 0);
    }
    const uint8_t* At(int x, int y) const { return &px[((size_t)y * w + x) * 4]; }
};

// 抓取屏幕 (x,y,w,h) 区域；抓取瞬间把 self 设为 WDA_EXCLUDEFROMCAPTURE，
// 这样抓到的是窗口背后的桌面/壁纸/其它窗口，而不是玻璃窗口自己，抓完立即恢复。
bool BackdropCapture(HWND self, int x, int y, int w, int h, GImage& out);

// 直通 alpha 的 ARGB 打包：a/r/g/b 为 0..1
inline uint32_t PackArgb(float a, float r, float g, float b) {
    auto c = [](float v) -> uint32_t {
        if (v < 0) v = 0;
        if (v > 1) v = 1;
        return (uint32_t)(v * 255.0f + 0.5f);
    };
    return (c(a) << 24) | (c(r) << 16) | (c(g) << 8) | c(b);
}
