# 鼠标轨迹

Windows 鼠标轨迹特效工具，D3D11 + DirectComposition GPU 绘制透明覆盖层。
by B站 简朴无谓

<img width="496" height="1058" alt="image" src="https://github.com/user-attachments/assets/426b2c51-4c68-4e40-8c65-b80c1e359ca7" />


## 功能

- 彩虹流动 / 单色轨迹，弧长平滑渐变
- 圆形接头、辉光、消散时间、不透明度、粗细、彩虹流速可调
- 稀疏点曲线插值、低 FPS 曲线预测
- 三角形粒子效果及大小调节
- 鼠标原始输入高精度采样
- 进程黑名单：编辑框填写，或按住「拖到目标窗口」按钮拖到目标窗口松开自动识别并添加
- 屏幕捕获时隐藏（截图/录屏不可见）
- 开机自动启动、提升窗口层级（UIAccess）、高进程优先级
- 液态玻璃设置面板 / 经典设置面板可切换
- 关闭面板收进托盘，托盘单击恢复

## 使用

1. 运行 `mouse_trails.exe`（也可从 Releases 下载）。
2. 设置面板中的修改立即生效，并自动保存到同目录 `mouse_trails.json`。
3. 关闭设置面板后程序留在系统托盘，单击托盘图标重新打开，右键菜单可退出。

## 构建

Windows 10/11 x64，安装 Visual Studio（MSVC），在项目目录执行：

```bat
build.bat
```

或使用 VS 开发者命令行手动编译：

```bat
cl /nologo /O2 /arch:AVX2 /fp:fast /EHsc /utf-8 /DUNICODE /D_UNICODE mouse_trails.cpp tray_and_icon.cpp win_boost.cpp raw_input.cpp uiaccess_boost.cpp trail_sim.cpp trail_gpu.cpp gpu_d3d.cpp gpu_glass.cpp glass_ui.cpp glass_backdrop.cpp /Fe:mouse_trails.exe /link "/MANIFESTUAC:level='asInvoker' uiAccess='true'" user32.lib gdi32.lib winmm.lib comctl32.lib comdlg32.lib shell32.lib advapi32.lib d3d11.lib dxgi.lib dcomp.lib d3dcompiler.lib
```

## 配置说明

配置文件为运行目录下的 `mouse_trails.json`，面板修改会自动写回（旧版 `mouse_trails_v2.json` 会自动迁移）：

| 配置项 | 说明 |
| --- | --- |
| `ColorPreset` | 颜色预设：0 彩虹流动，1 单色 |
| `CustomColor` | 单色颜色，`#RRGGBB` |
| `Opacity` | 不透明度，0~1 |
| `RibbonThickness` | 丝带粗细 |
| `RoundTrailJoints` | 圆形轨迹接头 |
| `SparsePointCurveInterp` | 稀疏点曲线插值 |
| `CurveInterpMinDistance` | 曲线插值最小距离（px） |
| `LowFpsCurvePrediction` | 低 FPS 曲线预测 |
| `TriangleParticles` | 三角形粒子 |
| `ParticleSize` | 粒子大小倍率 |
| `Glow` | 辉光 |
| `TailLifeMs` | 尾迹消散时间（ms） |
| `HueSpeed` | 彩虹流动速度（度/秒） |
| `NotWhenCursorHidden` | 光标隐藏时停用 |
| `Blacklist` | 进程黑名单，分号/逗号分隔 |
| `ShowPanelOnStart` | 启动时显示设置窗口 |
| `BoostWindowBand` | 提升窗口层级（UIAccess） |
| `BoostHighPriority` | 高进程优先级 |
| `UseRawInput` | 使用鼠标原始输入 |
| `ExcludeFromCapture` | 屏幕捕获时隐藏 |
| `LiquidGlassUI` | 使用液态玻璃设置面板 |

## 注意

- 反截屏功能需要 Windows 10 2004 及以上版本。
- 提升窗口层级（UIAccess）需要以管理员身份运行，未满足条件时自动跳过。
- 需要支持 Direct3D 11 的显卡，没有硬件加速时自动回落 WARP 软件渲染。

## 开源协议与致谢

本项目基于 [Apache License 2.0](LICENSE) 开源，第三方参考项目声明见 [NOTICE](NOTICE)。

- [AndroidLiquidGlass](https://github.com/Kyant0/AndroidLiquidGlass)（Apache-2.0）：液态玻璃设置面板（Backdrop）的视觉与交互设计参考，本项目为 Windows C++/D3D11 重写实现。
- [uiaccess](https://github.com/killtimer0/uiaccess)：通过系统进程令牌获取 UIAccess 权限的方案参考，本项目按其思路重写实现。
