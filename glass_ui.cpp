// ============================================================================
// glass_ui.cpp —— 液态玻璃设置面板（AndroidLiquidGlass-KMP / Backdrop 风格）
//
// 界面参照 Kyant0/AndroidLiquidGlass（kmp 分支 backdrop 库）的示例与组件重写：
//   · 整块亮色玻璃卡片（背景模糊 + 鲜艳度 + 边缘折射/色散 + 高光/内阴影）
//   · LiquidSlider 风格滑块：6px 胶囊轨道 + 蓝色进度 + 40×24 玻璃胶囊拇指（按下折射/放大）
//   · LiquidToggle 风格开关：56×24 胶囊轨道（灰→绿）+ 34×20 玻璃滑块（可拖动、滑动动画）
//   · 胶囊分段预设、色块按钮、圆角输入框（自绘编辑/光标/粘贴/按键）、蓝色胶囊按钮
//   · 文字颜色随背后画面平均亮度自适应（对应库的 Adaptive Luminance）
//
// 界面所有绘制（玻璃背景/卡片/控件/阴影/文字）都通过 gpu_glass 在 GPU（D3D11 +
// DirectComposition）上完成；CPU 只负责抓屏、布局、命中和文字覆盖率光栅（图集纹理源）。
// ============================================================================
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <algorithm>
#include <string>
#include <vector>
#include <unordered_map>
#include "glass_ui.h"
#include "panel_ids.h"
#include "glass_backdrop.h"
#include "gpu_glass.h"

namespace {

// ===================== 主题与尺寸常量 =====================
static const int WIN_W = 480;
static const int MARGIN = 12;            // 窗口四周留白（外阴影 / 折射）
static const int CARD_R = 30;            // 卡片圆角（对照库 RoundedRectangle(24~30dp)）

static const int TITLE_H = 52;
static const int SEC_H = 28;
static const int ROW_SLIDER_H = 46;
static const int ROW_TOGGLE_H = 32;
static const int ROW_PRESET_H = 38;
static const int ROW_EDIT_H = 56;
static const int ROW_STATUS_H = 20;
static const int BTN_H = 40;
static const int BTN_W = 132;

static const int THUMB_W = 40, THUMB_H = 24;   // 滑块拇指（库 LiquidSlider 40×24dp）
static const int TGL_W = 56, TGL_H = 24;       // 开关轨道（库 LiquidToggle 64×28dp 略缩）
static const int TGL_TW = 34, TGL_TH = 20;     // 开关滑块
static const int TGL_TRAVEL = TGL_W - TGL_TW - 4;   // 18

static const uint32_t C_ACCENT = 0xFF0091FF;   // 库深色主题强调蓝 #0091FF
static const uint32_t C_GREEN = 0xFF30D158;    // 库开关开启色 #30D158

enum {
    GK_SECTION = 0, GK_SLIDER, GK_TOGGLE, GK_PRESET, GK_COLOR, GK_EDIT, GK_STATUS, GK_BUTTON
};

struct Item {
    int id = 0;
    int kind = GK_SECTION;
    const wchar_t* label = L"";
    float minV = 0, maxV = 1, dispMul = 1;
    const wchar_t* fmt = L"%.0f";
    RECT rc = {};        // 行区域（命中/布局）
    RECT sub1 = {};      // SLIDER: 轨道胶囊 / TOGGLE: 轨道 / PRESET: 左段 / COLOR: 色块 / EDIT: 输入框 / BUTTON: 按钮
    RECT sub2 = {};      // PRESET: 右段
    RECT sub3 = {};      // SLIDER: 拇指中心行程左右界 / TOGGLE: 滑块左缘行程 / PRESET: 分段容器
    float f = 0;
    int iv = 0;
    bool b = false;
    COLORREF color = RGB(230, 30, 140);
    float anim = 0.0f;   // TOGGLE: 0..1；PRESET: 0=左段 1=右段（用于滑动动画）
    wchar_t text[256] = {};
};

struct Theme {
    uint32_t text = 0xFF1C1C1E;
    uint32_t text2 = 0xA33C3C43;
    uint32_t track = 0x4D787880;
    uint32_t segBg = 0x33787880;
    uint32_t editBg = 0x73FFFFFF;
    uint32_t editBgFocus = 0x94FFFFFF;
    uint32_t surface = 0x66FFFFFF;
    uint32_t pill = 0xC2FFFFFF;      // 分段选中胶囊
    float hlAlpha = 0.46f;
    float amb = 0.30f;
};

// 文本覆盖率缓存：字形光栅只做一次，之后由 GPU 图集纹理采样合成
struct TextCov {
    int w = 0, h = 0;
    std::vector<uint8_t> cov;   // 每像素覆盖率 0..255
    GpuTextCache gpu;           // GPU 图集位置
};

struct GlassCtx {
    HINSTANCE inst = nullptr;
    HWND hwnd = nullptr;
    GlassHost host = {};
    bool ready = false;

    std::vector<Item> items;
    std::wstring status;

    int W = WIN_W, H = 1000;
    RECT cardRc = {};
    RECT titleRc = {};
    RECT closeRc = {};

    // 交互状态
    int mx = 0, my = 0;
    bool tracking = false;
    bool down = false;
    int pressedId = 0;
    float press = 0.0f;
    int dragSlider = 0;
    int dragToggle = 0;
    float dragStartX = 0, dragStartFrac = 0;
    bool didDrag = false;
    bool pickDragging = false;     // 正在按住「拖到目标窗口」按钮拖拽识别

    // 动画定时器
    bool animTimerOn = false;
    ULONGLONG lastTick = 0;

    // 编辑框
    wchar_t editText[256] = {};
    int editLen = 0;
    int editCaret = 0;
    bool editFocus = false;
    bool caretOn = true;
    bool caretTimerOn = false;
    float editScroll = 0;

    // 背景（CPU 抓屏结果 + 探测用缓冲；玻璃效果全部在 GPU 上计算）
    GImage bgRaw, bgProbe;
    bool backdropDirty = true;
    bool bgCardValid = false;      // GPU 背景（鲜艳度+模糊）是否已与 bgRaw 同步
    bool renderPending = false;    // 是否已投递合并渲染消息
    bool moveTimerOn = false;      // 拖动窗口期间限制重抓背景频率
    int screenX = 0, screenY = 0;
    Theme th;
    bool darkText = true;
    float avgLum = 0.5f;
    std::unordered_map<std::wstring, TextCov> textCache;

    // 字体 / 文本光栅
    HFONT fTitle = nullptr, fSection = nullptr, fLabel = nullptr, fBold = nullptr, fSmall = nullptr;
    HDC measDc = nullptr;
    HDC trDc = nullptr;
    HBITMAP trBmp = nullptr;
    void* trBits = nullptr;
    int trW = 0, trH = 0;
    HBITMAP trOld = nullptr;
};

static GlassCtx G;

static void RenderFrame();   // 前向声明

// 定时器 ID
enum { TMR_ANIM = 1, TMR_BACKDROP = 2, TMR_CARET = 3, TMR_MOVE = 4 };
// 合并渲染消息：所有交互/动画只标脏并投递一次，避免高频消息堆叠造成卡顿
static const UINT WM_GLASS_RENDER = WM_APP + 0x61;
static void ScheduleRender() {
    if (!G.hwnd || G.renderPending) return;
    G.renderPending = true;
    PostMessageW(G.hwnd, WM_GLASS_RENDER, 0, 0);
}

// ===================== 基础工具 =====================
static bool InRc(const RECT& r, int x, int y) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

static inline float Clamp01(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }

static inline uint32_t LerpArgb(uint32_t c0, uint32_t c1, float t) {
    t = Clamp01(t);
    auto ch = [&](int sh) -> uint32_t {
        const float a = (float)((c0 >> sh) & 0xFF);
        const float b = (float)((c1 >> sh) & 0xFF);
        return (uint32_t)(a + (b - a) * t + 0.5f);
    };
    return (ch(24) << 24) | (ch(16) << 16) | (ch(8) << 8) | ch(0);
}

// ===================== 字体与文本光栅 =====================
static HFONT MakeFont(int px, int weight) {
    return CreateFontW(-px, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                       DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
}

static void CreateFonts() {
    G.fTitle = MakeFont(20, FW_SEMIBOLD);
    G.fSection = MakeFont(12, FW_SEMIBOLD);
    G.fLabel = MakeFont(13, FW_NORMAL);
    G.fBold = MakeFont(13, FW_SEMIBOLD);
    G.fSmall = MakeFont(11, FW_NORMAL);
    if (!G.measDc) G.measDc = CreateCompatibleDC(nullptr);
}

static bool TextRasterEnsure(int w, int h) {
    if (w < 8) w = 8;
    if (h < 8) h = 8;
    if (G.trDc && G.trW >= w && G.trH >= h) return true;
    int nw = std::max(w, 512);
    int nh = std::max(h, 48);
    if (G.trW > nw) nw = G.trW;
    if (G.trH > nh) nh = G.trH;
    if (G.trBmp) {
        if (G.trDc && G.trOld) SelectObject(G.trDc, G.trOld);
        DeleteObject(G.trBmp); G.trBmp = nullptr;
    }
    if (!G.trDc) G.trDc = CreateCompatibleDC(nullptr);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = nw;
    bi.bmiHeader.biHeight = -nh;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    G.trBmp = CreateDIBSection(G.trDc, &bi, DIB_RGB_COLORS, &G.trBits, nullptr, 0);
    if (!G.trBmp) return false;
    G.trOld = (HBITMAP)SelectObject(G.trDc, G.trBmp);
    G.trW = nw; G.trH = nh;
    return true;
}

// 取（并缓存）一行文字的覆盖率位图：字形光栅只做一次
static TextCov* GetTextCov(HFONT f, const wchar_t* s) {
    if (!f || !s || !*s || !G.measDc) return nullptr;
    std::wstring key;
    key.reserve(wcslen(s) + 12);
    key += std::to_wstring((unsigned long long)(uintptr_t)f);
    key += L'|';
    key += s;
    auto it = G.textCache.find(key);
    if (it != G.textCache.end()) return &it->second;

    HFONT of = (HFONT)SelectObject(G.measDc, f);
    RECT rc = { 0, 0, 4096, 200 };
    DrawTextW(G.measDc, s, -1, &rc, DT_CALCRECT | DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(G.measDc, of);
    const int mw = rc.right - rc.left;
    const int mh = rc.bottom - rc.top;

    TextCov tc;
    if (mw > 0 && mh > 0 && TextRasterEnsure(mw + 4, mh + 4)) {
        HDC dc = G.trDc;
        RECT blackRc = { 0, 0, mw + 4, mh + 4 };
        FillRect(dc, &blackRc, (HBRUSH)GetStockObject(BLACK_BRUSH));
        HFONT of2 = (HFONT)SelectObject(dc, f);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        RECT dr = { 0, 0, mw + 4, mh + 4 };
        DrawTextW(dc, s, -1, &dr, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);
        GdiFlush();
        SelectObject(dc, of2);
        tc.w = mw; tc.h = mh;
        tc.cov.resize((size_t)mw * mh);
        const uint8_t* base = (const uint8_t*)G.trBits;
        const int stride = G.trW * 4;
        for (int j = 0; j < mh; ++j) {
            const uint8_t* row = base + (size_t)j * stride;
            uint8_t* o = &tc.cov[(size_t)j * mw];
            for (int i = 0; i < mw; ++i) o[i] = row[i * 4 + 2];   // R 通道即覆盖率（白字黑底）
        }
    }
    if (G.textCache.size() > 1024) G.textCache.clear();
    auto ins = G.textCache.emplace(std::move(key), std::move(tc));
    return &ins.first->second;
}

// 测量文本宽度（单行，走覆盖率缓存）
static int TextWidth(HFONT f, const wchar_t* s) {
    TextCov* tc = GetTextCov(f, s);
    return tc ? tc->w : 0;
}

// 把一行文字交给 GPU 图集绘制（覆盖率纹理 + 预乘混合）
// align: 0=左对齐（x 为左边界）, 1=居中（x 为中心）, 2=右对齐（x 为右边界）
static void DrawTextGpu(HFONT f, const wchar_t* s, int x, int y, uint32_t argb,
                        int align, const RECT* clip) {
    TextCov* tc = GetTextCov(f, s);
    if (!tc || tc->w <= 0 || tc->h <= 0) return;
    int dx = x;
    if (align == 1) dx = x - tc->w / 2;
    else if (align == 2) dx = x - tc->w;
    GpuGlassDrawText(&tc->gpu, tc->cov.data(), tc->w, tc->h, dx, y, argb, clip);
}

// ===================== 布局 =====================
static Item& PushItem(const Item& it) {
    G.items.push_back(it);
    return G.items.back();
}

static void BuildLayout() {
    G.items.clear();
    const int L = MARGIN + 22;
    const int R = WIN_W - MARGIN - 22;
    int y = MARGIN + TITLE_H;

    G.titleRc = { L, MARGIN + 4, R - 40, MARGIN + 46 };
    G.closeRc = { R - 30, MARGIN + 12, R, MARGIN + 42 };

    auto section = [&](const wchar_t* name) {
        Item it;
        it.kind = GK_SECTION;
        it.label = name;
        it.rc = { L, y, R, y + SEC_H };
        PushItem(it);
        y += SEC_H;
    };
    auto slider = [&](int id, const wchar_t* name, float mn, float mx, float mul, const wchar_t* fmt) {
        Item it;
        it.id = id; it.kind = GK_SLIDER; it.label = name;
        it.minV = mn; it.maxV = mx; it.dispMul = mul; it.fmt = fmt;
        it.rc = { L, y, R, y + ROW_SLIDER_H };
        it.sub1 = { L, y + 29, R, y + 35 };            // 6px 胶囊轨道
        it.sub3 = { L + THUMB_W / 4, 0, R - THUMB_W / 4, 0 };  // 拇指中心行程（同库 clamp 到 1/4 处）
        PushItem(it);
        y += ROW_SLIDER_H;
    };
    auto toggle = [&](int id, const wchar_t* name) {
        Item it;
        it.id = id; it.kind = GK_TOGGLE; it.label = name;
        it.rc = { L, y, R, y + ROW_TOGGLE_H };
        const int ty = y + (ROW_TOGGLE_H - TGL_H) / 2;
        it.sub1 = { R - TGL_W, ty, R, ty + TGL_H };
        it.sub3 = { it.sub1.left + 2, 0, it.sub1.left + 2 + TGL_TRAVEL, 0 };
        PushItem(it);
        y += ROW_TOGGLE_H;
    };

    section(L"外观");
    {
        // 分段预设：右对齐两段胶囊 + 左侧色块按钮
        Item it;
        it.id = IDC_PRESET_COMBO; it.kind = GK_PRESET; it.label = L"颜色预设";
        it.rc = { L, y, R, y + ROW_PRESET_H };
        const int segW = 152, segH = 30;
        const int sx = R - segW, sy = y + (ROW_PRESET_H - segH) / 2;
        it.sub3 = { sx, sy, sx + segW, sy + segH };
        const int half = segW / 2;
        it.sub1 = { sx + 2, sy + 2, sx + half, sy + segH - 2 };
        it.sub2 = { sx + half, sy + 2, sx + segW - 2, sy + segH - 2 };
        PushItem(it);
        Item cb;
        cb.id = IDC_COLOR_BTN; cb.kind = GK_COLOR;
        cb.rc = it.rc;
        cb.sub1 = { sx - 10 - 28, y + (ROW_PRESET_H - 28) / 2, sx - 10, y + (ROW_PRESET_H - 28) / 2 + 28 };
        PushItem(cb);
        y += ROW_PRESET_H;
    }
    slider(IDC_HUESPEED_TRK, L"彩虹流速", 0, 360, 1, L"%.0f 度/秒");
    slider(IDC_OPACITY_TRK, L"不透明度", 20, 100, 0.01f, L"%.2f");
    slider(IDC_WIDTH_TRK, L"丝带粗细", 1, 40, 1, L"%.1f");

    section(L"轨迹");
    toggle(IDC_JOINT_CHK, L"圆形轨迹接头");
    toggle(IDC_SPARSE_CHK, L"稀疏点曲线插值");
    slider(IDC_MINDIST_TRK, L"曲线插值最小距离", 1, 30, 1, L"%.0f px");
    toggle(IDC_LOWFPS_CHK, L"低 FPS 曲线预测");
    toggle(IDC_PARTICLE_CHK, L"三角形粒子");
    slider(IDC_PSIZE_TRK, L"三角形粒子大小", 20, 400, 1, L"%.0f%%");
    toggle(IDC_GLOW_CHK, L"辉光");
    slider(IDC_TAIL_TRK, L"尾迹消散时间", 50, 2000, 1, L"%.0f ms");
    toggle(IDC_HIDECURSOR_CHK, L"光标隐藏时停用");

    section(L"采样与窗口");
    toggle(IDC_RAWINPUT_CHK, L"使用鼠标原始输入");
    toggle(IDC_CAPTURE_CHK, L"屏幕捕获时隐藏 (反截屏)");
    {
        Item it;
        it.id = IDC_BLACKLIST_EDT; it.kind = GK_EDIT; it.label = L"进程黑名单（分号分隔）";
        it.rc = { L, y, R, y + ROW_EDIT_H };
        it.sub1 = { L, y + 20, R, y + 20 + 34 };
        PushItem(it);
        y += ROW_EDIT_H;
    }
    {
        // 黑名单拖拽识别按钮：按住拖到目标窗口松开即可把该进程加入黑名单
        Item it;
        it.id = IDC_PICKWIN_BTN; it.kind = GK_BUTTON; it.label = L"按住拖到目标窗口识别并加入黑名单";
        it.rc = { L, y, R, y + 34 };
        it.sub1 = it.rc;
        PushItem(it);
        y += 40;
    }
    toggle(IDC_SHOWSTART_CHK, L"启动时显示设置窗口");
    toggle(IDC_AUTOSTART_CHK, L"开机自动启动");
    toggle(IDC_WINBAND_CHK, L"提升窗口层级 (UIAccess)");
    toggle(IDC_PRIORITY_CHK, L"高进程优先级");
    toggle(IDC_GLASS_UI_CHK, L"液态玻璃界面 (AndroidLiquidGlass-KMP)");
    {
        Item it;
        it.kind = GK_STATUS;
        it.rc = { L, y, R, y + ROW_STATUS_H };
        PushItem(it);
        y += ROW_STATUS_H;
    }
    {
        Item it;
        it.id = IDC_EXIT_BTN; it.kind = GK_BUTTON; it.label = L"退出程序";
        it.rc = { R - BTN_W, y + 2, R, y + 2 + BTN_H };
        it.sub1 = it.rc;
        PushItem(it);
        y += BTN_H + 2;
    }

    G.cardRc = { MARGIN, MARGIN, WIN_W - MARGIN, y + 14 };
    G.W = WIN_W;
    G.H = G.cardRc.bottom + MARGIN;
}

// ===================== 主题（随背景亮度自适应） =====================
static void ChooseTheme() {
    if (G.darkText) {
        G.th.text = 0xFF1C1C1E;
        G.th.text2 = 0xA33C3C43;
        G.th.track = 0x4D787880;
        G.th.segBg = 0x2E787880;
        G.th.editBg = 0x73FFFFFF;
        G.th.editBgFocus = 0x94FFFFFF;
        G.th.surface = 0x66FFFFFF;
        G.th.pill = 0xC4FFFFFF;
        G.th.hlAlpha = 0.46f;
        G.th.amb = 0.30f;
    } else {
        G.th.text = 0xFFF5F7FB;
        G.th.text2 = 0xA8E6EAF2;
        G.th.track = 0x42EBEBF5;
        G.th.segBg = 0x2EEBEBF5;
        G.th.editBg = 0x2EFFFFFF;
        G.th.editBgFocus = 0x47FFFFFF;
        G.th.surface = 0x2EFFFFFF;
        G.th.pill = 0x4DFFFFFF;
        G.th.hlAlpha = 0.34f;
        G.th.amb = 0.26f;
    }
}

// ===================== 编辑框辅助 =====================
static int EditPrefixWidth(int count) {
    if (count <= 0) return 0;
    wchar_t tmp[256];
    if (count > G.editLen) count = G.editLen;
    if (count > 255) count = 255;
    wcsncpy_s(tmp, G.editText, count);
    tmp[count] = 0;
    return TextWidth(G.fLabel, tmp);
}

static void StartCaretTimer() {
    if (!G.hwnd || G.caretTimerOn) return;
    G.caretTimerOn = SetTimer(G.hwnd, TMR_CARET, 530, nullptr) != 0;
    G.caretOn = true;
}
static void StopCaretTimer() {
    if (G.hwnd && G.caretTimerOn) KillTimer(G.hwnd, TMR_CARET);
    G.caretTimerOn = false;
    G.caretOn = false;
}

static void EditNotify() {
    G.editLen = (int)wcslen(G.editText);
    if (G.editCaret > G.editLen) G.editCaret = G.editLen;
    if (G.host.setText) G.host.setText(G.host.ctx, IDC_BLACKLIST_EDT, G.editText);
    if (G.host.changed) G.host.changed(G.host.ctx, IDC_BLACKLIST_EDT);
    G.caretOn = true;
    if (G.hwnd) {
        if (G.caretTimerOn) KillTimer(G.hwnd, TMR_CARET);
        G.caretTimerOn = SetTimer(G.hwnd, TMR_CARET, 530, nullptr) != 0;
    }
}

static bool EditInsert(wchar_t ch) {
    if (G.editLen >= 240 || G.editCaret > G.editLen) return false;
    for (int i = G.editLen; i >= G.editCaret; --i) G.editText[i + 1] = G.editText[i];
    G.editText[G.editCaret] = ch;
    G.editLen++;
    G.editCaret++;
    EditNotify();
    return true;
}

static void EditDeleteRange(int pos, int count) {
    if (pos < 0 || pos >= G.editLen || count <= 0) return;
    if (pos + count > G.editLen) count = G.editLen - pos;
    for (int i = pos; i + count <= G.editLen; ++i) G.editText[i] = G.editText[i + count];
    G.editLen -= count;
    EditNotify();
}

static void EditPaste() {
    if (!G.hwnd || !OpenClipboard(G.hwnd)) return;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    bool changed = false;
    if (h) {
        const wchar_t* s = (const wchar_t*)GlobalLock(h);
        if (s) {
            const int n = (int)wcslen(s);
            for (int i = 0; i < n && G.editLen < 240; ++i) {
                wchar_t c = s[i];
                if (c < 0x20 || c == 0x7F) continue;
                if (c == 0x3000) c = L' ';
                for (int j = G.editLen; j >= G.editCaret; --j) G.editText[j + 1] = G.editText[j];
                G.editText[G.editCaret] = c;
                G.editLen++;
                G.editCaret++;
                changed = true;
            }
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    if (changed) {
        EditNotify();
        ScheduleRender();
    }
}

static void UnfocusEdit() {
    if (G.editFocus) {
        G.editFocus = false;
        StopCaretTimer();
    }
}

// ===================== 动画 =====================
static float Ease(float cur, float target, float dt) {
    const float k = 1.0f - std::exp(-dt / 0.06f);
    float v = cur + (target - cur) * k;
    if (std::fabs(target - v) < 0.003f) v = target;
    return v;
}

static bool StepAnimations(float dt) {
    bool active = false;
    for (auto& it : G.items) {
        if (it.kind == GK_TOGGLE && G.dragToggle != it.id) {
            const float target = it.b ? 1.0f : 0.0f;
            it.anim = Ease(it.anim, target, dt);
            if (it.anim != target) active = true;
        } else if (it.kind == GK_PRESET) {
            const float target = it.iv == 0 ? 0.0f : 1.0f;
            it.anim = Ease(it.anim, target, dt);
            if (it.anim != target) active = true;
        }
    }
    const float pt = G.down ? 1.0f : 0.0f;
    G.press = Ease(G.press, pt, dt);
    if (G.press != pt) active = true;
    else if (!G.down) G.pressedId = 0;
    return active;
}

static void EnsureAnimTimer() {
    if (!G.hwnd || G.animTimerOn) return;
    G.lastTick = 0;
    G.animTimerOn = SetTimer(G.hwnd, TMR_ANIM, 15, nullptr) != 0;
}

// ===================== GPU 绘制 =====================
static GpuShape MakeFill(float x, float y, float w, float h, float r, uint32_t argb) {
    GpuShape s;
    s.type = 0;
    s.x = x; s.y = y; s.w = w; s.h = h; s.radius = r; s.argb = argb;
    return s;
}

static GpuShape MakeShadow(float x, float y, float w, float h, float r, float blur, float alpha) {
    GpuShape s;
    s.type = 1;
    s.x = x; s.y = y; s.w = w; s.h = h; s.radius = r;
    s.blur = blur;
    s.alpha = alpha;
    return s;
}

// 玻璃控件（阴影 + 玻璃成对追加，保持与 CPU 版一致的绘制顺序）
static void AddThumbGlass(std::vector<GpuShape>& out, float x, float y, float w, float h,
                          float press, float surfaceA) {
    const float rad = h * 0.5f;
    out.push_back(MakeShadow(x, y + 1.0f, w, h, rad, 5.0f, 0.20f + 0.10f * press));
    GpuShape g;
    g.type = 2;
    g.x = x; g.y = y; g.w = w; g.h = h; g.radius = rad;
    g.argb = PackArgb(surfaceA, 1, 1, 1);
    g.blur = 2.0f + 8.0f * press;            // refractionHeight
    g.alpha = 0.50f;                          // highlightAlpha
    g.refractionAmount = 3.0f + 9.0f * press;
    g.ambientIntensity = 0.16f;
    g.innerShadowRadius = 3.0f + 3.0f * press;
    g.innerShadowAlpha = 0.10f + 0.42f * press;
    g.chromatic = 1;
    out.push_back(g);
}

static void RenderFrame() {
    if (!G.hwnd) return;
    G.renderPending = false;
    RECT wr;
    GetWindowRect(G.hwnd, &wr);
    G.screenX = wr.left; G.screenY = wr.top;

    // 1. 抓取窗口背后的画面（只在需要时重新抓取）
    if (G.backdropDirty || G.bgRaw.w != G.W || G.bgRaw.h != G.H) {
        BackdropCapture(G.hwnd, G.screenX, G.screenY, G.W, G.H, G.bgRaw);
        G.backdropDirty = false;
        G.bgCardValid = false;
    }

    // 2. 背景像素变化时：平均亮度 → 自适应主题（GPU 上的鲜艳度/模糊由 UploadBackdrop 完成）
    bool needUpload = false;
    if (!G.bgCardValid) {
        double sum = 0; int cnt = 0;
        for (int y = MARGIN + 16; y < G.H - MARGIN - 16; y += 12) {
            for (int x = MARGIN + 16; x < G.W - MARGIN - 16; x += 12) {
                const uint8_t* p = G.bgRaw.At(x, y);
                sum += (0.2126 * p[2] + 0.7152 * p[1] + 0.0722 * p[0]) / 255.0;
                ++cnt;
            }
        }
        G.avgLum = cnt ? (float)(sum / cnt) : 0.5f;
        G.darkText = G.avgLum > 0.5f;
        ChooseTheme();
        G.bgCardValid = true;
        needUpload = true;
    }

    if (!GpuGlassBeginFrame()) return;
    if (needUpload) GpuGlassUploadBackdrop(G.bgRaw.px.data(), G.W, G.H);

    // 3. 玻璃卡片（全屏 pass：外阴影 + 折射/色散 + 高光 + 内阴影 + 表面色）
    {
        const RECT cr = G.cardRc;
        GpuShape card;
        card.type = 2;
        card.x = (float)cr.left; card.y = (float)cr.top;
        card.w = (float)(cr.right - cr.left); card.h = (float)(cr.bottom - cr.top);
        card.radius = (float)CARD_R;
        card.argb = G.th.surface;
        card.blur = 18.0f;
        card.alpha = G.th.hlAlpha;
        card.refractionAmount = 22.0f;
        card.ambientIntensity = G.th.amb;
        card.innerShadowRadius = 18.0f;
        card.innerShadowAlpha = 0.10f;
        card.chromatic = 1;
        card.outerShadowBlur = 12.0f;
        card.outerShadowAlpha = 0.30f;
        GpuGlassDrawCard(card);
    }

    // 4. 非玻璃的静态控件底色（轨道 / 填充 / 分段底 / 色块 / 输入框）
    std::vector<GpuShape> fills;
    fills.reserve(64);
    for (auto& it : G.items) {
        if (it.kind == GK_SLIDER) {
            const float t = Clamp01((it.f - it.minV) / std::max(1e-6f, it.maxV - it.minV));
            const float tx = (float)it.sub1.left;
            const float ty = (float)it.sub1.top;
            const float tw = (float)(it.sub1.right - it.sub1.left);
            fills.push_back(MakeFill(tx, ty, tw, 6.0f, 3.0f, G.th.track));
            const float fw = tw * t;
            if (fw > 2.0f) fills.push_back(MakeFill(tx, ty, fw, 6.0f, 3.0f, C_ACCENT));
        } else if (it.kind == GK_TOGGLE) {
            const uint32_t col = LerpArgb(G.th.track, C_GREEN, it.anim);
            fills.push_back(MakeFill((float)it.sub1.left, (float)it.sub1.top,
                                     (float)TGL_W, (float)TGL_H, (float)(TGL_H / 2), col));
        } else if (it.kind == GK_PRESET) {
            fills.push_back(MakeFill((float)it.sub3.left, (float)it.sub3.top,
                                     (float)(it.sub3.right - it.sub3.left),
                                     (float)(it.sub3.bottom - it.sub3.top),
                                     (float)((it.sub3.bottom - it.sub3.top) / 2), G.th.segBg));
            for (auto& cb : G.items) {
                if (cb.kind == GK_COLOR) {
                    fills.push_back(MakeShadow((float)cb.sub1.left, (float)cb.sub1.top + 1.0f,
                                               28.0f, 28.0f, 12.0f, 4.0f, 0.18f));
                    fills.push_back(MakeFill((float)(cb.sub1.left - 2), (float)(cb.sub1.top - 2),
                                             32.0f, 32.0f, 11.0f, 0x66FFFFFF));
                    const uint32_t cc = 0xFF000000u |
                                        ((uint32_t)GetRValue(cb.color) << 16) |
                                        ((uint32_t)GetGValue(cb.color) << 8) |
                                        (uint32_t)GetBValue(cb.color);
                    fills.push_back(MakeFill((float)cb.sub1.left, (float)cb.sub1.top,
                                             28.0f, 28.0f, 9.0f, cc));
                    fills.push_back(MakeFill((float)cb.sub1.left + 5.0f, (float)cb.sub1.top + 3.0f,
                                             18.0f, 3.0f, 1.5f, 0x33FFFFFF));
                }
            }
        } else if (it.kind == GK_EDIT) {
            const RECT& f = it.sub1;
            const float w = (float)(f.right - f.left), h = (float)(f.bottom - f.top);
            if (G.editFocus)
                fills.push_back(MakeFill((float)f.left - 2.0f, (float)f.top - 2.0f,
                                         w + 4.0f, h + 4.0f, h / 2 + 2.0f, 0xDD0091FF));
            fills.push_back(MakeFill((float)f.left, (float)f.top, w, h, h / 2,
                                     G.editFocus ? G.th.editBgFocus : G.th.editBg));
        }
    }
    GpuGlassSubmit(fills.data(), (int)fills.size());

    // 快照当前画面：后续小玻璃控件采样快照做玻璃折射（对应原 CPU 版对背景的局部模糊）
    GpuGlassSnapshot();

    // 5. 玻璃控件：滑块拇指 / 开关滑块 / 分段选中胶囊 / 退出按钮 / 关闭圆钮
    std::vector<GpuShape> overlay;
    overlay.reserve(40);
    for (auto& it : G.items) {
        const float p = (G.pressedId == it.id) ? G.press : 0.0f;
        if (it.kind == GK_SLIDER) {
            const float t = Clamp01((it.f - it.minV) / std::max(1e-6f, it.maxV - it.minV));
            const float cx = (float)it.sub3.left + (float)(it.sub3.right - it.sub3.left) * t;
            const float cy = (float)it.sub1.top + 3.0f;
            const float sc = 1.0f + 0.26f * p;
            const float tw = THUMB_W * sc, th = THUMB_H * sc;
            AddThumbGlass(overlay, cx - tw * 0.5f, cy - th * 0.5f, tw, th, p, 1.0f - 0.28f * p);
        } else if (it.kind == GK_TOGGLE) {
            const float tx = (float)it.sub3.left + (float)TGL_TRAVEL * it.anim;
            const float ty = (float)it.sub1.top + 2.0f;
            const float sc = 1.0f + 0.22f * p;
            const float tw = TGL_TW * sc, th = TGL_TH * sc;
            AddThumbGlass(overlay, tx + TGL_TW * 0.5f - tw * 0.5f, ty + TGL_TH * 0.5f - th * 0.5f,
                          tw, th, p, 1.0f - 0.22f * p);
        } else if (it.kind == GK_PRESET) {
            const float innerW = (float)(it.sub3.right - it.sub3.left) - 4.0f;
            const float x = (float)it.sub3.left + 2.0f + (innerW / 2.0f) * it.anim;
            const float w = innerW / 2.0f;
            const float y = (float)it.sub3.top + 2.0f;
            const float h = (float)(it.sub3.bottom - it.sub3.top) - 4.0f;
            overlay.push_back(MakeShadow(x, y + 1.0f, w, h, h * 0.5f, 4.0f, 0.16f));
            GpuShape g;
            g.type = 2;
            g.x = x; g.y = y; g.w = w; g.h = h; g.radius = h * 0.5f;
            g.argb = G.th.pill;
            g.blur = 3.0f;
            g.alpha = 0.55f;
            g.refractionAmount = 4.0f;
            g.ambientIntensity = 0.15f;
            overlay.push_back(g);
        } else if (it.kind == GK_BUTTON) {
            const RECT& b = it.sub1;
            const float w = (float)(b.right - b.left), h = (float)(b.bottom - b.top);
            overlay.push_back(MakeShadow((float)b.left, (float)b.top + 2.0f, w, h, h * 0.5f, 8.0f, 0.24f));
            GpuShape g;
            g.type = 2;
            g.x = (float)b.left; g.y = (float)b.top; g.w = w; g.h = h; g.radius = h * 0.5f;
            g.argb = PackArgb(0.93f - 0.10f * p, 0.0f, 0.57f, 1.0f);
            g.blur = 5.0f + 3.0f * p;
            g.alpha = 0.45f;
            g.refractionAmount = 7.0f + 4.0f * p;
            g.ambientIntensity = 0.22f;
            g.innerShadowRadius = 6.0f;
            g.innerShadowAlpha = 0.08f + 0.20f * p;
            g.chromatic = 1;
            overlay.push_back(g);
        }
    }
    {
        const bool cPressed = (G.pressedId == -1) && G.down;
        const float p = cPressed ? G.press : 0.0f;
        const float x = (float)G.closeRc.left, y = (float)G.closeRc.top;
        const float w = (float)(G.closeRc.right - G.closeRc.left);
        const float h = (float)(G.closeRc.bottom - G.closeRc.top);
        overlay.push_back(MakeShadow(x, y + 1.0f, w, h, w * 0.5f, 4.0f, 0.18f));
        GpuShape g;
        g.type = 2;
        g.x = x; g.y = y; g.w = w; g.h = h; g.radius = w * 0.5f;
        g.argb = G.darkText ? PackArgb(0.45f + 0.15f * p, 1, 1, 1)
                            : PackArgb(0.16f + 0.12f * p, 1, 1, 1);
        g.blur = 3.0f;
        g.alpha = 0.50f;
        g.refractionAmount = 4.0f;
        g.ambientIntensity = 0.18f;
        overlay.push_back(g);
    }
    GpuGlassSubmit(overlay.data(), (int)overlay.size());

    // 6. 文本（GPU 图集纹理混合；caret 记录后在文本之后绘制）
    DrawTextGpu(G.fTitle, L"鼠标轨迹", G.titleRc.left, G.titleRc.top, G.th.text, 0, nullptr);
    DrawTextGpu(G.fSmall, L"by B站 简朴无谓", G.titleRc.left, G.titleRc.top + 25,
                G.th.text2, 0, nullptr);
    DrawTextGpu(G.fBold, L"×", (G.closeRc.left + G.closeRc.right) / 2,
                G.closeRc.top + (G.closeRc.bottom - G.closeRc.top - 21) / 2, G.th.text, 1, nullptr);

    int caretCx = -1, caretTop = 0, caretH = 0;
    for (auto& it : G.items) {
        switch (it.kind) {
        case GK_SECTION:
            DrawTextGpu(G.fSection, it.label, it.rc.left + 2, it.rc.top + (SEC_H - 16) / 2,
                        G.th.text2, 0, nullptr);
            break;
        case GK_SLIDER: {
            const int ly = it.rc.top + 1;
            DrawTextGpu(G.fLabel, it.label, it.rc.left, ly, G.th.text, 0, nullptr);
            wchar_t vb[64] = {};
            _snwprintf_s(vb, _countof(vb), _TRUNCATE, it.fmt, it.f * it.dispMul);
            DrawTextGpu(G.fLabel, vb, it.rc.right, ly, G.th.text2, 2, nullptr);
            break;
        }
        case GK_TOGGLE:
            DrawTextGpu(G.fLabel, it.label, it.rc.left, it.rc.top + (ROW_TOGGLE_H - 18) / 2,
                        G.th.text, 0, nullptr);
            break;
        case GK_PRESET: {
            DrawTextGpu(G.fLabel, it.label, it.rc.left, it.rc.top + (ROW_PRESET_H - 18) / 2,
                        G.th.text, 0, nullptr);
            const int cy = it.sub3.top + (it.sub3.bottom - it.sub3.top - 18) / 2;
            const uint32_t c0 = (it.iv == 0) ? G.th.text : G.th.text2;
            const uint32_t c1 = (it.iv == 1) ? G.th.text : G.th.text2;
            DrawTextGpu(G.fBold, L"彩虹流动", (it.sub1.left + it.sub1.right) / 2, cy, c0, 1, &it.sub1);
            DrawTextGpu(G.fBold, L"单色", (it.sub2.left + it.sub2.right) / 2, cy, c1, 1, &it.sub2);
            break;
        }
        case GK_EDIT: {
            DrawTextGpu(G.fLabel, it.label, it.rc.left, it.rc.top + 1, G.th.text, 0, nullptr);
            const RECT& f = it.sub1;
            const int innerW = (f.right - f.left) - 28;
            const int caretW = EditPrefixWidth(G.editCaret);
            if (caretW - (int)G.editScroll > innerW) G.editScroll = (float)(caretW - innerW + 4);
            if (caretW - (int)G.editScroll < 0) G.editScroll = (float)caretW;
            if (G.editScroll < 0) G.editScroll = 0;
            RECT clip = { f.left + 10, f.top + 1, f.right - 10, f.bottom };
            const int tx = f.left + 14 - (int)G.editScroll;
            const int ty = f.top + (f.bottom - f.top - 18) / 2;
            if (G.editLen > 0) {
                DrawTextGpu(G.fLabel, G.editText, tx, ty, G.th.text, 0, &clip);
            } else {
                DrawTextGpu(G.fLabel, L"输入进程名，用 ; 分隔", tx, ty, G.th.text2, 0, &clip);
            }
            if (G.editFocus && G.caretOn) {
                int cx = tx + caretW;
                if (cx < clip.left) cx = clip.left;
                if (cx > clip.right - 2) cx = clip.right - 2;
                caretCx = cx;
                caretTop = f.top + 8;
                caretH = (f.bottom - f.top) - 16;
            }
            break;
        }
        case GK_STATUS:
            if (!G.status.empty())
                DrawTextGpu(G.fSmall, G.status.c_str(), it.rc.left + 2, it.rc.top + 2, G.th.text2, 0, &it.rc);
            break;
        case GK_BUTTON: {
            const wchar_t* lbl = (it.id == IDC_PICKWIN_BTN && G.pickDragging)
                                     ? L"松开鼠标识别目标窗口…" : it.label;
            DrawTextGpu(G.fBold, lbl, (it.sub1.left + it.sub1.right) / 2,
                        it.sub1.top + (it.sub1.bottom - it.sub1.top - 18) / 2, 0xFFFFFFFF, 1, &it.sub1);
            break;
        }
        default: break;
        }
    }
    if (caretCx >= 0) {
        GpuShape cs = MakeFill((float)caretCx - 1.0f, (float)caretTop, 2.0f, (float)caretH, 1.0f, 0xFF0091FF);
        GpuGlassSubmit(&cs, 1);
    }

    // 7. 呈现（DirectComposition 合成了预乘 alpha 的交换链）
    GpuGlassPresent();
}

// ===================== 窗口生命周期 =====================
static void CloseGlassWindow();   // 前向声明
static void RenderFrame();
static LRESULT CALLBACK GlassProc(HWND h, UINT m, WPARAM w, LPARAM l);

static void OnSliderFromX(Item& it, int x) {
    const int l = it.sub3.left, r = it.sub3.right;
    float t = (float)(x - l) / (float)std::max(1, (int)(r - l));
    t = Clamp01(t);
    float v = std::floor(it.minV + t * (it.maxV - it.minV) + 0.5f);
    if (v < it.minV) v = it.minV;
    if (v > it.maxV) v = it.maxV;
    if (v != it.f) {
        it.f = v;
        if (G.host.setFloat) G.host.setFloat(G.host.ctx, it.id, v);
    }
}

static int EditCaretFromX(int x) {
    RECT field = {};
    for (auto& it : G.items) if (it.kind == GK_EDIT) { field = it.sub1; break; }
    const int rel = x - (field.left + 14) + (int)G.editScroll;
    int best = 0, bestDist = 0x7FFFFFFF;
    for (int i = 0; i <= G.editLen; ++i) {
        const int w = EditPrefixWidth(i);
        const int d = std::abs(w - rel);
        if (d < bestDist) { bestDist = d; best = i; }
    }
    return best;
}

// 命中测试：返回可交互控件 id（用于手型光标）；0 = 无
static int HitInteractive(int x, int y) {
    if (InRc(G.closeRc, x, y)) return -1;
    for (auto& it : G.items) {
        switch (it.kind) {
        case GK_SLIDER:
        case GK_TOGGLE:
            if (InRc(it.rc, x, y)) return it.id;
            break;
        case GK_PRESET:
            if (InRc(it.sub1, x, y) || InRc(it.sub2, x, y)) return it.id;
            break;
        case GK_COLOR:
        case GK_EDIT:
        case GK_BUTTON:
            if (InRc(it.sub1, x, y)) return it.id;
            break;
        default: break;
        }
    }
    return 0;
}

static void OnLButtonDown(int x, int y) {
    if (InRc(G.closeRc, x, y)) {
        CloseGlassWindow();
        return;
    }
    const bool hadEdit = G.editFocus;
    for (auto& it : G.items) {
        switch (it.kind) {
        case GK_SLIDER:
            if (InRc(it.rc, x, y)) {
                UnfocusEdit();
                G.down = true; G.pressedId = it.id; G.dragSlider = it.id;
                SetCapture(G.hwnd);
                OnSliderFromX(it, x);
                EnsureAnimTimer();
                ScheduleRender();
                return;
            }
            break;
        case GK_TOGGLE:
            if (InRc(it.rc, x, y)) {
                UnfocusEdit();
                G.down = true; G.pressedId = it.id; G.dragToggle = it.id;
                G.dragStartX = (float)x;
                G.dragStartFrac = it.anim;
                G.didDrag = false;
                SetCapture(G.hwnd);
                EnsureAnimTimer();
                ScheduleRender();
                return;
            }
            break;
        case GK_PRESET:
            if (InRc(it.sub1, x, y) || InRc(it.sub2, x, y)) {
                UnfocusEdit();
                const int want = InRc(it.sub1, x, y) ? 0 : 1;
                if (want != it.iv) {
                    it.iv = want;
                    if (G.host.setInt) G.host.setInt(G.host.ctx, it.id, want);
                    if (G.host.changed) G.host.changed(G.host.ctx, it.id);
                    EnsureAnimTimer();
                    ScheduleRender();
                }
                return;
            }
            break;
        case GK_COLOR:
            if (InRc(it.sub1, x, y)) {
                UnfocusEdit();
                if (G.host.pickColor) G.host.pickColor(G.host.ctx, G.hwnd);
                it.color = (COLORREF)G.host.getInt(G.host.ctx, IDC_COLOR_BTN);
                for (auto& p : G.items) {
                    if (p.kind == GK_PRESET) {
                        p.iv = G.host.getInt(G.host.ctx, IDC_PRESET_COMBO);
                        EnsureAnimTimer();
                    }
                }
                ScheduleRender();
                return;
            }
            break;
        case GK_EDIT:
            if (InRc(it.sub1, x, y)) {
                G.editFocus = true;
                G.caretOn = true;
                G.editCaret = EditCaretFromX(x);
                StartCaretTimer();
                ScheduleRender();
                return;
            }
            break;
        case GK_BUTTON:
            if (InRc(it.sub1, x, y)) {
                UnfocusEdit();
                G.down = true; G.pressedId = it.id;
                if (it.id == IDC_PICKWIN_BTN) {         // 开始拖拽识别目标窗口
                    G.pickDragging = true;
                    SetCapture(G.hwnd);
                    SetCursor(LoadCursorW(nullptr, IDC_CROSS));
                }
                EnsureAnimTimer();
                ScheduleRender();
                return;
            }
            break;
        default: break;
        }
    }
    if (hadEdit) {
        G.editFocus = false;
        StopCaretTimer();
        ScheduleRender();
    }
}

static void OnLButtonUp(int x, int y) {
    const bool wasDown = G.down;
    G.down = false;
    if (G.pickDragging) {                               // 松开：按屏幕坐标识别窗口并加入黑名单
        G.pickDragging = false;
        if (GetCapture() == G.hwnd) ReleaseCapture();
        POINT pt = { x, y };
        ClientToScreen(G.hwnd, &pt);
        if (G.host.pickWindow) G.host.pickWindow(G.host.ctx, pt.x, pt.y);
        if (!G.hwnd) return;
        G.pressedId = 0;
        EnsureAnimTimer();
        ScheduleRender();
        return;
    }
    if (G.dragSlider) {
        const int id = G.dragSlider;
        G.dragSlider = 0;
        if (GetCapture() == G.hwnd) ReleaseCapture();
        if (G.host.changed) G.host.changed(G.host.ctx, id);
    } else if (G.dragToggle) {
        const int id = G.dragToggle;
        G.dragToggle = 0;
        if (GetCapture() == G.hwnd) ReleaseCapture();
        for (auto& it : G.items) {
            if (it.kind == GK_TOGGLE && it.id == id) {
                bool target = G.didDrag ? (it.anim >= 0.5f) : (!it.b);
                if (target != it.b) {
                    it.b = target;
                    if (G.host.setBool) G.host.setBool(G.host.ctx, id, target);
                    if (G.host.changed) G.host.changed(G.host.ctx, id);
                    if (!G.hwnd) return;      // 切换界面/重启进程时窗口可能已销毁
                    if (id == IDC_AUTOSTART_CHK || id == IDC_WINBAND_CHK ||
                        id == IDC_PRIORITY_CHK || id == IDC_CAPTURE_CHK)
                        GlassUiSync();
                }
                break;
            }
        }
    } else if (wasDown && G.pressedId) {
        const int id = G.pressedId;
        for (auto& it : G.items) {
            if (it.kind == GK_BUTTON && it.id == id && InRc(it.sub1, x, y)) {
                if (G.host.exitApp) { G.host.exitApp(G.host.ctx); return; }
            }
        }
    }
    if (!G.hwnd) return;
    G.didDrag = false;
    EnsureAnimTimer();
    ScheduleRender();
}

static void OnMouseMove(int x, int y) {
    G.mx = x; G.my = y;
    if (!G.tracking && G.hwnd) {
        TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, G.hwnd, 0 };
        TrackMouseEvent(&tme);
        G.tracking = true;
    }
    if (G.pickDragging) {
        SetCursor(LoadCursorW(nullptr, IDC_CROSS));
        return;
    }
    if (G.dragSlider) {
        for (auto& it : G.items) {
            if (it.kind == GK_SLIDER && it.id == G.dragSlider) { OnSliderFromX(it, x); break; }
        }
        ScheduleRender();
        return;
    }
    if (G.dragToggle) {
        for (auto& it : G.items) {
            if (it.kind == GK_TOGGLE && it.id == G.dragToggle) {
                const float dx = (float)x - G.dragStartX;
                if (std::fabs(dx) >= 1.5f) G.didDrag = true;
                const float travel = (float)std::max(1, (int)(it.sub3.right - it.sub3.left));
                it.anim = Clamp01(G.dragStartFrac + dx / travel);
                break;
            }
        }
        ScheduleRender();
        return;
    }
}

static LRESULT CALLBACK GlassProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_GLASS_RENDER:
        RenderFrame();
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        EndPaint(h, &ps);
        RenderFrame();
        return 0;
    }
    case WM_NCHITTEST: {
        POINT pt = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        ScreenToClient(h, &pt);
        if (InRc(G.closeRc, pt.x, pt.y)) return HTCLIENT;
        if (pt.y >= 0 && pt.y < MARGIN + TITLE_H && pt.x >= 0 && pt.x < G.W) return HTCAPTION;
        return HTCLIENT;
    }
    case WM_SETCURSOR:
        if (G.pickDragging) {
            SetCursor(LoadCursorW(nullptr, IDC_CROSS));
            return TRUE;
        }
        if ((HWND)w == h && LOWORD(l) == HTCLIENT) {
            if (HitInteractive(G.mx, G.my) != 0) SetCursor(LoadCursorW(nullptr, IDC_HAND));
            else SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_MOUSEMOVE:
        OnMouseMove(GET_X_LPARAM(l), GET_Y_LPARAM(l));
        return 0;
    case WM_MOUSELEAVE:
        G.tracking = false;
        return 0;
    case WM_LBUTTONDOWN:
        SetFocus(h);
        OnLButtonDown(GET_X_LPARAM(l), GET_Y_LPARAM(l));
        return 0;
    case WM_LBUTTONUP:
        OnLButtonUp(GET_X_LPARAM(l), GET_Y_LPARAM(l));
        return 0;
    case WM_CAPTURECHANGED:
        if (G.dragSlider || G.dragToggle || G.pickDragging) {
            G.dragSlider = 0; G.dragToggle = 0; G.pickDragging = false;
            G.down = false; G.didDrag = false; G.pressedId = 0;
        }
        return 0;
    case WM_CHAR: {
        if (!G.editFocus) break;
        const wchar_t ch = (wchar_t)w;
        if (ch == 22) { EditPaste(); return 0; }        // Ctrl+V
        if (ch == L'\b' || ch == L'\r' || ch == L'\n' || ch == L'\t' || ch == 27) break;
        if (ch < 0x20 || ch == 0x7F) break;
        if (EditInsert(ch)) return 0;
        break;
    }
    case WM_KEYDOWN: {
        if (!G.editFocus) {
            if (w == VK_ESCAPE) { CloseGlassWindow(); return 0; }
            break;
        }
        switch (w) {
        case VK_BACK:
            if (G.editCaret > 0) { G.editCaret--; EditDeleteRange(G.editCaret, 1); ScheduleRender(); }
            return 0;
        case VK_DELETE:
            if (G.editCaret < G.editLen) { EditDeleteRange(G.editCaret, 1); ScheduleRender(); }
            return 0;
        case VK_LEFT:
            if (G.editCaret > 0) G.editCaret--;
            G.caretOn = true; ScheduleRender();
            return 0;
        case VK_RIGHT:
            if (G.editCaret < G.editLen) G.editCaret++;
            G.caretOn = true; ScheduleRender();
            return 0;
        case VK_HOME:
            G.editCaret = 0; G.caretOn = true; ScheduleRender();
            return 0;
        case VK_END:
            G.editCaret = G.editLen; G.caretOn = true; ScheduleRender();
            return 0;
        default: break;
        }
        break;
    }
    case WM_TIMER:
        if (w == TMR_ANIM) {
            ULONGLONG now = GetTickCount64();
            float dt = G.lastTick ? (float)(now - G.lastTick) / 1000.0f : 0.016f;
            if (dt > 0.05f) dt = 0.05f;
            if (dt < 0.001f) dt = 0.001f;
            G.lastTick = now;
            const bool active = StepAnimations(dt);
            if (!active) {
                if (G.hwnd) KillTimer(G.hwnd, TMR_ANIM);
                G.animTimerOn = false;
                G.lastTick = 0;
            }
            ScheduleRender();
            return 0;
        }
        if (w == TMR_BACKDROP) {
            if (G.hwnd && IsWindowVisible(G.hwnd)) {
                // 背景探测：只有窗口背后的画面真的变化时才整帧重绘，静态桌面下几乎零开销
                RECT wr;
                GetWindowRect(G.hwnd, &wr);
                if (BackdropCapture(G.hwnd, wr.left, wr.top, G.W, G.H, G.bgProbe)) {
                    if (G.bgRaw.px.size() == G.bgProbe.px.size() &&
                        std::memcmp(G.bgRaw.px.data(), G.bgProbe.px.data(), G.bgRaw.px.size()) == 0)
                        return 0;
                    G.bgRaw.px.swap(G.bgProbe.px);
                    G.bgRaw.w = G.W; G.bgRaw.h = G.H;
                    G.backdropDirty = false;
                    G.bgCardValid = false;
                    G.screenX = wr.left; G.screenY = wr.top;
                    ScheduleRender();
                }
            }
            return 0;
        }
        if (w == TMR_CARET) {
            G.caretOn = !G.caretOn;
            if (G.editFocus) ScheduleRender();
            return 0;
        }
        if (w == TMR_MOVE) {
            // 拖动窗口期间：窗口本身由系统平滑移动，玻璃背景按 ~30ms 刷新（降低背景延迟）
            if (G.backdropDirty) {
                ScheduleRender();
            } else {
                KillTimer(h, TMR_MOVE);
                G.moveTimerOn = false;
            }
            return 0;
        }
        break;
    case WM_MOVE:
        if (G.hwnd == h) {
            G.backdropDirty = true;
            if (!G.moveTimerOn) G.moveTimerOn = SetTimer(h, TMR_MOVE, 30, nullptr) != 0;
        }
        return 0;
    case WM_EXITSIZEMOVE:
        if (G.moveTimerOn) {
            KillTimer(h, TMR_MOVE);
            G.moveTimerOn = false;
        }
        G.backdropDirty = true;
        ScheduleRender();
        return 0;
    case WM_CLOSE:
        CloseGlassWindow();
        return 0;
    default:
        break;
    }
    return DefWindowProcW(h, m, w, l);
}

static void CloseGlassWindow() {
    HWND hh = G.hwnd;
    G.hwnd = nullptr;
    G.down = false;
    G.pressedId = 0;
    G.press = 0.0f;
    G.dragSlider = 0;
    G.dragToggle = 0;
    G.pickDragging = false;
    G.didDrag = false;
    G.tracking = false;
    G.animTimerOn = false;
    G.lastTick = 0;
    G.editFocus = false;
    G.caretOn = true;
    G.caretTimerOn = false;
    G.editScroll = 0;
    G.renderPending = false;
    G.moveTimerOn = false;
    G.bgCardValid = false;
    GpuGlassDetach();
    if (hh) DestroyWindow(hh);
}

} // namespace

// ===================== 对外接口 =====================
bool GlassUiSupported(wchar_t* reason, int cap) {
    auto fail = [&](const wchar_t* msg) {
        if (reason && cap > 0) wcscpy_s(reason, cap, msg);
        return false;
    };
    // 1) DWM 合成（分层窗口与背景抓取依赖桌面合成）
    BOOL dwm = FALSE;
    HMODULE dwmApi = LoadLibraryW(L"dwmapi.dll");
    typedef HRESULT(WINAPI* PFN_DWMISCOMP)(BOOL*);
    auto pDwm = dwmApi ? (PFN_DWMISCOMP)GetProcAddress(dwmApi, "DwmIsCompositionEnabled") : nullptr;
    if (!pDwm || FAILED(pDwm(&dwm)) || !dwm)
        return fail(L"当前系统未启用 DWM 桌面合成");
    // 2) Windows 10 2004 (19041) 及以上（WDA_EXCLUDEFROMCAPTURE 需该版本）
    typedef LONG(WINAPI* PFN_RTLGETVER)(void*);
    struct OsVer {
        ULONG size; ULONG major; ULONG minor; ULONG build; ULONG platform;
        WCHAR csd[128];
    } ov = {};
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    auto pVer = ntdll ? (PFN_RTLGETVER)GetProcAddress(ntdll, "RtlGetVersion") : nullptr;
    if (pVer) { ov.size = sizeof(ov); pVer(&ov); }
    if (ov.major < 10 || (ov.major == 10 && ov.build < 19041))
        return fail(L"需要 Windows 10 2004 (19041) 及以上版本");
    // 3) GPU 管线（D3D11 设备 + 着色器 + DirectComposition）
    if (!GpuGlassInit())
        return fail(L"无法初始化 D3D11 / GPU 液态玻璃渲染管线");
    return true;
}

bool GlassUiInit(HINSTANCE inst, const GlassHost& host) {
    G = GlassCtx();
    G.inst = inst;
    G.host = host;
    BuildLayout();
    CreateFonts();

    static bool clsReg = false;
    if (!clsReg) {
        WNDCLASSEXW wc = { sizeof(wc) };
        wc.lpfnWndProc = GlassProc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = L"mouse_trails_v2_glass";
        if (!RegisterClassExW(&wc)) return false;
        clsReg = true;
    }
    G.ready = true;
    return true;
}

static bool CreateGlassWindow() {
    if (G.hwnd) return true;
    if (!G.ready) return false;
    const int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    int x = (sw - G.W) / 2, y = (sh - G.H) / 2;
    if (y < 0) y = 0;
    // 不使用 WS_EX_LAYERED：透明与呈现由 DirectComposition 合成的交换链完成（GPU 绘制）
    G.hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
                             L"mouse_trails_v2_glass",
                             L"鼠标轨迹 设置",
                             WS_POPUP, x, y, G.W, G.H, nullptr, nullptr, G.inst, nullptr);
    if (!G.hwnd) return false;
    if (!GpuGlassAttach(G.hwnd, G.W, G.H)) {
        DestroyWindow(G.hwnd);
        G.hwnd = nullptr;
        return false;
    }
    G.screenX = x; G.screenY = y;
    G.backdropDirty = true;
    G.bgCardValid = false;
    return true;
}

void GlassUiSync() {
    if (!G.hwnd) return;
    wchar_t editText[256] = {};
    for (auto& it : G.items) {
        switch (it.kind) {
        case GK_SLIDER:
            it.f = G.host.getFloat ? G.host.getFloat(G.host.ctx, it.id) : 0.0f;
            break;
        case GK_TOGGLE:
            it.b = G.host.getBool ? G.host.getBool(G.host.ctx, it.id) : false;
            if (G.dragToggle != it.id) it.anim = it.b ? 1.0f : 0.0f;
            break;
        case GK_PRESET:
            it.iv = G.host.getInt ? G.host.getInt(G.host.ctx, it.id) : 0;
            it.anim = (it.iv == 0) ? 0.0f : 1.0f;
            break;
        case GK_COLOR:
            it.color = (COLORREF)(G.host.getInt ? G.host.getInt(G.host.ctx, IDC_COLOR_BTN) : 0);
            break;
        case GK_EDIT:
            if (G.host.getText) G.host.getText(G.host.ctx, IDC_BLACKLIST_EDT, editText, 256);
            wcscpy_s(it.text, editText);
            break;
        default: break;
        }
    }
    wcscpy_s(G.editText, editText);
    G.editLen = (int)wcslen(G.editText);
    if (G.editCaret > G.editLen) G.editCaret = G.editLen;
    if (G.host.getStatus) {
        wchar_t st[256] = {};
        G.host.getStatus(G.host.ctx, st, 256);
        G.status = st;
    }
    G.backdropDirty = true;
    RenderFrame();
}

void GlassUiShow(bool show) {
    if (!show) { CloseGlassWindow(); return; }
    if (!CreateGlassWindow()) return;
    G.editFocus = false;
    StopCaretTimer();
    GlassUiSync();                 // 先离屏渲染好首帧（背景抓取 + GPU 模糊），显示时直接呈现
    ShowWindow(G.hwnd, SW_SHOW);
    SetForegroundWindow(G.hwnd);
    SetTimer(G.hwnd, TMR_BACKDROP, 100, nullptr);   // 背景探测 100ms 周期，降低背景绘制延迟
}

bool GlassUiIsVisible() {
    return G.hwnd && IsWindowVisible(G.hwnd) != FALSE;
}

HWND GlassUiHwnd() {
    return G.hwnd;
}
