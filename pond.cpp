// An orthographic pond. Draw on a fixed text grid, with curves in physical pixels.
#include <algorithm>
#include <array>
#include <cairo.h>
#include <cmath>
#include <cstdint>
#include <vector>

namespace {
constexpr double pi = 3.141592653589793;
using std::abs;
using std::cos;
using std::sin;
struct Vec {
    double x, y;
    Vec operator+(Vec b) const { return {x + b.x, y + b.y}; }
    Vec operator-(Vec b) const { return {x - b.x, y - b.y}; }
    Vec operator*(double k) const { return {x * k, y * k}; }
    Vec normal() const { return {-y, x}; }
    double length() const { return std::hypot(x, y); }
    double dot(Vec b) const { return x * b.x + y * b.y; }
};
double clamp(double x) {
    return std::clamp(x, 0., 1.);
}
double fract(double x) {
    return x - std::floor(x);
}
double hash(int x, int y) {
    uint32_t v = uint32_t(x) * 0x8da6b343u + uint32_t(y) * 0xd8163841u;
    v = (v ^ (v >> 16)) * 0x7feb352du;
    return (v ^ (v >> 15)) / 4294967296.;
}
uint32_t mix(uint32_t a, uint32_t b, double k) {
    int t = int(clamp(k) * 256);
    constexpr uint32_t mask = 0xff00ff;
    return (((((a & mask) * (256 - t) + (b & mask) * t) >> 8) & mask) |
            ((((a & 0xff00) * (256 - t) + (b & 0xff00) * t) >> 8) & 0xff00));
}
char stroke(Vec d) {
    if (abs(d.x) > 2.2 * abs(d.y))
        return '-';
    if (abs(d.y) > 2.2 * abs(d.x))
        return '|';
    return d.x * d.y > 0 ? '\\' : '/';
}

// Tabulate distance along a smooth closed path so that short bends don't stall the fish.
struct Route {
    std::vector<Vec> samples;
    Route(std::vector<Vec> p, double w, double h) {
        for (auto &v : p)
            v = {w * v.x, h * v.y};
        int n = p.size();
        Vec prev = p[0];
        samples.push_back(prev);
        double next = 1;
        for (int i = 0; i < n; i++) {
            auto a = p[(i + n - 1) % n], b = p[i], c = p[(i + 1) % n], d = p[(i + 2) % n];
            for (int j = 1; j <= 96; j++) {
                double t = j / 96.;
                Vec pos =
                    b + ((c - a) + ((a * 2 - b * 5 + c * 4 - d) + (b * 3 - c * 3 + d - a) * t) * t) *
                            (.5 * t);
                double dist = (pos - prev).length();
                for (; next <= dist; next++)
                    samples.push_back(prev + (pos - prev) * (next / dist));
                next -= dist;
                prev = pos;
            }
        }
    }
    Vec at(double s) const {
        int n = samples.size();
        double a = fract(s / n) * n;
        int i = int(a) % n;
        return samples[i] + (samples[(i + 1) % n] - samples[i]) * fract(a);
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
};
struct Pond {
    int w, h, cw, ch, cols, rows;
    double unit;
    const uint32_t *pal = nullptr;
    std::vector<Cell> grid, previous;
    std::array<std::vector<uint8_t>, 128> masks;
    std::vector<Route> paths;
    uint32_t old_water = ~0u;
    Pond(int width, int height) : w(width), h(height) {
        unit = std::min(std::min(w, h) / 1080., std::max(w, h) / 1740.);
        cw = std::max(3, int(std::round(7 * unit)));
        ch = std::max(5, int(std::round(cw * 1.75)));
        cols = (w + cw - 1) / cw;
        rows = (h + ch - 1) / ch;
        grid.resize(cols * rows);
        prepareRoutes();
    }
    void prepareGlyphs() {
        previous = grid;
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
            for (int y = 0; y < ch; y++) {
                auto *line = cairo_image_surface_get_data(s) + y * cairo_image_surface_get_stride(s);
                masks[int(c)].insert(masks[int(c)].end(), line, line + cw);
            }
        }
        cairo_destroy(cr);
        cairo_surface_destroy(s);
    }
    void prepareRoutes() {
        auto route = [&](std::vector<Vec> points) {
            if (h > w)
                for (auto &p : points)
                    std::swap(p.x, p.y);
            paths.emplace_back(points, w, h);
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
    template <class F> void area(Vec c, double rx, double ry, F fn) {
        int x0 = std::max(0, int((c.x - rx) / cw)), x1 = std::min(cols - 1, int((c.x + rx) / cw));
        int y0 = std::max(0, int((c.y - ry) / ch)), y1 = std::min(rows - 1, int((c.y + ry) / ch));
        for (int y = y0; y <= y1; y++)
            for (int x = x0; x <= x1; x++)
                fn(grid[y * cols + x], Vec{(x + .5) * cw - c.x, (y + .5) * ch - c.y});
    }
    Cell ink(char c, Ink role, double light) { return {mix(pal[Water], pal[role], light), c}; }
    void water(double t) {
        for (int i = 0; i < 31; i++) {
            double phase = t * .52 + 13 * i;
            Vec centre{w * fract(hash(i, 45) + t * .003 * (.45 + hash(i, 9))), h * hash(i, 2)};
            double span = (58 + hash(i, 5) * 115) * unit;
            area(centre, span + 6 * cw, 3 * ch, [&](Cell &cell, Vec p) {
                double v = p.y / ch, u = p.x / span + .21 * v + .18 * sin(phase + v * .81);
                double f = 1 - u * u - .157 * v * v + .12 * sin(phase + u * 5);
                if (f > 0)
                    cell = ink(f > .48 ? '~' : '-', Wave, f * (.56 + .27 * sin(phase + v * .4)));
            });
        }
        for (int i = 0; i < 4; i++) {
            double a = t / 9 + i * .25, k = fract(a);
            if (k > .45)
                continue;
            int seed = i + int(a) * 4;
            Vec centre{(.08 + .84 * hash(seed, 23)) * w, (.08 + .84 * hash(seed, 27)) * h};
            double r = (11 + 240 * k) * unit;
            area(centre, r + cw, r * .57 + ch, [&](Cell &cell, Vec p) {
                double d = std::hypot(p.x, p.y * 1.8);
                double weight = std::max(1 - abs(d - r) / cw, .5 - abs(d - r + 18 * unit) / cw);
                if (weight > 0)
                    cell = ink(stroke({-p.y * 3.24, p.x}), Glint, weight * (1 - k / .45) * .8);
            });
        }
    }
    void lily(double x, double y, double radius, double angle, bool flower) {
        if (w < h)
            std::swap(x, y);
        Vec o = {w * x, h * y};
        double r = radius * unit;
        area(o, r * 1.05, r * 1.05, [&](Cell &cell, Vec p) {
            p = p * (1 / r);
            p.y *= 1.065;
            double a = std::atan2(p.y, p.x) - angle;
            double d = p.length() + .014 * sin(5 * a) + .009 * cos(9 * a);
            double slit = std::remainder(a, 2 * pi);
            if (d > 1 || (abs(slit) < .178 && d > .1))
                return;
            double ridge = abs(std::remainder(a, pi / 6)) * d * r;
            double sun = clamp(.53 - p.x * .35 - p.y * .49 + .055 * sin(a * 12));
            if (d > 1 - 8 * unit / r || abs(slit) * d < .18 * d + .038)
                cell = ink('o', Rim, .57 + .43 * sun);
            else if (ridge < 3.5 * unit && d < .93)
                cell = ink(stroke(p), Vein, .75 + sun * .23);
            else {
                double shade = clamp(sun * .77 + .15 * d + .11 * sin(a * 6 + d * 5));
                char c = ":;;++**ooOO%"[int(shade * 11)];
                cell = {mix(pal[PadDark], pal[Pad], shade), c};
            }
        });
        if (!flower)
            return;
        Vec centre = o + Vec{r * .265, r * .29};
        double size = std::max(29 * unit, .235 * r);
        area(centre, size * 1.16, size * 1.16, [&](Cell &cell, Vec p) {
            p = p * (1 / size);
            double d = p.length(), a = std::atan2(p.y, p.x);
            double edge = .78 + .19 * cos(6 * a + .5);
            if (d < .24)
                cell = ink('@', Pollen, 1);
            else if (d < .57 + .125 * cos(6 * a + pi))
                cell = ink('O', Pearl, .97 - .2 * p.y);
            else if (d < edge + .11)
                cell = ink('o', Violet, 1.2 - .5 * d - .19 * p.y);
        });
    }
    // Sweep a fin out from the spine. The outer rays trail the inner ones.
    void fin(Vec root, Vec axis, double len, double width, double sweep, double bend, Ink color,
             double light, bool tail = false) {
        auto perp = axis.normal();
        area(root + axis * (len * .5), len, len, [&](Cell &cell, Vec p) {
            p = p + axis * (len * .5);
            double u = p.dot(axis) / len;
            if (u < 0 || u > 1.02)
                return;
            double centre = u * (sweep + bend * u);
            double envelope = tail ? .15 + 1.04 * sin(u * 1.39) : .18 + .83 * sin(std::pow(u, .84) * pi);
            double v = (p.dot(perp) / width - centre) / envelope;
            if (abs(v) > 1)
                return;
            double end = tail ? .57 + .43 * sin(abs(v) * 2.15) : .96 + .04 * cos(v * 5);
            if (u > end)
                return;
            double slope = sweep + 2 * bend * u + v * (tail ? 1.35 * cos(u * 1.39) : 2.5 * cos(u * pi));
            double ray = cos(v * (tail ? 18 : 11));
            char c = ray < -.19 ? ':' : stroke(axis * len + perp * (width * slope));
            if (tail && u < .13)
                c = '+';
            cell = ink(c, color, light * (.67 + .24 * ray + .15 * abs(v)) * (1 - .35 * u));
        });
    }
    void fish(int id, double t, double size) {
        double L = size * unit;
        auto &path = paths[id];
        double beat = t * (2.85 + id * .38) + id * 1.76;
        // Stagger the three routes with smooth changes of pace at crossings.
        static constexpr int offsets[3][16] = {
            {0, -210, -190, -120, -40, 110, 180, 10, -190, -280, -180, -40, 90, 200, 200, 110},
            {0, 210, 220, 160, 110, 140, 140, 150, 120, 130, 150, 150, 120, 70, 90, 110},
            {0, 30, -10, -120, -240, -350, -270, -190, -80, 30, 120, -20, -160, -210, -220, -160}};
        double phase = fract(t / 68.) * 16;
        auto pace = [&](int i) { return offsets[id][(int(phase) + i + 16) % 16]; };
        double f = fract(phase);
        double a = pace(-1), b = pace(0), c = pace(1), d = pace(2);
        double drift =
            b + .5 * f * ((c - a) + f * (2 * a - 5 * b + 4 * c - d + f * (3 * b - 3 * c + d - a)));
        double s = path.samples.size() * phase / 16 * (id ? 2 : 1) +
                   unit * (drift + 12 * sin(.7 * t) + 6 * sin(beat * .5));
        double depth = .91 + .085 * sin(t * .66 + id * 2.);
        constexpr int count = 38;
        Vec spine[count + 1];
        spine[0] = path.at(s);
        // A travelling curvature wave grows toward the caudal peduncle.
        for (int i = 1; i <= count; i++) {
            double u = (i - .5) / count;
            double a = s - L * .758 * u;
            Vec dir = path.at(a - 3) - path.at(a + 3);
            double sway = (.03 + .48 * u * u) * sin(beat - u * 5.7);
            dir = (dir * cos(sway) + dir.normal() * sin(sway)) * (L * .758 / count / dir.length());
            spine[i] = spine[i - 1] + dir;
        }
        auto axis = [&](int i) {
            Vec d = spine[i] - spine[i - 1];
            return d * (1 / d.length());
        };
        Ink fins = id == 1 ? Honey : Fin;
        for (double side : {-1., 1.}) {
            for (int k : {12, 25}) {
                double f = k == 12 ? 1 : .66;
                Vec dir = axis(k), n = dir.normal() * side;
                Vec root = spine[k] + n * (L * .064 * f);
                double a = .79 + .19 * sin(beat + side * .6 + k * .4);
                fin(root, dir * cos(a) + n * sin(a), L * .154 * f, L * .048 * f, -.24 * side, -.69 * side,
                    fins, .71 * depth);
            }
        }
        Vec last = axis(count);
        fin(spine[count] - last * (L * .012), last, L * .265, L * .098, .48 * sin(beat - 5.6),
            1.02 * sin(beat - 7.4), fins, .93 * depth, true);

        // A cell belongs to its closest spine segment. Interpolate in fish space,
        // so the pattern swims with the body instead of crawling across the grid.
        struct Sample {
            double u, v, dist;
        };
        double radius = .118 * L;
        int x0 = cols, y0 = rows, x1 = 0, y1 = 0;
        for (auto v : spine) {
            x0 = std::min(x0, int((v.x - radius) / cw));
            x1 = std::max(x1, int((v.x + radius) / cw));
            y0 = std::min(y0, int((v.y - radius) / ch));
            y1 = std::max(y1, int((v.y + radius) / ch));
        }
        x0 = std::max(0, x0);
        y0 = std::max(0, y0);
        x1 = std::min(cols - 1, x1);
        y1 = std::min(rows - 1, y1);
        if (x1 < x0 || y1 < y0)
            return;
        int stride = x1 - x0 + 1;
        std::vector<Sample> samples(stride * (y1 - y0 + 1), {0, 0, 1e20});
        for (int i = 1; i <= count; i++) {
            Vec dir = axis(i), n = dir.normal();
            Vec mid = (spine[i] + spine[i - 1]) * .5;
            double half = L * .379 / count;
            int left = std::max(x0, int((mid.x - radius) / cw)),
                right = std::min(x1, int((mid.x + radius) / cw));
            int top = std::max(y0, int((mid.y - radius) / ch)),
                bot = std::min(y1, int((mid.y + radius) / ch));
            for (int y = top; y <= bot; y++)
                for (int x = left; x <= right; x++) {
                    Vec p = {(x + .5) * cw - mid.x, (y + .5) * ch - mid.y};
                    double along = p.dot(dir), across = p.dot(n);
                    double beyond = std::max(0., abs(along) - half);
                    double d = beyond * beyond + across * across;
                    auto &b = samples[(y - y0) * stride + x - x0];
                    if (d < b.dist)
                        b = {((i - .5) + std::clamp(along / half, -1., 1.) * .5) / count, across / L, d};
                }
        }
        for (int y = y0; y <= y1; y++)
            for (int x = x0; x <= x1; x++) {
                auto [u, v, d2] = samples[(y - y0) * stride + x - x0];
                if (u <= 0 || u >= 1)
                    continue;
                double half = .104 * std::sqrt(1 - std::pow(1 - std::min(u / .315, 1.), 2)) *
                              (.17 + .83 * (.5 + .5 * cos(pi * clamp((u - .29) / .71))));
                double d = std::sqrt(d2) / (L * half);
                if (d > 1.035)
                    continue;
                double fleck = hash(int(57 * u), int(74 * (v + .2)));
                double light =
                    clamp(.94 - .43 * d * d + .07 * fleck - .11 * v / .1 - .24 * std::pow(u, 5));
                double pattern = sin(u * 17 + v * 15) + .58 * cos(u * 28 - v * 38) +
                                 .38 * sin(u * 36 + v * 59) + .17 * sin(u * 87 + v * 65);
                Ink role = Ivory;
                if (id == 0) {
                    if (pattern > .18 || std::hypot((u - .114) * 1.25, v + .01) < .05)
                        role = Scarlet;
                } else if (id == 1) {
                    role = pattern < -.36 ? Honey : Gold;
                } else {
                    role = pattern < -.92 ? Ivory : (pattern > .04 ? Scarlet : Copper);
                }
                double density = clamp(.89 - .48 * d * d - .29 * u + .39 * (fleck - .46));
                char mark = ":;+*ooOO%%#@#@"[int(13 * density)];
                if (d > .93)
                    mark = d > .99 ? '+' : 'o';
                if (u > .22 && u < .68 && abs(v) < .012 && fleck > .32) {
                    mark = stroke(axis(std::max(1, int(u * count))));
                    light *= .87;
                }
                auto &cell = grid[y * cols + x];
                cell = ink(mark, role, depth * light);
                if (d > .96 && role == Ivory)
                    cell = ink(mark, Silk, depth * .76);
            }
        for (int side : {-1, 1}) {
            Vec eye = spine[4] + axis(4).normal() * (L * .059 * side);
            int x = int(eye.x / cw), y = int(eye.y / ch);
            if (x >= 0 && y >= 0 && x < cols && y < rows)
                grid[y * cols + x] = ink('@', Eye, 1);
        }
    }
    void compose(double t, const uint32_t *colors) {
        pal = colors;
        std::fill(grid.begin(), grid.end(), Cell{});
        water(t);
        fish(2, t, 385);
        fish(1, t, 425);
        fish(0, t, 518);
        lily(.457, .146, 122, -1.48, true);
        lily(.149, .48, 99, -1.32, true);
        lily(.762, .826, 136, -1.19, false);
    }
    void draw(double t, const uint32_t *colors, uint32_t *buffer) {
        compose(t, colors);
        if (previous.empty())
            prepareGlyphs();
        // Repaint only changed glyphs, including the space left behind a tail.
        for (int y = 0; y < rows; y++)
            for (int x = 0; x < cols; x++) {
                int k = y * cols + x;
                Cell cell = grid[k];
                if (old_water == pal[Water] && cell == previous[k])
                    continue;
                const uint8_t *mask = masks[int(cell.ch)].data();
                int end = std::min(cw, w - x * cw);
                for (int j = 0; j < ch && y * ch + j < h; j++) {
                    auto *dst = buffer + (y * ch + j) * w + x * cw;
                    if (!cell.ch)
                        std::fill_n(dst, end, pal[Water]);
                    else
                        for (int i = 0; i < end; i++) {
                            int a = mask[j * cw + i];
                            dst[i] = mix(pal[Water], cell.rgb, a / 255.);
                        }
                }
            }
        previous.swap(grid);
        old_water = pal[Water];
    }
};
} // namespace
#ifndef KOI_TEXT_ONLY
extern "C" {
Pond *pond_new(int w, int h) {
    return new Pond(w, h);
}
void pond_render(Pond *pond, double t, const uint32_t *colors, uint32_t *pixels) {
    pond->draw(t, colors, pixels);
}
void pond_free(Pond *pond) {
    delete pond;
}
}
#endif
