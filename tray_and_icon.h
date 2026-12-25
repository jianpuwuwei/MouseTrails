#pragma once
#include <windows.h>

// ============================================================================
// tray_and_icon.h —— 托盘图标 / 运行时自绘程序图标 / 开机自启动
//
// 只依赖 Win32 API（user32 / gdi32 / shell32 / advapi32），不使用任何第三方库，
// 不依赖主程序内部变量：托盘交互结果通过 TrayAction 枚举返回，
// 由主程序决定具体动作（模块自身不操作 g_panel / 配置 / 进程）。
// ============================================================================

// 托盘回调消息：用 WM_APP+1（自定义消息起点，不与系统消息冲突）。
// 主程序窗口过程接线示例：
//   case WM_TRAYICON: {
//       TrayAction a = TrayHandleMessage(h, wParam, lParam,
//                                        IsWindowVisible(g_panel) != FALSE,
//                                        AutostartIsEnabled());
//       if (a == TrayTogglePanel) { ... 切换 g_panel 显隐 ... }
//       else if (a == TrayToggleAutostart) { AutostartSet(!AutostartIsEnabled()); }
//       else if (a == TrayExit) { PostQuitMessage(0); }
//       return 0;
//   }
#define WM_TRAYICON (WM_APP + 1)

enum TrayAction {
    TrayNone = 0,          // 无动作（非托盘消息 / 菜单被取消）
    TrayTogglePanel,       // 左键单击、菜单「显示设置」：切换设置面板显隐
    TrayToggleAutostart,   // 菜单「开机自启动」：切换开机自启动开关
    TrayExit               // 菜单「退出」：退出程序
};

// ---------- 1. 运行时自绘程序图标 ----------
// 用 GDI + 32 位 DIB 现画图标（深色圆角方底 + 青→品红→黄渐细弧线 + 末端三角），
// 不使用任何外部图片。返回的 HICON 由调用者用 DestroyAppIcon 销毁。
// size：常用 16 / 32，内部按比例缩放绘制（越界值钳制到 8..256）。
HICON CreateAppIcon(int size);
void  DestroyAppIcon(HICON icon);

// ---------- 2. 托盘图标 ----------
// 向通知区域添加托盘图标。owner 必须是能收到 WM_TRAYICON 的窗口
// （建议用设置面板 g_panel；全屏覆盖窗是 NOACTIVATE/TRANSPARENT，不适合做 owner）。
// tip 建议以半角双引号包裹，最长 127 字符，超长自动截断。
bool TrayInit(HWND owner, HICON icon, const wchar_t* tip);
void TraySetIcon(HICON icon);          // 换图标（不接管所有权，不销毁传入的 HICON）
void TraySetTip(const wchar_t* tip);   // 换提示文字（超长自动截断）
void TrayRemove();                     // 移除托盘图标（退出前调用）

// 重新向通知区域注册图标（幂等：已注册时等于覆盖，不会重复出现）。
// 开机自启动时进程往往比 Explorer 早启动，此时 NIM_ADD 会失败且图标永久缺失；
// 因此需要 ①收到 "TaskbarCreated" 广播（Explorer 重启/就绪）时调用
//           ②启动后短暂定时重试直到成功。
// 返回 true 表示本次注册成功。
bool TrayReAdd();

// Explorer 就绪/重启时向所有顶层窗口广播的注册消息（"TaskbarCreated"）。
// 窗口过程需在 switch 之前用 if (m == TrayTaskbarCreatedMessage()) 判断（不是编译期常量）。
UINT TrayTaskbarCreatedMessage();

// 窗口过程收到 WM_TRAYICON 时调用。
// panelVisible / autostartOn 只用于菜单勾选态展示，模块不保存这两项状态。
// 返回 TrayAction，由主程序据此执行对应动作。
TrayAction TrayHandleMessage(HWND owner, WPARAM wParam, LPARAM lParam,
                             bool panelVisible, bool autostartOn);

// ---------- 3. 开机自启动（Windows 计划任务） ----------
// 通过 schtasks 创建名为 "MouseTrails" 的登录触发器任务（登录后启动本程序），
// 同时清理老版本写在 HKCU\...\Run 的同名值，避免开机启动两份。
// 任务以「最高权限」(RunLevel=HighestAvailable) 运行：登录时静默提权、无 UAC 弹窗，
// 主程序因此能在启动阶段自动获取 UIAccess。
// 创建 / 删除计划任务需要管理员权限；AutostartSet 失败时返回 false。
bool AutostartIsEnabled();   // 计划任务是否存在（带 1 秒缓存）
bool AutostartSet(bool on);  // 创建 / 删除计划任务，成功返回 true
void AutostartMigrateLegacy();  // 将旧版 MouseTrailsV2 计划任务迁移到新名称
