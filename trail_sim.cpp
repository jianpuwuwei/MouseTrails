// ============================================================================
// trail_sim.cpp —— 鼠标轨迹模拟（JackalClient v1.2.0 Mouse Trails V2 还原）
// ============================================================================
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cmath>
#include <cstring>
#include <climits>
#include <algorithm>
#include "trail_sim.h"

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDeg2Rad = kPi / 180.0f;

// ---- 原版确定性伪随机（0x1230250 内 fmix32 + 掩码 0xFFFFFF）----
uint32_t Fmix32(uint32_t h) {
    h ^= h >> 16; h *= 0x7feb352du;
    h ^= h >> 15; h *= 0x846ca68bu;
    h ^= h >> 16; return h;
}
float Rand01(uint32_t n) {
    return (float)(Fmix32(n) & 0xFFFFFFu) / 16777215.0f;
}
float LerpEps(float a, float b, float t) {
    if (std::fabs(t) < 0.001f) return a;
    if (std::fabs(t - 1.0f) < 0.001f) return b;
    return a + (b - a) * t;
}
// HSV(S=1, V=1)：与 HSL(S=1, L=0.5) 等价
void HueToRgb(float hue01, float* r, float* g, float* b) {
    hue01 = hue01 - std::floor(hue01);
    auto f = [&](int n) {
        float k = std::fmod(n + hue01 * 12.0f, 12.0f);
        float a = std::min(1.0f, 1.0f) * 0.5f;   // s * min(l, 1-l) = 0.5
        return 0.5f - a * std::max(-1.0f, std::min({ k - 3.0f, 9.0f - k, 1.0f }));
    };
    *r = f(0); *g = f(8); *b = f(4);
}

// 取色（0x1231b20 / 0xaadee0 / 0x5e65e0）
void TrailColor(const TrailParams& p, float seed, double nowSec, float* r, float* g, float* b) {
    if (p.colorPreset == 1) {
        *r = ((p.customColor >> 16) & 0xFF) / 255.0f;
        *g = ((p.customColor >> 8) & 0xFF) / 255.0f;
        *b = (p.customColor & 0xFF) / 255.0f;
        return;
    }
    float fi = std::floor(seed);
    int i;
    if (fi >= 2147483648.0f || fi <= -2147483648.0f) i = INT_MIN;   // cvttss2si 溢出
    else i = (int)fi;
    float hue01 = std::fmod((float)i * (1.0f / 600.0f), 1.0f);
    float hueDeg = std::fmod(hue01 * 360.0f + (float)nowSec * p.hueSpeed, 360.0f);
    if (hueDeg < 0.0f) hueDeg += 360.0f;
    HueToRgb(hueDeg / 360.0f, r, g, b);
}

float Clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

// 加密用的 Hermite 端点切向量（0x1230ef0 的还原）
struct V2 { float x, y; };

struct RPoint { float x, y; double t; float hash; };
struct DPoint { float x, y; double t; float hash; bool valid; };

V2 TangentAtImpl(const std::vector<RPoint>& in, const std::vector<char>& marked, size_t idx) {
    const size_t n = in.size();
    const bool prevOk = idx > 0 && (in[idx].t - in[idx - 1].t) <= 0.2;
    const bool nextOk = idx + 1 < n && (in[idx + 1].t - in[idx].t) <= 0.2;
    if (!prevOk && !nextOk) return { 0.0f, 0.0f };
    if (prevOk && !nextOk)
        return { (in[idx].x - in[idx - 1].x) * 0.5f, (in[idx].y - in[idx - 1].y) * 0.5f };
    if (!prevOk && nextOk)
        return { (in[idx + 1].x - in[idx].x) * 0.5f, (in[idx + 1].y - in[idx].y) * 0.5f };

    const float pdx = in[idx].x - in[idx - 1].x, pdy = in[idx].y - in[idx - 1].y;
    const float ndx = in[idx + 1].x - in[idx].x, ndy = in[idx + 1].y - in[idx].y;
    const float lenPrev = std::sqrt(pdx * pdx + pdy * pdy);
    const float lenNext = std::sqrt(ndx * ndx + ndy * ndy);
    if (lenPrev <= 0.001f && lenNext <= 0.001f) return { 0.0f, 0.0f };
    if (lenPrev <= 0.001f) return { ndx * 0.5f, ndy * 0.5f };
    if (lenNext <= 0.001f) return { pdx * 0.5f, pdy * 0.5f };

    const bool curLong = marked[idx] != 0;
    const bool nextLong = (idx + 1 < n) && marked[idx + 1] != 0;
    if (curLong && nextLong) {
        const float mag = std::min(lenPrev, lenNext) * 0.55f;
        // 当前段与下一段都需要加密时，按 jc 取下一段方向缩放
        return { ndx / lenNext * mag, ndy / lenNext * mag };
    }
    if (curLong) return { ndx * 0.5f, ndy * 0.5f };
    return { pdx * 0.5f, pdy * 0.5f };
}

// 0x1231300：原始点 → 绘制用加密点
void BuildDense(const std::vector<RPoint>& in, bool curveInterp, float minDist,
                std::vector<DPoint>& out) {
    out.clear();
    const size_t n = in.size();
    if (n == 0) return;
    out.reserve(n * 4);
    out.push_back({ in[0].x, in[0].y, in[0].t, in[0].hash, false });

    const float md = minDist < 4.0f ? 4.0f : minDist;   // getter 0x1230d60 下限 4
    std::vector<char> marked(n, 0);
    if (curveInterp) {
        auto segDist = [&](size_t a, size_t b) {
            const float dx = in[a].x - in[b].x, dy = in[a].y - in[b].y;
            return std::sqrt(dx * dx + dy * dy);
        };
        auto gapOk = [&](size_t a, size_t b) { return (in[b].t - in[a].t) <= 0.2; };
        for (size_t i = 1; i < n; ++i) {
            if (!gapOk(i - 1, i)) continue;
            bool dl = segDist(i - 1, i) >= md;
            if (!dl && i >= 2 && gapOk(i - 2, i - 1) && segDist(i - 2, i - 1) >= md) dl = true;
            if (!dl && i + 1 < n && gapOk(i, i + 1) && segDist(i, i + 1) >= md) dl = true;
            marked[i] = dl ? 1 : 0;
        }
    }

    for (size_t i = 1; i < n; ++i) {
        const double gap = in[i].t - in[i - 1].t;
        if (gap > 0.2) {
            out.push_back({ in[i].x, in[i].y, in[i].t, in[i].hash, false });
            continue;
        }
        int sub = 1;
        const float dx = in[i].x - in[i - 1].x, dy = in[i].y - in[i - 1].y;
        const float dist = std::sqrt(dx * dx + dy * dy);
        if (marked[i]) {
            sub = (int)std::ceil(dist / 3.0f);
            if (sub < 3) sub = 3;
            if (sub > 48) sub = 48;
        }
        V2 ta = { 0, 0 }, tb = { 0, 0 };
        if (sub > 1 || marked[i]) {
            ta = TangentAtImpl(in, marked, i - 1);
            tb = TangentAtImpl(in, marked, i);
        }
        const float dt = (float)gap;
        for (int j = 1; j <= sub; ++j) {
            const float t = (float)j / (float)sub;
            float nx, ny;
            if (sub == 1) {
                nx = in[i].x; ny = in[i].y;
            } else {
                const float t2 = t * t, t3 = t2 * t;
                const float h00 = 2 * t3 - 3 * t2 + 1;
                const float h10 = t3 - 2 * t2 + t;
                const float h01 = -2 * t3 + 3 * t2;
                const float h11 = t3 - t2;
                nx = h00 * in[i - 1].x + h10 * ta.x + h01 * in[i].x + h11 * tb.x;
                ny = h00 * in[i - 1].y + h10 * ta.y + h01 * in[i].y + h11 * tb.y;
            }
            const double nt = in[i - 1].t + (double)t * dt;
            const DPoint& prev = out.back();
            const float sx = nx - prev.x, sy = ny - prev.y;
            const float step = std::sqrt(sx * sx + sy * sy);
            out.push_back({ nx, ny, nt, prev.hash + step, true });
        }
    }
}
} // namespace

// ===================== TrailSim =====================
void TrailSim::Clear() {
    std::lock_guard<std::mutex> lk(mtx_);
    raw_.clear();
    parts_.clear();
}

bool TrailSim::AddCursor(float x, float y, double nowSec, const TrailParams& p) {
    std::lock_guard<std::mutex> lk(mtx_);
    const double life = std::max(p.tailLifeMs, 1.0f) / 1000.0;
    // 丢弃过期原始点
    size_t drop = 0;
    while (drop < raw_.size() && nowSec - raw_[drop].t > life) ++drop;
    if (drop) raw_.erase(raw_.begin(), raw_.begin() + drop);

    if (raw_.empty()) {
        raw_.push_back({ x, y, nowSec, 0.0f });    // 向量为空时首点 hash = 0
        return true;
    }
    const Raw& last = raw_.back();
    const float dx = x - last.x, dy = y - last.y;
    const float d2 = dx * dx + dy * dy;
    if (d2 <= 9.0f) return false;                   // 0x1a59274 = 9.0f
    const double gap = nowSec - last.t;
    const float add = (gap <= 0.2) ? std::sqrt(d2) : 0.0f;
    raw_.push_back({ x, y, nowSec, last.hash + add });
    return true;
}

void TrailSim::StepParticles(float cx, float cy, double nowSec, const TrailParams& p, bool allowSpawn) {
    std::lock_guard<std::mutex> lk(mtx_);
    const uint32_t tnow = (uint32_t)(int64_t)(nowSec * 100000.0);

    // jc 的粒子生成在「本帧新增了原始点（光标移动 >3px）」分支内；静止时只推进已有粒子
    if (p.triangleParticles && allowSpawn) {
        const uint32_t seed1 = (uint32_t)(int)(cx * 31.0f + cy * 131.0f) ^ tnow;
        if (Rand01(seed1) < 0.34f) {                // 概率 0x1a58450 = 0.34f
            const uint32_t seed2 = (uint32_t)(int)(cy * 193.0f + cx * 97.0f) ^ tnow;
            const float th0 = Rand01(seed2 + 0x0B) * 360.0f;
            const float spdMul = LerpEps(0.8f, 1.8f, Rand01(seed2 + 0x11));
            float spd = std::max(p.thickness, 0.5f) / 10.0f;
            const float rad = th0 * kDeg2Rad;
            const float sn = std::sin(rad), cs = std::cos(rad);
            Particle q;
            q.x = cx + sn * spd * 8.0f;
            q.y = cy + cs * spd * 8.0f;
            q.vx = sn * spdMul * spd;
            q.vy = cs * spdMul * spd;
            q.angle = Rand01(seed2 + 0x17) * 360.0f;
            q.spin = LerpEps(-8.0f, 8.0f, Rand01(seed2 + 0x1D));
            q.size = LerpEps(7.0f, 11.0f, Rand01(seed2 + 0x1F)) * spd * p.particleSize;
            q.life = 0.78f;
            parts_.push_back(q);
        }
    }
    // 逐帧步进（0x1230ac7 起）
    for (auto& q : parts_) {
        q.x += q.vx;
        q.y += q.vy;
        q.vx *= 0.94f;
        q.vy *= 0.94f;
        q.angle += q.spin;
        q.spin *= 0.92f;
        q.life -= 0.025f;
    }
    size_t w = 0;
    for (size_t i = 0; i < parts_.size(); ++i) {
        if (parts_[i].life > 0.0f) parts_[w++] = parts_[i];
    }
    parts_.resize(w);
}

bool TrailSim::HasContent(double nowSec, const TrailParams& p) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (!parts_.empty()) return true;
    const double life = std::max(p.tailLifeMs, 1.0f) / 1000.0;
    // raw_ 按时间递增排列：只要最新一点尚未过期就还有可画的轨迹
    return !raw_.empty() && (nowSec - raw_.back().t) <= life;
}

void TrailSim::BuildFrame(double nowSec, const TrailParams& p, std::vector<TrailPrim>& out) {
    out.clear();
    const float life = std::max(p.tailLifeMs, 1.0f) / 1000.0f;
    const float thickness = std::max(p.thickness, 0.5f);

    std::vector<RPoint> rawCopy;
    std::vector<Particle> partsCopy;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        size_t drop = 0;
        while (drop < raw_.size() && nowSec - raw_[drop].t > life) ++drop;
        if (drop) raw_.erase(raw_.begin(), raw_.begin() + drop);
        rawCopy.reserve(raw_.size());
        for (const auto& r : raw_) rawCopy.push_back({ r.x, r.y, r.t, r.hash });
        partsCopy = parts_;
    }

    std::vector<DPoint> d;
    BuildDense(rawCopy, p.curveInterp, p.minDist, d);
    const size_t n = d.size();

    auto EmitPass = [&](float extra, float passAlpha) {
        // ---- 段 quad（0x1232615 起）----
        for (size_t k = 1; k < n; ++k) {
            if (!d[k].valid) continue;
            const float fade = Clamp01(1.0f - (float)((nowSec - d[k].t) / (double)life));
            const float w = thickness * fade * fade + 1.0f + extra;
            float r, g, b;
            TrailColor(p, d[k].hash, nowSec, &r, &g, &b);
            const float a = fade * p.opacity * passAlpha;
            if (a <= 0.0f || w <= 0.0f) continue;
            const float dx = d[k].x - d[k - 1].x, dy = d[k].y - d[k - 1].y;
            if (dx * dx + dy * dy < 1e-8f) continue;
            TrailPrim q = {};
            q.type = 0;
            q.x0 = d[k - 1].x; q.y0 = d[k - 1].y;
            q.x1 = d[k].x;     q.y1 = d[k].y;
            q.p0 = w;
            q.r = r; q.g = g; q.b = b; q.a = a;
            out.push_back(q);
        }
        // ---- 圆头（0x12327b6 起）----
        if (p.roundJoints) {
            for (size_t i = 0; i < n; ++i) {
                const bool cur = (i != 0) && d[i].valid;
                const bool nxt = (i + 1 < n) && d[i + 1].valid;
                if (!cur && !nxt) continue;
                const size_t sel = cur ? i : (i + 1);
                const float fade = Clamp01(1.0f - (float)((nowSec - d[sel].t) / (double)life));
                float w = thickness * fade * fade + 1.0f + extra;
                if (i + 1 < n && d[i + 1].valid) {
                    const float fade2 = Clamp01(1.0f - (float)((nowSec - d[i + 1].t) / (double)life));
                    const float w2 = thickness * fade2 * fade2 + 1.0f + extra;
                    if (w2 > w) w = w2;
                }
                float r, g, b;
                TrailColor(p, d[sel].hash, nowSec, &r, &g, &b);
                const float a = fade * p.opacity * passAlpha;
                if (a <= 0.0f || w <= 0.0f) continue;
                TrailPrim c = {};
                c.type = 1;
                c.x0 = d[sel].x; c.y0 = d[sel].y;
                c.p0 = w * 0.5f;
                c.r = r; c.g = g; c.b = b; c.a = a;
                out.push_back(c);
            }
        }
    };

    if (p.glow) EmitPass(thickness * 0.4f, 0.22f);   // 外圈 pass
    EmitPass(0.0f, 1.0f);                            // 主带 pass

    // ---- 三角形粒子（0x1232390 起，0x122f8f0 绘制）----
    if (p.triangleParticles) {
        for (size_t i = 0; i < partsCopy.size(); ++i) {
            const Particle& q = partsCopy[i];
            if (q.life <= 0.0f) continue;
            float r, g, b;
            TrailColor(p, (float)i, nowSec, &r, &g, &b);    // 粒子颜色 seed = 粒子序号
            const float a = p.opacity * q.life;
            const float a1 = (q.angle + 30.0f) * kDeg2Rad;
            const float a2 = (q.angle + 150.0f) * kDeg2Rad;
            const float a3 = (q.angle - 90.0f) * kDeg2Rad;
            TrailPrim t = {};
            t.type = 2;
            t.x0 = q.x + q.size * std::sin(a1);
            t.y0 = q.y + q.size * std::cos(a1);
            t.x1 = q.x + q.size * std::sin(a2);
            t.y1 = q.y + q.size * std::cos(a2);
            t.x2 = q.x + q.size * std::sin(a3);
            t.y2 = q.y + q.size * std::cos(a3);
            t.r = r; t.g = g; t.b = b; t.a = a;
            out.push_back(t);
        }
    }
}
