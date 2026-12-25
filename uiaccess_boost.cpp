// ============================================================================
// uiaccess_boost.cpp —— 运行时获取 UIAccess（移植自 killtimer0/uiaccess，MIT）
//
// 与参考实现保持一致的三步：
//   DuplicateWinlogonToken → 复制 winlogon 令牌（借它的 SeTcbPrivilege）
//   CreateUIAccessToken    → 在模拟上下文里给自身令牌加 TokenUIAccess
//   CreateProcessAsUser    → 用新令牌重启自身
// 参考实现里没显式开 SeDebugPrivilege（依赖管理员令牌恰好带着），
// 这里补上，避免在部分策略下 OpenProcess(winlogon) 直接 ACCESS_DENIED。
// ============================================================================

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "uiaccess_boost.h"
#include <tlhelp32.h>
#include <string>

#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "user32.lib")

namespace {

// 提升一个特权（已启用则视为成功）
bool EnablePrivilege(const wchar_t* name) {
    HANDLE hTok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &hTok))
        return false;
    TOKEN_PRIVILEGES tp = {};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    bool ok = false;
    if (LookupPrivilegeValueW(nullptr, name, &tp.Privileges[0].Luid)) {
        SetLastError(ERROR_SUCCESS);
        if (AdjustTokenPrivileges(hTok, FALSE, &tp, sizeof(tp), nullptr, nullptr))
            ok = (GetLastError() == ERROR_SUCCESS);
    }
    CloseHandle(hTok);
    return ok;
}

std::wstring ExePath() {
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    return path;
}

// 找同 Session 的 winlogon.exe，复制一份只有 TOKEN_IMPERSONATE 的模拟令牌。
// winlogon 的令牌持有 SeTcbPrivilege，SetTokenInformation(TokenUIAccess) 必须靠它。
DWORD DuplicateWinlogonToken(DWORD sessionId, DWORD desiredAccess, PHANDLE outToken) {
    PRIVILEGE_SET ps = {};
    ps.PrivilegeCount = 1;
    ps.Control = PRIVILEGE_SET_ALL_NECESSARY;
    if (!LookupPrivilegeValueW(nullptr, SE_TCB_NAME, &ps.Privilege[0].Luid))
        return GetLastError();

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return GetLastError();

    DWORD err = ERROR_NOT_FOUND;
    PROCESSENTRY32W pe = {};
    pe.dwSize = sizeof(pe);
    for (BOOL cont = Process32FirstW(snap, &pe); cont; cont = Process32NextW(snap, &pe)) {
        if (_wcsicmp(pe.szExeFile, L"winlogon.exe") != 0) continue;

        HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
        if (!proc) continue;

        HANDLE tok = nullptr;
        if (OpenProcessToken(proc, TOKEN_QUERY | TOKEN_DUPLICATE, &tok)) {
            BOOL hasTcb = FALSE;
            DWORD sid = 0, len = 0;
            // 只认同 Session 且确实带 SeTcbPrivilege 的那个
            if (PrivilegeCheck(tok, &ps, &hasTcb) && hasTcb &&
                GetTokenInformation(tok, TokenSessionId, &sid, sizeof(sid), &len) && sid == sessionId) {
                err = DuplicateTokenEx(tok, desiredAccess, nullptr, SecurityImpersonation,
                                       TokenImpersonation, outToken)
                          ? ERROR_SUCCESS
                          : GetLastError();
                CloseHandle(tok);
                CloseHandle(proc);
                break;
            }
            CloseHandle(tok);
        }
        CloseHandle(proc);
    }
    CloseHandle(snap);
    return err;
}

// 复制自身主令牌并打上 TokenUIAccess（必须在模拟 winlogon 的状态下调用）
DWORD CreateUIAccessToken(PHANDLE outToken) {
    HANDLE self = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &self))
        return GetLastError();

    DWORD err = ERROR_SUCCESS;
    DWORD sessionId = 0, len = 0;
    if (!GetTokenInformation(self, TokenSessionId, &sessionId, sizeof(sessionId), &len)) {
        err = GetLastError();
    } else {
        HANDLE winlogonTok = nullptr;
        err = DuplicateWinlogonToken(sessionId, TOKEN_IMPERSONATE, &winlogonTok);
        if (err == ERROR_SUCCESS) {
            if (SetThreadToken(nullptr, winlogonTok)) {
                if (DuplicateTokenEx(self,
                                     TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT,
                                     nullptr, SecurityAnonymous, TokenPrimary, outToken)) {
                    BOOL uia = TRUE;
                    if (!SetTokenInformation(*outToken, TokenUIAccess, &uia, sizeof(uia))) {
                        err = GetLastError();
                        CloseHandle(*outToken);
                        *outToken = nullptr;
                    }
                } else {
                    err = GetLastError();
                }
                RevertToSelf();
            } else {
                err = GetLastError();
            }
            CloseHandle(winlogonTok);
        }
    }
    CloseHandle(self);
    return err;
}

} // namespace

bool UiaHasAccess() {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    BOOL uia = FALSE;
    DWORD len = 0;
    const BOOL ok = GetTokenInformation(tok, TokenUIAccess, &uia, sizeof(uia), &len);
    CloseHandle(tok);
    return ok && uia;
}

DWORD UiaAcquireAndRelaunch(bool* outLaunched, bool showPanel) {
    if (outLaunched) *outLaunched = false;
    if (UiaHasAccess()) return ERROR_SUCCESS;

    // 打开 winlogon 进程需要 SeDebugPrivilege
    EnablePrivilege(SE_DEBUG_NAME);

    HANDLE uiaTok = nullptr;
    DWORD err = CreateUIAccessToken(&uiaTok);
    if (err != ERROR_SUCCESS) return err;

    const std::wstring exe = ExePath();
    // --uia-elevate：已重启过一次的标记，万一新进程仍拿不到 TokenUIAccess
    //   （例如系统策略限制），主程序不会再次重启，避免无限拉起进程。
    // --show-panel ：需要让用户看到设置窗口时才加（运行中手动勾选选项 / 配置本身开着）。
    std::wstring cmd = L"\"" + exe + L"\" --uia-elevate";
    if (showPanel) cmd += L" --show-panel";
    std::wstring dir = exe.substr(0, exe.find_last_of(L'\\'));

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    const BOOL ok = CreateProcessAsUserW(uiaTok, exe.c_str(), &cmd[0], nullptr, nullptr,
                                         FALSE, 0, nullptr, dir.c_str(), &si, &pi);
    if (!ok) {
        err = GetLastError();
        CloseHandle(uiaTok);
        return err;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(uiaTok);
    if (outLaunched) *outLaunched = true;
    return ERROR_SUCCESS;
}

