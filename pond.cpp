// An orthographic pond. Draw on a fixed text grid, with curves in physical pixels.
#include <algorithm>
#include <array>
#ifndef KOI_TEXT_ONLY
#include <cairo.h>
#endif
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace {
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
    constexpr uint32_t mask = 0xff00ff;
    uint32_t inv = 256u - t;
    return (((((a & mask) * inv + (b & mask) * t) >> 8) & mask) |
            ((((a & 0xff00u) * inv + (b & 0xff00u) * t) >> 8) & 0xff00u));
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
    std::vector<Vec> samples;
    Route() = default;
    Route(std::vector<Vec> p, double w, double h) {
        samples.reserve(int((w + h) * 2.5));
        for (auto &v : p)
            v = {w * v.x, h * v.y};
        int n = p.size();
        Vec prev = p[0];
        samples.push_back(prev);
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
                    for (; next <= dist; next++)
                        samples.push_back(prev + delta * (next * inv_dist));
                }
                next -= dist;
                prev = pos;
            }
        }
    }
    inline Vec at(double s) const {
        int n = int(samples.size());
        double a = fract(s / n) * n;
        int i = int(a);
        if (i >= n)
            i = 0;
        int j = (i + 1 == n) ? 0 : i + 1;
        double f = a - i;
        return samples[i] + (samples[j] - samples[i]) * f;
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
    uint32_t rgb = 0;
    char ch = 0;
    bool operator==(Cell b) const { return ch == b.ch && rgb == b.rgb; }
    bool operator!=(Cell b) const { return ch != b.ch || rgb != b.rgb; }
};
} // namespace

#include "weather.hpp"

namespace {
struct DamageRect {
    int x, y, w, h;
};
// Optional geometry shared by the desktop renderers and the Hyprlock label.
// Directions are sampled along the fish's actual trail, before its tail beat.
constexpr int segments = 38;
constexpr double sizes[] = {518, 425, 385};
struct Trail {
    bool active;
    Vec head;
    Vec back[segments];
    double phase;
};
struct Ring {
    Vec centre;
    double radius, light;
};
struct EffectFrame {
    Trail fish[3];
    Ring rings[4];
    int count;
    bool musicEnabled;
    double flash;
};

struct Pond {
    const EffectFrame *effects = nullptr;
    Weather weather;
    int w, h, cw, ch, cols, rows;
    double unit;
    const uint32_t *pal = nullptr;
    std::vector<Cell> grid, previous;
    struct Glyph {
        std::vector<uint16_t> tmask; // pre-mapped 0..256 alpha weight
        int y_min = 0;
        int y_max = -1;
    };
    std::array<Glyph, 128> glyphs;
    std::vector<Route> paths;
    uint32_t old_water = ~0u;

    struct WaveConst {
        double x0, vx, y, span, inv_span, phase0;
    };
    std::array<WaveConst, 31> waves{};

    struct LilySpec {
        int idx;
        uint16_t t256;
        uint8_t role_a;
        uint8_t role_b;
        char ch;
    };
    struct LilyCell {
        int idx;
        Cell cell;
    };
    std::vector<LilySpec> lily_specs;
    std::vector<LilyCell> lily_cells;
    std::array<uint32_t, Eye + 1> lily_pal{};
    bool lily_pal_valid = false;
    bool snowy_lilies = false;
    std::array<uint32_t, Eye + 1> winter_pal{};

    struct Sample {
        float u, v, dist;
    };
    std::vector<Sample> samples_buf;

    static constexpr int spine_count = segments;
    std::array<double, spine_count + 1> seg_max_half{};
    std::array<float, 257> fin_env_lut{};
    std::array<float, 513> body_half_lut{};

    Pond(int width, int height, bool with_lilies = true, bool build_routes = true) : w(width), h(height) {
        unit = std::min(std::min(w, h) / 1080., std::max(w, h) / 1740.);
        cw = std::max(3, int(std::round(7 * unit)));
        ch = std::max(5, int(std::round(cw * 1.75)));
        cols = (w + cw - 1) / cw;
        rows = (h + ch - 1) / ch;
        grid.resize(cols * rows);
        for (int i = 0; i < 31; i++) {
            double span = (58 + hash(i, 5) * 115) * unit;
            waves[i] = {hash(i, 45), .003 * (.45 + hash(i, 9)), h * hash(i, 2), span, 1.0 / span,
                        13.0 * i};
        }
        auto body_half = [](double u) {
            double q = 1.0 - std::min(u / .315, 1.0);
            return .104 * std::sqrt(1.0 - q * q) *
                   (.17 + .83 * (.5 + .5 * cos(pi * clamp((u - .29) / .71))));
        };
        for (int i = 0; i <= 512; i++)
            body_half_lut[i] = float(body_half(i / 512.0));
        for (int i = 0; i <= 256; i++) {
            double u = i / 256.0 * 1.02;
            fin_env_lut[i] = float(.18 + .83 * sin(std::pow(u, .84) * pi));
        }
        for (int i = 1; i <= spine_count; i++) {
            double u0 = std::max(0.0, (i - 1.5) / spine_count);
            double u1 = std::min(1.0, (i + 0.5) / spine_count);
            double um = (i - 0.5) / spine_count;
            seg_max_half[i] = std::max({body_half(u0), body_half(um), body_half(u1)});
        }
        if (build_routes)
            prepareRoutes();
        if (with_lilies)
            prepareLilies();
    }

#ifndef KOI_TEXT_ONLY
    void prepareGlyphs() {
        if (!glyphs[33].tmask.empty())
            return;
        auto *s = cairo_image_surface_create(CAIRO_FORMAT_A8, cw, ch);
        auto *cr = cairo_create(s);
        cairo_select_font_face(cr, "DejaVu Sans Mono", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, cw * 1.61);
        auto *opts = cairo_font_options_create();
        cairo_font_options_set_antialias(opts, CAIRO_ANTIALIAS_GRAY);
        cairo_font_options_set_hint_style(opts, CAIRO_HINT_STYLE_SLIGHT);
        cairo_set_font_options(cr, opts);
        cairo_font_options_destroy(opts);
        for (char c = 33; c < 127; c++) {
            cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
            cairo_paint(cr);
            cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
            char buf[] = {c, 0};
            cairo_text_extents_t e;
            cairo_text_extents(cr, buf, &e);
            cairo_move_to(cr, (cw - e.x_advance) * .5, std::round(ch * .78));
            cairo_show_text(cr, buf);
            cairo_surface_flush(s);
            auto &g = glyphs[int(c)];
            g.tmask.resize(cw * ch);
            g.y_min = ch;
            g.y_max = -1;
            for (int y = 0; y < ch; y++) {
                auto *line = cairo_image_surface_get_data(s) + y * cairo_image_surface_get_stride(s);
                bool any = false;
                for (int x = 0; x < cw; x++) {
                    uint8_t a = line[x];
                    g.tmask[y * cw + x] = uint16_t(int((a / 255.) * 256));
                    if (a)
                        any = true;
                }
                if (any) {
                    if (y < g.y_min)
                        g.y_min = y;
                    g.y_max = y;
                }
            }
        }
        cairo_destroy(cr);
        cairo_surface_destroy(s);
    }
#endif

    void releaseScratch() {
        grid.clear();
        grid.shrink_to_fit();
        previous.clear();
        previous.shrink_to_fit();
        samples_buf.clear();
        samples_buf.shrink_to_fit();
        lily_cells.clear();
        lily_cells.shrink_to_fit();
        lily_pal_valid = false;
        old_water = ~0u;
    }

    void prepareRoutes() {
        auto route = [&](std::vector<Vec> points) {
            if (h > w)
                for (auto &p : points)
                    std::swap(p.x, p.y);
            paths.emplace_back(std::move(points), w, h);
        };
        route({{.638, .506},
               {.472, .402},
               {.268, .495},
               {.128, .75},
               {.27, .89},
               {.526, .73},
               {.74, .78},
               {.943, .53},
               {.855, .19},
               {.65, .148},
               {.392, .263},
               {.117, .16},
               {.06, .43},
               {.349, .675},
               {.57, .605},
               {.813, .32},
               {.93, .48},
               {.806, .636}});
        route({{.347, .245},
               {.56, .342},
               {.755, .18},
               {.933, .274},
               {.874, .538},
               {.708, .834},
               {.468, .868},
               {.274, .69},
               {.074, .47},
               {.147, .199}});
        route({{.328, .774},
               {.39, .539},
               {.22, .298},
               {.294, .11},
               {.621, .261},
               {.849, .434},
               {.915, .672},
               {.774, .889},
               {.541, .652},
               {.278, .445},
               {.119, .63},
               {.188, .87}});
    }

    void bakeLily(double x, double y, double radius, double angle, bool flower,
                  std::vector<LilySpec> &tmp_grid) {
        if (w < h)
            std::swap(x, y);
        Vec o = {w * x, h * y};
        double r = radius * unit;
        double inv_r = 1.0 / r;
        int x0 = std::max(0, int((o.x - r * 1.05) / cw));
        int x1 = std::min(cols - 1, int((o.x + r * 1.05) / cw));
        int y0 = std::max(0, int((o.y - r * 1.05) / ch));
        int y1 = std::min(rows - 1, int((o.y + r * 1.05) / ch));
        for (int gy = y0; gy <= y1; gy++) {
            for (int gx = x0; gx <= x1; gx++) {
                Vec p = {((gx + .5) * cw - o.x) * inv_r, ((gy + .5) * ch - o.y) * inv_r * 1.065};
                double a = std::atan2(p.y, p.x) - angle;
                double d = p.length() + .014 * sin(5 * a) + .009 * cos(9 * a);
                double slit = std::remainder(a, 2 * pi);
                if (d > 1 || (abs(slit) < .178 && d > .1))
                    continue;
                double ridge = abs(std::remainder(a, pi / 6)) * d * r;
                double sun = clamp(.53 - p.x * .35 - p.y * .49 + .055 * sin(a * 12));
                int idx = gy * cols + gx;
                if (d > 1 - 8 * unit / r || abs(slit) * d < .18 * d + .038)
                    tmp_grid[idx] = {idx, uint16_t(int(clamp(.57 + .43 * sun) * 256)), Water, Rim, 'o'};
                else if (ridge < 3.5 * unit && d < .93)
                    tmp_grid[idx] = {idx, uint16_t(int(clamp(.75 + sun * .23) * 256)), Water, Vein,
                                     stroke(p)};
                else {
                    double shade = clamp(sun * .77 + .15 * d + .11 * sin(a * 6 + d * 5));
                    char c = ":;;++**ooOO%"[int(shade * 11)];
                    tmp_grid[idx] = {idx, uint16_t(int(clamp(shade) * 256)), PadDark, Pad, c};
                }
            }
        }
        if (!flower)
            return;
        Vec centre = o + Vec{r * .265, r * .29};
        double size = std::max(29 * unit, .235 * r);
        double inv_size = 1.0 / size;
        x0 = std::max(0, int((centre.x - size * 1.16) / cw));
        x1 = std::min(cols - 1, int((centre.x + size * 1.16) / cw));
        y0 = std::max(0, int((centre.y - size * 1.16) / ch));
        y1 = std::min(rows - 1, int((centre.y + size * 1.16) / ch));
        for (int gy = y0; gy <= y1; gy++) {
            for (int gx = x0; gx <= x1; gx++) {
                Vec p = {((gx + .5) * cw - centre.x) * inv_size,
                         ((gy + .5) * ch - centre.y) * inv_size};
                double d = p.length(), a = std::atan2(p.y, p.x);
                double edge = .78 + .19 * cos(6 * a + .5);
                int idx = gy * cols + gx;
                if (d < .24)
                    tmp_grid[idx] = {idx, 256, Water, Pollen, '@'};
                else if (d < .57 + .125 * cos(6 * a + pi))
                    tmp_grid[idx] = {idx, uint16_t(int(clamp(.97 - .2 * p.y) * 256)), Water, Pearl, 'O'};
                else if (d < edge + .11)
                    tmp_grid[idx] = {idx, uint16_t(int(clamp(1.2 - .5 * d - .19 * p.y) * 256)), Water,
                                     Violet, 'o'};
            }
        }
    }

    void prepareLilies() {
        std::vector<LilySpec> tmp(cols * rows, {-1, 0, 0, 0, 0});
        bakeLily(.457, .146, 122, -1.48, true, tmp);
        bakeLily(.149, .48, 99, -1.32, true, tmp);
        bakeLily(.762, .826, 136, -1.19, false, tmp);
        lily_specs.clear();
        for (const auto &s : tmp)
            if (s.ch)
                lily_specs.push_back(s);
        lily_specs.shrink_to_fit();
    }

    void setPalette(const uint32_t *colors) {
        pal = colors;
        if (weather.mode == Weather::Snow) {
            std::copy_n(colors, Eye + 1, winter_pal.begin());
            winter_pal[Water] = mix(colors[Water], 0x487bb6, .105);
            winter_pal[Wave] = mix(colors[Wave], Weather::frost(colors), .10);
            pal = winter_pal.data();
        }
    }

    void resolveLilies() {
        bool snow = weather.mode == Weather::Snow;
        if (lily_pal_valid && snow == snowy_lilies && std::memcmp(lily_pal.data(), pal, sizeof(lily_pal)) == 0)
            return;
        snowy_lilies = snow;
        std::memcpy(lily_pal.data(), pal, sizeof(lily_pal));
        lily_cells.resize(lily_specs.size());
        for (size_t i = 0; i < lily_specs.size(); i++) {
            const auto &s = lily_specs[i];
            lily_cells[i] = {s.idx, {mix256(pal[s.role_a], pal[s.role_b], s.t256), s.ch}};
            if (snow)
                lily_cells[i].cell = Weather::snowCap(lily_cells[i].cell, Ink(s.role_b), s.t256 / 256.,
                                                      s.idx % cols, s.idx / cols, pal);
        }
        lily_pal_valid = true;
    }

    template <class F> inline void area(Vec c, double rx, double ry, F fn) {
        int x0 = std::max(0, int((c.x - rx) / cw)), x1 = std::min(cols - 1, int((c.x + rx) / cw));
        int y0 = std::max(0, int((c.y - ry) / ch)), y1 = std::min(rows - 1, int((c.y + ry) / ch));
        for (int y = y0; y <= y1; y++) {
            double py = (y + .5) * ch - c.y;
            Cell *row = &grid[y * cols];
            for (int x = x0; x <= x1; x++)
                fn(row[x], Vec{(x + .5) * cw - c.x, py});
        }
    }
    inline Cell ink(char c, Ink role, double light) { return {mix(pal[Water], pal[role], light), c}; }

    void water(double t) {
        double inv_ch = 1.0 / ch;
        for (int i = 0; i < 31; i++) {
            const auto &wc = waves[i];
            double phase = t * .52 + wc.phase0;
            double cx = w * fract(wc.x0 + t * wc.vx);
            double cy = wc.y;
            double rx = wc.span + 6 * cw;
            double ry = 3 * ch;
            int x0 = std::max(0, int((cx - rx) / cw));
            int x1 = std::min(cols - 1, int((cx + rx) / cw));
            int y0 = std::max(0, int((cy - ry) / ch));
            int y1 = std::min(rows - 1, int((cy + ry) / ch));
            double du = cw * wc.inv_span;
            for (int y = y0; y <= y1; y++) {
                double v = ((y + .5) * ch - cy) * inv_ch;
                double base_u =
                    ((x0 + .5) * cw - cx) * wc.inv_span + .21 * v + .18 * fsin(phase + v * .81);
                double base_f = 1.0 - .157 * v * v;
                double amp = .56 + .27 * fsin(phase + v * .4);
                Cell *row = &grid[y * cols];
                double u = base_u;
                for (int x = x0; x <= x1; x++, u += du) {
                    double q = base_f - u * u;
                    if (q <= -.12)
                        continue;
                    double f = q + .12 * fsin(phase + u * 5);
                    if (f > 0)
                        row[x] = ink(f > .48 ? '~' : '-', Wave, f * amp);
                }
            }
        }
        weather.draw(t, cols, rows, pal, [&](int idx, Cell cell) { grid[idx] = cell; });
        for (int i = 0; i < 4; i++) {
            Ring ring = waterRing(i, t);
            if (ring.radius > 0)
                drawRing(ring.centre, ring.radius, ring.light);
        }
    }

    uint32_t ringColor(const uint32_t *colors) const {
        return effects && effects->flash > 0 ? mix(colors[Glint], colors[Pearl], effects->flash)
                                             : colors[Glint];
    }

    // At most two ambient rings overlap. Reuse spare slots for the newest
    // splashes, displacing ambient rings only when all four slots are needed.
    Ring waterRing(int i, double t) const {
        if (effects) {
            if (i < effects->count)
                return effects->rings[i];
            // Leave the water quiet between hits instead of adding unrelated rings.
            if (effects->musicEnabled)
                return {};
        }
        if (effects && effects->count) {
            int newest = int(std::floor(t * (4.0 / 9.0)));
            i = (i - effects->count - newest) & 3;
        }
        double a = t * (1.0 / 9.0) + i * .25, k = fract(a);
        if (k > .45)
            return {};
        int seed = i + int(a) * 4;
        return {{(.08 + .84 * hash(seed, 23)) * w, (.08 + .84 * hash(seed, 27)) * h},
                (11 + 240 * k) * unit, (1.0 - k * (1.0 / .45)) * .8};
    }

    void drawRing(Vec centre, double r, double fade) {
        uint32_t color = ringColor(pal);
        double inv_cw = 1.0 / cw;
        double r2 = r - 18 * unit;
        double max_d = r + cw;
        double min_d = std::max(0.0, r2 - .5 * cw);
        double max_d2 = max_d * max_d;
        double min_d2 = min_d * min_d;
        area(centre, r + cw, r * .57 + ch, [&](Cell &cell, Vec p) {
            double py18 = p.y * 1.8;
            double d2 = p.x * p.x + py18 * py18;
            if (d2 > max_d2 || d2 < min_d2)
                return;
            double d = std::sqrt(d2);
            double weight = std::max(1.0 - abs(d - r) * inv_cw, .5 - abs(d - r2) * inv_cw);
            if (weight > 0)
                cell = {mix(pal[Water], color, weight * fade), stroke({-p.y * 3.24, p.x})};
        });
    }

    // Sweep a fin out from the spine. The outer rays trail the inner ones.
    void fin(Vec root, Vec axis, double len, double width, double sweep, double bend, Ink color,
             double light, bool tail = false) {
        auto perp = axis.normal();
        double inv_len = 1.0 / len;
        double inv_width = 1.0 / width;
        double max_lat = width * (abs(sweep) + abs(bend) + 1.25);
        double rx = abs(axis.x) * (len * .55) + abs(perp.x) * max_lat + cw;
        double ry = abs(axis.y) * (len * .55) + abs(perp.y) * max_lat + ch;
        Vec mid = root + axis * (len * .5);
        area(mid, rx, ry, [&](Cell &cell, Vec p) {
            Vec q = p + axis * (len * .5);
            double u = q.dot(axis) * inv_len;
            if (u < 0 || u > 1.02)
                return;
            double centre = u * (sweep + bend * u);
            double envelope;
            if (tail) {
                envelope = .15 + 1.04 * fsin(u * 1.39);
            } else {
                double idx = u * (256.0 / 1.02);
                int ii = int(idx);
                if (ii >= 256)
                    envelope = fin_env_lut[256];
                else
                    envelope = fin_env_lut[ii] + (fin_env_lut[ii + 1] - fin_env_lut[ii]) * (idx - ii);
            }
            double v = (q.dot(perp) * inv_width - centre) / envelope;
            if (abs(v) > 1)
                return;
            double end = tail ? .57 + .43 * fsin(abs(v) * 2.15) : .96 + .04 * fcos(v * 5);
            if (u > end)
                return;
            double slope =
                sweep + 2 * bend * u + v * (tail ? 1.35 * fcos(u * 1.39) : 2.5 * fcos(u * pi));
            double ray = fcos(v * (tail ? 18 : 11));
            char c = ray < -.19 ? ':' : stroke(axis * len + perp * (width * slope));
            if (tail && u < .13)
                c = '+';
            cell = ink(c, color, light * (.67 + .24 * ray + .15 * abs(v)) * (1 - .35 * u));
        });
    }

    template<bool gpu = false> double routeDistance(int id, double t, double beat) const {
        auto &path = paths[id];
        // Stagger the three routes with smooth changes of pace at crossings.
        static constexpr int offsets[3][16] = {
            {0, -210, -190, -120, -40, 110, 180, 10, -190, -280, -180, -40, 90, 200, 200, 110},
            {0, 210, 220, 160, 110, 140, 140, 150, 120, 130, 150, 150, 120, 70, 90, 110},
            {0, 30, -10, -120, -240, -350, -270, -190, -80, 30, 120, -20, -160, -210, -220, -160}};
        double phase = fract(t * (1.0 / 68.)) * 16;
        int iphase = int(phase);
        auto pace = [&](int i) { return offsets[id][(iphase + i + 16) & 15]; };
        double f = fract(phase);
        double a = pace(-1), b = pace(0), c = pace(1), d = pace(2);
        double drift =
            b + .5 * f * ((c - a) + f * (2 * a - 5 * b + 4 * c - d + f * (3 * b - 3 * c + d - a)));
        auto wave = [](double x) { return gpu ? std::sin(x) : fsin(x); };
        return path.samples.size() * phase * (1.0 / 16.0) * (id ? 2 : 1) +
               unit * (drift + 12 * wave(.7 * t) + 6 * wave(beat * .5));
    }

    template<bool gpu = false>
    void buildSpine(int id, double t, double beat, double L, Vec *spine, Vec *directions) const {
        double seg_len = L * .758 / segments;
        // A travelling curvature wave grows toward the caudal peduncle.
        auto bend = [&](auto direction) {
            for (int i = 1; i <= segments; i++) {
                double u = (i - .5) / segments;
                Vec dir = direction(i, u);
                double phase = beat - u * 5.7;
                double sway = (.03 + .48 * u * u) * (gpu ? std::sin(phase) : fsin(phase));
                double cs = gpu ? std::cos(sway) : fcos(sway);
                double sn = gpu ? std::sin(sway) : fsin(sway);
                Vec rot = dir * cs + dir.normal() * sn;
                directions[i] = rot * (1.0 / rot.length());
                spine[i] = spine[i - 1] + directions[i] * seg_len;
            }
        };
        if (effects && effects->fish[id].active) {
            const Trail &trail = effects->fish[id];
            spine[0] = trail.head;
            bend([&](int i, double) { return trail.back[i - 1]; });
        } else {
            const Route &path = paths[id];
            double s = routeDistance<gpu>(id, t, beat);
            spine[0] = path.at(s);
            bend([&](int, double u) {
                double sa = s - L * .758 * u;
                return path.at(sa - 3) - path.at(sa + 3);
            });
        }
    }

    double tailBeat(int id, double t) const {
        double beat = t * (2.85 + id * .38) + id * 1.76;
        return effects && effects->fish[id].active ? beat + effects->fish[id].phase : beat;
    }

    void fish(int id, double t) {
        double L = sizes[id] * unit;
        float inv_L = float(1.0 / L);
        double beat = tailBeat(id, t);
        double depth = .91 + .085 * fsin(t * .66 + id * 2.);
        constexpr int count = spine_count;
        Vec spine[count + 1];
        Vec spine_dir[count + 1];
        buildSpine(id, t, beat, L, spine, spine_dir);
        double seg_len = L * .758 / count;
        Ink fins = id == 1 ? Honey : Fin;
        for (double side : {-1., 1.}) {
            for (int k : {12, 25}) {
                double fk = k == 12 ? 1 : .66;
                Vec dir = spine_dir[k], n = dir.normal() * side;
                Vec root = spine[k] + n * (L * .064 * fk);
                double ang = .79 + .19 * fsin(beat + side * .6 + k * .4);
                fin(root, dir * fcos(ang) + n * fsin(ang), L * .154 * fk, L * .048 * fk, -.24 * side,
                    -.69 * side, fins, .71 * depth);
            }
        }
        Vec last = spine_dir[count];
        fin(spine[count] - last * (L * .012), last, L * .265, L * .098, .48 * fsin(beat - 5.6),
            1.02 * fsin(beat - 7.4), fins, .93 * depth, true);

        // A cell belongs to its closest spine segment. Interpolate in fish space,
        // so the pattern swims with the body instead of crawling across the grid.
        double radius = .118 * L;
        int x0 = cols, y0 = rows, x1 = 0, y1 = 0;
        for (int i = 0; i <= count; i++) {
            double r_i = (i == 0 ? radius : std::min(radius, L * seg_max_half[i] * 1.12 + seg_len));
            x0 = std::min(x0, int((spine[i].x - r_i) / cw));
            x1 = std::max(x1, int((spine[i].x + r_i) / cw));
            y0 = std::min(y0, int((spine[i].y - r_i) / ch));
            y1 = std::max(y1, int((spine[i].y + r_i) / ch));
        }
        x0 = std::max(0, x0);
        y0 = std::max(0, y0);
        x1 = std::min(cols - 1, x1);
        y1 = std::min(rows - 1, y1);
        if (x1 < x0 || y1 < y0)
            return;
        int stride = x1 - x0 + 1;
        int box_cells = stride * (y1 - y0 + 1);
        samples_buf.resize(box_cells);
        for (int i = 0; i < box_cells; i++)
            samples_buf[i] = {0.f, 0.f, 1e20f};
        float half = float(L * .379 / count);
        float inv_half = 1.0f / half;
        float inv_count = 1.0f / count;
        float fcw = float(cw), fch = float(ch);
        for (int i = 1; i <= count; i++) {
            float dx = float(spine_dir[i].x), dy = float(spine_dir[i].y);
            float nx = -dy, ny = dx;
            float mx = float((spine[i].x + spine[i - 1].x) * .5);
            float my = float((spine[i].y + spine[i - 1].y) * .5);
            double seg_r = std::min(radius, L * seg_max_half[i] * 1.12 + half + std::max(cw, ch));
            float seg_r2 = float(seg_r * seg_r);
            int left = std::max(x0, int((mx - seg_r) / cw));
            int right = std::min(x1, int((mx + seg_r) / cw));
            int top = std::max(y0, int((my - seg_r) / ch));
            int bot = std::min(y1, int((my + seg_r) / ch));
            float u_base = float(i) - .5f;
            for (int y = top; y <= bot; y++) {
                float py = (y + .5f) * fch - my;
                float px = (left + .5f) * fcw - mx;
                Sample *srow = &samples_buf[(y - y0) * stride - x0];
                for (int x = left; x <= right; x++, px += fcw) {
                    float along = px * dx + py * dy;
                    float across = px * nx + py * ny;
                    float beyond = std::max(0.f, std::abs(along) - half);
                    float dist2 = beyond * beyond + across * across;
                    if (dist2 < srow[x].dist && dist2 <= seg_r2) {
                        float t_along = std::clamp(along * inv_half, -1.f, 1.f);
                        srow[x] = {(u_base + t_along * .5f) * inv_count, across * inv_L, dist2};
                    }
                }
            }
        }
        for (int y = y0; y <= y1; y++) {
            const Sample *srow = &samples_buf[(y - y0) * stride - x0];
            Cell *grow = &grid[y * cols];
            for (int x = x0; x <= x1; x++) {
                auto [fu, fv, fd2] = srow[x];
                if (fu <= 0.f || fu >= 1.f)
                    continue;
                double u = fu, v = fv;
                double idx = u * 512.0;
                int ii = int(idx);
                double bhalf = body_half_lut[ii] + (body_half_lut[ii + 1] - body_half_lut[ii]) * (idx - ii);
                double Lb = L * bhalf;
                double limit = Lb * 1.035;
                if (fd2 > limit * limit)
                    continue;
                double dd = std::sqrt(double(fd2)) / Lb;
                double fleck = hash(int(57 * u), int(74 * (v + .2)));
                double u2 = u * u;
                double u5 = u2 * u2 * u;
                double light = clamp(.94 - .43 * dd * dd + .07 * fleck - 1.1 * v - .24 * u5);
                double pattern = fsin(u * 17 + v * 15) + .58 * fcos(u * 28 - v * 38) +
                                 .38 * fsin(u * 36 + v * 59) + .17 * fsin(u * 87 + v * 65);
                Ink role = Ivory;
                if (id == 0) {
                    double ex = (u - .114) * 1.25, ey = v + .01;
                    if (pattern > .18 || ex * ex + ey * ey < .0025)
                        role = Scarlet;
                } else if (id == 1) {
                    role = pattern < -.36 ? Honey : Gold;
                } else {
                    role = pattern < -.92 ? Ivory : (pattern > .04 ? Scarlet : Copper);
                }
                double density = clamp(.89 - .48 * dd * dd - .29 * u + .39 * (fleck - .46));
                char mark = ":;+*ooOO%%#@#@"[int(13 * density)];
                if (dd > .93)
                    mark = dd > .99 ? '+' : 'o';
                if (u > .22 && u < .68 && abs(v) < .012 && fleck > .32) {
                    mark = stroke(spine_dir[std::max(1, int(u * count))]);
                    light *= .87;
                }
                if (dd > .96 && role == Ivory)
                    grow[x] = ink(mark, Silk, depth * .76);
                else
                    grow[x] = ink(mark, role, depth * light);
            }
        }
        for (int side : {-1, 1}) {
            Vec eye = spine[4] + spine_dir[4].normal() * (L * .059 * side);
            int x = int(eye.x / cw), y = int(eye.y / ch);
            if (x >= 0 && y >= 0 && x < cols && y < rows)
                grid[y * cols + x] = ink('@', Eye, 1);
        }
    }

    void compose(double t, const uint32_t *colors, bool include_lilies = true) {
        setPalette(colors);
        if (grid.size() != size_t(cols * rows))
            grid.resize(cols * rows);
        std::fill(grid.begin(), grid.end(), Cell{});
        water(t);
        fish(2, t);
        fish(1, t);
        fish(0, t);
        if (include_lilies && !lily_specs.empty()) {
            resolveLilies();
            for (const auto &lc : lily_cells)
                grid[lc.idx] = lc.cell;
        }
    }

#ifndef KOI_TEXT_ONLY
    void drawDamage(double t, const uint32_t *colors, uint32_t *buffer,
                    std::vector<DamageRect> *damage, bool force_full = false) {
        drawDamageWithState(t, colors, buffer, previous, old_water, damage, force_full);
    }

    void drawDamageWithState(double t, const uint32_t *colors, uint32_t *buffer,
                             std::vector<Cell> &prev_grid, uint32_t &prev_water,
                             std::vector<DamageRect> *damage, bool force_full = false) {
        compose(t, colors, true);
        prepareGlyphs();
        if (prev_grid.size() != size_t(cols * rows)) {
            prev_grid.assign(cols * rows, Cell{});
            force_full = true;
        }
        uint32_t water_rgb = pal[Water];
        bool full = force_full || (prev_water != water_rgb);
        if (damage)
            damage->clear();
        if (full && damage)
            damage->push_back({0, 0, w, h});

        // Repaint only changed glyphs, including the space left behind a tail.
        for (int y = 0; y < rows; y++) {
            int row_off = y * cols;
            int py0 = y * ch;
            int max_j = std::min(ch, h - py0);
            int span_x0 = -1, span_x1 = -1;
            const Cell *grow = &grid[row_off];
            const Cell *prow = &prev_grid[row_off];
            for (int x = 0; x < cols; x++) {
                Cell cell = grow[x];
                Cell prev = prow[x];
                if (!full && cell == prev)
                    continue;
                if (!full && damage) {
                    if (span_x0 < 0) {
                        span_x0 = x;
                        span_x1 = x;
                    } else if (x - span_x1 <= 6) {
                        span_x1 = x;
                    } else {
                        int px0 = span_x0 * cw;
                        int px1 = std::min(w, (span_x1 + 1) * cw);
                        damage->push_back({px0, py0, px1 - px0, max_j});
                        span_x0 = span_x1 = x;
                    }
                }
                int px = x * cw;
                int end = std::min(cw, w - px);
                if (!cell.ch) {
                    int j0 = 0, j1 = max_j;
                    if (!full && prev.ch) {
                        const auto &pg = glyphs[int(prev.ch)];
                        j0 = std::min(pg.y_min, max_j);
                        j1 = std::min(pg.y_max + 1, max_j);
                    }
                    for (int j = j0; j < j1; j++)
                        std::fill_n(buffer + (py0 + j) * w + px, end, water_rgb);
                } else {
                    const auto &g = glyphs[int(cell.ch)];
                    int y0 = std::min(g.y_min, max_j);
                    int y1 = std::min(g.y_max + 1, max_j);
                    int clear_top = full ? 0 : (prev.ch ? std::min(glyphs[int(prev.ch)].y_min, max_j) : y0);
                    int clear_bot = full ? max_j : (prev.ch ? std::min(glyphs[int(prev.ch)].y_max + 1, max_j) : y1);
                    for (int j = clear_top; j < y0; j++)
                        std::fill_n(buffer + (py0 + j) * w + px, end, water_rgb);
                    const uint16_t *tmask = g.tmask.data();
                    uint32_t fg = cell.rgb;
                    uint32_t w_rb = water_rgb & 0xff00ffu;
                    uint32_t w_g = water_rgb & 0xff00u;
                    uint32_t f_rb = fg & 0xff00ffu;
                    uint32_t f_g = fg & 0xff00u;
                    for (int j = y0; j < y1; j++) {
                        uint32_t *dst = buffer + (py0 + j) * w + px;
                        const uint16_t *mrow = tmask + j * cw;
                        for (int i = 0; i < end; i++) {
                            uint32_t t = mrow[i];
                            uint32_t inv = 256u - t;
                            dst[i] = (((w_rb * inv + f_rb * t) >> 8) & 0xff00ffu) |
                                     (((w_g * inv + f_g * t) >> 8) & 0xff00u);
                        }
                    }
                    for (int j = y1; j < clear_bot; j++)
                        std::fill_n(buffer + (py0 + j) * w + px, end, water_rgb);
                }
            }
            if (!full && damage && span_x0 >= 0) {
                int px0 = span_x0 * cw;
                int px1 = std::min(w, (span_x1 + 1) * cw);
                damage->push_back({px0, py0, px1 - px0, max_j});
            }
        }
        // Merge vertically adjacent damage rects with identical x/w.
        if (!full && damage && damage->size() > 1) {
            std::vector<DamageRect> merged;
            merged.reserve(damage->size());
            for (const auto &r : *damage) {
                bool combined = false;
                for (auto it = merged.rbegin(); it != merged.rend(); ++it) {
                    if (it->y + it->h < r.y)
                        break;
                    if (it->y + it->h == r.y && it->x == r.x && it->w == r.w) {
                        it->h += r.h;
                        combined = true;
                        break;
                    }
                }
                if (!combined)
                    merged.push_back(r);
            }
            damage->swap(merged);
        }
        prev_grid.swap(grid);
        prev_water = water_rgb;
    }

    void draw(double t, const uint32_t *colors, uint32_t *buffer) {
        drawDamage(t, colors, buffer, nullptr, false);
    }

    // Render static lilies onto a transparent ARGB32 (premultiplied) buffer for Hyprlock.
    void drawLiliesARGB(const uint32_t *colors, uint32_t *buffer) {
        setPalette(colors);
        prepareGlyphs();
        resolveLilies();
        std::memset(buffer, 0, size_t(w) * size_t(h) * sizeof(uint32_t));
        uint32_t water_rgb = pal[Water];
        for (const auto &lc : lily_cells) {
            int y = lc.idx / cols;
            int x = lc.idx % cols;
            int py0 = y * ch;
            int px = x * cw;
            int max_j = std::min(ch, h - py0);
            int end = std::min(cw, w - px);
            const auto &g = glyphs[int(lc.cell.ch)];
            const uint16_t *tmask = g.tmask.data();
            uint32_t fg = lc.cell.rgb;
            for (int j = 0; j < max_j; j++) {
                uint32_t *dst = buffer + (py0 + j) * w + px;
                const uint16_t *mrow = tmask + j * cw;
                for (int i = 0; i < end; i++)
                    dst[i] = 0xff000000u | mix256(water_rgb, fg, mrow[i]);
            }
        }
    }
#endif
};
} // namespace
#if !defined(KOI_TEXT_ONLY) && !defined(KOI_EMBEDDED)
extern "C" {
Pond *pond_new(int w, int h) {
    return new Pond(w, h);
}
void pond_weather(Pond *pond, const char *name, double density) {
    Weather weather;
    if (weather.setMode(name) && density >= .25 && density <= 2)
        weather.density = density;
    pond->weather = weather;
}
void pond_render(Pond *pond, double t, const uint32_t *colors, uint32_t *pixels) {
    pond->draw(t, colors, pixels);
}
void pond_free(Pond *pond) {
    delete pond;
}
}
#endif
