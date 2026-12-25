#pragma once
#include <windows.h>

// ============================================================================
// win_boost.h —— 窗口层级（Z 序带）/ UIAccess / 进程优先级
//
// 只依赖 Win32 API（user32 / win32u / kernelbase），不使用第三方库。
// 模块不保存状态，全部由调用者（主程序配置）决定。
// ============================================================================

// 当前进程是否已获得 UIAccess 权限。
// 常规途径由 AppInfo 服务在进程创建时授予（清单 uiAccess="true" + 数字签名 +
// 可信目录）；本项目用 uiaccess_boost 在运行时给令牌打 TokenUIAccess（需管理员）。
bool WinBoostUIAccessEnabled();

// 当前进程是否为提权（管理员）运行。
bool WinBoostElevated();

// 设置进程优先级：high=true → HIGH_PRIORITY_CLASS，false → NORMAL_PRIORITY_CLASS
bool WinBoostSetPriority(bool high);
const wchar_t* WinBoostPriorityName();

// 应用窗口层级（Z 序带）。
//   aggressive=true ：优先 ZBID_UIACCESS(2)（仅当已获得 UIAccess），其次 ZBID_SYSTEM_TOOLS(16)
//   aggressive=false：回到普通桌面层 ZBID_DESKTOP(1)
// 返回实际生效的层级带（0/1/2/16），失败返回 -1。
int WinBoostApplyBand(HWND hwnd, bool aggressive);

// 查询窗口当前所在层级带，失败返回 -1。
int WinBoostGetBand(HWND hwnd);

// 层级带名称：0=默认 1=桌面 2=UIAccess 16=系统工具 其他=未知
const wchar_t* WinBoostBandName(int band);
