// Frozen scalar reference renderer from commit 581a892.
// Test-only: never ship in any binary or modify when optimising the live renderer.
#pragma once
// An orthographic pond. Draw on a fixed text grid, with curves in physical pixels.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace koi_ref {
constexpr double pi = 3.141592653589793;
constexpr double two_pi = 2.0 * pi;
constexpr double inv_two_pi = 1.0 / two_pi;
using std::abs;
using std::cos;
using std::sin;

// 2048-entry sine table with linear interpolation (~1e-6 max error, 10x faster than libm sin/cos).
struct TrigLUT {
    static constexpr int N = 2048;
    float table[N + 1];
    TrigLUT() {
        for (int i = 0; i <= N; i++)
            table[i] = float(std::sin(two_pi * i / N));
    }
    inline double sin_fast(double x) const {
        double p = x * inv_two_pi;
        p -= std::floor(p);
        double idx = p * N;
        int i = int(idx);
        double f = idx - i;
        return table[i] + (table[i + 1] - table[i]) * f;
    }
    inline double cos_fast(double x) const {
        return sin_fast(x + pi * 0.5);
    }
};
inline const TrigLUT &trig_lut() {
    static const TrigLUT lut;
    return lut;
}
inline double fsin(double x) {
    return trig_lut().sin_fast(x);
}
inline double fcos(double x) {
    return trig_lut().cos_fast(x);
}

struct Vec {
    double x, y;
    Vec operator+(Vec b) const { return {x + b.x, y + b.y}; }
    Vec operator-(Vec b) const { return {x - b.x, y - b.y}; }
    Vec operator*(double k) const { return {x * k, y * k}; }
    Vec normal() const { return {-y, x}; }
    double length() const { return std::sqrt(x * x + y * y); }
    double dot(Vec b) const { return x * b.x + y * b.y; }
};
struct VecF {
    float x, y;
    operator Vec() const { return {x, y}; }
    Vec operator-(Vec b) const { return {x - b.x, y - b.y}; }
};
inline double clamp(double x) {
    return x < 0. ? 0. : (x > 1. ? 1. : x);
}
inline double fract(double x) {
    return x - std::floor(x);
}
inline double hash(int x, int y) {
    uint32_t v = uint32_t(x) * 0x8da6b343u + uint32_t(y) * 0xd8163841u;
    v = (v ^ (v >> 16)) * 0x7feb352du;
    return (v ^ (v >> 15)) * (1.0 / 4294967296.);
}
inline uint32_t mix256(uint32_t a, uint32_t b, uint32_t t) {
    // a * (256 - t) + b * t, with one multiply per pair of packed channels.
    auto blend = [=](uint32_t mask) {
        uint32_t base = a & mask;
        return (((base << 8) + ((b & mask) - base) * t) >> 8) & mask;
    };
    return blend(0xff00ffu) | blend(0xff00u);
}
inline uint32_t mix(uint32_t a, uint32_t b, double k) {
    return mix256(a, b, uint32_t(int(clamp(k) * 256)));
}
inline char stroke(Vec d) {
    if (abs(d.x) > 2.2 * abs(d.y))
        return '-';
    if (abs(d.y) > 2.2 * abs(d.x))
        return '|';
    return d.x * d.y > 0 ? '\\' : '/';
}

// Tabulate distance along a smooth closed path so that short bends don't stall the fish.
struct Route {
    std::vector<VecF> samples;
    Route() = default;
    Route(std::vector<Vec> p, double w, double h) {
        samples.reserve(size_t((w + h) * 2.2));
        for (auto &v : p)
            v = {w * v.x, h * v.y};
        int n = p.size();
        Vec prev = p[0];
        samples.push_back({float(prev.x), float(prev.y)});
        double next = 1;
        for (int i = 0; i < n; i++) {
            auto a = p[(i + n - 1) % n], b = p[i], c = p[(i + 1) % n], d = p[(i + 2) % n];
            Vec c1 = c - a;
            Vec c2 = a * 2 - b * 5 + c * 4 - d;
            Vec c3 = b * 3 - c * 3 + d - a;
            for (int j = 1; j <= 96; j++) {
                double t = j * (1.0 / 96.);
                Vec pos = b + (c1 + (c2 + c3 * t) * t) * (.5 * t);
                Vec delta = pos - prev;
                double dist = delta.length();
                if (dist > 0) {
                    double inv_dist = 1.0 / dist;
                    for (; next <= dist; next++) {
                        Vec q = prev + delta * (next * inv_dist);
                        samples.push_back({float(q.x), float(q.y)});
                    }
                }
                next -= dist;
                prev = pos;
            }
        }
        samples.shrink_to_fit();
    }
    inline Vec at(double s) const {
        int n = int(samples.size());
        double a = fract(s / n) * n;
        int i = int(a);
        if (i >= n)
            i = 0;
        int j = (i + 1 == n) ? 0 : i + 1;
        double f = a - i;
        Vec p0 = samples[i], p1 = samples[j];
        return p0 + (p1 - p0) * f;
    }
};

enum Ink {
    Water,
    Wave,
    Glint,
    PadDark,
    Pad,
    Rim,
    Vein,
    Violet,
    Pearl,
    Pollen,
    Ivory,
    Scarlet,
    Copper,
    Gold,
    Honey,
    Fin,
    Silk,
    Eye
};
struct Cell {
    uint32_t rgb : 24;
    char ch : 8;
    inline uint32_t bits() const {
        uint32_t v;
        std::memcpy(&v, this, 4);
        return v;
    }
    bool operator==(Cell b) const { return bits() == b.bits(); }
    bool operator!=(Cell b) const { return bits() != b.bits(); }
};
static_assert(sizeof(Cell) == 4, "Cell must pack into 4 bytes");
} // namespace
