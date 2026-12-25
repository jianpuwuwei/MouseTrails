// ============================================================================
// raw_input.cpp —— 鼠标原始输入事件源（独立线程 + 隐藏窗口）
//
// 只依赖 user32.lib。线程内建一个隐藏窗口接收 WM_INPUT，
// 每收到一次鼠标移动就 SetEvent 通知采样线程。
// ============================================================================

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "raw_input.h"

#pragma comment(lib, "user32.lib")

namespace {

HANDLE s_evt    = nullptr;    // 自动重置事件：有硬件事件就 Set
HANDLE s_stop   = nullptr;    // 手动重置事件：置位后线程退出
HANDLE s_thread = nullptr;
HANDLE s_ready  = nullptr;    // 线程内注册完成后 Set
bool   s_ok     = false;      // RegisterRawInputDevices 是否成功
HWND   s_wnd    = nullptr;    // 接收 WM_INPUT 的隐藏窗口

LRESULT CALLBACK RawWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_INPUT) {
        // 必须读走数据，否则同一批原始输入会被反复投递（CPU 空转）
        RAWINPUT ri = {};
        UINT sz = sizeof(ri);
        if (GetRawInputData((HRAWINPUT)l, RID_INPUT, &ri, &sz, sizeof(RAWINPUTHEADER)) != (UINT)-1) {
            // 仅「真实移动」才唤醒采样线程：部分驱动/触控板会持续投递零位移包，
            // 若无条件 SetEvent 会让采样线程一直空转吃 CPU。
            if (ri.header.dwType == RIM_TYPEMOUSE && s_evt &&
                (ri.data.mouse.lLastX != 0 || ri.data.mouse.lLastY != 0))
                SetEvent(s_evt);
        }
        // WM_INPUT 处理完仍需交给默认处理，系统才会释放相关资源
        return DefWindowProcW(h, m, w, l);
    }
    return DefWindowProcW(h, m, w, l);
}

DWORD WINAPI RawThread(LPVOID) {
    const HINSTANCE inst = GetModuleHandleW(nullptr);

    WNDCLASSW wc = {};
    wc.lpfnWndProc   = RawWndProc;
    wc.hInstance     = inst;
    wc.lpszClassName = L"mouse_trails_v2_rawinput";
    RegisterClassW(&wc);

    // 普通隐藏窗口（不要用 HWND_MESSAGE：消息专用窗口在部分系统上
    // 收不到 RIDEV_INPUTSINK 的原始输入）。不显示，所以不会出现在任务栏。
    s_wnd = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP,
                            0, 0, 0, 0, nullptr, nullptr, inst, nullptr);

    RAWINPUTDEVICE rid = {};
    rid.usUsagePage = 0x01;          // Generic Desktop Controls
    rid.usUsage     = 0x02;          // Mouse
    rid.dwFlags     = RIDEV_INPUTSINK;   // 进程不在前台也接收
    rid.hwndTarget  = s_wnd;
    s_ok = (s_wnd != nullptr) && RegisterRawInputDevices(&rid, 1, sizeof(rid)) != FALSE;

    SetEvent(s_ready);               // 把注册结果告诉 RawInputStart

    // 消息循环：等「停止信号」或「有新消息」
    for (;;) {
        const DWORD r = MsgWaitForMultipleObjects(1, &s_stop, FALSE, INFINITE, QS_ALLINPUT);
        if (r == WAIT_OBJECT_0) break;             // 退出
        if (r != WAIT_OBJECT_0 + 1) break;         // 意外错误

        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) goto done;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

done:
    if (s_wnd) {
        // 注销本进程的原始输入注册
        RAWINPUTDEVICE rid = {};
        rid.usUsagePage = 0x01;
        rid.usUsage     = 0x02;
        rid.dwFlags     = RIDEV_REMOVE;
        rid.hwndTarget  = nullptr;
        RegisterRawInputDevices(&rid, 1, sizeof(rid));
        DestroyWindow(s_wnd);
        s_wnd = nullptr;
    }
    return 0;
}

} // namespace

bool RawInputStart() {
    if (s_thread) return s_ok;

    s_evt   = CreateEventW(nullptr, FALSE, FALSE, nullptr);   // 自动重置
    s_stop  = CreateEventW(nullptr, TRUE,  FALSE, nullptr);
    s_ready = CreateEventW(nullptr, TRUE,  FALSE, nullptr);
    if (!s_evt || !s_stop || !s_ready) return false;

    s_thread = CreateThread(nullptr, 0, RawThread, nullptr, 0, nullptr);
    if (!s_thread) return false;

    // 等注册结果（最多 1 秒），避免采样线程拿到一个永远不触发的事件
    WaitForSingleObject(s_ready, 1000);
    return s_ok;
}

bool RawInputAvailable() { return s_ok; }

HANDLE RawInputEvent() { return s_ok ? s_evt : nullptr; }

void RawInputStop() {
    if (!s_thread) return;
    if (s_stop) SetEvent(s_stop);
    WaitForSingleObject(s_thread, 2000);
    CloseHandle(s_thread);
    s_thread = nullptr;
    if (s_evt)   { CloseHandle(s_evt);   s_evt = nullptr; }
    if (s_stop)  { CloseHandle(s_stop);  s_stop = nullptr; }
    if (s_ready) { CloseHandle(s_ready); s_ready = nullptr; }
}
