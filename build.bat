@echo off
rem 鼠标轨迹 构建脚本
rem 源文件：mouse_trails_v2.cpp（主程序/采样/托盘宿主/经典面板）
rem         + tray_and_icon.cpp（托盘/自绘图标/自启动）
rem         + win_boost.cpp（窗口层级 UIAccess / 进程优先级）
rem         + raw_input.cpp（鼠标原始输入事件源）
rem         + uiaccess_boost.cpp（运行时获取 UIAccess，令牌方案）
rem         + trail_sim.cpp（轨迹/粒子模拟）
rem         + trail_gpu.cpp（轨迹 D3D11 + DirectComposition GPU 绘制）
rem         + gpu_d3d.cpp（D3D11/DirectComposition 公共辅助）
rem         + gpu_glass.cpp（液态玻璃面板 GPU 着色器渲染器）
rem         + glass_ui.cpp（液态玻璃面板布局/交互）
rem         + glass_backdrop.cpp（窗口背后画面抓取）
rem 清单：/MANIFESTUAC 申请 uiAccess（配合签名 + Program Files 才会被系统授予；
rem       本项目改用 uiaccess_boost 的令牌方案，不需要签名）
where cl >nul 2>nul
if %errorlevel%==0 (
    cl /nologo /O2 /arch:AVX2 /fp:fast /EHsc /utf-8 /DUNICODE /D_UNICODE mouse_trails_v2.cpp tray_and_icon.cpp win_boost.cpp raw_input.cpp uiaccess_boost.cpp trail_sim.cpp trail_gpu.cpp gpu_d3d.cpp gpu_glass.cpp glass_ui.cpp glass_backdrop.cpp /Fe:mouse_trails_v2.exe /link "/MANIFESTUAC:level='asInvoker' uiAccess='true'" user32.lib gdi32.lib winmm.lib comctl32.lib comdlg32.lib shell32.lib advapi32.lib d3d11.lib dxgi.lib dcomp.lib d3dcompiler.lib
    goto :done
)
echo [!] 未找到 cl，请在 VS 开发者命令行中运行本脚本。
exit /b 1
:done
echo [+] 构建完成: mouse_trails_v2.exe
