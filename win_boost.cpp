// ============================================================================
// win_boost.cpp —— 窗口层级（Z 序带）/ UIAccess / 进程优先级
//
// 说明：
//   · SetWindowBand / GetWindowBand 在 Win8.1 起由 user32 导出（内部转发 win32u），
//     但不在公开 SDK 头里声明，因此这里用 GetProcAddress 动态取，兼容老系统。
//   · ZBID 取值：0=默认  2=UIAccess  15=系统工具
//   · 调用 ZBID_UIACCESS 前必须先确认进程确实持有 UIAccess（否则可能被系统终止），
//     所以这里先查 TokenUIAccess 再尝试。
// ============================================================================

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "win_boost.h"

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "advapi32.lib")

namespace {

// ---- Z 序带编号（与系统 ZBID 枚举一致）----
//   0=ZBID_DEFAULT 1=ZBID_DESKTOP 2=ZBID_UIACCESS 16=ZBID_SYSTEM_TOOLS
// 普通 Win32 窗口实际落在 ZBID_DESKTOP(1)，所以「关闭提升」要回到 1。
constexpr int kBidDefault     = 0;
constexpr int kBidDesktop     = 1;
constexpr int kBidUIAccess    = 2;
constexpr int kBidSystemTools = 16;

// ---- 未在 SDK 头中声明的可选令牌信息类 ----
constexpr int kTokenUIAccess  = 26;   // TokenUIAccess   (DWORD, 非零 = 已获得)
constexpr int kTokenElevation = 20;   // TokenElevation  (TOKEN_ELEVATION)

typedef BOOL(WINAPI* FnSetWindowBand)(HWND, HWND, DWORD);
typedef BOOL(WINAPI* FnGetWindowBand)(HWND, PDWORD);

FnSetWindowBand LoadSetWindowBand() {
    // 依次在 user32 / win32u 中查找（不同系统版本导出位置不同）
    HMODULE mods[2] = { GetModuleHandleW(L"user32.dll"), LoadLibraryW(L"win32u.dll") };
    for (HMODULE m : mods) {
        if (!m) continue;
        if (auto f = (FnSetWindowBand)GetProcAddress(m, "SetWindowBand"))
            return f;
        if (auto f = (FnSetWindowBand)GetProcAddress(m, "NtUserSetWindowBand"))
            return f;
    }
    return nullptr;
}

FnGetWindowBand LoadGetWindowBand() {
    HMODULE m = GetModuleHandleW(L"user32.dll");
    if (!m) return nullptr;
    if (auto f = (FnGetWindowBand)GetProcAddress(m, "GetWindowBand")) return f;
    return (FnGetWindowBand)GetProcAddress(m, "NtUserGetWindowBand");
}

// 读当前进程令牌的某个 DWORD 信息
bool QueryTokenDword(int cls, DWORD* out) {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    DWORD v = 0, len = 0;
    const BOOL ok = GetTokenInformation(tok, (TOKEN_INFORMATION_CLASS)cls,
                                        &v, sizeof(v), &len);
    CloseHandle(tok);
    if (!ok) return false;
    *out = v;
    return true;
}

}  // namespace

bool WinBoostUIAccessEnabled() {
    DWORD v = 0;
    return QueryTokenDword(kTokenUIAccess, &v) && v != 0;
}

bool WinBoostElevated() {
    TOKEN_ELEVATION te = {};
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    DWORD len = 0;
    const BOOL ok = GetTokenInformation(tok, (TOKEN_INFORMATION_CLASS)kTokenElevation,
                                        &te, sizeof(te), &len);
    CloseHandle(tok);
    return ok && te.TokenIsElevated != 0;
}

bool WinBoostSetPriority(bool high) {
    DWORD cls = high ? HIGH_PRIORITY_CLASS : NORMAL_PRIORITY_CLASS;
    return SetPriorityClass(GetCurrentProcess(), cls) != FALSE;
}

const wchar_t* WinBoostPriorityName() {
    switch (GetPriorityClass(GetCurrentProcess())) {
    case HIGH_PRIORITY_CLASS:           return L"高";
    case ABOVE_NORMAL_PRIORITY_CLASS:   return L"高于正常";
    case NORMAL_PRIORITY_CLASS:         return L"普通";
    case BELOW_NORMAL_PRIORITY_CLASS:   return L"低于正常";
    case IDLE_PRIORITY_CLASS:           return L"低";
    case REALTIME_PRIORITY_CLASS:       return L"实时";
    default:                            return L"未知";
    }
}

int WinBoostApplyBand(HWND hwnd, bool aggressive) {
    if (!hwnd || !IsWindow(hwnd)) return -1;
    static FnSetWindowBand pSet = LoadSetWindowBand();
    if (!pSet) return -1;

    // GetWindowBand 在部分系统上对普通进程不可用，读不到就以 SetWindowBand
    // 的返回值作为结果（TRUE = 系统接受）。
    auto applied = [&](int want) -> int {
        const int got = WinBoostGetBand(hwnd);
        return (got >= 0) ? got : want;
    };

    if (!aggressive) {
        // 关闭提升：回到普通桌面层。普通进程调用会返回 ACCESS_DENIED，
        // 但窗口本来就在这个层，所以以实际查询结果为准，不算失败。
        pSet(hwnd, HWND_TOP, kBidDesktop);
        const int got = WinBoostGetBand(hwnd);
        return (got >= 0) ? got : kBidDesktop;
    }

    // 有 UIAccess 才敢要 UIACCESS 带（无权限时系统可能直接终止进程）
    if (WinBoostUIAccessEnabled() && pSet(hwnd, HWND_TOP, kBidUIAccess))
        return applied(kBidUIAccess);

    // 退而求其次：系统工具带（普通进程基本会被拒绝）
    if (pSet(hwnd, HWND_TOP, kBidSystemTools))
        return applied(kBidSystemTools);

    // 都没成功 → 落回桌面层
    pSet(hwnd, HWND_TOP, kBidDesktop);
    return applied(kBidDesktop);
}

int WinBoostGetBand(HWND hwnd) {
    static FnGetWindowBand pGet = LoadGetWindowBand();
    if (!pGet || !hwnd) return -1;
    DWORD band = 0;
    if (!pGet(hwnd, &band)) return -1;
    return (int)band;
}

const wchar_t* WinBoostBandName(int band) {
    switch (band) {
    case kBidUIAccess:    return L"UIAccess";
    case kBidSystemTools: return L"系统工具";
    case kBidDesktop:     return L"桌面";
    case kBidDefault:     return L"默认";
    default:              return L"未知";
    }
}
