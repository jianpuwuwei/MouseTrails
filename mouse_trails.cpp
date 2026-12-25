// ============================================================================
// Mouse Trails V2 —— 独立复刻版 v8（基于 JackalClient v1.2.0 逆向还原）
//
// v8：轨迹效果完全照抄 jc Mouse Trails V2（两遍 alpha 混合描边 + 圆头 + 弧长彩虹 + 粒子），
//     轨迹与液态玻璃界面全部改为 GPU（D3D11 + DirectComposition）绘制
//
// v7 新增：
//   UIAccess 改为按配置自动静默获取：计划任务以「最高权限」启动（登录时无 UAC），
//   程序启动时若「提升窗口层级」开启且已提权，就自动换令牌重启，不需要点按钮；
//   运行中勾选该选项同样立即重启提权（已提权时），重启后的新实例会显示设置界面
//
// v6 新增：
//   运行时获取 UIAccess（移植 killtimer0/uiaccess 的令牌方案：模拟 winlogon
//   令牌 → SetTokenInformation(TokenUIAccess) → CreateProcessAsUser 重启自身，
//   不需要代码签名、不需要装进 Program Files，但要管理员权限）
//
// v5 新增：
//   托盘图标自启动兜底（TaskbarCreated 广播 + 定时重试，解决登录时 Explorer 未就绪导致无图标）
//   鼠标原始输入（RAW INPUT）开关：硬件事件驱动采样，静止时线程阻塞、空闲≈0 CPU
//
// v4 新增：
//   彩虹流速（呼吸速率，度/秒，默认 60）
//   提升窗口层级（UIAccess / 系统工具带，需签名+可信目录才会被系统授予）
//   高进程优先级开关
//   渲染性能：离屏 DIB/HDC 缓存（不再每帧 CreateDIBSection）+ 脏矩形局部重绘
//   （清屏/辉光合成/预乘转换都只做局部，静止时完全不提交）+ TOPMOST 重申降频
//
// v3 新增：完整配置面板（关闭即收进托盘，托盘单击唤出），选项与原版设置界面一一对应：
//   颜色{预设: 彩虹流动/单色 + 自定义选色}
//   不透明度(-0~1)、丝带粗细、圆形轨迹接头、稀疏点曲线插值、
//   曲线插值最小距离、低FPS曲线预测、三角形粒子、
//   辉光、尾迹消散时间、
//   光标隐藏时停用、进程黑名单(分号分隔)
//   —— 全部实时生效并持久化到 exe 同目录 mouse_trails.json
//
// v2 已有：Per-Monitor-V2 DPI 感知(修偏移)、渲染期连续外推(修抽搐)、
//          距离场光栅化(圆点接头/union混色)、三角粒子(真实dt)
//
// 原版实现要点（逆向证据）：每显示器透明覆盖窗(mouse_trails_v2 /
// mouse_trails_v2_particle)、Direct2D+D3D11、稀疏采点(>=12px)+曲线插值+
// 低帧预测、Ghost Ribbon 锥形渐隐、Rainbow 配色 + 正弦呼吸
//
// 编译(MSVC) : cl /O2 /EHsc /utf-8 /DUNICODE /D_UNICODE mouse_trails_v2.cpp ^
//               tray_and_icon.cpp win_boost.cpp raw_input.cpp uiaccess_boost.cpp /link
//               "/MANIFESTUAC:level='asInvoker' uiAccess='true'" ^
//               user32.lib gdi32.lib winmm.lib comctl32.lib comdlg32.lib shell32.lib advapi32.lib
// ============================================================================

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <mmsystem.h>
#include <psapi.h>
#include <commctrl.h>
#include <commdlg.h>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <climits>
#include <cstring>
#include <vector>
#include <string>
#include <mutex>
#include <algorithm>
#include <atomic>

#include "tray_and_icon.h"      // 托盘 / 自绘图标 / 开机自启动
#include "win_boost.h"          // 窗口层级(Z序) / UIAccess / 进程优先级
#include "raw_input.h"          // 鼠标原始输入（硬件事件驱动采样）
#include "uiaccess_boost.h"     // 运行时获取 UIAccess（令牌方案）
#include "panel_ids.h"          // 面板控件 ID（经典/玻璃界面共用）
#include "glass_ui.h"           // 液态玻璃（AndroidLiquidGlass-KMP / Backdrop 风格）设置界面
#include "gpu_glass.h"          // 玻璃界面 GPU 渲染器清理
#include "trail_sim.h"          // 鼠标轨迹模拟（完全按 jc Mouse Trails V2 逆向还原）
#include "trail_gpu.h"          // 轨迹 GPU 绘制（D3D11 + DirectComposition）

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(linker, "/subsystem:windows /entry:mainCRTStartup")

// ===================== 配置（对应原版 JSON 选项，图中默认值） =====================
namespace cfg {
    static int    ColorPreset                 = 0;      // 颜色.预设: 0=彩虹流动 1=单色
    static COLORREF CustomColor               = RGB(230, 30, 140); // 单色（截图玫红）
    static float  Opacity                     = 0.46f;  // 不透明度 (-0~1)（jc 默认 0.46）
    static float  RibbonThickness             = 10.0f;  // 丝带粗细（图中 10.0）
    static bool   RoundTrailJoints            = true;   // 圆形轨迹接头
    static bool   SparsePointCurveInterp      = true;   // 稀疏点曲线插值
    static float  CurveInterpMinDistance      = 12.0f;  // 曲线插值最小距离（图中 12）
    static bool   LowFpsCurvePrediction       = false;  // 低FPS曲线预测（jc 默认 false）
    static bool   TriangleParticles           = false;  // 三角形粒子（jc 默认 false）
    static float  ParticleSize                = 1.00f;  // 三角形粒子大小倍率（1.0 = 原版尺寸）
    static bool   Glow                        = true;   // 辉光（原版固定双层描边、关不掉，默认按原版开）
    static float  TailLifeMs                  = 900.0f; // 尾迹消散时间
    static float  HueSpeed                    = 60.0f;  // 彩虹流动/呼吸速率（度每秒）
    static bool   NotWhenCursorHidden         = true;   // 光标隐藏时停用
    static wchar_t Blacklist[256]             = L"javaw.exe"; // 进程黑名单(分号分隔)
    static bool   ShowPanelOnStart            = true;   // 启动时显示设置窗口
    static bool   BoostWindowBand             = false;  // 提升窗口层级（UIAccess / 系统工具带）
    static bool   BoostHighPriority           = false;  // 高进程优先级
    static bool   UseRawInput                 = false;  // 用鼠标原始输入驱动采样（高精度）
    static bool   ExcludeFromCapture          = false;  // 屏幕捕获（截图/录屏）时隐藏叠加层
    static bool   LiquidGlassUI               = false;  // 界面类型：true = 液态玻璃(AndroidLiquidGlass-KMP 风格) false = 经典面板
}

// ===================== 轨迹/粒子模拟（jc 还原）与 GPU 渲染状态 =====================
static TrailSim          g_sim;                 // 轨迹与粒子（内部加锁，jc 算法）
static TrailGpu          g_trailGpu;            // D3D11 + DirectComposition 覆盖层
static std::atomic<bool> g_run(true);
static HWND              g_hwnd = nullptr;
static HWND              g_panel = nullptr;
static int               g_vsX = 0, g_vsY = 0, g_vsW = 0, g_vsH = 0;
static std::atomic<bool> g_needResize(true);

// ===================== 工具 =====================
static TrailParams MakeTrailParams() {
    TrailParams p;
    p.colorPreset = cfg::ColorPreset;
    p.customColor = ((uint32_t)GetRValue(cfg::CustomColor) << 16) |
                    ((uint32_t)GetGValue(cfg::CustomColor) << 8) |
                    (uint32_t)GetBValue(cfg::CustomColor);
    p.opacity = cfg::Opacity;
    p.thickness = cfg::RibbonThickness;
    p.roundJoints = cfg::RoundTrailJoints;
    p.curveInterp = cfg::SparsePointCurveInterp || cfg::LowFpsCurvePrediction;
    p.minDist = cfg::CurveInterpMinDistance;
    p.triangleParticles = cfg::TriangleParticles;
    p.particleSize = cfg::ParticleSize;
    p.glow = cfg::Glow;
    p.tailLifeMs = cfg::TailLifeMs;
    p.hueSpeed = cfg::HueSpeed;
    return p;
}

// 解析黑名单（分号分隔 -> 小写宽字符列表）
static std::vector<std::wstring> g_blacklist;
static void ParseBlacklist() {
    g_blacklist.clear();
    wchar_t buf[256];
    wcscpy_s(buf, cfg::Blacklist);
    wchar_t* ctx = nullptr;
    wchar_t* tok = wcstok_s(buf, L";；, ", &ctx);
    while (tok) {
        if (*tok) { _wcslwr_s(tok, wcslen(tok) + 1); g_blacklist.push_back(tok); }
        tok = wcstok_s(nullptr, L";；, ", &ctx);
    }
}

// 单次判定：窗口所属进程的文件名是否在黑名单里（OpenProcess + 查询镜像路径）
static bool WindowBlacklisted(HWND w) {
    if (!w) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (!pid) return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    wchar_t path[MAX_PATH] = {};
    DWORD len = MAX_PATH;
    bool hit = false;
    if (QueryFullProcessImageNameW(h, 0, path, &len)) {
        const wchar_t* name = path;
        for (const wchar_t* p = path; *p; ++p)
            if (*p == L'\\') name = p + 1;
        wchar_t low[MAX_PATH];
        wcscpy_s(low, name); _wcslwr_s(low, wcslen(low) + 1);
        for (auto& b : g_blacklist)
            if (wcscmp(low, b.c_str()) == 0) { hit = true; break; }
    }
    CloseHandle(h);
    return hit;
}

// 自己的窗口（透明覆盖层 / 设置面板）：判断黑名单时要跳过
static bool OwnWindow(HWND w) {
    HWND root = GetAncestor(w, GA_ROOT);
    return w == g_hwnd || root == g_hwnd || w == g_panel || root == g_panel;
}

// 光标正下方最上层的「他人」窗口。
// 取词/翻译类叠加层（有道词典、划词工具等）通常带 WS_EX_NOACTIVATE，
// 永远拿不到前台，只查前台窗口会完全漏掉，轨迹就会画在它的覆盖层上。
static HWND WindowUnderCursor() {
    POINT pt = {};
    if (!GetCursorPos(&pt)) return nullptr;
    HWND w = WindowFromPoint(pt);
    for (int guard = 0; w && guard < 64; ++guard) {
        HWND root = GetAncestor(w, GA_ROOT);
        if (!root) root = w;
        if (!OwnWindow(root)) return root;
        w = GetWindow(root, GW_HWNDNEXT);      // 我们的窗口在此时往下找一层
    }
    return nullptr;
}

// 黑名单命中判定：前台窗口 或 光标下最上层窗口，任一命中即停用。
// OpenProcess + 查询镜像路径单次要几百微秒到十几毫秒，采样线程 500Hz 全查会白吃
// 可观 CPU。这里按「前台窗口 / 光标下窗口都没变 → 复用上次结果」加 1s 最短复查
// 间隔做缓存，且只在光标移动时才调用，稳态下几乎没有开销。
static bool BlacklistHit() {
    if (g_blacklist.empty()) return false;
    static HWND      s_fg = nullptr;
    static HWND      s_under = nullptr;
    static ULONGLONG s_t  = 0;
    static bool      s_hit = false;

    HWND fg = GetForegroundWindow();
    HWND under = WindowUnderCursor();
    ULONGLONG now = GetTickCount64();
    if (fg == s_fg && under == s_under && now - s_t < 1000) return s_hit;
    s_fg = fg; s_under = under; s_t = now;
    s_hit = WindowBlacklisted(fg) || WindowBlacklisted(under);
    return s_hit;
}

static bool CursorHidden() {
    CURSORINFO ci = { sizeof(ci) };
    if (!GetCursorInfo(&ci)) return false;
    return !(ci.flags & CURSOR_SHOWING);
}

// ===================== 设置持久化（mouse_trails.json） =====================
static std::wstring ExeDir() {
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring s = path;
    size_t p = s.find_last_of(L'\\');
    return s.substr(0, p + 1);
}
static std::wstring SettingsPath() { return ExeDir() + L"mouse_trails.json"; }
static std::wstring LegacySettingsPath() { return ExeDir() + L"mouse_trails_v2.json"; }

static bool JsonFind(const std::string& j, const char* key, std::string* out) {
    std::string pat = "\"" + std::string(key) + "\"";
    size_t p = j.find(pat);
    if (p == std::string::npos) return false;
    p = j.find(':', p + pat.size());
    if (p == std::string::npos) return false;
    ++p;
    while (p < j.size() && (j[p] == ' ' || j[p] == '\t')) ++p;
    size_t e = p;
    if (p < j.size() && j[p] == '"') {
        e = j.find('"', p + 1);
        *out = j.substr(p + 1, e - p - 1);
    } else {
        while (e < j.size() && j[e] != ',' && j[e] != '}' && j[e] != '\n') ++e;
        *out = j.substr(p, e - p);
    }
    return true;
}
static float JsonGetF(const std::string& j, const char* k, float def) {
    std::string v; return JsonFind(j, k, &v) ? (float)atof(v.c_str()) : def;
}
static int JsonGetI(const std::string& j, const char* k, int def) {
    std::string v; return JsonFind(j, k, &v) ? atoi(v.c_str()) : def;
}
static bool JsonGetB(const std::string& j, const char* k, bool def) {
    std::string v;
    if (!JsonFind(j, k, &v)) return def;
    return v.find("true") != std::string::npos;
}
static std::string WToUtf8(const wchar_t* w) {
    char buf[512] = {};
    WideCharToMultiByte(CP_UTF8, 0, w, -1, buf, 511, nullptr, nullptr);
    return buf;
}

static void SaveSettings() {
    FILE* f = nullptr;
    _wfopen_s(&f, SettingsPath().c_str(), L"wb");
    if (!f) return;
    char col[16];
    sprintf_s(col, "#%02X%02X%02X", (unsigned)GetRValue(cfg::CustomColor),
              (unsigned)GetGValue(cfg::CustomColor), (unsigned)GetBValue(cfg::CustomColor));
    fprintf(f,
        "{\n"
        "  \"ColorPreset\": %d,\n"
        "  \"CustomColor\": \"%s\",\n"
        "  \"Opacity\": %.3f,\n"
        "  \"RibbonThickness\": %.2f,\n"
        "  \"RoundTrailJoints\": %s,\n"
        "  \"SparsePointCurveInterp\": %s,\n"
        "  \"CurveInterpMinDistance\": %.1f,\n"
        "  \"LowFpsCurvePrediction\": %s,\n"
        "  \"TriangleParticles\": %s,\n"
        "  \"ParticleSize\": %.2f,\n"
        "  \"Glow\": %s,\n"
        "  \"TailLifeMs\": %.0f,\n"
        "  \"HueSpeed\": %.1f,\n"
        "  \"NotWhenCursorHidden\": %s,\n"
        "  \"ShowPanelOnStart\": %s,\n"
        "  \"BoostWindowBand\": %s,\n"
        "  \"BoostHighPriority\": %s,\n"
        "  \"UseRawInput\": %s,\n"
        "  \"ExcludeFromCapture\": %s,\n"
        "  \"LiquidGlassUI\": %s,\n"
        "  \"Blacklist\": \"%s\"\n"
        "}\n",
        cfg::ColorPreset, col,
        cfg::Opacity, cfg::RibbonThickness,
        cfg::RoundTrailJoints ? "true" : "false",
        cfg::SparsePointCurveInterp ? "true" : "false",
        cfg::CurveInterpMinDistance,
        cfg::LowFpsCurvePrediction ? "true" : "false",
        cfg::TriangleParticles ? "true" : "false",
        cfg::ParticleSize,
        cfg::Glow ? "true" : "false",
        cfg::TailLifeMs,
        cfg::HueSpeed,
        cfg::NotWhenCursorHidden ? "true" : "false",
        cfg::ShowPanelOnStart ? "true" : "false",
        cfg::BoostWindowBand ? "true" : "false",
        cfg::BoostHighPriority ? "true" : "false",
        cfg::UseRawInput ? "true" : "false",
        cfg::ExcludeFromCapture ? "true" : "false",
        cfg::LiquidGlassUI ? "true" : "false",
        WToUtf8(cfg::Blacklist).c_str());
    fclose(f);
}

static void LoadSettings() {
    FILE* f = nullptr;
    bool fromLegacy = false;
    _wfopen_s(&f, SettingsPath().c_str(), L"rb");
    if (!f) {                                   // 兼容旧版配置文件名并自动迁移
        _wfopen_s(&f, LegacySettingsPath().c_str(), L"rb");
        fromLegacy = (f != nullptr);
    }
    if (!f) { ParseBlacklist(); return; }
    std::string j;
    char buf[1024];
    while (fgets(buf, sizeof(buf), f)) j += buf;
    fclose(f);
    cfg::ColorPreset             = JsonGetI(j, "ColorPreset", cfg::ColorPreset);
    // 历史遗留的非法预设值（曾写入过 -1）一律回落为 0（彩虹流动）
    if (cfg::ColorPreset != 0 && cfg::ColorPreset != 1) cfg::ColorPreset = 0;
    std::string col;
    if (JsonFind(j, "CustomColor", &col) && col.size() >= 7 && col[0] == '#') {
        const unsigned rgb = (unsigned)strtoul(col.c_str() + 1, nullptr, 16);
        cfg::CustomColor = RGB((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
    }
    cfg::Opacity                 = JsonGetF(j, "Opacity", cfg::Opacity);
    cfg::RibbonThickness         = JsonGetF(j, "RibbonThickness", cfg::RibbonThickness);
    cfg::RoundTrailJoints        = JsonGetB(j, "RoundTrailJoints", cfg::RoundTrailJoints);
    cfg::SparsePointCurveInterp  = JsonGetB(j, "SparsePointCurveInterp", cfg::SparsePointCurveInterp);
    cfg::CurveInterpMinDistance  = JsonGetF(j, "CurveInterpMinDistance", cfg::CurveInterpMinDistance);
    cfg::LowFpsCurvePrediction   = JsonGetB(j, "LowFpsCurvePrediction", cfg::LowFpsCurvePrediction);
    cfg::TriangleParticles       = JsonGetB(j, "TriangleParticles", cfg::TriangleParticles);
    cfg::ParticleSize            = JsonGetF(j, "ParticleSize", cfg::ParticleSize);
    if (cfg::ParticleSize < 0.1f) cfg::ParticleSize = 0.1f;
    if (cfg::ParticleSize > 4.0f) cfg::ParticleSize = 4.0f;
    cfg::Glow                    = JsonGetB(j, "Glow", cfg::Glow);
    cfg::TailLifeMs              = JsonGetF(j, "TailLifeMs", cfg::TailLifeMs);
    cfg::HueSpeed                = JsonGetF(j, "HueSpeed", cfg::HueSpeed);
    if (cfg::HueSpeed < 0.0f)   cfg::HueSpeed = 0.0f;
    if (cfg::HueSpeed > 360.0f) cfg::HueSpeed = 360.0f;
    cfg::NotWhenCursorHidden     = JsonGetB(j, "NotWhenCursorHidden", cfg::NotWhenCursorHidden);
    cfg::ShowPanelOnStart        = JsonGetB(j, "ShowPanelOnStart", cfg::ShowPanelOnStart);
    cfg::BoostWindowBand         = JsonGetB(j, "BoostWindowBand", cfg::BoostWindowBand);
    cfg::BoostHighPriority       = JsonGetB(j, "BoostHighPriority", cfg::BoostHighPriority);
    cfg::UseRawInput             = JsonGetB(j, "UseRawInput", cfg::UseRawInput);
    cfg::ExcludeFromCapture      = JsonGetB(j, "ExcludeFromCapture", cfg::ExcludeFromCapture);
    cfg::LiquidGlassUI           = JsonGetB(j, "LiquidGlassUI", cfg::LiquidGlassUI);
    std::string bl;
    if (JsonFind(j, "Blacklist", &bl) && !bl.empty()) {
        int n = MultiByteToWideChar(CP_UTF8, 0, bl.c_str(), -1, cfg::Blacklist, 255);
        if (n <= 0) wcscpy_s(cfg::Blacklist, L"javaw.exe");
    }
    ParseBlacklist();
    if (fromLegacy) SaveSettings();             // 迁移到新配置文件名
}

// ===================== 采样线程（~500Hz，jc 规则：距上一原始点 >3px 才落点） =====================
static DWORD WINAPI SamplerThread(LPVOID) {
    timeBeginPeriod(1);
    // 原始输入事件句柄（注册失败时为 nullptr → 自动回落 2ms 轮询）
    const HANDLE rawEvt = RawInputEvent();
    float frameAcc = 0.0f;
    ULONGLONG prevStep = 0;
    bool tickMoved = false;       // 本 60Hz 步进周期内是否有新原始点落点
    while (g_run.load()) {
        POINT pt{};
        // 只有光标真的在动才需要判断黑名单：静止时既不采点也不绘制，
        // 而 OpenProcess + 查询镜像路径单次可达十几毫秒，静止时白查很吃 CPU。
        static POINT s_lastPt = { INT_MIN, INT_MIN };
        const bool got = GetCursorPos(&pt) != FALSE;
        const bool moved = got && (pt.x != s_lastPt.x || pt.y != s_lastPt.y);
        if (got) s_lastPt = pt;
        const bool ok = got &&
                        !(cfg::NotWhenCursorHidden && CursorHidden()) &&
                        !(moved && BlacklistHit());
        const ULONGLONG now = GetTickCount64();
        const double nowSec = (double)now / 1000.0;
        const TrailParams tp = MakeTrailParams();
        if (!ok) {
            g_sim.Clear();                           // 停用/挂起立即清空（对应 jc 清空轨迹与粒子）
            tickMoved = false;
            frameAcc = 0.0f;
        } else {
            const float x = (float)pt.x, y = (float)pt.y;
            if (g_sim.AddCursor(x, y, nowSec, tp)) tickMoved = true;
            // 60Hz 固定步长：粒子生成与物理（jc 每帧调用一次，与显示帧率解耦）
            const ULONGLONG stepMs = (prevStep && now > prevStep) ? (now - prevStep) : 2;
            prevStep = now;
            frameAcc += (float)std::min<ULONGLONG>(stepMs, 16);
            while (frameAcc >= 16.6667f) {
                frameAcc -= 16.6667f;
                const bool spawn = tickMoved;
                tickMoved = false;
                g_sim.StepParticles(x, y, nowSec, tp, spawn);
            }
        }
        // 采样节拍：开「原始输入」时由鼠标硬件事件唤醒——静止时阻塞在事件上，
        // 几乎不占 CPU；一有事件立刻采样，不会被 2ms 轮询栅格化（1000Hz 鼠标不丢帧）。
        // 仍保留 4ms 上限，避免个别设备不发事件时完全不采样。关闭时沿用 2ms 轮询。
        if (cfg::UseRawInput && rawEvt) {
            if (WaitForSingleObject(rawEvt, 4) == WAIT_OBJECT_0) {
                // 事件密集（部分高回报率鼠标/驱动补包）时限制最快 1ms 一次，避免空转
                const ULONGLONG spent = GetTickCount64() - now;
                if (spent < 1) Sleep(1);
            }
        } else {
            Sleep(2);
        }
    }
    timeEndPeriod(1);
    return 0;
}

// ===================== 渲染线程：轨迹 GPU 绘制 =====================
static void RenderFrame() {
    if (!g_hwnd) return;
    // 分辨率变化由窗口过程置标志，实际重建放在渲染线程里做，避免跨线程改交换链
    if (g_needResize.exchange(false)) g_trailGpu.Resize(g_vsW, g_vsH);
    if (g_vsW <= 0 || g_vsH <= 0) return;
    const ULONGLONG now = GetTickCount64();
    const TrailParams tp = MakeTrailParams();
    static std::vector<TrailPrim> prims;
    g_sim.BuildFrame((double)now / 1000.0, tp, prims);
    g_trailGpu.Render(prims, (float)g_vsX, (float)g_vsY, g_vsW, g_vsH);
}

// ===================== 覆盖窗口 =====================
// 覆盖层属性守护（独立守护线程，每 5 秒一次，不占主消息循环/绘制循环）：
//   · 扩展样式（分层/透明穿透/置顶等）、分层 alpha、反截屏亲和度；
//   · 窗口隐藏状态、最小化状态（禁止最小化，被最小化就恢复）；
//   · DWM 系统背景材质（Mica / Acrylic / MicaAlt / 纯色）。
//
// 跨进程鼠标穿透的关键：仅 WS_EX_TRANSPARENT 只能穿透同线程窗口；
// 必须同时具备 WS_EX_LAYERED + WS_EX_TRANSPARENT，系统才会把鼠标消息交给下方任意进程窗口。
static bool ApplyCaptureAffinity();

// 覆盖层窗口的期望扩展样式（带 WS_EX_LAYERED 才能跨进程穿透）
static const LONG_PTR kOverlayWantEx = WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED | WS_EX_TRANSPARENT |
                                       WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;

// 覆盖层置顶插入位置：设置面板（玻璃/经典）打开时把面板提到最前、覆盖层排在其下，
// 避免覆盖层的系统背景材质（Mica/Acrylic 等）把面板盖住；否则直接置顶。
static HWND OverlayInsertAfter() {
    HWND panel = nullptr;
    if (GlassUiIsVisible()) {
        HWND gh = GlassUiHwnd();
        if (gh && IsWindowVisible(gh)) panel = gh;
    }
    if (!panel && g_panel && IsWindowVisible(g_panel)) panel = g_panel;
    if (panel)
        SetWindowPos(panel, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    return panel ? panel : HWND_TOPMOST;
}

// ---------- DWM 系统背景材质（DWMWA_SYSTEMBACKDROP_TYPE = 38） ----------
typedef HRESULT(WINAPI* FnDwmSetAttr)(HWND, DWORD, LPCVOID, DWORD);
typedef HRESULT(WINAPI* FnDwmGetAttr)(HWND, DWORD, PVOID, DWORD);
static FnDwmSetAttr LoadDwmSetAttr() {
    static FnDwmSetAttr fn = nullptr;
    static bool tried = false;
    if (!tried) {
        tried = true;
        if (HMODULE m = LoadLibraryW(L"dwmapi.dll"))
            fn = (FnDwmSetAttr)GetProcAddress(m, "DwmSetWindowAttribute");
    }
    return fn;
}
static FnDwmGetAttr LoadDwmGetAttr() {
    static FnDwmGetAttr fn = nullptr;
    static bool tried = false;
    if (!tried) {
        tried = true;
        if (HMODULE m = LoadLibraryW(L"dwmapi.dll"))
            fn = (FnDwmGetAttr)GetProcAddress(m, "DwmGetWindowAttribute");
    }
    return fn;
}
// 轨迹覆盖层始终保持透明背景：明确关闭 DWM 系统背景材质（DWMSBT_NONE=1）
static void ApplyOverlayTransparentBackground() {
    if (!g_hwnd || !IsWindow(g_hwnd)) return;
    FnDwmSetAttr pSet = LoadDwmSetAttr();
    if (!pSet) return;
    const int type = 1;   // DWMSBT_NONE：无系统背景材质，窗口背景全透明
    pSet(g_hwnd, 38 /*DWMWA_SYSTEMBACKDROP_TYPE*/, &type, sizeof(type));
}
// 守护线程：覆盖层背景材质被外部打开就关回透明
static void EnsureOverlayBackground() {
    if (!g_hwnd || !IsWindow(g_hwnd)) return;
    FnDwmGetAttr pGet = LoadDwmGetAttr();
    if (!pGet) return;
    int cur = -1;
    if (FAILED(pGet(g_hwnd, 38, &cur, sizeof(cur))) || cur != 1)
        ApplyOverlayTransparentBackground();
}

// 恢复被最小化/隐藏的覆盖层（不激活、不抢焦点、不显示在任务栏）
static void EnsureOverlayShown() {
    const LONG_PTR st = GetWindowLongPtrW(g_hwnd, GWL_STYLE);
    if ((st & WS_VISIBLE) == 0 || !IsWindowVisible(g_hwnd)) {
        ShowWindow(g_hwnd, SW_SHOWNOACTIVATE);
        SetWindowPos(g_hwnd, OverlayInsertAfter(), 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_FRAMECHANGED);
    }
    if (IsIconic(g_hwnd) || (st & WS_MINIMIZE)) {
        // 清掉最小化标志并原地还原，保持不抢焦点
        SetWindowLongPtrW(g_hwnd, GWL_STYLE, st & ~WS_MINIMIZE);
        WINDOWPLACEMENT wp = { sizeof(wp) };
        if (GetWindowPlacement(g_hwnd, &wp)) {
            wp.showCmd = SW_SHOWNOACTIVATE;
            SetWindowPlacement(g_hwnd, &wp);
        }
        ShowWindow(g_hwnd, SW_SHOWNOACTIVATE);
        SetWindowPos(g_hwnd, OverlayInsertAfter(), 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_FRAMECHANGED);
    }
}

// 禁止轨迹覆盖层被聚焦/激活：若被外部强行激活，立即把焦点交还桌面
static void EnsureOverlayNotFocused() {
    if (!g_hwnd || !IsWindow(g_hwnd)) return;
    GUITHREADINFO gti = { sizeof(gti) };
    const DWORD tid = GetWindowThreadProcessId(g_hwnd, nullptr);
    if (GetGUIThreadInfo(tid, &gti) &&
        (gti.hwndActive == g_hwnd || gti.hwndFocus == g_hwnd)) {
        HWND desk = GetShellWindow();
        if (desk && desk != g_hwnd) SetForegroundWindow(desk);
    }
}

static void GuardOverlayAttributes() {
    if (!g_hwnd || !IsWindow(g_hwnd)) return;
    LONG_PTR ex = GetWindowLongPtrW(g_hwnd, GWL_EXSTYLE);
    if ((ex & kOverlayWantEx) != kOverlayWantEx) {
        SetWindowLongPtrW(g_hwnd, GWL_EXSTYLE, ex | kOverlayWantEx);
        SetWindowPos(g_hwnd, OverlayInsertAfter(), 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        // 样式被外部改过：重新应用分层属性（alpha=255 保持画面不透明，穿透由 LAYERED|TRANSPARENT 负责）
        SetLayeredWindowAttributes(g_hwnd, 0, 255, LWA_ALPHA);
    } else {
        // 样式完好时仅校验分层属性是否被改成透明/色键
        COLORREF key = 0;
        BYTE alpha = 0;
        DWORD flags = 0;
        if (!GetLayeredWindowAttributes(g_hwnd, &key, &alpha, &flags) ||
            (flags & LWA_ALPHA) == 0 || alpha != 255) {
            SetLayeredWindowAttributes(g_hwnd, 0, 255, LWA_ALPHA);
        }
    }
    EnsureOverlayShown();          // 隐藏状态 + 最小化状态检查
    EnsureOverlayNotFocused();     // 禁止被聚焦/激活
    EnsureOverlayBackground();     // 系统背景材质检查
    DWORD aff = 0;
    if (GetWindowDisplayAffinity(g_hwnd, &aff)) {
        const DWORD wantAff = cfg::ExcludeFromCapture ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE;
        if (aff != wantAff) SetWindowDisplayAffinity(g_hwnd, wantAff);
    } else if (cfg::ExcludeFromCapture) {
        ApplyCaptureAffinity();
    }
}

// 独立守护线程：每 5 秒执行一次属性检查，避免占用主消息循环/绘制线程
static HANDLE g_guardEvt = nullptr;
static DWORD WINAPI GuardThread(LPVOID) {
    while (WaitForSingleObject(g_guardEvt, 5000) == WAIT_TIMEOUT)
        GuardOverlayAttributes();
    return 0;
}

#define WM_OVERLAY_REFOCUS (WM_APP + 9)

static LRESULT CALLBACK OverlayProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATEANDEAT;                     // 鼠标点击不激活、不分发
    case WM_SETFOCUS:
        return 0;                                       // 不接受键盘焦点
    case WM_ACTIVATE:
        if (LOWORD(w) != WA_INACTIVE)                   // 被外部激活：稍后把焦点还给桌面
            PostMessageW(h, WM_OVERLAY_REFOCUS, 0, 0);
        return 0;
    case WM_OVERLAY_REFOCUS:
        if (GetForegroundWindow() == h) {
            HWND desk = GetShellWindow();
            if (desk && desk != h) SetForegroundWindow(desk);
        }
        return 0;
    case WM_SYSCOMMAND:
        if ((w & 0xFFF0) == SC_MINIMIZE) return 0;      // 禁止最小化
        break;
    case WM_SIZE:
        if (w == SIZE_MINIMIZED) {                      // 被外部最小化：立即还原（不抢焦点）
            ShowWindow(h, SW_SHOWNOACTIVATE);
            SetWindowPos(h, OverlayInsertAfter(), 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_FRAMECHANGED);
            return 0;
        }
        break;
    case WM_DISPLAYCHANGE: {
        g_vsX = GetSystemMetrics(SM_XVIRTUALSCREEN);
        g_vsY = GetSystemMetrics(SM_YVIRTUALSCREEN);
        g_vsW = GetSystemMetrics(SM_CXVIRTUALSCREEN);
        g_vsH = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        g_needResize.store(true);        // 缓冲区与离屏表面由渲染线程重建
        SetWindowPos(h, OverlayInsertAfter(), g_vsX, g_vsY, g_vsW, g_vsH,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
        return 0;
    }
    case WM_NCHITTEST: return HTTRANSPARENT;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static DWORD WINAPI RenderThread(LPVOID) {
    timeBeginPeriod(1);
    ULONGLONG lastTop = 0;
    while (g_run.load()) {
        if (g_hwnd) {
            // TOPMOST 只需定期重申（别的置顶窗口可能插到前面），
            // 每 7ms 调一次是在白烧 API 时间，降到 250ms 一次足够。
            ULONGLONG now = GetTickCount64();
            if (now - lastTop >= 250) {
                SetWindowPos(g_hwnd, OverlayInsertAfter(), 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                lastTop = now;
            }
            // 空闲判定：轨迹点与粒子全部过期、且覆盖层已呈现过全透明帧时，
            // 不构建图元也不提交交换链，仅低速轮询等待下一次鼠标活动
            const ULONGLONG nowMs = GetTickCount64();
            if (g_sim.HasContent((double)nowMs / 1000.0, MakeTrailParams()) || !g_trailGpu.IsIdle()) {
                RenderFrame();
                Sleep(7);
            } else {
                Sleep(15);
            }
        } else {
            Sleep(10);
        }
    }
    timeEndPeriod(1);
    return 0;
}

// ===================== 配置面板（托盘/关闭按钮切换显隐，与原版选项一致） =====================
// 控件 ID 定义在 panel_ids.h（经典面板与液态玻璃面板共用同一套 ID）

#define IDT_TRAY_RETRY     1      // 托盘图标重试定时器（Explorer 未就绪时用）

static HWND g_opaLbl, g_wLbl, g_mdLbl, g_tailLbl, g_hueLbl, g_boostLbl, g_pLbl;

// 初始化抑制标志：控件创建/填充期间会同步触发 EN_CHANGE、WM_HSCROLL、
// CBN_SELCHANGE 等通知，此时控件尚未全部就绪，若顺手 ApplyControlsToCfg+SaveSettings
// 会把"滑块在0/未勾选/下拉未选"的临时态落盘，覆盖掉 LoadSettings 刚读到的用户配置。
// 因此创建与填充全程置 true，期间一律不落盘。
static bool g_initGuard = false;

static void SyncLabels() {
    wchar_t t[64];
    swprintf_s(t, L"不透明度 (-0~1):  %.2f", cfg::Opacity);          SetWindowTextW(g_opaLbl, t);
    swprintf_s(t, L"丝带粗细:  %.1f", cfg::RibbonThickness);          SetWindowTextW(g_wLbl, t);
    swprintf_s(t, L"曲线插值最小距离:  %.0f", cfg::CurveInterpMinDistance); SetWindowTextW(g_mdLbl, t);
    swprintf_s(t, L"尾迹消散时间:  %.0f ms", cfg::TailLifeMs);        SetWindowTextW(g_tailLbl, t);
    swprintf_s(t, L"彩虹流速（呼吸速率）:  %.0f 度/秒", cfg::HueSpeed); SetWindowTextW(g_hueLbl, t);
    swprintf_s(t, L"三角形粒子大小:  %.2f x", cfg::ParticleSize);       SetWindowTextW(g_pLbl, t);
}

// 层级/优先级按钮的真实状态回显（UIAccess 由系统决定，无法凭开关获得）
static int g_bandNow = -1;      // 上次应用后的层级带（-1 = 系统不支持该 API）

static void UpdateBoostLabel() {
    if (!g_boostLbl) return;
    wchar_t t[160];
    const wchar_t* band;
    if (g_bandNow < 0)                                   band = L"不支持";
    else if (cfg::BoostWindowBand && g_bandNow <= 1)     band = L"桌面（无法提升）";
    else                                                 band = WinBoostBandName(g_bandNow);
    swprintf_s(t, L"UIAccess: %s   层级: %s   优先级: %s",
               WinBoostUIAccessEnabled() ? L"已获得" : L"未获得",
               band, WinBoostPriorityName());
    SetWindowTextW(g_boostLbl, t);
}

// 显示亲和度：让叠加层在屏幕捕获（截图/录屏/渲染 API）里不可见。
// WDA_EXCLUDEFROMCAPTURE 需要 Win10 2004(19041) 及以上；旧系统调用失败则保持可捕获。
#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

static bool ApplyCaptureAffinity() {
    if (!g_hwnd) return false;
    return SetWindowDisplayAffinity(g_hwnd,
               cfg::ExcludeFromCapture ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE) != FALSE;
}

// 把「提升窗口层级 / 高优先级」两个开关真正应用到进程与覆盖窗
static void ApplyBoostStatus() {
    WinBoostSetPriority(cfg::BoostHighPriority);
    if (g_hwnd) g_bandNow = WinBoostApplyBand(g_hwnd, cfg::BoostWindowBand);
    UpdateBoostLabel();
}

static void ApplyControlsToCfg(HWND h) {
    wchar_t bl[256] = {};
    GetDlgItemTextW(h, IDC_BLACKLIST_EDT, bl, 256);
    wcscpy_s(cfg::Blacklist, bl);
    cfg::ColorPreset            = (int)SendMessageW(GetDlgItem(h, IDC_PRESET_COMBO), CB_GETCURSEL, 0, 0);
    cfg::Opacity                = (float)SendMessageW(GetDlgItem(h, IDC_OPACITY_TRK), TBM_GETPOS, 0, 0) / 100.0f;
    cfg::RibbonThickness        = (float)SendMessageW(GetDlgItem(h, IDC_WIDTH_TRK), TBM_GETPOS, 0, 0);
    cfg::RoundTrailJoints       = IsDlgButtonChecked(h, IDC_JOINT_CHK) == BST_CHECKED;
    cfg::SparsePointCurveInterp = IsDlgButtonChecked(h, IDC_SPARSE_CHK) == BST_CHECKED;
    cfg::CurveInterpMinDistance = (float)SendMessageW(GetDlgItem(h, IDC_MINDIST_TRK), TBM_GETPOS, 0, 0);
    cfg::LowFpsCurvePrediction  = IsDlgButtonChecked(h, IDC_LOWFPS_CHK) == BST_CHECKED;
    cfg::TriangleParticles      = IsDlgButtonChecked(h, IDC_PARTICLE_CHK) == BST_CHECKED;
    cfg::ParticleSize           = (float)SendMessageW(GetDlgItem(h, IDC_PSIZE_TRK), TBM_GETPOS, 0, 0) / 100.0f;
    cfg::Glow                   = IsDlgButtonChecked(h, IDC_GLOW_CHK) == BST_CHECKED;
    cfg::TailLifeMs             = (float)SendMessageW(GetDlgItem(h, IDC_TAIL_TRK), TBM_GETPOS, 0, 0);
    cfg::HueSpeed               = (float)SendMessageW(GetDlgItem(h, IDC_HUESPEED_TRK), TBM_GETPOS, 0, 0);
    cfg::NotWhenCursorHidden    = IsDlgButtonChecked(h, IDC_HIDECURSOR_CHK) == BST_CHECKED;
    cfg::ShowPanelOnStart       = IsDlgButtonChecked(h, IDC_SHOWSTART_CHK) == BST_CHECKED;
    cfg::BoostWindowBand        = IsDlgButtonChecked(h, IDC_WINBAND_CHK) == BST_CHECKED;
    cfg::BoostHighPriority      = IsDlgButtonChecked(h, IDC_PRIORITY_CHK) == BST_CHECKED;
    cfg::UseRawInput            = IsDlgButtonChecked(h, IDC_RAWINPUT_CHK) == BST_CHECKED;
    cfg::ExcludeFromCapture     = IsDlgButtonChecked(h, IDC_CAPTURE_CHK) == BST_CHECKED;
    ParseBlacklist();
    SyncLabels();
}

static void CfgToControls(HWND h) {
    bool prevGuard = g_initGuard;
    g_initGuard = true;                          // 填充期间产生的通知一律不落盘
    SendMessageW(GetDlgItem(h, IDC_PRESET_COMBO), CB_SETCURSEL, cfg::ColorPreset, 0);
    SendDlgItemMessageW(h, IDC_OPACITY_TRK, TBM_SETPOS, TRUE, (LPARAM)(cfg::Opacity * 100));
    SendDlgItemMessageW(h, IDC_WIDTH_TRK,   TBM_SETPOS, TRUE, (LPARAM)cfg::RibbonThickness);
    CheckDlgButton(h, IDC_JOINT_CHK,       cfg::RoundTrailJoints ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(h, IDC_SPARSE_CHK,      cfg::SparsePointCurveInterp ? BST_CHECKED : BST_UNCHECKED);
    SendDlgItemMessageW(h, IDC_MINDIST_TRK, TBM_SETPOS, TRUE, (LPARAM)cfg::CurveInterpMinDistance);
    CheckDlgButton(h, IDC_LOWFPS_CHK,      cfg::LowFpsCurvePrediction ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(h, IDC_PARTICLE_CHK,    cfg::TriangleParticles ? BST_CHECKED : BST_UNCHECKED);
    SendDlgItemMessageW(h, IDC_PSIZE_TRK, TBM_SETPOS, TRUE, (LPARAM)(cfg::ParticleSize * 100));
    CheckDlgButton(h, IDC_GLOW_CHK,        cfg::Glow ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(h, IDC_HIDECURSOR_CHK,  cfg::NotWhenCursorHidden ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(h, IDC_SHOWSTART_CHK,   cfg::ShowPanelOnStart ? BST_CHECKED : BST_UNCHECKED);
    // 开机自启动以计划任务的实际状态为准（不读 JSON）
    CheckDlgButton(h, IDC_AUTOSTART_CHK,   AutostartIsEnabled() ? BST_CHECKED : BST_UNCHECKED);
    SendDlgItemMessageW(h, IDC_TAIL_TRK,    TBM_SETPOS, TRUE, (LPARAM)cfg::TailLifeMs);
    SendDlgItemMessageW(h, IDC_HUESPEED_TRK, TBM_SETPOS, TRUE, (LPARAM)cfg::HueSpeed);
    CheckDlgButton(h, IDC_WINBAND_CHK,     cfg::BoostWindowBand ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(h, IDC_PRIORITY_CHK,    cfg::BoostHighPriority ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(h, IDC_RAWINPUT_CHK,    cfg::UseRawInput ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(h, IDC_CAPTURE_CHK,     cfg::ExcludeFromCapture ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(h, IDC_GLASS_UI_CHK,    cfg::LiquidGlassUI ? BST_CHECKED : BST_UNCHECKED);
    SetDlgItemTextW(h, IDC_BLACKLIST_EDT, cfg::Blacklist);
    SyncLabels();
    UpdateBoostLabel();
    g_initGuard = prevGuard;
}

// ===================== 液态玻璃界面（AndroidLiquidGlass-KMP 风格）宿主适配 =====================
static bool g_glassReady = false;

static bool GlassActive() { return cfg::LiquidGlassUI && g_glassReady; }

// 与经典面板相同的原始刻度：滑块值直接对应 cfg 字段
static float GlassGetF(void*, int id) {
    switch (id) {
    case IDC_HUESPEED_TRK: return cfg::HueSpeed;
    case IDC_OPACITY_TRK:  return cfg::Opacity * 100.0f;
    case IDC_WIDTH_TRK:    return cfg::RibbonThickness;
    case IDC_MINDIST_TRK:  return cfg::CurveInterpMinDistance;
    case IDC_PSIZE_TRK:    return cfg::ParticleSize * 100.0f;
    case IDC_TAIL_TRK:     return cfg::TailLifeMs;
    }
    return 0.0f;
}
static void GlassSetF(void*, int id, float v) {
    switch (id) {
    case IDC_HUESPEED_TRK: cfg::HueSpeed = v; break;
    case IDC_OPACITY_TRK:  cfg::Opacity = v / 100.0f; break;
    case IDC_WIDTH_TRK:    cfg::RibbonThickness = v; break;
    case IDC_MINDIST_TRK:  cfg::CurveInterpMinDistance = v; break;
    case IDC_PSIZE_TRK:    cfg::ParticleSize = v / 100.0f; break;
    case IDC_TAIL_TRK:     cfg::TailLifeMs = v; break;
    }
}
static int GlassGetI(void*, int id) {
    switch (id) {
    case IDC_PRESET_COMBO: return cfg::ColorPreset;
    case IDC_COLOR_BTN:    return (int)cfg::CustomColor;
    }
    return 0;
}
static void GlassSetI(void*, int id, int v) {
    if (id == IDC_PRESET_COMBO) cfg::ColorPreset = v;
}
static bool GlassGetB(void*, int id) {
    switch (id) {
    case IDC_JOINT_CHK:      return cfg::RoundTrailJoints;
    case IDC_SPARSE_CHK:     return cfg::SparsePointCurveInterp;
    case IDC_LOWFPS_CHK:     return cfg::LowFpsCurvePrediction;
    case IDC_PARTICLE_CHK:   return cfg::TriangleParticles;
    case IDC_GLOW_CHK:       return cfg::Glow;
    case IDC_HIDECURSOR_CHK: return cfg::NotWhenCursorHidden;
    case IDC_RAWINPUT_CHK:   return cfg::UseRawInput;
    case IDC_CAPTURE_CHK:    return cfg::ExcludeFromCapture;
    case IDC_SHOWSTART_CHK:  return cfg::ShowPanelOnStart;
    case IDC_AUTOSTART_CHK:  return AutostartIsEnabled();
    case IDC_WINBAND_CHK:    return cfg::BoostWindowBand;
    case IDC_PRIORITY_CHK:   return cfg::BoostHighPriority;
    case IDC_GLASS_UI_CHK:   return cfg::LiquidGlassUI;
    }
    return false;
}
static void GlassSetB(void*, int id, bool v) {
    switch (id) {
    case IDC_JOINT_CHK:      cfg::RoundTrailJoints = v; break;
    case IDC_SPARSE_CHK:     cfg::SparsePointCurveInterp = v; break;
    case IDC_LOWFPS_CHK:     cfg::LowFpsCurvePrediction = v; break;
    case IDC_PARTICLE_CHK:   cfg::TriangleParticles = v; break;
    case IDC_GLOW_CHK:       cfg::Glow = v; break;
    case IDC_HIDECURSOR_CHK: cfg::NotWhenCursorHidden = v; break;
    case IDC_RAWINPUT_CHK:   cfg::UseRawInput = v; break;
    case IDC_CAPTURE_CHK:    cfg::ExcludeFromCapture = v; break;
    case IDC_SHOWSTART_CHK:  cfg::ShowPanelOnStart = v; break;
    case IDC_AUTOSTART_CHK:  // 开机自启动写计划任务，不进 JSON
        if (v && !AutostartSet(true)) {
            MessageBoxW(GetActiveWindow(), L"创建计划任务需要管理员权限。\n请右键以管理员身份运行本程序后再开启。",
                        L"开机自启动", MB_ICONWARNING);
        } else if (!v) {
            AutostartSet(false);
        }
        break;
    case IDC_WINBAND_CHK:    cfg::BoostWindowBand = v; break;
    case IDC_PRIORITY_CHK:   cfg::BoostHighPriority = v; break;
    case IDC_GLASS_UI_CHK:   cfg::LiquidGlassUI = v; break;
    }
}
static void GlassGetText(void*, int id, wchar_t* buf, int cap) {
    if (id == IDC_BLACKLIST_EDT) wcsncpy_s(buf, (size_t)cap, cfg::Blacklist, _TRUNCATE);
}
static void GlassSetText(void*, int id, const wchar_t* txt) {
    if (id == IDC_BLACKLIST_EDT) wcscpy_s(cfg::Blacklist, txt);
}
static void GlassChanged(void*, int id) {
    switch (id) {
    case IDC_AUTOSTART_CHK:
        return;                                       // 计划任务已处理，不落盘
    case IDC_BLACKLIST_EDT:
        ParseBlacklist();
        break;
    case IDC_CAPTURE_CHK:
        ApplyCaptureAffinity();
        break;
    case IDC_WINBAND_CHK:
    case IDC_PRIORITY_CHK:
        ApplyBoostStatus();
        break;
    case IDC_GLASS_UI_CHK: {                          // 关闭玻璃界面 → 切回经典面板
        SaveSettings();
        if (!cfg::LiquidGlassUI) {
            GlassUiShow(false);
            CfgToControls(g_panel);
            ShowWindow(g_panel, SW_SHOW);
            SetForegroundWindow(g_panel);
            OverlayInsertAfter();
        }
        return;
    }
    default: break;
    }
    SaveSettings();
    if (id == IDC_WINBAND_CHK && cfg::BoostWindowBand &&
        !UiaHasAccess() && WinBoostElevated()) {
        bool launched = false;
        if (UiaAcquireAndRelaunch(&launched, true) == ERROR_SUCCESS && launched) {
            TrayRemove();
            ExitProcess(0);
        }
    }
}
static void GlassExitApp(void*) {
    SaveSettings();
    PostQuitMessage(0);
}
static bool AddBlacklistWindowAtPoint(int sx, int sy);   // 按屏幕坐标识别窗口进程并加入黑名单

static void GlassPickWindow(void*, int sx, int sy) {
    if (AddBlacklistWindowAtPoint(sx, sy)) {
        if (GlassUiIsVisible()) GlassUiSync();          // 刷新玻璃面板编辑框内容
    }
}
static void GlassPickColor(void*, HWND owner) {
    static COLORREF cust[16] = {};
    CHOOSECOLORW cc = { sizeof(cc) };
    cc.hwndOwner = owner;
    cc.rgbResult = cfg::CustomColor;
    cc.lpCustColors = cust;
    cc.Flags = CC_FULLOPEN | CC_RGBINIT;
    if (ChooseColorW(&cc)) {
        cfg::CustomColor = cc.rgbResult;
        cfg::ColorPreset = 1;                         // 选色即切到单色
        SaveSettings();
    }
}
static void GlassGetStatus(void*, wchar_t* buf, int cap) {
    const wchar_t* band;
    if (g_bandNow < 0)                                 band = L"不支持";
    else if (cfg::BoostWindowBand && g_bandNow <= 1)   band = L"桌面（无法提升）";
    else                                               band = WinBoostBandName(g_bandNow);
    swprintf_s(buf, (size_t)cap, L"UIAccess: %s   层级: %s   优先级: %s",
               WinBoostUIAccessEnabled() ? L"已获得" : L"未获得",
               band, WinBoostPriorityName());
}
static GlassHost MakeGlassHost() {
    GlassHost hst = {};
    hst.getInt = GlassGetI;      hst.setInt = GlassSetI;
    hst.getFloat = GlassGetF;    hst.setFloat = GlassSetF;
    hst.getBool = GlassGetB;     hst.setBool = GlassSetB;
    hst.getText = GlassGetText;  hst.setText = GlassSetText;
    hst.changed = GlassChanged;  hst.exitApp = GlassExitApp;
    hst.pickColor = GlassPickColor;
    hst.pickWindow = GlassPickWindow;
    hst.getStatus = GlassGetStatus;
    return hst;
}

// 当前活动面板（经典 / 液态玻璃）的显隐
static bool ActivePanelVisible() {
    return GlassActive() ? GlassUiIsVisible()
                         : (IsWindowVisible(g_panel) != FALSE);
}
static void ShowActivePanel(bool show) {
    if (GlassActive()) {
        GlassUiShow(show);
        if (show) OverlayInsertAfter();
    } else if (show) {
        ShowWindow(g_panel, SW_SHOW);
        SetForegroundWindow(g_panel);
        OverlayInsertAfter();
    } else {
        ShowWindow(g_panel, SW_HIDE);
    }
}

static HWND AddCtrl(HWND h, const wchar_t* cls, const wchar_t* txt, DWORD style,
                    int x, int y, int w, int hgt, int id) {
    HWND c = CreateWindowExW(0, cls, txt, WS_CHILD | WS_VISIBLE | style,
                             x, y, w, hgt, h, (HMENU)(INT_PTR)id, nullptr, nullptr);
    SendMessageW(c, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
    return c;
}

static LRESULT CALLBACK PanelProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    // Explorer 就绪/重启广播（注册消息，不是编译期常量，只能放在 switch 之前判断）。
    // 开机自启动时进程常比通知区域更早启动，靠这条广播补上托盘图标。
    if (m == TrayTaskbarCreatedMessage() && TrayTaskbarCreatedMessage() != 0) {
        TrayReAdd();
        return 0;
    }

    switch (m) {
    case WM_TIMER:
        // 托盘图标还没加成功就继续重试（最多约 20 次 / 30 秒）
        if (w == IDT_TRAY_RETRY) {
            static int s_tries = 0;
            if (TrayReAdd() || ++s_tries > 20) KillTimer(h, IDT_TRAY_RETRY);
            return 0;
        }
        break;
    case WM_HSCROLL:
    case WM_COMMAND: {
        if (LOWORD(w) == IDC_EXIT_BTN) {                     // 退出程序
            SaveSettings();
            PostQuitMessage(0);
            return 0;
        }
        if (LOWORD(w) == IDC_AUTOSTART_CHK) {                // 开机自启动（写计划任务，不进 JSON）
            if (g_initGuard) return 0;
            const bool want = IsDlgButtonChecked(h, IDC_AUTOSTART_CHK) == BST_CHECKED;
            if (want && !AutostartSet(true)) {
                MessageBoxW(h, L"创建计划任务需要管理员权限。\n请右键以管理员身份运行本程序后再勾选。",
                            L"开机自启动", MB_ICONWARNING);
                CheckDlgButton(h, IDC_AUTOSTART_CHK, BST_UNCHECKED);
            } else if (!want) {
                AutostartSet(false);
            }
            return 0;
        }
        if (LOWORD(w) == IDC_WINBAND_CHK || LOWORD(w) == IDC_PRIORITY_CHK) {
            if (g_initGuard) return 0;
            ApplyControlsToCfg(h);
            ApplyBoostStatus();                       // 立即应用层级 / 优先级
            SaveSettings();                           // 先落盘：新实例启动时要读它

            // 运行中才勾上「提升窗口层级」→ 立即换 UIAccess 令牌重启自身。
            // 与启动时同样的前提：进程已提权才能静默完成；未提权则保持现状。
            if (LOWORD(w) == IDC_WINBAND_CHK && cfg::BoostWindowBand &&
                !UiaHasAccess() && WinBoostElevated()) {
                bool launched = false;
                if (UiaAcquireAndRelaunch(&launched, true) == ERROR_SUCCESS && launched) {
                    TrayRemove();
                    ExitProcess(0);                   // 交棒给带 UIAccess 的新实例
                }
            }
            return 0;
        }
        if (LOWORD(w) == IDC_GLASS_UI_CHK) {                 // 切换界面类型：液态玻璃 (AndroidLiquidGlass-KMP 风格)
            if (g_initGuard) return 0;
            const bool want = IsDlgButtonChecked(h, IDC_GLASS_UI_CHK) == BST_CHECKED;
            if (want) {
                wchar_t why[200] = {};
                if (!GlassUiSupported(why, 200)) {           // 切换前检测当前设备是否支持
                    wchar_t msg[360];
                    swprintf_s(msg, L"当前设备不支持液态玻璃界面：\n%s", why);
                    MessageBoxW(h, msg, L"液态玻璃界面", MB_ICONWARNING);
                    CheckDlgButton(h, IDC_GLASS_UI_CHK, BST_UNCHECKED);
                    return 0;
                }
                ApplyControlsToCfg(h);
                cfg::LiquidGlassUI = true;
                SaveSettings();
                if (!g_glassReady) g_glassReady = GlassUiInit(GetModuleHandleW(nullptr), MakeGlassHost());
                if (g_glassReady) {
                    ShowWindow(h, SW_HIDE);
                    GlassUiShow(true);
                    OverlayInsertAfter();
                } else {
                    cfg::LiquidGlassUI = false;
                    SaveSettings();
                    CheckDlgButton(h, IDC_GLASS_UI_CHK, BST_UNCHECKED);
                }
            } else {
                cfg::LiquidGlassUI = false;
                SaveSettings();
            }
            return 0;
        }
        if (HIWORD(w) == CBN_SELCHANGE || HIWORD(w) == EN_CHANGE ||
            LOWORD(w) == IDC_JOINT_CHK ||
            LOWORD(w) == IDC_SPARSE_CHK || LOWORD(w) == IDC_LOWFPS_CHK ||
            LOWORD(w) == IDC_PARTICLE_CHK || LOWORD(w) == IDC_GLOW_CHK ||
            LOWORD(w) == IDC_HIDECURSOR_CHK || LOWORD(w) == IDC_SHOWSTART_CHK ||
            LOWORD(w) == IDC_RAWINPUT_CHK || LOWORD(w) == IDC_CAPTURE_CHK ||
            HIWORD(w) == EN_KILLFOCUS ||
            m == WM_HSCROLL) {
            if (g_initGuard) return 0;   // 控件创建/填充期的通知，不能写回配置
            ApplyControlsToCfg(h);
            SaveSettings();
            if (LOWORD(w) == IDC_CAPTURE_CHK) ApplyCaptureAffinity();       // 立即生效
        }
        if (LOWORD(w) == IDC_PICKWIN_BTN) return 0;          // 拖拽识别按钮（由子类处理）
        if (LOWORD(w) == IDC_COLOR_BTN) {                    // 自定义选色
            static COLORREF cust[16] = {};
            CHOOSECOLORW cc = { sizeof(cc) };
            cc.hwndOwner = h;
            cc.rgbResult = cfg::CustomColor;
            cc.lpCustColors = cust;
            cc.Flags = CC_FULLOPEN | CC_RGBINIT;
            if (ChooseColorW(&cc)) {
                cfg::CustomColor = cc.rgbResult;
                if (cfg::ColorPreset != 1) {                 // 选色即切到单色
                    cfg::ColorPreset = 1;
                    SendMessageW(GetDlgItem(h, IDC_PRESET_COMBO), CB_SETCURSEL, 1, 0);
                }
                SaveSettings();
            }
        }
        return 0;
    }
    case WM_TRAYICON: {
        // 托盘交互：模块只返回动作，具体行为由这里执行
        TrayAction a = TrayHandleMessage(h, w, l,
                                         ActivePanelVisible(),
                                         AutostartIsEnabled());
        if (a == TrayTogglePanel) {                          // 左键单击 / 菜单「显示设置」
            ShowActivePanel(!ActivePanelVisible());
        } else if (a == TrayToggleAutostart) {                // 菜单「开机自启动」
            const bool want = !AutostartIsEnabled();
            if (want && !AutostartSet(true))
                MessageBoxW(h, L"创建计划任务需要管理员权限。\n请右键以管理员身份运行本程序后再开启。",
                            L"开机自启动", MB_ICONWARNING);
            else if (!want)
                AutostartSet(false);
            CheckDlgButton(g_panel, IDC_AUTOSTART_CHK,
                           AutostartIsEnabled() ? BST_CHECKED : BST_UNCHECKED);
            if (GlassActive()) GlassUiSync();
        } else if (a == TrayExit) {                           // 菜单「退出」
            SaveSettings();
            PostQuitMessage(0);
        }
        return 0;
    }
    case WM_CLOSE: ShowWindow(h, SW_HIDE); return 0;         // 关闭 = 收进托盘
    }
    return DefWindowProcW(h, m, w, l);
}

// ---------- 黑名单拖拽识别：取屏幕坐标处窗口所属进程名加入黑名单 ----------
struct PickWinCtx { POINT pt; HWND found; };
static BOOL CALLBACK PickWinEnumProc(HWND h, LPARAM lp) {
    auto* c = (PickWinCtx*)lp;
    if (!IsWindowVisible(h) || IsIconic(h)) return TRUE;
    const LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    if (ex & WS_EX_TRANSPARENT) return TRUE;            // 跳过鼠标穿透覆盖层（如轨迹窗口）
    // 跳过 DWM 幽灵/隐形窗口（TextInputHost 等系统输入宿主常驻全屏 cloaked 窗口）
    if (FnDwmGetAttr pGet = LoadDwmGetAttr()) {
        DWORD cloaked = 0;
        if (SUCCEEDED(pGet(h, 14 /*DWMWA_CLOAKED*/, &cloaked, sizeof(cloaked))) && cloaked != 0)
            return TRUE;
    }
    // 跳过完全透明的分层窗口
    if ((ex & WS_EX_LAYERED) != 0) {
        COLORREF key = 0;
        BYTE alpha = 0;
        DWORD flags = 0;
        if (GetLayeredWindowAttributes(h, &key, &alpha, &flags) &&
            (flags & LWA_ALPHA) != 0 && alpha == 0)
            return TRUE;
    }
    wchar_t cls[64] = {};
    GetClassNameW(h, cls, 64);
    if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"Shell_TrayWnd"))
        return TRUE;                                    // 跳过桌面/任务栏
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (!pid || pid == GetCurrentProcessId()) return TRUE;   // 跳过本程序窗口（覆盖层/面板）
    RECT rc = {};
    if (!GetWindowRect(h, &rc) || !PtInRect(&rc, c->pt)) return TRUE;
    c->found = h;
    return FALSE;                                       // EnumWindows 按 Z 序从顶到底，首个命中即目标
}
static bool AddBlacklistWindowAtPoint(int sx, int sy) {
    PickWinCtx ctx = { { sx, sy }, nullptr };
    EnumWindows(PickWinEnumProc, (LPARAM)&ctx);
    if (!ctx.found) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(ctx.found, &pid);
    if (!pid || pid == GetCurrentProcessId()) return false;
    HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hp) return false;
    wchar_t path[MAX_PATH * 2] = {};
    DWORD sz = (DWORD)_countof(path);
    const bool ok = QueryFullProcessImageNameW(hp, 0, path, &sz) != FALSE;
    CloseHandle(hp);
    if (!ok) return false;
    const wchar_t* base = wcsrchr(path, L'\\');
    base = base ? base + 1 : path;
    if (!*base) return false;
    // 系统输入宿主不是用户想屏蔽的目标程序，直接忽略
    if (_wcsicmp(base, L"TextInputHost.exe") == 0) return false;
    // 去重（不区分大小写）：按 ; ； , 空格 拆分现有黑名单（与 ParseBlacklist 一致）
    std::wstring cur = cfg::Blacklist;
    {
        wchar_t tmp[256] = {};
        wcsncpy_s(tmp, cur.c_str(), _TRUNCATE);
        wchar_t* ctx2 = nullptr;
        for (wchar_t* tok = wcstok_s(tmp, L";；, ", &ctx2); tok;
             tok = wcstok_s(nullptr, L";；, ", &ctx2)) {
            if (_wcsicmp(tok, base) == 0) return false; // 已存在
        }
    }
    // 沿用现有黑名单的分隔符风格（默认分号）
    wchar_t sep = L';';
    if (cur.find(L';') == std::wstring::npos && cur.find(L',') != std::wstring::npos) sep = L',';
    std::wstring out = cur;
    while (!out.empty() && (out.back() == L' ' || out.back() == L';' || out.back() == L',' || out.back() == L'；'))
        out.pop_back();
    if (!out.empty()) out += sep;
    out += base;
    wcsncpy_s(cfg::Blacklist, _countof(cfg::Blacklist), out.c_str(), _TRUNCATE);
    ParseBlacklist();
    SaveSettings();
    if (g_panel && IsWindowVisible(g_panel))
        SetDlgItemTextW(g_panel, IDC_BLACKLIST_EDT, cfg::Blacklist);
    return true;
}

// 经典面板「拖到目标窗口识别」按钮子类：按住按钮拖到目标窗口松开
static LRESULT CALLBACK PickBtnSubclassProc(HWND h, UINT m, WPARAM w, LPARAM l,
                                            UINT_PTR, DWORD_PTR) {
    static bool dragging = false;
    switch (m) {
    case WM_LBUTTONDOWN:
        dragging = true;
        SetCapture(h);
        SetCursor(LoadCursorW(nullptr, IDC_CROSS));
        return 0;
    case WM_MOUSEMOVE:
        if (dragging) { SetCursor(LoadCursorW(nullptr, IDC_CROSS)); return 0; }
        break;
    case WM_LBUTTONUP:
        if (dragging) {
            dragging = false;
            if (GetCapture() == h) ReleaseCapture();
            POINT pt = {};
            GetCursorPos(&pt);
            AddBlacklistWindowAtPoint(pt.x, pt.y);
            return 0;
        }
        break;
    case WM_CAPTURECHANGED:
        dragging = false;
        break;
    }
    return DefSubclassProc(h, m, w, l);
}

static void CreatePanel(HINSTANCE inst) {
    WNDCLASSW wc = {};
    wc.lpfnWndProc = PanelProc;
    wc.hInstance = inst;
    wc.lpszClassName = L"mouse_trails_v2_panel";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    RegisterClassW(&wc);

    const int W = 400, H = 916;      // 高度按实际控件底边留白（含黑名单拖拽识别按钮）
    g_panel = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        wc.lpszClassName, L"鼠标轨迹 设置  (关闭 = 收进托盘 / 托盘单击恢复)", 
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, W, H, nullptr, nullptr, inst, nullptr);

    const int LX = 16, RW = W - 40, LABH = 20;
    g_initGuard = true;              // 创建控件全程抑制"写回配置+落盘"
    int y = 12;
    AddCtrl(g_panel, L"STATIC", L"颜色 — 预设:", 0, LX, y + 3, 100, LABH, 0);
    HWND cb = AddCtrl(g_panel, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP,
                      LX + 105, y, 130, 200, IDC_PRESET_COMBO);
    SendMessageW(cb, CB_ADDSTRING, 0, (LPARAM)L"彩虹流动");
    SendMessageW(cb, CB_ADDSTRING, 0, (LPARAM)L"单色");
    AddCtrl(g_panel, L"BUTTON", L"自定义颜色...", BS_PUSHBUTTON,
            LX + 245, y - 2, 120, 26, IDC_COLOR_BTN);
    y += 34;
    g_hueLbl = AddCtrl(g_panel, L"STATIC", L"", 0, LX, y, RW, LABH, 0); y += LABH;
    AddCtrl(g_panel, L"msctls_trackbar32", L"", TBS_HORZ | TBS_AUTOTICKS,
            LX, y, RW, 30, IDC_HUESPEED_TRK);
    SendDlgItemMessageW(g_panel, IDC_HUESPEED_TRK, TBM_SETRANGE, TRUE, MAKELPARAM(0, 360));
    y += 34;
    g_opaLbl = AddCtrl(g_panel, L"STATIC", L"", 0, LX, y, RW, LABH, 0); y += LABH;
    AddCtrl(g_panel, L"msctls_trackbar32", L"", TBS_HORZ | TBS_AUTOTICKS,
            LX, y, RW, 30, IDC_OPACITY_TRK);
    SendDlgItemMessageW(g_panel, IDC_OPACITY_TRK, TBM_SETRANGE, TRUE, MAKELPARAM(0, 100));
    y += 34;
    g_wLbl = AddCtrl(g_panel, L"STATIC", L"", 0, LX, y, RW, LABH, 0); y += LABH;
    AddCtrl(g_panel, L"msctls_trackbar32", L"", TBS_HORZ | TBS_AUTOTICKS,
            LX, y, RW, 30, IDC_WIDTH_TRK);
    SendDlgItemMessageW(g_panel, IDC_WIDTH_TRK, TBM_SETRANGE, TRUE, MAKELPARAM(1, 40));
    y += 34;
    AddCtrl(g_panel, L"BUTTON", L"圆形轨迹接头", BS_AUTOCHECKBOX,
            LX, y, RW, LABH, IDC_JOINT_CHK); y += 26;
    AddCtrl(g_panel, L"BUTTON", L"稀疏点曲线插值", BS_AUTOCHECKBOX,
            LX, y, RW, LABH, IDC_SPARSE_CHK); y += 26;
    g_mdLbl = AddCtrl(g_panel, L"STATIC", L"", 0, LX, y, RW, LABH, 0); y += LABH;
    AddCtrl(g_panel, L"msctls_trackbar32", L"", TBS_HORZ | TBS_AUTOTICKS,
            LX, y, RW, 30, IDC_MINDIST_TRK);
    SendDlgItemMessageW(g_panel, IDC_MINDIST_TRK, TBM_SETRANGE, TRUE, MAKELPARAM(1, 64));
    y += 34;
    AddCtrl(g_panel, L"BUTTON", L"低FPS曲线预测", BS_AUTOCHECKBOX,
            LX, y, RW, LABH, IDC_LOWFPS_CHK); y += 26;
    AddCtrl(g_panel, L"BUTTON", L"三角形粒子", BS_AUTOCHECKBOX,
            LX, y, RW, LABH, IDC_PARTICLE_CHK); y += 26;
    g_pLbl = AddCtrl(g_panel, L"STATIC", L"", 0, LX, y, RW, LABH, 0); y += LABH;
    AddCtrl(g_panel, L"msctls_trackbar32", L"", TBS_HORZ | TBS_AUTOTICKS,
            LX, y, RW, 30, IDC_PSIZE_TRK);
    SendDlgItemMessageW(g_panel, IDC_PSIZE_TRK, TBM_SETRANGE, TRUE, MAKELPARAM(10, 400));
    y += 34;
    AddCtrl(g_panel, L"BUTTON", L"辉光", BS_AUTOCHECKBOX,
            LX, y, RW, LABH, IDC_GLOW_CHK); y += 26;
    g_tailLbl = AddCtrl(g_panel, L"STATIC", L"", 0, LX, y, RW, LABH, 0); y += LABH;
    AddCtrl(g_panel, L"msctls_trackbar32", L"", TBS_HORZ | TBS_AUTOTICKS,
            LX, y, RW, 30, IDC_TAIL_TRK);
    SendDlgItemMessageW(g_panel, IDC_TAIL_TRK, TBM_SETRANGE, TRUE, MAKELPARAM(100, 1500));
    y += 34;
    AddCtrl(g_panel, L"BUTTON", L"光标隐藏时停用", BS_AUTOCHECKBOX,
            LX, y, RW, LABH, IDC_HIDECURSOR_CHK); y += 26;
    AddCtrl(g_panel, L"BUTTON", L"使用鼠标原始输入（高精度采样）", BS_AUTOCHECKBOX,
            LX, y, RW, LABH, IDC_RAWINPUT_CHK); y += 26;
    AddCtrl(g_panel, L"BUTTON", L"屏幕捕获时隐藏（截图/录屏不可见）", BS_AUTOCHECKBOX,
            LX, y, RW, LABH, IDC_CAPTURE_CHK); y += 26;
    AddCtrl(g_panel, L"STATIC", L"进程黑名单 (分号分隔):", 0, LX, y, RW, LABH, 0); y += LABH;
    // 初始文本传空，避免创建瞬间的 EN_CHANGE 拿到"半成品"状态；创建后再填入真实值
    AddCtrl(g_panel, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP,
            LX, y, RW, 24, IDC_BLACKLIST_EDT);
    SetDlgItemTextW(g_panel, IDC_BLACKLIST_EDT, cfg::Blacklist);
    y += 34;
    {
        HWND pickBtn = AddCtrl(g_panel, L"BUTTON", L"按住拖到目标窗口识别并加入黑名单", BS_PUSHBUTTON,
                               LX, y, RW, 26, IDC_PICKWIN_BTN);
        SetWindowSubclass(pickBtn, PickBtnSubclassProc, 1, 0);
    }
    y += 32;
    AddCtrl(g_panel, L"BUTTON", L"启动时显示设置窗口", BS_AUTOCHECKBOX,
            LX, y, 190, LABH, IDC_SHOWSTART_CHK);
    y += 26;
    AddCtrl(g_panel, L"BUTTON", L"开机自启动", BS_AUTOCHECKBOX,
            LX, y, 190, LABH, IDC_AUTOSTART_CHK);
    y += 26;
    AddCtrl(g_panel, L"BUTTON", L"提升窗口层级 (UIAccess，需管理员启动)", BS_AUTOCHECKBOX,
            LX, y, RW, LABH, IDC_WINBAND_CHK);
    y += 26;
    AddCtrl(g_panel, L"BUTTON", L"高进程优先级", BS_AUTOCHECKBOX,
            LX, y, RW, LABH, IDC_PRIORITY_CHK);
    y += 26;
    AddCtrl(g_panel, L"BUTTON", L"液态玻璃界面 (AndroidLiquidGlass-KMP)", BS_AUTOCHECKBOX,
            LX, y, RW, LABH, IDC_GLASS_UI_CHK);
    y += 26;
    g_boostLbl = AddCtrl(g_panel, L"STATIC", L"", 0, LX, y, RW, 36, 0);
    y += 42;
    AddCtrl(g_panel, L"BUTTON", L"退出程序", BS_PUSHBUTTON,
            W - 136, y - 4, 108, 30, IDC_EXIT_BTN);

    CfgToControls(g_panel);
    g_initGuard = false;             // 控件已就绪，恢复用户操作的实时保存
}

int main() {
    srand(GetTickCount());
    // Per-Monitor-V2 DPI 感知：修复缩放屏下丝带与光标的偏移错位
    typedef BOOL(WINAPI* FnSetCtx)(DPI_AWARENESS_CONTEXT);
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    auto pSetCtx = (FnSetCtx)GetProcAddress(u32, "SetProcessDpiAwarenessContext");
    if (pSetCtx) {
        if (!pSetCtx(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
            SetProcessDPIAware();
    } else {
        SetProcessDPIAware();
    }

    InitCommonControls();
    LoadSettings();

    // 按配置自动获取 UIAccess（静默，无 UAC 弹窗）：
    //   仅在「已提权」时可行——复制 winlogon 令牌必须管理员上下文。计划任务
    //   已设为「最高权限」，登录自启时进程本身就是管理员，所以不需要任何点击。
    //   手动双击启动（非管理员）则跳过，等下次以管理员身份启动时再生效。
    //   --uia-elevate 是重启标记：万一新进程仍拿不到权限，不再重启，避免死循环。
    const bool uiaRelaunched = wcsstr(GetCommandLineW(), L"--uia-elevate") != nullptr;
    const bool showPanelArg = wcsstr(GetCommandLineW(), L"--show-panel") != nullptr;
    if (!uiaRelaunched && cfg::BoostWindowBand && !UiaHasAccess() && WinBoostElevated()) {
        bool launched = false;
        if (UiaAcquireAndRelaunch(&launched, cfg::ShowPanelOnStart) == ERROR_SUCCESS && launched)
            ExitProcess(0);                    // 交棒给带 UIAccess 的新实例
    }

    g_vsX = GetSystemMetrics(SM_XVIRTUALSCREEN);
    g_vsY = GetSystemMetrics(SM_YVIRTUALSCREEN);
    g_vsW = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    g_vsH = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    g_needResize.store(true);        // 缓冲区/离屏表面由渲染线程按实际分辨率建立

    HINSTANCE inst = GetModuleHandleW(nullptr);

    WNDCLASSW wc = {};
    wc.lpfnWndProc = OverlayProc;
    wc.hInstance = inst;
    wc.lpszClassName = L"mouse_trails_v2";
    RegisterClassW(&wc);
    g_hwnd = CreateWindowExW(
        kOverlayWantEx,
        wc.lpszClassName, L"鼠标轨迹", WS_POPUP,
        g_vsX, g_vsY, g_vsW, g_vsH, nullptr, nullptr, inst, nullptr);
    if (!g_hwnd) return 1;
    // 不透明 alpha=255 + WS_EX_LAYERED|WS_EX_TRANSPARENT：整个覆盖层对鼠标完全穿透（跨进程）
    SetLayeredWindowAttributes(g_hwnd, 0, 255, LWA_ALPHA);
    g_trailGpu.Init(g_hwnd, g_vsW, g_vsH);   // D3D11 + DirectComposition 透明覆盖层
    g_needResize.store(false);
    ShowWindow(g_hwnd, SW_SHOWNOACTIVATE);
    ApplyOverlayTransparentBackground();     // 轨迹覆盖层始终透明背景

    CreatePanel(inst);
    // 液态玻璃界面：按配置创建；检测到当前设备不支持时自动回退到经典面板
    if (cfg::LiquidGlassUI) {
        wchar_t why[200] = {};
        if (GlassUiSupported(why, 200))
            g_glassReady = GlassUiInit(inst, MakeGlassHost());
        if (!g_glassReady) { cfg::LiquidGlassUI = false; SaveSettings(); }
    }
    ApplyBoostStatus();                            // 启动时按配置应用优先级 / 窗口层级
    ApplyCaptureAffinity();                        // 启动时按配置应用显示亲和度（捕获隐藏）
    // 自绘程序图标（深色圆角底 + 彩虹弧线 + 末端三角），同时用于窗口与托盘
    HICON hIconBig = CreateAppIcon(32);
    HICON hIconSm  = CreateAppIcon(16);
    SendMessageW(g_panel, WM_SETICON, ICON_BIG,   (LPARAM)hIconBig);
    SendMessageW(g_panel, WM_SETICON, ICON_SMALL, (LPARAM)hIconSm);
    // 托盘图标：开机自启动时 Explorer 往往还没就绪，NIM_ADD 会失败，
    // 因此失败后启动定时器重试（同时靠 TaskbarCreated 广播兜底）。
    AutostartMigrateLegacy();               // 旧版计划任务改名并指向新 exe
    if (!TrayInit(g_panel, hIconBig, L"鼠标轨迹"))
        SetTimer(g_panel, IDT_TRAY_RETRY, 1500, nullptr);

    // 鼠标原始输入（事件驱动采样）；失败时采样线程会自动回落 2ms 轮询
    RawInputStart();

    // 默认打开设置窗口（可关）；运行中勾选「提升窗口层级」触发的重启会带 --show-panel
    if (cfg::ShowPanelOnStart || showPanelArg) {
        if (GlassActive()) {
            GlassUiShow(true);
            OverlayInsertAfter();
        } else {
            ShowWindow(g_panel, SW_SHOW);
            SetForegroundWindow(g_panel);
            OverlayInsertAfter();
        }
    }

    CreateThread(nullptr, 0, SamplerThread, nullptr, 0, nullptr);
    CreateThread(nullptr, 0, RenderThread, nullptr, 0, nullptr);
    g_guardEvt = CreateEventW(nullptr, FALSE, FALSE, nullptr);   // 独立守护线程（5 秒周期）
    if (g_guardEvt) CreateThread(nullptr, 0, GuardThread, nullptr, 0, nullptr);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
        if (msg.message == WM_QUIT) break;
    }
    g_run.store(false);
    if (g_guardEvt) SetEvent(g_guardEvt);
    Sleep(60);
    g_trailGpu.Shutdown();
    GpuGlassShutdown();
    SaveSettings();
    TrayRemove();
    RawInputStop();
    DestroyAppIcon(hIconBig);
    DestroyAppIcon(hIconSm);
    return 0;
}
