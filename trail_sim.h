// ============================================================================
// trail_sim.h —— 鼠标轨迹模拟（完全按 JackalClient v1.2.0 Mouse Trails V2 逆向还原）
//
// 逆向要点（反汇编地址见 _analysis/mtp_full.txt）：
//   · 原始采点(0x1230250)：光标距上一原始点 >3px（dist² > 9）时新增一点；
//     hash 字段为 float 链：新 hash = 旧 hash + (间隔 ≤0.2s ? 距离 : 0)，首点 hash=0；
//   · 加密(0x1231300)：相邻原始点间隔 ≤0.2s 才输出；标记段(≥最小距离或邻段满足)
//     用三次 Hermite 按 3px 步长细分（份数 clamp(ceil(dist/3), 3, 48)），
//     未标记段仅输出终点；每输出一点 hash += 与上一输出点的距离（哈希≈弧长）；
//   · 绘制(0x1231d50/0x1232590)：两遍 source-over：
//       外圈 pass：extra = 0.4*thickness, alpha *= 0.22
//       主带 pass：extra = 0,           alpha *= 1.0
//     段：fade=clamp(1-(now-t)/0.9), w=thickness*fade²+1+extra，quad 用终点颜色；
//     圆头：每个有效节点画半径 w*0.5 的圆，w 取自身与下一有效节点宽度的最大值；
//   · 取色(0x1231b20/0xaadee0)：i = floor(seed)，彩虹 hue01 = fmod(i/600, 1)，
//     hue = fmod(hue01*360 + t*HueSpeed, 360)，HSV(S=1,V=1)；
//     轨迹 seed = 节点 hash float；粒子 seed = 粒子序号 float；
//   · 粒子(0x1230483 起 / 0x122f8f0)：仅在新增原始点的帧（光标移动 >3px）以 34% 概率
//     在光标处生成三角形；速度/旋转/尺寸/寿命衰减与逆向常量一致；绘制 alpha = opacity * life。
// ============================================================================
#pragma once
#include <cstdint>
#include <vector>
#include <mutex>

struct TrailParams {
    int      colorPreset = 0;       // 0 = 彩虹流动, 1 = 单色
    uint32_t customColor = 0;       // 单色 0x00RRGGBB
    float    opacity = 0.46f;
    float    thickness = 10.0f;
    bool     roundJoints = true;
    bool     curveInterp = true;    // Sparse Point Curve Interpolation || Low FPS Curve Prediction
    float    minDist = 12.0f;
    bool     triangleParticles = false;
    float    particleSize = 1.0f;   // 本程序扩展项（jc 无此键，1.0 = 原版尺寸）
    bool     glow = true;           // 外圈 pass（jc 固定绘制，这里允许关闭外圈）
    float    tailLifeMs = 900.0f;
    float    hueSpeed = 60.0f;      // 彩虹旋转角速度（度/秒，jc 固定 60）
};

// 绘制图元（由一个 quad / 圆 / 三角形组成；坐标均为虚拟屏物理像素）
struct TrailPrim {
    int   type;                 // 0 = quad, 1 = circle, 2 = triangle
    float x0, y0, x1, y1, x2, y2;
    float p0;                   // quad: 线宽；circle: 半径
    float r, g, b, a;           // 直通颜色 0..1 与 alpha
};

class TrailSim {
public:
    void Clear();
    // 采样线程：每次光标位置更新时调用（内部按 jc 的 >3px 条件决定是否落点）
    // 返回 true 表示本次真正落了一个新原始点（jc 只在落点帧才尝试生成粒子）
    bool AddCursor(float x, float y, double nowSec, const TrailParams& p);
    // 采样线程：单次 60Hz 步进（粒子生成概率 + 粒子物理）；allowSpawn=false 时只做物理与清理
    void StepParticles(float cx, float cy, double nowSec, const TrailParams& p, bool allowSpawn);
    // 渲染线程：丢弃过期点并生成当前帧全部图元
    void BuildFrame(double nowSec, const TrailParams& p, std::vector<TrailPrim>& out);
    // 渲染线程：判断是否还有未过期轨迹点或存活粒子（用于空闲时跳过整帧构建/绘制）
    bool HasContent(double nowSec, const TrailParams& p);

private:
    struct Raw     { float x, y; double t; float hash; };
    struct Particle{ float x, y, vx, vy, angle, spin, size, life; };

    std::mutex            mtx_;
    std::vector<Raw>      raw_;
    std::vector<Particle> parts_;
};
