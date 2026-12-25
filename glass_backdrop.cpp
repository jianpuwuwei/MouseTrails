// ============================================================================
// glass_backdrop.cpp —— 抓取窗口背后的画面（CPU 抓屏；玻璃效果由 gpu_glass 在 GPU 上完成）
// ============================================================================
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstring>
#include "glass_backdrop.h"

namespace {
struct GrabCache {
    HDC mem = nullptr;
    HBITMAP bmp = nullptr;
    void* bits = nullptr;
    int w = 0, h = 0;
};
GrabCache g_grab;
}

bool BackdropCapture(HWND self, int x, int y, int w, int h, GImage& out) {
    if (w <= 0 || h <= 0) return false;
    out.Resize(w, h);

    HDC scr = GetDC(nullptr);
    if (!scr) return false;

    if (g_grab.w != w || g_grab.h != h || !g_grab.mem) {
        if (g_grab.bmp) { DeleteObject(g_grab.bmp); g_grab.bmp = nullptr; }
        if (g_grab.mem) { DeleteDC(g_grab.mem); g_grab.mem = nullptr; }
        BITMAPINFO bi = {};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        g_grab.bmp = CreateDIBSection(scr, &bi, DIB_RGB_COLORS, &g_grab.bits, nullptr, 0);
        g_grab.mem = CreateCompatibleDC(scr);
        if (g_grab.bmp) SelectObject(g_grab.mem, g_grab.bmp);
        g_grab.w = w; g_grab.h = h;
    }

    if (self) SetWindowDisplayAffinity(self, (DWORD)0x11 /*WDA_EXCLUDEFROMCAPTURE*/);
    BOOL ok = FALSE;
    if (g_grab.mem && g_grab.bits) {
        ok = BitBlt(g_grab.mem, 0, 0, w, h, scr, x, y, SRCCOPY);
        GdiFlush();
        if (ok) {
            std::memcpy(out.px.data(), g_grab.bits, (size_t)w * h * 4);
            for (size_t i = 3; i < out.px.size(); i += 4) out.px[i] = 255;
        }
    }
    if (self) SetWindowDisplayAffinity(self, (DWORD)0 /*WDA_NONE*/);
    ReleaseDC(nullptr, scr);
    return ok != FALSE;
}
