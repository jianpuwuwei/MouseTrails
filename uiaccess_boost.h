#pragma once
#include <windows.h>

// ============================================================================
// uiaccess_boost.h —— 运行时获取 UIAccess 权限
//
// 方案来源（开源，MIT）：https://github.com/killtimer0/uiaccess
// 说明文档：https://github.com/killtimer0/uiaccess/blob/master/readme.md
//
// 背景：清单里写 uiAccess="true" 只是「申请」，AppInfo 服务只授予同时满足
//   ①有能链到本机「受信任根证书颁发机构」的 Authenticode 签名
//   ②安装在 %ProgramFiles% / %WinDir% 等只有管理员可写的目录
// 的程序。本项目既没有代码签名证书，也不装在受保护目录，所以清单永远无效。
//
// 该方案不做签名、不搬目录，直接给进程令牌打 TokenUIAccess：
//   1) 进程必须已提权（要 SeDebugPrivilege 才能碰 winlogon 的令牌）
//   2) 枚举同 Session 的 winlogon.exe，复制其令牌并 SetThreadToken 模拟
//      （winlogon 持有 SeTcbPrivilege，改 TokenUIAccess 必须有它）
//   3) 模拟状态下复制自身主令牌并 SetTokenInformation(TokenUIAccess=TRUE)
//   4) CreateProcessAsUser 用新令牌重启自身，旧进程退出（共 2 次启动，无 IPC）
//   5) 新进程持有 UIAccess → 窗口可进 ZBID_UIACCESS 带，高于任务管理器
// ============================================================================

// 当前进程是否已持有 UIAccess
bool UiaHasAccess();

// 创建 UIAccess 令牌并重启自身（无弹窗、无 IPC）。已持有权限时返回 ERROR_SUCCESS 且不重启。
// 调用者须先确认进程已提权（WinBoostElevated），未提权时无需调用：无法静默完成。
// showPanel = true 时给新实例加 --show-panel，让它启动后显示设置窗口。
// 成功重启时 *outLaunched = true（调用方应立即退出让位）；
// 失败返回 Win32 错误码，常见：
//   ERROR_ACCESS_DENIED / ERROR_PRIVILEGE_NOT_HELD → 没有提权
//   ERROR_NOT_FOUND                                → 没找到可用的 winlogon 令牌
DWORD UiaAcquireAndRelaunch(bool* outLaunched, bool showPanel);
