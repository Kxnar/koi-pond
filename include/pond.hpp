#pragma once
#include "damage.hpp"
#include "weather.hpp"
#if defined(__x86_64__)
#include <immintrin.h>
#endif
#ifndef KOI_TEXT_ONLY
#include "glyph_atlas.hpp"
#include <dlfcn.h>
#include <memory>
#endif

namespace koi {
inline bool &forcePortableDispatch() {
    static bool force = false;
    return force;
}
inline bool useAvx2() {
#if defined(__x86_64__)
    static const bool supported = [] {
        __builtin_cpu_init();
        return __builtin_cpu_supports("avx2") && __builtin_cpu_supports("bmi") &&
               __builtin_cpu_supports("bmi2");
    }();
    return supported && !forcePortableDispatch();
#else
    return false;
#endif
}
// Optional geometry shared by the desktop renderers and the Hyprlock label.
// Directions are sampled along the fish's actual trail, before its tail beat.
constexpr int segments = 38;
inline constexpr double sizes[] = {518, 425, 385};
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
    static constexpr int capacity = 256;
    Ring rings[capacity];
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
    // Damage is relative to the last frame sent to the compositor. That can be
    // newer than the contents of the buffer being drawn.
    std::vector<Cell> shown;
    uint32_t shown_water = ~0u;
    DamageCover cover;
    const uint8_t *glyph_data = nullptr;
    std::vector<uint8_t> glyph_buf;
    std::array<int8_t, 128> glyph_ymin{};
    std::array<int8_t, 128> glyph_ymax{};
    std::array<uint64_t, 128> glyph_row_mask{};
    int glyph_t_stride = 0;
    std::vector<uint16_t> glyph_t;
    std::vector<uint8_t> glyph_xmin;
    std::vector<uint8_t> glyph_xend;
    std::vector<int> diff_cols;
    std::vector<Route> paths;
    uint32_t old_water = ~0u;

    struct WaveConst {
        double x0, vx, y, span, inv_span, phase0;
    };
    std::array<WaveConst, 31> waves{};

    struct LilySpec {
        uint32_t idx;
        uint8_t t255;
        uint8_t role_a;
        uint8_t role_b;
        char ch;
    };
    static_assert(sizeof(LilySpec) == 8, "LilySpec must pack into 8 bytes");
    struct LilyCell {
        int idx;
        Cell cell;
    };
    static_assert(sizeof(LilyCell) == 8, "LilyCell must pack into 8 bytes");
    std::vector<LilySpec> lily_specs;
    std::vector<LilyCell> lily_cells;
    std::array<uint32_t, Eye + 1> lily_pal{};
    bool lily_pal_valid = false;
    bool snowy_lilies = false;
    std::array<uint32_t, Eye + 1> winter_pal{};

    std::vector<float> sample_u;
    std::vector<float> sample_v;
    std::vector<float> sample_d2;

    static constexpr int spine_count = segments;
    struct SharedLUT {
        std::array<double, spine_count + 1> seg_max_half{};
        std::array<float, 257> fin_env{};
        std::array<float, 513> body_half{};
        SharedLUT() {
            auto bh = [](double u) {
                double q = 1.0 - std::min(u / .315, 1.0);
                return .104 * std::sqrt(1.0 - q * q) *
                       (.17 + .83 * (.5 + .5 * cos(pi * clamp((u - .29) / .71))));
            };
            for (int i = 0; i <= 512; i++)
                body_half[i] = float(bh(i / 512.0));
            for (int i = 0; i <= 256; i++) {
                double u = i / 256.0 * 1.02;
                fin_env[i] = float(.18 + .83 * sin(std::pow(u, .84) * pi));
            }
            for (int i = 1; i <= spine_count; i++) {
                double u0 = std::max(0.0, (i - 1.5) / spine_count);
                double u1 = std::min(1.0, (i + 0.5) / spine_count);
                double um = (i - 0.5) / spine_count;
                seg_max_half[i] = std::max({bh(u0), bh(um), bh(u1)});
            }
        }
    };
    static inline const SharedLUT kSharedLut{};
    static const SharedLUT &lut() {
        return kSharedLut;
    }

    struct CellSize { int width, height; };
    Pond(int width, int height, bool with_lilies = true, bool build_routes = true,
         CellSize fixed = {0, 0}) : w(width), h(height) {
        unit = std::min(std::min(w, h) / 1080., std::max(w, h) / 1740.);
        cw = fixed.width ? fixed.width : std::max(3, int(std::round(7 * unit)));
        ch = fixed.height ? fixed.height : std::max(5, int(std::round(cw * 1.75)));
        cols = (w + cw - 1) / cw;
        rows = (h + ch - 1) / ch;
        for (int i = 0; i < 31; i++) {
            double span = (58 + hash(i, 5) * 115) * unit;
            waves[i] = {hash(i, 45), .003 * (.45 + hash(i, 9)), h * hash(i, 2), span, 1.0 / span,
                        13.0 * i};
        }
        if (build_routes)
            prepareRoutes();
        if (with_lilies)
            prepareLilies();
    }

#ifndef KOI_TEXT_ONLY
    inline const uint8_t *glyphRow(char c, int y) const {
        return glyph_data + (size_t(int(c) - 33) * size_t(ch) + size_t(y)) * size_t(cw);
    }

    // Cairo's toy face can reuse the first size's Fontconfig hinting rules.
    // Match each font size separately and reuse its face across resizes.
    bool selectSizedFont(void *lib, void *cr) const {
        auto init = reinterpret_cast<int (*)()>(dlsym(lib, "FcInit"));
        auto parse = reinterpret_cast<void *(*)(const unsigned char *)>(dlsym(lib, "FcNameParse"));
        auto drop = reinterpret_cast<void (*)(void *)>(dlsym(lib, "FcPatternDestroy"));
        auto create = reinterpret_cast<void *(*)(void *)>(dlsym(lib, "cairo_ft_font_face_create_for_pattern"));
        auto set = reinterpret_cast<void (*)(void *, void *)>(dlsym(lib, "cairo_set_font_face"));
        auto destroy = reinterpret_cast<void (*)(void *)>(dlsym(lib, "cairo_font_face_destroy"));
        if (!init || !parse || !drop || !create || !set || !destroy)
            return false;
        // Font size depends only on cell width. Bound the cache even for
        // unusually large virtual outputs.
        static thread_local std::array<std::shared_ptr<void>, 64> faces;
        std::shared_ptr<void> temporary;
        auto &face = size_t(cw) < faces.size() ? faces[cw] : temporary;
        if (!face) {
            if (!init())
                return false;
            auto pattern = parse(reinterpret_cast<const unsigned char *>("DejaVu Sans Mono:weight=bold"));
            if (!pattern)
                return false;
            face.reset(create(pattern), destroy);
            drop(pattern);
        }
        set(cr, face.get());
        return true;
    }

    void prepareGlyphs(bool keepLibrary = false) {
        if (glyph_data)
            return;
        if (cw == kAtlasW && ch == kAtlasH) {
            glyph_data = kGlyphAtlas7x12;
        } else {
            glyph_buf.assign(94u * size_t(cw) * size_t(ch), 0);
            bool rendered = false;
            // Unloading Cairo strands its font caches on every resize. Keep
            // one handle for the process, loaded only for non-atlas sizes.
            auto load = [] { return dlopen("libcairo.so.2", RTLD_LAZY | RTLD_LOCAL); };
            void *lib;
            if (keepLibrary) {
                static void *const shared = load();
                lib = shared;
            } else {
                lib = load();
            }
            if (lib) {
                struct Extents {
                    double x_bearing, y_bearing, width, height, x_advance, y_advance;
                };
                auto surf_create = reinterpret_cast<void *(*)(int, int, int)>(
                    dlsym(lib, "cairo_image_surface_create"));
                auto cr_create = reinterpret_cast<void *(*)(void *)>(dlsym(lib, "cairo_create"));
                auto select_font = reinterpret_cast<void (*)(void *, const char *, int, int)>(
                    dlsym(lib, "cairo_select_font_face"));
                auto font_size = reinterpret_cast<void (*)(void *, double)>(
                    dlsym(lib, "cairo_set_font_size"));
                auto opts_create = reinterpret_cast<void *(*)()>(dlsym(lib, "cairo_font_options_create"));
                auto set_aa = reinterpret_cast<void (*)(void *, int)>(
                    dlsym(lib, "cairo_font_options_set_antialias"));
                auto set_hint = reinterpret_cast<void (*)(void *, int)>(
                    dlsym(lib, "cairo_font_options_set_hint_style"));
                auto cr_set_opts = reinterpret_cast<void (*)(void *, const void *)>(
                    dlsym(lib, "cairo_set_font_options"));
                auto opts_destroy = reinterpret_cast<void (*)(void *)>(
                    dlsym(lib, "cairo_font_options_destroy"));
                auto set_op = reinterpret_cast<void (*)(void *, int)>(dlsym(lib, "cairo_set_operator"));
                auto paint = reinterpret_cast<void (*)(void *)>(dlsym(lib, "cairo_paint"));
                auto extents = reinterpret_cast<void (*)(void *, const char *, Extents *)>(
                    dlsym(lib, "cairo_text_extents"));
                auto move_to = reinterpret_cast<void (*)(void *, double, double)>(dlsym(lib, "cairo_move_to"));
                auto show_text = reinterpret_cast<void (*)(void *, const char *)>(
                    dlsym(lib, "cairo_show_text"));
                auto flush = reinterpret_cast<void (*)(void *)>(dlsym(lib, "cairo_surface_flush"));
                auto get_data = reinterpret_cast<unsigned char *(*)(void *)>(
                    dlsym(lib, "cairo_image_surface_get_data"));
                auto get_stride = reinterpret_cast<int (*)(void *)>(
                    dlsym(lib, "cairo_image_surface_get_stride"));
                auto cr_destroy = reinterpret_cast<void (*)(void *)>(dlsym(lib, "cairo_destroy"));
                auto surf_destroy = reinterpret_cast<void (*)(void *)>(dlsym(lib, "cairo_surface_destroy"));
                if (surf_create && cr_create && select_font && font_size && opts_create && set_aa &&
                    set_hint && cr_set_opts && opts_destroy && set_op && paint && extents && move_to &&
                    show_text && flush && get_data && get_stride && cr_destroy && surf_destroy) {
                    void *s = surf_create(2 /* CAIRO_FORMAT_A8 */, cw, ch);
                    void *cr = cr_create(s);
                    if (!keepLibrary || !selectSizedFont(lib, cr))
                        select_font(cr, "DejaVu Sans Mono", 0 /* NORMAL */, 1 /* BOLD */);
                    font_size(cr, cw * 1.61);
                    void *opts = opts_create();
                    set_aa(opts, 2 /* GRAY */);
                    set_hint(opts, 2 /* SLIGHT */);
                    cr_set_opts(cr, opts);
                    opts_destroy(opts);
                    int stride = get_stride(s);
                    unsigned char *data = get_data(s);
                    for (int c = 33; c < 127; c++) {
                        set_op(cr, 0 /* CLEAR */);
                        paint(cr);
                        set_op(cr, 2 /* OVER */);
                        char buf[] = {char(c), 0};
                        Extents e{};
                        extents(cr, buf, &e);
                        move_to(cr, (cw - e.x_advance) * .5, std::round(ch * .78));
                        show_text(cr, buf);
                        flush(s);
                        uint8_t *dst = glyph_buf.data() + size_t(c - 33) * size_t(cw * ch);
                        for (int y = 0; y < ch; y++)
                            std::memcpy(dst + size_t(y) * size_t(cw), data + y * stride, size_t(cw));
                    }
                    cr_destroy(cr);
                    surf_destroy(s);
                    rendered = true;
                }
                if (!keepLibrary)
                    dlclose(lib);
            }
            if (!rendered) {
                // Bilinear resample from baked 7x12 atlas if Cairo isn't installed.
                for (int c = 33; c < 127; c++) {
                    const uint8_t *src = kGlyphAtlas7x12 + size_t(c - 33) * size_t(kAtlasW * kAtlasH);
                    uint8_t *dst = glyph_buf.data() + size_t(c - 33) * size_t(cw * ch);
                    for (int y = 0; y < ch; y++) {
                        double sy = (y + .5) * kAtlasH / ch - .5;
                        int y0 = std::clamp(int(std::floor(sy)), 0, kAtlasH - 1);
                        int y1 = std::min(kAtlasH - 1, y0 + 1);
                        double fy = std::clamp(sy - y0, 0., 1.);
                        for (int x = 0; x < cw; x++) {
                            double sx = (x + .5) * kAtlasW / cw - .5;
                            int x0 = std::clamp(int(std::floor(sx)), 0, kAtlasW - 1);
                            int x1 = std::min(kAtlasW - 1, x0 + 1);
                            double fx = std::clamp(sx - x0, 0., 1.);
                            double top = src[y0 * kAtlasW + x0] * (1 - fx) + src[y0 * kAtlasW + x1] * fx;
                            double bot = src[y1 * kAtlasW + x0] * (1 - fx) + src[y1 * kAtlasW + x1] * fx;
                            dst[y * cw + x] = uint8_t(std::lround(top * (1 - fy) + bot * fy));
                        }
                    }
                }
            }
            glyph_data = glyph_buf.data();
        }
        glyph_ymin.fill(int8_t(std::min(127, ch)));
        glyph_ymax.fill(-1);
        glyph_row_mask.fill(0);
        glyph_t_stride = std::max(8, cw);
        glyph_t.assign(94u * size_t(ch) * size_t(glyph_t_stride), 0);
        glyph_xmin.assign(94u * size_t(ch), uint8_t(std::min(255, cw)));
        glyph_xend.assign(94u * size_t(ch), 0);
        for (int c = 33; c < 127; c++) {
            int ymin = ch, ymax = -1;
            uint64_t rmask = 0;
            size_t gi = size_t(c - 33);
            for (int y = 0; y < ch; y++) {
                const uint8_t *row = glyphRow(char(c), y);
                uint16_t *trow = &glyph_t[(gi * size_t(ch) + size_t(y)) * size_t(glyph_t_stride)];
                int xmin = cw, xend = 0;
                for (int x = 0; x < cw; x++) {
                    uint32_t a = row[x];
                    trow[x] = uint16_t(a + (a >> 7));
                    if (a) {
                        if (x < xmin)
                            xmin = x;
                        xend = x + 1;
                    }
                }
                glyph_xmin[gi * size_t(ch) + size_t(y)] = uint8_t(std::min(255, xmin));
                glyph_xend[gi * size_t(ch) + size_t(y)] = uint8_t(std::min(255, xend));
                if (xend > 0) {
                    if (y < ymin)
                        ymin = y;
                    ymax = y;
                    if (y < 64)
                        rmask |= (uint64_t(1) << y);
                }
            }
            glyph_ymin[c] = int8_t(std::min(127, ymin));
            glyph_ymax[c] = int8_t(std::min(127, ymax));
            glyph_row_mask[c] = rmask;
        }
    }
#endif

    void releaseScratch() {
        grid.clear();
        grid.shrink_to_fit();
        previous.clear();
        previous.shrink_to_fit();
        shown.clear();
        shown.shrink_to_fit();
        sample_u.clear();
        sample_u.shrink_to_fit();
        sample_v.clear();
        sample_v.shrink_to_fit();
        sample_d2.clear();
        sample_d2.shrink_to_fit();
        lily_cells.clear();
        lily_cells.shrink_to_fit();
        diff_cols.clear();
        diff_cols.shrink_to_fit();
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
                    tmp_grid[idx] = {uint32_t(idx), uint8_t(int(clamp(.57 + .43 * sun) * 255)), Water, Rim, 'o'};
                else if (ridge < 3.5 * unit && d < .93)
                    tmp_grid[idx] = {uint32_t(idx), uint8_t(int(clamp(.75 + sun * .23) * 255)), Water, Vein,
                                     stroke(p)};
                else {
                    double shade = clamp(sun * .77 + .15 * d + .11 * sin(a * 6 + d * 5));
                    char c = ":;;++**ooOO%"[int(shade * 11)];
                    tmp_grid[idx] = {uint32_t(idx), uint8_t(int(clamp(shade) * 255)), PadDark, Pad, c};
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
                    tmp_grid[idx] = {uint32_t(idx), 255, Water, Pollen, '@'};
                else if (d < .57 + .125 * cos(6 * a + pi))
                    tmp_grid[idx] = {uint32_t(idx), uint8_t(int(clamp(.97 - .2 * p.y) * 255)), Water, Pearl, 'O'};
                else if (d < edge + .11)
                    tmp_grid[idx] = {uint32_t(idx), uint8_t(int(clamp(1.2 - .5 * d - .19 * p.y) * 255)), Water,
                                     Violet, 'o'};
            }
        }
    }

    void prepareLilies() {
        std::vector<LilySpec> tmp(cols * rows, {0, 0, 0, 0, 0});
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
            uint32_t t256 = uint32_t(s.t255) + (uint32_t(s.t255) >> 7);
            lily_cells[i] = {int(s.idx), {mix256(pal[s.role_a], pal[s.role_b], t256), s.ch}};
            if (snow)
                lily_cells[i].cell = Weather::snowCap(lily_cells[i].cell, Ink(s.role_b), s.t255 / 255.,
                                                      int(s.idx) % cols, int(s.idx) / cols, pal);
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

    // Every wave uses the same two colors. Cache the exact mix256 results.
    // With 0 < f <= 1.12 and amp <= .83 the weight always fits the table.
    std::array<uint32_t, 257> wave_colors{};
    uint32_t wave_bg = 0, wave_fg = 0;

#if defined(__x86_64__)
    // Convert four double comparison results to one mask for four packed cells.
    __attribute__((target("avx2"))) static __m128i cellMask(__m256d test) {
        const __m256i lanes = _mm256_setr_epi32(0, 2, 4, 6, 0, 0, 0, 0);
        return _mm256_castsi256_si128(_mm256_permutevar8x32_epi32(_mm256_castpd_si256(test), lanes));
    }

    // Return the first column still to draw, with its position for the scalar tail.
    __attribute__((target("avx2,bmi,bmi2"))) int waveRowAvx2(Cell *row, int x, int x1, double &position,
                                                             double du, double phase, double base_f,
                                                             double amp) const {
        double u = position;
        const __m256d base = _mm256_set1_pd(base_f);
        const __m256d angle = _mm256_set1_pd(phase);
        const __m256d scale = _mm256_set1_pd(amp * 256);
        for (; x + 3 <= x1; x += 4) {
            // Preserve scalar rounding of successive positions.
            double a = u, b = a + du, c = b + du, d = c + du;
            u = d + du;
            __m256d pos = _mm256_setr_pd(a, b, c, d);
            __m256d q = _mm256_sub_pd(base, _mm256_mul_pd(pos, pos));
            if (!_mm256_movemask_pd(_mm256_cmp_pd(q, _mm256_set1_pd(-.12), _CMP_GT_OQ))) {
                if (a > 0)
                    return x1 + 1;
                continue;
            }

            // Match sin_fast, including the float subtraction before interpolation.
            __m256d arg = _mm256_add_pd(angle, _mm256_mul_pd(pos, _mm256_set1_pd(5)));
            __m256d p = _mm256_mul_pd(arg, _mm256_set1_pd(inv_two_pi));
            __m256d idx = _mm256_mul_pd(_mm256_sub_pd(p, _mm256_floor_pd(p)), _mm256_set1_pd(TrigLUT::N));
            __m128i vi = _mm256_cvttpd_epi32(idx);
            __m256d frac = _mm256_sub_pd(idx, _mm256_cvtepi32_pd(vi));
            __m128 lo = _mm_i32gather_ps(kTrigLut.table, vi, 4);
            // A tiny negative phase can round to exactly one turn after wrapping.
            __m128i next = _mm_min_epi32(_mm_add_epi32(vi, _mm_set1_epi32(1)), _mm_set1_epi32(TrigLUT::N));
            __m128 hi = _mm_i32gather_ps(kTrigLut.table, next, 4);
            __m256d sin =
                _mm256_add_pd(_mm256_cvtps_pd(lo), _mm256_mul_pd(_mm256_cvtps_pd(_mm_sub_ps(hi, lo)), frac));
            __m256d f = _mm256_add_pd(q, _mm256_mul_pd(_mm256_set1_pd(.12), sin));

            __m128i mask = cellMask(_mm256_cmp_pd(f, _mm256_setzero_pd(), _CMP_GT_OQ));
            __m128i bright = cellMask(_mm256_cmp_pd(f, _mm256_set1_pd(.48), _CMP_GT_OQ));
            __m128i weight = _mm256_cvttpd_epi32(_mm256_mul_pd(f, scale));
            __m128i rgb = _mm_i32gather_epi32(reinterpret_cast<const int *>(wave_colors.data()),
                                              _mm_and_si128(weight, mask), 4);
            __m128i ch = _mm_blendv_epi8(_mm_set1_epi32(Cell{0, '-'}.bits()),
                                         _mm_set1_epi32(Cell{0, '~'}.bits()), bright);
            _mm_maskstore_epi32(reinterpret_cast<int *>(row + x), mask, _mm_or_si128(ch, rgb));
        }
        position = u;
        return x;
    }
#endif

    void water(double t) {
        if (wave_bg != pal[Water] || wave_fg != pal[Wave]) {
            wave_bg = pal[Water];
            wave_fg = pal[Wave];
            for (unsigned i = 0; i < wave_colors.size(); ++i)
                wave_colors[i] = mix256(wave_bg, wave_fg, i);
        }
#if defined(__x86_64__)
        const bool avx2 = useAvx2();
#endif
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
                double base_f = 1.0 - .157 * v * v;
                if (base_f <= -.12)
                    continue;
                double u = ((x0 + .5) * cw - cx) * wc.inv_span + .21 * v + .18 * fsin(phase + v * .81);
                double amp = .56 + .27 * fsin(phase + v * .4);
                Cell *row = &grid[y * cols];
                int x = x0;
#if defined(__x86_64__)
                if (avx2)
                    x = waveRowAvx2(row, x, x1, u, du, phase, base_f, amp);
#endif
                for (; x <= x1; x++, u += du) {
                    double q = base_f - u * u;
                    if (q <= -.12) {
                        if (u > 0)
                            break;
                        continue;
                    }
                    double f = q + .12 * fsin(phase + u * 5);
                    if (f > 0)
                        row[x] = {wave_colors[int(f * amp * 256)], f > .48 ? '~' : '-'};
                }
            }
        }
        weather.draw(t, cols, rows, pal, [&](int idx, Cell cell) { grid[idx] = cell; });
        for (int i = 0; i < waterRingCount(); i++) {
            Ring ring = waterRing(i, t);
            if (ring.radius > 0)
                drawRing(ring.centre, ring.radius, ring.light);
        }
    }

    uint32_t ringColor(const uint32_t *colors) const {
        return effects && effects->flash > 0 ? mix(colors[Glint], colors[Pearl], effects->flash)
                                             : colors[Glint];
    }

    int waterRingCount() const {
        // Keep the four ambient phases when there are only a few splashes.
        return effects && effects->musicEnabled ? effects->count
                                                : std::max(4, effects ? effects->count : 0);
    }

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

    // Intersect [rx0, rx1] with {x : lo <= val0 + x * slope <= hi} with a conservative margin.
    static inline void clipStrip(double slope, double val0, double lo, double hi, int &rx0, int &rx1) {
        double eps = 1e-6 * (abs(hi - lo) + 1.0);
        double a = lo - eps - val0;
        double b = hi + eps - val0;
        if (slope > 1e-12) {
            double lo_x = std::ceil(a / slope);
            double hi_x = std::floor(b / slope);
            if (lo_x > rx0)
                rx0 = lo_x > rx1 ? rx1 + 1 : int(lo_x);
            if (hi_x < rx1)
                rx1 = hi_x < rx0 ? rx0 - 1 : int(hi_x);
        } else if (slope < -1e-12) {
            double lo_x = std::ceil(b / slope);
            double hi_x = std::floor(a / slope);
            if (lo_x > rx0)
                rx0 = lo_x > rx1 ? rx1 + 1 : int(lo_x);
            if (hi_x < rx1)
                rx1 = hi_x < rx0 ? rx0 - 1 : int(hi_x);
        } else if (val0 < lo - eps || val0 > hi + eps) {
            rx0 = rx1 + 1;
        }
    }

    template <bool Tail>
    inline void finCore(Vec root, Vec axis, double len, double width, double sweep, double bend,
                        Ink color, double light) {
        auto perp = axis.normal();
        double inv_len = 1.0 / len;
        double inv_width = 1.0 / width;
        double max_lat = width * (abs(sweep) + abs(bend) + 1.25);
        double rx = abs(axis.x) * (len * .55) + abs(perp.x) * max_lat + cw;
        double ry = abs(axis.y) * (len * .55) + abs(perp.y) * max_lat + ch;
        Vec mid = root + axis * (len * .5);
        int x0 = std::max(0, int((mid.x - rx) / cw));
        int x1 = std::min(cols - 1, int((mid.x + rx) / cw));
        int y0 = std::max(0, int((mid.y - ry) / ch));
        int y1 = std::min(rows - 1, int((mid.y + ry) / ch));
        if (x0 > x1 || y0 > y1)
            return;
        // Tight lateral bounds of centre(u) +- envelope(u) for u in [0, 1.02].
        double c1 = 1.02 * (sweep + bend * 1.02);
        double c_min = std::min(0.0, c1), c_max = std::max(0.0, c1);
        if (bend != 0.0) {
            double uv = -sweep / (2.0 * bend);
            if (uv > 0.0 && uv < 1.02) {
                double cv = uv * (sweep + bend * uv);
                c_min = std::min(c_min, cv);
                c_max = std::max(c_max, cv);
            }
        }
        double max_env = Tail ? 1.20 : 1.02;
        double lat_min = width * (c_min - max_env);
        double lat_max = width * (c_max + max_env);
        double half_len_ax = axis.x * (len * .5);
        double half_len_ay = axis.y * (len * .5);
        double qx0 = .5 * cw - mid.x + half_len_ax;
        double slope_u = cw * axis.x;
        double slope_lat = cw * perp.x;
        const float *fin_env_lut = lut().fin_env.data();
        const uint32_t water_rgb = pal[Water];
        const uint32_t role_rgb = pal[color];

        for (int y = y0; y <= y1; y++) {
            double py = (y + .5) * ch - mid.y;
            double qy = py + half_len_ay;
            int rx0 = x0, rx1 = x1;
            clipStrip(slope_u, qx0 * axis.x + qy * axis.y, 0.0, 1.02 * len, rx0, rx1);
            if (rx0 > rx1)
                continue;
            clipStrip(slope_lat, qx0 * perp.x + qy * perp.y, lat_min, lat_max, rx0, rx1);
            if (rx0 > rx1)
                continue;
            Cell *row = &grid[y * cols];
            for (int x = rx0; x <= rx1; x++) {
                double px = (x + .5) * cw - mid.x;
                Vec q = {px + half_len_ax, qy};
                double u = q.dot(axis) * inv_len;
                if (u < 0 || u > 1.02)
                    continue;
                double centre = u * (sweep + bend * u);
                double envelope;
                if constexpr (Tail) {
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
                    continue;
                double end = Tail ? .57 + .43 * fsin(abs(v) * 2.15) : .96 + .04 * fcos(v * 5);
                if (u > end)
                    continue;
                double slope =
                    sweep + 2 * bend * u + v * (Tail ? 1.35 * fcos(u * 1.39) : 2.5 * fcos(u * pi));
                double ray = fcos(v * (Tail ? 18 : 11));
                char c = ray < -.19 ? ':' : stroke(axis * len + perp * (width * slope));
                if constexpr (Tail) {
                    if (u < .13)
                        c = '+';
                }
                row[x] = {mix(water_rgb, role_rgb, light * (.67 + .24 * ray + .15 * abs(v)) * (1 - .35 * u)), c};
            }
        }
    }

#if defined(__x86_64__)
    __attribute__((target("avx2,bmi,bmi2"), optimize("fp-contract=off")))
    void finAvx2(Vec root, Vec axis, double len, double width, double sweep, double bend, Ink color,
                 double light, bool tail) {
        if (tail)
            finCore<true>(root, axis, len, width, sweep, bend, color, light);
        else
            finCore<false>(root, axis, len, width, sweep, bend, color, light);
    }
#endif

    // Sweep a fin out from the spine. The outer rays trail the inner ones.
    void fin(Vec root, Vec axis, double len, double width, double sweep, double bend, Ink color,
             double light, bool tail = false) {
#if defined(__x86_64__)
        if (useAvx2()) {
            finAvx2(root, axis, len, width, sweep, bend, color, light, tail);
            return;
        }
#endif
        if (tail)
            finCore<true>(root, axis, len, width, sweep, bend, color, light);
        else
            finCore<false>(root, axis, len, width, sweep, bend, color, light);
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
                double len = rot.length();
                directions[i] = len > 0 ? rot * (1.0 / len) : Vec{1, 0};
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

#if defined(__x86_64__)
    __attribute__((target("avx2,bmi,bmi2"), optimize("fp-contract=off")))
    void fishBodyAvx2(int id, double L, double depth, const Vec *spine, const Vec *spine_dir,
                      int x0, int y0, int x1, int y1, int stride, int row_stride) {
        constexpr int count = spine_count;
        const double radius = .118 * L;
        const auto &seg_max_half = lut().seg_max_half;
        const auto &body_half_lut = lut().body_half;
        const float half = float(L * .379 / count);
        const float inv_half = 1.0f / half;
        const float inv_count = 1.0f / count;
        const float inv_L = float(1.0 / L);
        const float fcw = float(cw), fch = float(ch);

        const __m256 v_zero = _mm256_setzero_ps();
        const __m256 v_sign = _mm256_set1_ps(-0.0f);
        const __m256 v_half = _mm256_set1_ps(half);
        const __m256 v_inv_half = _mm256_set1_ps(inv_half);
        const __m256 v_inv_count = _mm256_set1_ps(inv_count);
        const __m256 v_inv_L = _mm256_set1_ps(inv_L);
        const __m256 v_neg1 = _mm256_set1_ps(-1.0f);
        const __m256 v_pos1 = _mm256_set1_ps(1.0f);
        const __m256 v_pt5 = _mm256_set1_ps(0.5f);
        const __m256 v_step = _mm256_setr_ps(0.f, fcw, 2.f * fcw, 3.f * fcw, 4.f * fcw, 5.f * fcw,
                                             6.f * fcw, 7.f * fcw);
        alignas(32) static constexpr int32_t kTailI32[8][8] = {
            {0, 0, 0, 0, 0, 0, 0, 0},
            {-1, 0, 0, 0, 0, 0, 0, 0},
            {-1, -1, 0, 0, 0, 0, 0, 0},
            {-1, -1, -1, 0, 0, 0, 0, 0},
            {-1, -1, -1, -1, 0, 0, 0, 0},
            {-1, -1, -1, -1, -1, 0, 0, 0},
            {-1, -1, -1, -1, -1, -1, 0, 0},
            {-1, -1, -1, -1, -1, -1, -1, 0},
        };

        float *su = sample_u.data();
        float *sv = sample_v.data();
        float *sd = sample_d2.data();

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

            // The vector distance test already rejects cells outside the segment.
            // Keep the same lanes for every row and avoid a square root per scanline.
            const __m256 v_dx = _mm256_set1_ps(dx);
            const __m256 v_nx = _mm256_set1_ps(nx);
            const __m256 v_seg_r2 = _mm256_set1_ps(seg_r2);
            const __m256 v_ubase = _mm256_set1_ps(u_base);

            for (int y = top; y <= bot; y++) {
                float py = (y + .5f) * fch - my;
                const __m256 v_py_dy = _mm256_set1_ps(py * dy);
                const __m256 v_py_ny = _mm256_set1_ps(py * ny);
                size_t row_off = size_t(y - y0) * size_t(row_stride);
                float *urow = su + row_off;
                float *vrow = sv + row_off;
                float *drow = sd + row_off;

                int rx = left - x0;
                int r_end = right - x0;
                float px0 = (left + .5f) * fcw - mx;
                for (; rx <= r_end; rx += 8, px0 += 8.f * fcw) {
                    __m256 v_px = _mm256_add_ps(_mm256_set1_ps(px0), v_step);
                    __m256 v_along = _mm256_add_ps(_mm256_mul_ps(v_px, v_dx), v_py_dy);
                    __m256 v_across = _mm256_add_ps(_mm256_mul_ps(v_px, v_nx), v_py_ny);
                    __m256 v_abs_along = _mm256_andnot_ps(v_sign, v_along);
                    __m256 v_beyond = _mm256_max_ps(v_zero, _mm256_sub_ps(v_abs_along, v_half));
                    __m256 v_dist2 = _mm256_add_ps(_mm256_mul_ps(v_beyond, v_beyond),
                                                   _mm256_mul_ps(v_across, v_across));
                    __m256 v_old_d2 = _mm256_loadu_ps(drow + rx);
                    __m256 v_cmp = _mm256_and_ps(_mm256_cmp_ps(v_dist2, v_old_d2, _CMP_LT_OQ),
                                                 _mm256_cmp_ps(v_dist2, v_seg_r2, _CMP_LE_OQ));
                    int rem = r_end - rx + 1;
                    if (rem < 8)
                        v_cmp = _mm256_and_ps(
                            v_cmp, _mm256_castsi256_ps(_mm256_load_si256(
                                       reinterpret_cast<const __m256i *>(kTailI32[rem]))));
                    if (_mm256_movemask_ps(v_cmp) == 0)
                        continue;
                    __m256 v_ta = _mm256_min_ps(
                        v_pos1, _mm256_max_ps(v_neg1, _mm256_mul_ps(v_along, v_inv_half)));
                    __m256 v_new_u = _mm256_mul_ps(
                        _mm256_add_ps(v_ubase, _mm256_mul_ps(v_ta, v_pt5)), v_inv_count);
                    __m256 v_new_v = _mm256_mul_ps(v_across, v_inv_L);
                    _mm256_storeu_ps(drow + rx, _mm256_blendv_ps(v_old_d2, v_dist2, v_cmp));
                    _mm256_storeu_ps(urow + rx,
                                     _mm256_blendv_ps(_mm256_loadu_ps(urow + rx), v_new_u, v_cmp));
                    _mm256_storeu_ps(vrow + rx,
                                     _mm256_blendv_ps(_mm256_loadu_ps(vrow + rx), v_new_v, v_cmp));
                }
            }
        }

        const __m256 v_huge = _mm256_set1_ps(1e19f);
        const __m256d c_u = _mm256_setr_pd(17.0, 28.0, 36.0, 87.0);
        const __m256d c_v = _mm256_setr_pd(15.0, -38.0, 59.0, 65.0);
        const __m256d c_off = _mm256_setr_pd(0.0, pi * 0.5, 0.0, 0.0);
        const __m256d c_inv2pi = _mm256_set1_pd(inv_two_pi);
        const __m256d c_N = _mm256_set1_pd(double(TrigLUT::N));
        const __m256d c_w = _mm256_setr_pd(1.0, 0.58, 0.38, 0.17);
        const float *sin_tbl = kTrigLut.table;
        const uint32_t water_rgb = pal[Water];

        for (int y = y0; y <= y1; y++) {
            size_t row_off = size_t(y - y0) * size_t(row_stride);
            const float *urow = su + row_off;
            const float *vrow = sv + row_off;
            const float *drow = sd + row_off;
            Cell *grow = &grid[y * cols + x0];
            for (int rx = 0; rx < stride; rx += 8) {
                unsigned mask = unsigned(
                    _mm256_movemask_ps(_mm256_cmp_ps(_mm256_loadu_ps(drow + rx), v_huge, _CMP_LT_OQ)));
                int rem = stride - rx;
                if (rem < 8)
                    mask &= (1u << rem) - 1u;
                while (mask) {
                    int cx = rx + __builtin_ctz(mask);
                    mask &= mask - 1;
                    float fu = urow[cx];
                    if (fu <= 0.f || fu >= 1.f)
                        continue;
                    float fd2 = drow[cx];
                    double u = fu, v = vrow[cx];
                    double idx = u * 512.0;
                    int ii = int(idx);
                    double bhalf =
                        body_half_lut[ii] + (body_half_lut[ii + 1] - body_half_lut[ii]) * (idx - ii);
                    double Lb = L * bhalf;
                    double limit = Lb * 1.035;
                    if (fd2 > limit * limit)
                        continue;
                    double dd = std::sqrt(double(fd2)) / Lb;
                    double fleck = hash(int(57 * u), int(74 * (v + .2)));
                    double u2 = u * u;
                    double u5 = u2 * u2 * u;
                    double light = clamp(.94 - .43 * dd * dd + .07 * fleck - 1.1 * v - .24 * u5);

                    // Evaluate all four pattern trig terms in parallel with exact double math.
                    __m256d arg = _mm256_add_pd(
                        _mm256_add_pd(_mm256_mul_pd(_mm256_set1_pd(u), c_u),
                                      _mm256_mul_pd(_mm256_set1_pd(v), c_v)),
                        c_off);
                    __m256d p = _mm256_mul_pd(arg, c_inv2pi);
                    p = _mm256_sub_pd(p, _mm256_floor_pd(p));
                    __m256d vidx = _mm256_mul_pd(p, c_N);
                    __m128i vi = _mm256_cvttpd_epi32(vidx);
                    __m256d vf = _mm256_sub_pd(vidx, _mm256_cvtepi32_pd(vi));
                    __m256d t0 = _mm256_cvtps_pd(_mm_i32gather_ps(sin_tbl, vi, 4));
                    __m256d t1 = _mm256_cvtps_pd(_mm_i32gather_ps(sin_tbl + 1, vi, 4));
                    __m256d terms = _mm256_mul_pd(
                        _mm256_add_pd(t0, _mm256_mul_pd(_mm256_sub_pd(t1, t0), vf)), c_w);
                    alignas(32) double s[4];
                    _mm256_store_pd(s, terms);
                    double pattern = ((s[0] + s[1]) + s[2]) + s[3];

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
                        grow[cx] = {mix(water_rgb, pal[Silk], depth * .76), mark};
                    else
                        grow[cx] = {mix(water_rgb, pal[role], depth * light), mark};
                }
            }
        }
    }
#endif

    void fishBodyPortable(int id, double L, double depth, const Vec *spine, const Vec *spine_dir,
                          int x0, int y0, int x1, int y1, int stride, int row_stride) {
        constexpr int count = spine_count;
        const double radius = .118 * L;
        const auto &seg_max_half = lut().seg_max_half;
        const auto &body_half_lut = lut().body_half;
        const float half = float(L * .379 / count);
        const float inv_half = 1.0f / half;
        const float inv_count = 1.0f / count;
        const float inv_L = float(1.0 / L);
        const float fcw = float(cw), fch = float(ch);
        const float inv_fcw = 1.0f / fcw;

        float *su = sample_u.data();
        float *sv = sample_v.data();
        float *sd = sample_d2.data();

        for (int i = 1; i <= count; i++) {
            float dx = float(spine_dir[i].x), dy = float(spine_dir[i].y);
            float nx = -dy, ny = dx;
            float mx = float((spine[i].x + spine[i - 1].x) * .5);
            float my = float((spine[i].y + spine[i - 1].y) * .5);
            double seg_r = std::min(radius, L * seg_max_half[i] * 1.12 + half + std::max(cw, ch));
            float seg_r_f = float(seg_r);
            float seg_r2 = float(seg_r * seg_r);
            int left = std::max(x0, int((mx - seg_r) / cw));
            int right = std::min(x1, int((mx + seg_r) / cw));
            int top = std::max(y0, int((my - seg_r) / ch));
            int bot = std::min(y1, int((my + seg_r) / ch));
            float u_base = float(i) - .5f;
            float half_adx = half * std::abs(dx);
            float half_ady = half * std::abs(dy);
            for (int y = top; y <= bot; y++) {
                float py = (y + .5f) * fch - my;
                float py_rem = std::max(0.f, std::abs(py) - half_ady);
                if (py_rem > seg_r_f)
                    continue;
                float span_x = half_adx + std::sqrt(std::max(0.f, seg_r2 - py_rem * py_rem)) + 1e-2f;
                int rl = std::max(left, int(std::ceil((mx - span_x) * inv_fcw - .5f)));
                int rr = std::min(right, int(std::floor((mx + span_x) * inv_fcw - .5f)));
                if (rl > rr)
                    continue;
                float px = (rl + .5f) * fcw - mx;
                size_t row_off = size_t(y - y0) * size_t(row_stride);
                float *urow = su + row_off;
                float *vrow = sv + row_off;
                float *drow = sd + row_off;
                for (int x = rl; x <= rr; x++, px += fcw) {
                    float along = px * dx + py * dy;
                    float across = px * nx + py * ny;
                    float beyond = std::max(0.f, std::abs(along) - half);
                    float dist2 = beyond * beyond + across * across;
                    int rx = x - x0;
                    if (dist2 < drow[rx] && dist2 <= seg_r2) {
                        float t_along = std::clamp(along * inv_half, -1.f, 1.f);
                        urow[rx] = (u_base + t_along * .5f) * inv_count;
                        vrow[rx] = across * inv_L;
                        drow[rx] = dist2;
                    }
                }
            }
        }
        const uint32_t water_rgb = pal[Water];
        for (int y = y0; y <= y1; y++) {
            size_t row_off = size_t(y - y0) * size_t(row_stride);
            const float *urow = su + row_off;
            const float *vrow = sv + row_off;
            const float *drow = sd + row_off;
            Cell *grow = &grid[y * cols + x0];
            for (int rx = 0; rx < stride; rx++) {
                float fd2 = drow[rx];
                if (fd2 >= 1e19f)
                    continue;
                float fu = urow[rx];
                if (fu <= 0.f || fu >= 1.f)
                    continue;
                double u = fu, v = vrow[rx];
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
                    grow[rx] = {mix(water_rgb, pal[Silk], depth * .76), mark};
                else
                    grow[rx] = {mix(water_rgb, pal[role], depth * light), mark};
            }
        }
    }

    void fish(int id, double t) {
        double L = sizes[id] * unit;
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
        const auto &seg_max_half = lut().seg_max_half;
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
        int row_stride = stride + 8;
        size_t box_cells = size_t(row_stride) * size_t(y1 - y0 + 1);
        if (sample_d2.size() < box_cells) {
            sample_u.resize(box_cells);
            sample_v.resize(box_cells);
            sample_d2.resize(box_cells);
        }
        std::fill_n(sample_d2.data(), box_cells, 1e20f);
#if defined(__x86_64__)
        if (useAvx2())
            fishBodyAvx2(id, L, depth, spine, spine_dir, x0, y0, x1, y1, stride, row_stride);
        else
            fishBodyPortable(id, L, depth, spine, spine_dir, x0, y0, x1, y1, stride, row_stride);
#else
        fishBodyPortable(id, L, depth, spine, spine_dir, x0, y0, x1, y1, stride, row_stride);
#endif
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
        std::memset(grid.data(), 0, grid.size() * sizeof(Cell));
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
    // List what differs from the last frame shown, and remember this one.
    void findDamage(std::vector<DamageRect> &damage) {
        damage.clear();
        if (shown.size() != grid.size() || shown_water != pal[Water]) {
            damage.push_back({0, 0, w, h});
        } else {
            cover.mask.compare(shown.data(), grid.data(), cols, rows);
            cover.cover([&](int x, int y, int across, int down) {
                int left = x * cw, top = y * ch;
                damage.push_back({left, top, std::min(w - left, across * cw), std::min(h - top, down * ch)});
            });
        }
        shown = grid;
        shown_water = pal[Water];
    }

    static int findChangedColsPortable(const Cell *grow, const Cell *prow, int cols, int *out) {
        int n = 0;
        for (int x = 0; x < cols; x++) {
            if (grow[x] != prow[x])
                out[n++] = x;
        }
        return n;
    }

    static int findNonEmptyColsPortable(const Cell *grow, int cols, int *out) {
        int n = 0;
        for (int x = 0; x < cols; x++) {
            if (grow[x].ch)
                out[n++] = x;
        }
        return n;
    }

#if defined(__x86_64__)
    __attribute__((target("avx2,bmi,bmi2")))
    static int findChangedColsAvx2(const Cell *grow, const Cell *prow, int cols, int *out) {
        int n = 0;
        int x = 0;
        for (; x + 16 <= cols; x += 16) {
            __m256i eq0 = _mm256_cmpeq_epi32(
                _mm256_loadu_si256(reinterpret_cast<const __m256i *>(grow + x)),
                _mm256_loadu_si256(reinterpret_cast<const __m256i *>(prow + x)));
            __m256i eq1 = _mm256_cmpeq_epi32(
                _mm256_loadu_si256(reinterpret_cast<const __m256i *>(grow + x + 8)),
                _mm256_loadu_si256(reinterpret_cast<const __m256i *>(prow + x + 8)));
            if (_mm256_movemask_epi8(_mm256_and_si256(eq0, eq1)) == -1)
                continue;
            unsigned m0 = (~unsigned(_mm256_movemask_ps(_mm256_castsi256_ps(eq0)))) & 0xffu;
            unsigned m1 = (~unsigned(_mm256_movemask_ps(_mm256_castsi256_ps(eq1)))) & 0xffu;
            unsigned mask = m0 | (m1 << 8);
            while (mask) {
                out[n++] = x + __builtin_ctz(mask);
                mask &= mask - 1;
            }
        }
        for (; x + 8 <= cols; x += 8) {
            __m256i eq = _mm256_cmpeq_epi32(
                _mm256_loadu_si256(reinterpret_cast<const __m256i *>(grow + x)),
                _mm256_loadu_si256(reinterpret_cast<const __m256i *>(prow + x)));
            unsigned mask = (~unsigned(_mm256_movemask_ps(_mm256_castsi256_ps(eq)))) & 0xffu;
            while (mask) {
                out[n++] = x + __builtin_ctz(mask);
                mask &= mask - 1;
            }
        }
        for (; x < cols; x++) {
            if (grow[x] != prow[x])
                out[n++] = x;
        }
        return n;
    }

    __attribute__((always_inline, target("avx2,bmi,bmi2")))
    static inline __m256i blend8Avx2(const uint16_t *trow, __m256i base, __m256i diff,
                                     __m256i mask_lo, __m256i mask_hi) {
        // Glyph rows are padded to at least eight weights in prepareGlyphs.
        // water*256 + (fg - water)*t stays in [0, 65280], so 16-bit arithmetic is exact.
        __m256i weights = _mm256_broadcastsi128_si256(
            _mm_loadu_si128(reinterpret_cast<const __m128i *>(trow)));
        __m256i lo = _mm256_shuffle_epi8(weights, mask_lo);
        __m256i hi = _mm256_shuffle_epi8(weights, mask_hi);
        lo = _mm256_srli_epi16(_mm256_add_epi16(base, _mm256_mullo_epi16(diff, lo)), 8);
        hi = _mm256_srli_epi16(_mm256_add_epi16(base, _mm256_mullo_epi16(diff, hi)), 8);
        return _mm256_packus_epi16(lo, hi);
    }

    __attribute__((always_inline, target("avx2,bmi,bmi2")))
    static inline void blit8Avx2(uint32_t *dst, const uint16_t *trow, __m256i base,
                                 __m256i diff, __m256i mask_lo, __m256i mask_hi) {
        __m256i out = blend8Avx2(trow, base, diff, mask_lo, mask_hi);
        _mm256_storeu_si256(reinterpret_cast<__m256i *>(dst), out);
    }

    __attribute__((always_inline, target("avx2,bmi,bmi2")))
    static inline void storeNarrowAvx2(uint32_t *dst, __m256i pixels, int width) {
        if (width == 3) {
            std::memcpy(dst, &pixels, 3 * sizeof(uint32_t));
        } else {
            _mm_storeu_si128(reinterpret_cast<__m128i *>(dst), _mm256_castsi256_si128(pixels));
            _mm_storeu_si128(reinterpret_cast<__m128i *>(dst + (width - 4)),
                             _mm256_extracti128_si256(pixels, 1));
        }
    }

    __attribute__((target("avx2,bmi,bmi2")))
    void blitRowCellsAvx2(uint32_t *buffer, int py0, int max_j, uint32_t water_rgb, bool full,
                          const Cell *grow, const Cell *prow, const int *changed, int n) const {
        const uint32_t wrgb = water_rgb & 0xffffffu;
        const __m256i v_water = _mm256_set1_epi32(int(wrgb));
        const __m128i v_water_u16 = _mm_cvtepu8_epi16(_mm_cvtsi32_si128(int(wrgb)));
        const __m256i v_base = _mm256_broadcastq_epi64(_mm_slli_epi16(v_water_u16, 8));
        // Shuffle 8 uint16_t weights into two ymm regs so vpackuswb lands pixels in order.
        const __m256i mask8_lo = _mm256_setr_epi8(
            0, 1, 0, 1, 0, 1, 0, 1, 2, 3, 2, 3, 2, 3, 2, 3,
            8, 9, 8, 9, 8, 9, 8, 9, 10, 11, 10, 11, 10, 11, 10, 11);
        const __m256i mask8_hi = _mm256_setr_epi8(
            4, 5, 4, 5, 4, 5, 4, 5, 6, 7, 6, 7, 6, 7, 6, 7,
            12, 13, 12, 13, 12, 13, 12, 13, 14, 15, 14, 15, 14, 15, 14, 15);
        const uint64_t valid_rows = max_j >= 64 ? ~uint64_t(0) : ((uint64_t(1) << max_j) - 1);
        const uint16_t *gt_base = glyph_t.data();
        const int tstride = glyph_t_stride;

        if (cw < 3) {
            blitRowCellsPortable(buffer, py0, max_j, water_rgb, full, grow, prow, changed, n);
            return;
        }
        // Changed columns are sorted. Only the last can be clipped, so
        // handle it once and let both vector loops assume full cells.
        if (n && changed[n - 1] * cw + cw > w) {
            --n;
            blitRowCellsPortable(buffer, py0, max_j, water_rgb, full, grow, prow, changed + n, 1);
        }

        const int width = cw, pitch = w;
        const size_t glyph_rows = ch;
        if (width <= 8) {
            // For widths 4–8 store the first and last four pixels. Shift the
            // upper lane back by two bytes per overlapping weight so the two
            // stores agree. Width five uses [0 1 2 3] and [1 2 3 4].
            const __m256i overlap = _mm256_set_m128i(_mm_set1_epi8(2 * (8 - width)), _mm_setzero_si128());
            const __m256i narrow_lo = _mm256_sub_epi8(mask8_lo, overlap);
            const __m256i narrow_hi = _mm256_sub_epi8(mask8_hi, overlap);
            for (int ci = 0; ci < n; ci++) {
                int x = changed[ci];
                Cell cell = grow[x];
                int px = x * width;
                // A blank row in the new glyph has zero weights, so blending
                // the union of both masks also erases the old glyph's ink.
                const uint64_t mark = glyph_row_mask[uint8_t(cell.ch)];
                uint64_t ink = mark;
                if (!full)
                    ink |= glyph_row_mask[uint8_t(prow[x].ch)];
                ink &= valid_rows;
                if (!mark) {
                    while (ink) {
                        int j = __builtin_ctzll(ink);
                        ink &= ink - 1;
                        uint32_t *dst = buffer + (py0 + j) * pitch + px;
                        storeNarrowAvx2(dst, v_water, width);
                    }
                    continue;
                }
                __m128i fg_u16 = _mm_cvtepu8_epi16(_mm_cvtsi32_si128(int(cell.rgb)));
                __m256i v_diff = _mm256_broadcastq_epi64(_mm_sub_epi16(fg_u16, v_water_u16));
                size_t gi = size_t(uint8_t(cell.ch) - 33);
                const uint16_t *gt = gt_base + gi * glyph_rows * 8;
                while (ink) {
                    int j = __builtin_ctzll(ink);
                    ink &= ink - 1;
                    __m256i out = blend8Avx2(gt + j * 8, v_base, v_diff, narrow_lo, narrow_hi);
                    uint32_t *dst = buffer + (py0 + j) * pitch + px;
                    storeNarrowAvx2(dst, out, width);
                }
            }
            return;
        }

        for (int ci = 0; ci < n; ci++) {
            int x = changed[ci];
            Cell cell = grow[x];
            Cell prev = prow[x];
            int px = x * width;
            uint64_t new_mask = cell.ch ? (glyph_row_mask[uint8_t(cell.ch)] & valid_rows) : 0;
            uint64_t clear_mask = 0;
            if (!full && prev.ch && prev.ch != cell.ch)
                clear_mask = (glyph_row_mask[uint8_t(prev.ch)] & valid_rows) & ~new_mask;

            while (clear_mask) {
                int j = __builtin_ctzll(clear_mask);
                clear_mask &= clear_mask - 1;
                uint32_t *dst = buffer + (py0 + j) * pitch + px;
                for (int i = 0; i + 8 <= width; i += 8)
                    _mm256_storeu_si256(reinterpret_cast<__m256i *>(dst + i), v_water);
                if (width & 7)
                    _mm256_storeu_si256(reinterpret_cast<__m256i *>(dst + width - 8), v_water);
            }

            if (!new_mask)
                continue;

            __m128i fg_u16 = _mm_cvtepu8_epi16(_mm_cvtsi32_si128(int(cell.rgb)));
            __m256i v_diff = _mm256_broadcastq_epi64(_mm_sub_epi16(fg_u16, v_water_u16));
            size_t gi = size_t(uint8_t(cell.ch) - 33);
            const uint16_t *gt = gt_base + gi * glyph_rows * size_t(tstride);

            bool sparse_ok = full || !prev.ch || prev.ch == cell.ch;
            const uint8_t *gxmin = &glyph_xmin[gi * glyph_rows];
            const uint8_t *gxend = &glyph_xend[gi * glyph_rows];
            while (new_mask) {
                int j = __builtin_ctzll(new_mask);
                new_mask &= new_mask - 1;
                const uint16_t *trow = gt + size_t(j) * size_t(tstride);
                uint32_t *dst = buffer + (py0 + j) * pitch + px;
                if (sparse_ok && int(gxend[j]) - int(gxmin[j]) <= 8) {
                    int start = std::min(int(gxmin[j]), width - 8);
                    blit8Avx2(dst + start, trow + start, v_base, v_diff, mask8_lo, mask8_hi);
                } else {
                    for (int i = 0; i + 8 <= width; i += 8)
                        blit8Avx2(dst + i, trow + i, v_base, v_diff, mask8_lo, mask8_hi);
                    if (width & 7)
                        blit8Avx2(dst + width - 8, trow + width - 8, v_base, v_diff, mask8_lo, mask8_hi);
                }
            }
        }
    }
#endif

    void blitRowCellsPortable(uint32_t *buffer, int py0, int max_j, uint32_t water_rgb, bool full,
                              const Cell *grow, const Cell *prow, const int *changed, int n) const {
        const uint16_t *gt_base = glyph_t.data();
        const int tstride = glyph_t_stride;
        if (ch <= 64) {
            const uint64_t valid_rows = max_j >= 64 ? ~uint64_t(0) : ((uint64_t(1) << max_j) - 1);
            for (int ci = 0; ci < n; ci++) {
                int x = changed[ci];
                Cell cell = grow[x];
                Cell prev = prow[x];
                int px = x * cw;
                int end = std::min(cw, w - px);
                uint64_t new_mask = cell.ch ? (glyph_row_mask[uint8_t(cell.ch)] & valid_rows) : 0;
                bool has_other_prev = !full && prev.ch && prev.ch != cell.ch;
                uint64_t clear_mask =
                    has_other_prev ? ((glyph_row_mask[uint8_t(prev.ch)] & valid_rows) & ~new_mask) : 0;
                const uint8_t *pxmin =
                    has_other_prev ? &glyph_xmin[size_t(uint8_t(prev.ch) - 33) * size_t(ch)] : nullptr;
                const uint8_t *pxend =
                    has_other_prev ? &glyph_xend[size_t(uint8_t(prev.ch) - 33) * size_t(ch)] : nullptr;

                while (clear_mask) {
                    int j = __builtin_ctzll(clear_mask);
                    clear_mask &= clear_mask - 1;
                    int lo = pxmin[j];
                    int hi = std::min(end, int(pxend[j]));
                    if (lo < hi)
                        std::fill_n(buffer + (py0 + j) * w + px + lo, hi - lo, water_rgb);
                }

                if (!new_mask)
                    continue;

                size_t gi = size_t(uint8_t(cell.ch) - 33);
                const uint16_t *gt = gt_base + gi * size_t(ch) * size_t(tstride);
                const uint8_t *gxmin = &glyph_xmin[gi * size_t(ch)];
                const uint8_t *gxend = &glyph_xend[gi * size_t(ch)];
                while (new_mask) {
                    int j = __builtin_ctzll(new_mask);
                    new_mask &= new_mask - 1;
                    int lo = gxmin[j];
                    int hi = std::min(end, int(gxend[j]));
                    if (has_other_prev) {
                        lo = std::min(lo, int(pxmin[j]));
                        hi = std::min(end, std::max(hi, int(pxend[j])));
                    }
                    uint32_t *dst = buffer + (py0 + j) * w + px;
                    const uint16_t *trow = gt + size_t(j) * size_t(tstride);
                    for (int i = lo; i < hi; i++)
                        dst[i] = mix256(water_rgb, cell.rgb, trow[i]);
                }
            }
            return;
        }
        for (int ci = 0; ci < n; ci++) {
            int x = changed[ci];
            Cell cell = grow[x];
            Cell prev = prow[x];
            int px = x * cw;
            int end = std::min(cw, w - px);
            if (!cell.ch) {
                int j0 = 0, j1 = max_j;
                if (!full && prev.ch) {
                    j0 = std::min<int>(glyph_ymin[uint8_t(prev.ch)], max_j);
                    j1 = std::min<int>(glyph_ymax[uint8_t(prev.ch)] + 1, max_j);
                }
                for (int j = j0; j < j1; j++)
                    std::fill_n(buffer + (py0 + j) * w + px, end, water_rgb);
            } else {
                int y0 = std::min<int>(glyph_ymin[uint8_t(cell.ch)], max_j);
                int y1 = std::min<int>(glyph_ymax[uint8_t(cell.ch)] + 1, max_j);
                int clear_top = (!full && prev.ch) ? std::min<int>(glyph_ymin[uint8_t(prev.ch)], max_j) : y0;
                int clear_bot = (!full && prev.ch) ? std::min<int>(glyph_ymax[uint8_t(prev.ch)] + 1, max_j) : y1;
                for (int j = clear_top; j < y0; j++)
                    std::fill_n(buffer + (py0 + j) * w + px, end, water_rgb);
                size_t gi = size_t(uint8_t(cell.ch) - 33);
                const uint16_t *gt = gt_base + gi * size_t(ch) * size_t(tstride);
                for (int j = y0; j < y1; j++) {
                    uint32_t *dst = buffer + (py0 + j) * w + px;
                    const uint16_t *trow = gt + size_t(j) * size_t(tstride);
                    for (int i = 0; i < end; i++)
                        dst[i] = mix256(water_rgb, cell.rgb, trow[i]);
                }
                for (int j = y1; j < clear_bot; j++)
                    std::fill_n(buffer + (py0 + j) * w + px, end, water_rgb);
            }
        }
    }

    // Bring one buffer up to date. It may be several frames old, or new.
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
            findDamage(*damage);
        if (full)
            std::fill_n(buffer, size_t(w) * size_t(h), water_rgb);
        if (int(diff_cols.size()) < cols)
            diff_cols.resize(size_t(cols));
        const bool avx2 = useAvx2() && ch <= 64;

        // Repaint only changed glyphs, including the space left behind a tail.
        for (int y = 0; y < rows; y++) {
            int row_off = y * cols;
            int py0 = y * ch;
            int max_j = std::min(ch, h - py0);
            const Cell *grow = &grid[row_off];
            const Cell *prow = &prev_grid[row_off];
            int n;
            if (full) {
                n = findNonEmptyColsPortable(grow, cols, diff_cols.data());
            } else {
#if defined(__x86_64__)
                n = avx2 ? findChangedColsAvx2(grow, prow, cols, diff_cols.data())
                         : findChangedColsPortable(grow, prow, cols, diff_cols.data());
#else
                n = findChangedColsPortable(grow, prow, cols, diff_cols.data());
#endif
            }
            if (!n)
                continue;
#if defined(__x86_64__)
            if (avx2)
                blitRowCellsAvx2(buffer, py0, max_j, water_rgb, full, grow, prow, diff_cols.data(), n);
            else
                blitRowCellsPortable(buffer, py0, max_j, water_rgb, full, grow, prow, diff_cols.data(), n);
#else
            blitRowCellsPortable(buffer, py0, max_j, water_rgb, full, grow, prow, diff_cols.data(), n);
#endif
        }
        prev_grid.swap(grid);
        prev_water = water_rgb;
    }

    void draw(double t, const uint32_t *colors, uint32_t *buffer) {
        drawDamageWithState(t, colors, buffer, previous, old_water, nullptr);
    }
#endif
};
} // namespace koi
