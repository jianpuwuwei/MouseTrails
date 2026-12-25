// ============================================================================
// tray_and_icon.cpp —— 托盘图标 + 运行时自绘程序图标 + 开机自启动
//
// 依赖：user32.lib gdi32.lib shell32.lib advapi32.lib（最后一项为注册表 API）
// 编译：cl /O2 /EHsc /utf-8 /DUNICODE /D_UNICODE tray_and_icon.cpp
// 说明：本文件不含 main()，也不注册窗口类；托盘回调由主程序窗口过程转交。
// ============================================================================

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "tray_and_icon.h"
#include <shellapi.h>      // NOTIFYICONDATAW / Shell_NotifyIconW（windows.h 不含此头）
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")    // Shell_NotifyIconW
#pragma comment(lib, "advapi32.lib")   // 注册表 API

// ============================================================================
// 内部：二维几何 / 颜色 / DIB 画布
// ============================================================================
namespace {

struct Vec2 { double x, y; };

// 三次贝塞尔曲线求值
Vec2 Bez(const Vec2& p0, const Vec2& p1, const Vec2& p2, const Vec2& p3, double t) {
    const double u = 1.0 - t;
    const double a = u * u * u, b = 3.0 * u * u * t, c = 3.0 * u * t * t, d = t * t * t;
    Vec2 r = { a * p0.x + b * p1.x + c * p2.x + d * p3.x,
               a * p0.y + b * p1.y + c * p2.y + d * p3.y };
    return r;
}

// 三次贝塞尔曲线切线（未归一化）
Vec2 BezTan(const Vec2& p0, const Vec2& p1, const Vec2& p2, const Vec2& p3, double t) {
    const double u = 1.0 - t;
    Vec2 r = { 3.0 * u * u * (p1.x - p0.x) + 6.0 * u * t * (p2.x - p1.x) + 3.0 * t * t * (p3.x - p2.x),
               3.0 * u * u * (p1.y - p0.y) + 6.0 * u * t * (p2.y - p1.y) + 3.0 * t * t * (p3.y - p2.y) };
    return r;
}

Vec2 UnitOf(const Vec2& v) {
    const double len = std::sqrt(v.x * v.x + v.y * v.y);
    Vec2 r = (len < 1e-9) ? Vec2{ 1.0, 0.0 } : Vec2{ v.x / len, v.y / len };
    return r;
}

POINT ToPt(const Vec2& v) {
    POINT p = { (LONG)(v.x + 0.5), (LONG)(v.y + 0.5) };
    return p;
}

COLORREF MixColor(COLORREF from, COLORREF to, double t) {
    if (t < 0.0) t = 0.0;
    if (t > 1.0) t = 1.0;
    auto channel = [t](int a, int b) { return (int)(a + (b - a) * t + 0.5); };
    return RGB(channel(GetRValue(from), GetRValue(to)),
               channel(GetGValue(from), GetGValue(to)),
               channel(GetBValue(from), GetBValue(to)));
}

// 弧线配色：青 → 品红 → 黄
COLORREF ArcColor(double t) {
    const COLORREF cyan = RGB(0, 236, 255);
    const COLORREF magenta = RGB(255, 72, 209);
    const COLORREF yellow = RGB(255, 210, 64);
    if (t < 0.5) return MixColor(cyan, magenta, t * 2.0);
    return MixColor(magenta, yellow, (t - 0.5) * 2.0);
}

// 弧线在参数 t 处的半宽（像素），minW 为下限，保证小尺寸下细线不小于约 1.5px
double ArcHalfWidth(double t, double S, double minW) {
    double w = S * (0.150 + (0.045 - 0.150) * t);   // 起端最粗，末端最细
    if (w < minW) w = minW;
    return w * 0.5;
}

// 32 位自上而下 DIB 内存画布（Alpha 通道由我们自己填充）
struct Dib {
    HBITMAP bmp = nullptr;
    HDC     dc = nullptr;
    void*   bits = nullptr;
    int     w = 0, h = 0;
};

bool DibCreate(Dib& d, int w, int h) {
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;        // 负高度 = 自上而下，行序与屏幕一致
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    d.bmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &d.bits, nullptr, 0);
    if (!d.bmp || !d.bits) return false;
    d.dc = CreateCompatibleDC(nullptr);
    if (!d.dc) return false;
    SelectObject(d.dc, d.bmp);
    d.w = w;
    d.h = h;
    return true;
}

void DibDestroy(Dib& d) {
    if (d.dc) { DeleteDC(d.dc); d.dc = nullptr; }
    if (d.bmp) { DeleteObject(d.bmp); d.bmp = nullptr; }
    d.bits = nullptr;
}

// ---------------------------------------------------------------------------
// 把图标的所有几何形状画到 dc 上
//   S    ：画布边长（已按超采样倍率放大，例如 32px 图标 S=128）
//   mask ：true 时全部用纯白绘制，用来生成覆盖率（透明通道）
// ---------------------------------------------------------------------------
void DrawIconShapes(HDC dc, int S, bool mask, int ss) {
    SetPolyFillMode(dc, WINDING);

    // ---- 1. 深色圆角方形底 ----
    const double pad = S * 0.055;
    const double radius = S * 0.20;
    HBRUSH brBase = CreateSolidBrush(mask ? RGB(255, 255, 255) : RGB(22, 22, 30));
    HPEN   penEdge = CreatePen(PS_SOLID, ss, mask ? RGB(255, 255, 255) : RGB(88, 96, 134));
    HGDIOBJ oldBrush = SelectObject(dc, brBase);
    HGDIOBJ oldPen = SelectObject(dc, penEdge);
    RoundRect(dc, (int)pad, (int)pad, (int)(S - pad), (int)(S - pad),
              (int)(radius * 2), (int)(radius * 2));

    // ---- 2. 彩虹弧形尾迹：左下 → 右上，沿弧线逐渐变细 ----
    SelectObject(dc, GetStockObject(NULL_PEN));    // 之后的多边形不要描边

    const Vec2 P0 = { 0.160, 0.840 };
    const Vec2 P1 = { 0.240, 0.520 };
    const Vec2 P2 = { 0.500, 0.270 };
    const Vec2 P3 = { 0.780, 0.200 };
    const int  SEG = 64;                           // 分段数：颜色靠分段渐变，够密就平滑
    const double minW = ss * 1.5;                  // 线宽下限（最终图约 1.5px）

    for (int i = 0; i < SEG; ++i) {
        const double t0 = (double)i / SEG;
        const double t1 = (double)(i + 1) / SEG;
        const double ta = (i == 0) ? 0.0 : t0 - 0.35 / SEG;              // 与前段微重叠，消除接缝
        const double tb = (i == SEG - 1) ? 1.0 : t1 + 0.35 / SEG;

        const Vec2 ca = Bez(P0, P1, P2, P3, ta);
        const Vec2 cb = Bez(P0, P1, P2, P3, tb);
        const Vec2 da = UnitOf(BezTan(P0, P1, P2, P3, ta));
        const Vec2 db = UnitOf(BezTan(P0, P1, P2, P3, tb));
        const Vec2 na = { -da.y, da.x };           // 法线
        const Vec2 nb = { -db.y, db.x };
        const double ha = ArcHalfWidth(ta, S, minW);
        const double hb = ArcHalfWidth(tb, S, minW);

        POINT q[4] = {
            ToPt({ ca.x * S + na.x * ha, ca.y * S + na.y * ha }),
            ToPt({ cb.x * S + nb.x * hb, cb.y * S + nb.y * hb }),
            ToPt({ cb.x * S - nb.x * hb, cb.y * S - nb.y * hb }),
            ToPt({ ca.x * S - na.x * ha, ca.y * S - na.y * ha }),
        };

        HBRUSH br = CreateSolidBrush(mask ? RGB(255, 255, 255) : ArcColor((t0 + t1) * 0.5));
        SelectObject(dc, br);
        Polygon(dc, q, 4);
        SelectObject(dc, GetStockObject(NULL_BRUSH));   // 先取消选中再删除画笔
        DeleteObject(br);
    }

    // ---- 3. 弧线末端小三角（呼应主程序的三角形粒子）----
    const Vec2 dir = UnitOf({ P3.x - P2.x, P3.y - P2.y });     // 末端切线方向
    const Vec2 per = { -dir.y, dir.x };                        // 切线法向
    const Vec2 tip = { P3.x + dir.x * 0.125, P3.y + dir.y * 0.125 };
    const Vec2 base = { P3.x - dir.x * 0.020, P3.y - dir.y * 0.020 };
    const double halfBase = 0.095;

    POINT tri[3] = {
        ToPt({ tip.x * S, tip.y * S }),
        ToPt({ (base.x + per.x * halfBase) * S, (base.y + per.y * halfBase) * S }),
        ToPt({ (base.x - per.x * halfBase) * S, (base.y - per.y * halfBase) * S }),
    };

    HBRUSH brTri = CreateSolidBrush(mask ? RGB(255, 255, 255) : RGB(255, 246, 168));
    SelectObject(dc, brTri);
    Polygon(dc, tri, 3);
    SelectObject(dc, GetStockObject(NULL_BRUSH));
    DeleteObject(brTri);

    // ---- 还原 GDI 对象 ----
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(brBase);
    DeleteObject(penEdge);
}

// ---------------------------------------------------------------------------
// 超采样画布 → 目标尺寸的预乘 alpha 像素（0xAARRGGBB，与 DIB 内存布局一致）
//   覆盖率取自白模，颜色取自彩色画布；最终分量 = 颜色 × 覆盖率（即预乘 alpha）
// ---------------------------------------------------------------------------
void ResolvePremultiplied(const uint32_t* color, const uint32_t* mask,
                          int ss, int size, uint32_t* out) {
    const int S = size * ss;
    const double inv = 1.0 / (double)(ss * ss);

    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            double sumA = 0.0, sumR = 0.0, sumG = 0.0, sumB = 0.0;
            for (int dy = 0; dy < ss; ++dy) {
                const uint32_t* mrow = mask + (size_t)(y * ss + dy) * S + (size_t)x * ss;
                const uint32_t* crow = color + (size_t)(y * ss + dy) * S + (size_t)x * ss;
                for (int dx = 0; dx < ss; ++dx) {
                    const uint32_t m = mrow[dx];
                    const uint32_t c = crow[dx];
                    // 白模像素：白 = 全覆盖，黑 = 透明（RGB 三通道取均值）
                    const double cov = ((m & 0xFFu) + ((m >> 8) & 0xFFu) + ((m >> 16) & 0xFFu)) / 765.0;
                    sumA += cov;
                    sumR += cov * (double)(c & 0xFFu) / 255.0;
                    sumG += cov * (double)((c >> 8) & 0xFFu) / 255.0;
                    sumB += cov * (double)((c >> 16) & 0xFFu) / 255.0;
                }
            }

            double a = sumA * inv;
            double r = sumR * inv;
            double g = sumG * inv;
            double b = sumB * inv;
            // 预乘分量不允许超过 alpha（消除四舍五入导致的溢出）
            if (r > a) r = a;
            if (g > a) g = a;
            if (b > a) b = a;

            const uint32_t A = (uint32_t)(a * 255.0 + 0.5);
            const uint32_t R = (uint32_t)(r * 255.0 + 0.5);
            const uint32_t G = (uint32_t)(g * 255.0 + 0.5);
            const uint32_t B = (uint32_t)(b * 255.0 + 0.5);
            out[(size_t)y * size + x] = (A << 24) | (B << 16) | (G << 8) | R;
        }
    }
}

// ---------------------------------------------------------------------------
// 开机自启动用的注册表位置与值名
// ---------------------------------------------------------------------------
const wchar_t* const kRunKeyPath = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
const wchar_t* const kRunValue = L"MouseTrails";

// 生成带双引号的 exe 完整路径（""C:\...\mouse_trails.exe""）
bool BuildQuotedExePath(wchar_t* out, int cch) {
    wchar_t exe[32768] = {};
    const DWORD n = GetModuleFileNameW(nullptr, exe, (DWORD)(sizeof(exe) / sizeof(exe[0])));
    if (n == 0 || n >= sizeof(exe) / sizeof(exe[0])) return false;
    if (cch < (int)n + 3) return false;

    out[0] = L'"';
    memcpy(out + 1, exe, (size_t)n * sizeof(wchar_t));
    out[n + 1] = L'"';
    out[n + 2] = L'\0';
    return true;
}

// ---------------------------------------------------------------------------
// 托盘模块状态
// ---------------------------------------------------------------------------
HWND    s_trayOwner = nullptr;
HICON   s_trayIcon = nullptr;
bool    s_trayAdded = false;
const UINT TRAY_ID = 1;
wchar_t s_trayTip[128] = L"鼠标轨迹";

void FillNid(NOTIFYICONDATAW& nid, DWORD flags) {
    ZeroMemory(&nid, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd = s_trayOwner;
    nid.uID = TRAY_ID;
    nid.uFlags = flags;
    nid.uCallbackMessage = WM_TRAYICON;
    if (flags & NIF_ICON) nid.hIcon = s_trayIcon ? s_trayIcon : LoadIconW(nullptr, IDI_APPLICATION);
    if (flags & NIF_TIP) lstrcpynW(nid.szTip, s_trayTip, ARRAYSIZE(nid.szTip));
}

} // namespace

// ============================================================================
// 1. 运行时自绘程序图标
// ============================================================================
HICON CreateAppIcon(int size) {
    if (size < 8) size = 8;
    if (size > 256) size = 256;

    // 小图标用更高超采样倍率，保证 16×16 下边缘依然平滑
    const int ss = (size <= 20) ? 8 : 4;
    const int S = size * ss;

    Dib col, msk;
    if (!DibCreate(col, S, S)) return nullptr;
    if (!DibCreate(msk, S, S)) { DibDestroy(col); return nullptr; }

    // 画布清黑：黑底等价于“无颜色”，最终只需按覆盖率相乘即可得到预乘 alpha
    PatBlt(col.dc, 0, 0, S, S, BLACKNESS);
    PatBlt(msk.dc, 0, 0, S, S, BLACKNESS);

    DrawIconShapes(col.dc, S, false, ss);    // 彩色层
    DrawIconShapes(msk.dc, S, true, ss);     // 覆盖率层
    GdiFlush();

    Dib icon;
    if (!DibCreate(icon, size, size)) { DibDestroy(col); DibDestroy(msk); return nullptr; }
    ResolvePremultiplied((const uint32_t*)col.bits, (const uint32_t*)msk.bits,
                         ss, size, (uint32_t*)icon.bits);
    GdiFlush();

    // 颜色位图需要先退出内存 DC（DIB 段的像素在位图删除前一直有效）
    const uint32_t* px = (const uint32_t*)icon.bits;
    DeleteDC(icon.dc);
    icon.dc = nullptr;
    HBITMAP hbmColor = icon.bmp;

    // AND 掩码（1bpp）：全透明像素置 1（保留屏幕），其余置 0。
    // 注意 CreateBitmap 的 lpBits 按 WORD 对齐行宽（((w+15)/16)*2 字节），
    // 而不是 DIB 的 DWORD 对齐；用错会让 16/48 等宽度的掩码逐行错位。
    const int stride = ((size + 15) / 16) * 2;   // 最大 256 → 32 字节/行
    unsigned char maskBits[32 * 256] = {};
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const uint32_t a = px[(size_t)y * size + x] >> 24;
            if (a < 8) maskBits[(size_t)y * stride + (x >> 3)] |= (unsigned char)(0x80u >> (x & 7));
        }
    }

    HBITMAP hbmMask = CreateBitmap(size, size, 1, 1, maskBits);
    if (!hbmMask) {
        DeleteObject(hbmColor);
        DibDestroy(col);
        DibDestroy(msk);
        return nullptr;
    }

    ICONINFO ii = {};
    ii.fIcon = TRUE;
    ii.hbmMask = hbmMask;
    ii.hbmColor = hbmColor;
    HICON hIcon = CreateIconIndirect(&ii);

    DeleteObject(hbmMask);
    DeleteObject(hbmColor);
    DibDestroy(col);
    DibDestroy(msk);
    return hIcon;
}

void DestroyAppIcon(HICON icon) {
    if (icon) DestroyIcon(icon);
}

// ============================================================================
// 2. 托盘图标
// ============================================================================
bool TrayInit(HWND owner, HICON icon, const wchar_t* tip) {
    if (!owner) return false;

    s_trayOwner = owner;
    s_trayIcon = icon;
    if (tip) lstrcpynW(s_trayTip, tip, ARRAYSIZE(s_trayTip));

    s_trayAdded = false;
    return TrayReAdd();
}

// Explorer 尚未就绪时 NIM_ADD 会直接失败；已经注册过则这次调用等于刷新图标。
// 幂等，可以放心被"TaskbarCreated"广播和重试定时器反复调用。
bool TrayReAdd() {
    if (!s_trayOwner) return false;

    NOTIFYICONDATAW nid;
    FillNid(nid, NIF_ICON | NIF_MESSAGE | NIF_TIP);
    s_trayAdded = Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;
    if (!s_trayAdded) {
        // Explorer 偶尔尚未就绪：立即再试一次
        s_trayAdded = Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;
    }
    return s_trayAdded;
}

UINT TrayTaskbarCreatedMessage() {
    static const UINT msg = RegisterWindowMessageW(L"TaskbarCreated");
    return msg;
}

void TraySetIcon(HICON icon) {
    s_trayIcon = icon;
    if (!s_trayAdded) return;

    NOTIFYICONDATAW nid;
    FillNid(nid, NIF_ICON);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void TraySetTip(const wchar_t* tip) {
    if (!tip) return;
    lstrcpynW(s_trayTip, tip, ARRAYSIZE(s_trayTip));
    if (!s_trayAdded) return;

    NOTIFYICONDATAW nid;
    FillNid(nid, NIF_TIP);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void TrayRemove() {
    if (!s_trayAdded) return;

    NOTIFYICONDATAW nid;
    FillNid(nid, 0);
    Shell_NotifyIconW(NIM_DELETE, &nid);
    s_trayAdded = false;
}

TrayAction TrayHandleMessage(HWND owner, WPARAM wParam, LPARAM lParam,
                             bool panelVisible, bool autostartOn) {
    if (!owner || (UINT)wParam != TRAY_ID) return TrayNone;

    const UINT evt = (UINT)LOWORD(lParam);
    // 左键单击（含双击）：切换设置面板显隐
    if (evt == WM_LBUTTONUP || evt == WM_LBUTTONDBLCLK) return TrayTogglePanel;
    // 右键：弹出菜单（WM_CONTEXTMENU 兼容新版通知行为）
    if (evt != WM_RBUTTONUP && evt != WM_CONTEXTMENU) return TrayNone;

    enum { CMD_SHOW = 1, CMD_AUTOSTART = 2, CMD_EXIT = 3 };

    HMENU menu = CreatePopupMenu();
    if (!menu) return TrayNone;

    AppendMenuW(menu, MF_STRING | (panelVisible ? MF_CHECKED : 0), CMD_SHOW, L"显示设置");
    AppendMenuW(menu, MF_STRING | (autostartOn ? MF_CHECKED : 0), CMD_AUTOSTART, L"开机自启动");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, CMD_EXIT, L"退出");
    SetMenuDefaultItem(menu, CMD_SHOW, FALSE);

    POINT pt = { 0, 0 };
    GetCursorPos(&pt);

    // 必须置前台，否则菜单弹出后点击别处不会消失
    SetForegroundWindow(owner);
    const UINT cmd = (UINT)TrackPopupMenu(menu,
                                          TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
                                          pt.x, pt.y, 0, owner, nullptr);
    // 必须补一条空消息，让菜单真正关闭
    PostMessageW(owner, WM_NULL, 0, 0);
    DestroyMenu(menu);

    switch (cmd) {
    case CMD_SHOW:      return TrayTogglePanel;
    case CMD_AUTOSTART: return TrayToggleAutostart;
    case CMD_EXIT:      return TrayExit;
    }
    return TrayNone;
}

// ============================================================================
// 3. 开机自启动（Windows 计划任务，登录时触发）
//
// 不再写 HKCU\...\Run，而是建一个「登录触发器」计划任务：
//   - 在任务计划程序里可见、可禁用、可设权限，不会被安全软件当成注册表自启项拦掉；
//   - 任务 XML 里的 LogonTrigger 保证只在当前用户登录后启动一次。
// 老版本留下的 Run 值会在启用计划任务时一并清除，避免开机启动两份。
// ============================================================================
const wchar_t* const kTaskName = L"MouseTrails";
const wchar_t* const kLegacyTaskName = L"MouseTrailsV2";

// 无控制台地同步执行 schtasks.exe，返回退出码（0 = 成功）
static DWORD RunSchtasks(const std::wstring& args) {
    wchar_t sys[MAX_PATH] = {};
    if (GetSystemDirectoryW(sys, MAX_PATH) == 0) return (DWORD)-1;
    const std::wstring exe = std::wstring(sys) + L"\\schtasks.exe";
    std::wstring cmd = L"\"" + exe + L"\" " + args;
    std::vector<wchar_t> line(cmd.begin(), cmd.end());
    line.push_back(L'\0');

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return (DWORD)-1;
    WaitForSingleObject(pi.hProcess, 20000);
    DWORD code = (DWORD)-1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code;
}

// 清除老版本写在 HKCU\...\Run 的自启动值（迁移用）
static void RemoveLegacyRunValue() {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKeyPath, 0, KEY_SET_VALUE, &hk) == ERROR_SUCCESS) {
        RegDeleteValueW(hk, kRunValue);
        RegCloseKey(hk);
    }
}

static std::wstring XmlEsc(const wchar_t* s) {
    std::wstring r;
    for (const wchar_t* p = s; *p; ++p) {
        switch (*p) {
        case L'&': r += L"&amp;";  break;
        case L'<': r += L"&lt;";   break;
        case L'>': r += L"&gt;";   break;
        case L'"': r += L"&quot;"; break;
        default:   r += *p;
        }
    }
    return r;
}

// 生成登录触发器任务的 XML（InteractiveToken：不需要存密码，登录后启动）
// RunLevel 用 HighestAvailable（=「使用最高权限运行」，对应 schtasks /RL HIGHEST；
// 注意不是 HighestPrivilege，后者会被任务计划程序判为非法值）：
// 登录时由任务计划程序直接以管理员令牌启动，全程没有 UAC 弹窗，
// 程序因此能在启动阶段静默获取 UIAccess。
static std::wstring GenTaskXml(const wchar_t* exePath) {
    std::wstring xml;
    xml += L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>\n";
    xml += L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\n";
    xml += L"  <RegistrationInfo><Author>MouseTrails</Author></RegistrationInfo>\n";
    xml += L"  <Triggers><LogonTrigger><Enabled>true</Enabled></LogonTrigger></Triggers>\n";
    xml += L"  <Principals><Principal id=\"Author\">\n";
    xml += L"    <LogonType>InteractiveToken</LogonType>\n";
    xml += L"    <RunLevel>HighestAvailable</RunLevel>\n";
    xml += L"  </Principal></Principals>\n";
    xml += L"  <Settings>\n";
    xml += L"    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>\n";
    xml += L"    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>\n";
    xml += L"    <ExecutionTimeLimit>PT0S</ExecutionTimeLimit>\n";
    xml += L"    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>\n";
    xml += L"  </Settings>\n";
    xml += L"  <Actions Context=\"Author\"><Exec>\n";
    xml += L"    <Command>" + XmlEsc(exePath) + L"</Command>\n";
    xml += L"  </Exec></Actions>\n";
    xml += L"</Task>\n";
    return xml;
}

// 计划任务状态查询有几十毫秒开销（要起进程），这里做 1 秒缓存，
// 避免托盘消息 / 面板刷新时反复查询造成卡顿；Set 时立即失效。
static ULONGLONG s_asCheck = 0;
static bool      s_asState = false;

bool AutostartIsEnabled() {
    const ULONGLONG now = GetTickCount64();
    if (s_asCheck != 0 && now - s_asCheck < 1000) return s_asState;
    s_asState = RunSchtasks(std::wstring(L"/Query /TN \"") + kTaskName + L"\"") == 0;
    s_asCheck = now;
    return s_asState;
}

bool AutostartSet(bool on) {
    if (on) {
        wchar_t exe[32768] = {};
        const DWORD n = GetModuleFileNameW(nullptr, exe, (DWORD)ARRAYSIZE(exe));
        if (n == 0 || n >= ARRAYSIZE(exe)) return false;

        wchar_t tmp[MAX_PATH] = {};
        if (GetTempPathW(MAX_PATH, tmp) == 0) return false;
        const std::wstring xmlFile = std::wstring(tmp) + L"mousetrails_task.xml";

        // UTF-16LE + BOM：schtasks /XML 只认这种编码
        FILE* f = nullptr;
        _wfopen_s(&f, xmlFile.c_str(), L"wb");
        if (!f) return false;
        const std::wstring xml = GenTaskXml(exe);
        const unsigned short bom = 0xFEFF;
        fwrite(&bom, sizeof(bom), 1, f);
        fwrite(xml.c_str(), sizeof(wchar_t), xml.size(), f);
        fclose(f);

        const bool ok = RunSchtasks(L"/Create /F /TN \"" + std::wstring(kTaskName) +
                                    L"\" /XML \"" + xmlFile + L"\"") == 0;
        DeleteFileW(xmlFile.c_str());
        s_asCheck = 0;                       // 立即失效缓存
        if (ok) RemoveLegacyRunValue();      // 迁移：清掉旧的注册表自启动
        return ok;
    }

    // 关闭：删除计划任务（本来就不存在也算成功）
    RunSchtasks(L"/Delete /F /TN \"" + std::wstring(kTaskName) + L"\"");
    RemoveLegacyRunValue();
    s_asCheck = 0;
    return true;
}

// 迁移旧版 "MouseTrailsV2" 计划任务到新名称并指向当前 exe
void AutostartMigrateLegacy() {
    if (RunSchtasks(L"/Query /TN \"" + std::wstring(kLegacyTaskName) + L"\"") != 0) return;
    if (RunSchtasks(L"/Query /TN \"" + std::wstring(kTaskName) + L"\"") != 0)
        AutostartSet(true);                       // 新任务不存在：按当前 exe 路径创建
    RunSchtasks(L"/Delete /F /TN \"" + std::wstring(kLegacyTaskName) + L"\"");
    s_asCheck = 0;
}
