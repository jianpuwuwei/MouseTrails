// ============================================================================
// 液态玻璃（AndroidLiquidGlass-KMP / Backdrop 风格）设置界面 —— 模块接口
//   界面按 Kyant0/AndroidLiquidGlass(kmp 分支 Backdrop 库) 的视觉与效果重写：
//   亮色玻璃卡片 + 背景模糊/鲜艳度 + 边缘折射透镜（含色散）+ 胶囊滑块/开关/按钮。
//   渲染在 glass_backdrop 模块中完成，本模块只负责布局、控件、交互与动画。
//   本模块不直接访问 cfg，所有读写与动作通过 GlassHost 回调交给主程序。
// ============================================================================
#pragma once
#include <windows.h>

struct GlassHost {
    void* ctx;
    int   (*getInt)(void* ctx, int id);          // 预设 / 自定义颜色(COLORREF)
    void  (*setInt)(void* ctx, int id, int v);
    float (*getFloat)(void* ctx, int id);        // 滑块原始值（与经典面板轨道值一致）
    void  (*setFloat)(void* ctx, int id, float v);
    bool  (*getBool)(void* ctx, int id);
    void  (*setBool)(void* ctx, int id, bool v);
    void  (*getText)(void* ctx, int id, wchar_t* buf, int cap);
    void  (*setText)(void* ctx, int id, const wchar_t* txt);
    void  (*changed)(void* ctx, int id);         // 控件值已写入后的即时应用 + 保存
    void  (*exitApp)(void* ctx);
    void  (*pickColor)(void* ctx, HWND owner);   // 打开取色对话框
    void  (*pickWindow)(void* ctx, int sx, int sy);  // 拖拽到目标窗口松开：按屏幕坐标识别进程并加入黑名单
    void  (*getStatus)(void* ctx, wchar_t* buf, int cap);  // 状态行文字
};

// 检测当前设备是否支持液态玻璃界面（DWM 合成 + Windows 10 2004+ 窗口排除捕获/分层窗口）
bool GlassUiSupported(wchar_t* reason, int cap);
// 初始化界面状态（字体 / 布局 / 光栅缓冲），不创建窗口
bool GlassUiInit(HINSTANCE inst, const GlassHost& host);
// 从 cfg 刷新控件显示（每次显示时调用；窗口未创建则忽略）
void GlassUiSync();
// 显示（按需新建分层窗口并合成首帧）/ 隐藏（销毁窗口，下次显示重建）
void GlassUiShow(bool show);
bool GlassUiIsVisible();
// 当前玻璃窗口句柄（未创建时为 nullptr）
HWND GlassUiHwnd();
