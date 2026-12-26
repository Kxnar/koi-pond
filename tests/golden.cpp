// Golden and regression test suite for the Koi Pond CPU renderer.
// Compares the live renderer (koi::Pond) against the frozen scalar reference
// (koi_ref::Pond from commit 581a892), validates incremental damage, checks
// guard pages for out-of-bounds writes, and compares committed golden PNGs.
#include "pond.hpp"
#include "reference/pond.hpp"
#include "png_read.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

constexpr uint32_t kPalRef[koi::Eye + 1] = {
    0x19191b, 0x304849, 0x496464, 0x203024, 0x467042, 0x619459, 0x385c39, 0xb58acb, 0xebddf6,
    0xefbb57, 0xe5ded5, 0xdf4834, 0xa83a29, 0xefb449, 0xc88025, 0xa5a4a2, 0xb9b4ad, 0x100f13};

// High-contrast alternate palette (different water, foliage, and fish colours).
constexpr uint32_t kPalAlt[koi::Eye + 1] = {
    0x0e1c26, 0x2a5c72, 0x5ca4b8, 0x18382e, 0x36805c, 0x62b886, 0x266248, 0xd47ea8, 0xf7e3ee,
    0xffd152, 0xf2eee8, 0xe83b4a, 0x9e2d40, 0xf4c44e, 0xd47c2a, 0x9ab0bc, 0xc8d4dc, 0x090b10};

// Same water colour as kPalRef, different foreground colours (exercises non-full palette updates).
constexpr uint32_t kPalSameWater[koi::Eye + 1] = {
    0x19191b, 0x4a6b7c, 0x7cb0c4, 0x284032, 0x568854, 0x7ab472, 0x48724a, 0xc87ab8, 0xf5e0f8,
    0xf7cc48, 0xf0e8dc, 0xf05030, 0xb84228, 0xf8c240, 0xd88820, 0xb8b8b8, 0xd0ccc4, 0x08080a};

struct NamedPalette {
    const char *name;
    const uint32_t *colors;
};

constexpr NamedPalette kPalettes[] = {
    {"reference", kPalRef},
    {"alternate", kPalAlt},
};

struct SizeSpec {
    int w, h;
    const char *label;
};

static std::string sanitize_tag(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
            c == '_')
            out += c;
        else
            out += '_';
    }
    return out;
}

static void write_failure_images(const std::string &tag, int w, int h,
                                 const std::vector<uint32_t> &expected,
                                 const std::vector<uint32_t> &actual) {
    mkdir("build", 0755);
    mkdir("build/golden-fail", 0755);
    std::string base = "build/golden-fail/" + sanitize_tag(tag);
    std::vector<uint32_t> diff(size_t(w) * size_t(h), 0);
    for (size_t i = 0; i < diff.size(); i++) {
        uint32_t e = expected[i], a = actual[i];
        if (e == a) {
            // Dim matching pixels so differences stand out clearly.
            uint32_t r = ((e >> 16) & 255u) / 4;
            uint32_t g = ((e >> 8) & 255u) / 4;
            uint32_t b = (e & 255u) / 4;
            diff[i] = (r << 16) | (g << 8) | b;
        } else {
            int dr = std::abs(int((e >> 16) & 255u) - int((a >> 16) & 255u));
            int dg = std::abs(int((e >> 8) & 255u) - int((a >> 8) & 255u));
            int db = std::abs(int(e & 255u) - int(a & 255u));
            int m = std::max({dr, dg, db});
            uint32_t boost = uint32_t(std::min(255, 96 + m * 2));
            diff[i] = (boost << 16) | (0u << 8) | 0xffu;
        }
    }
    pngtest::write_xrgb_png(base + "_expected.png", w, h, expected.data());
    pngtest::write_xrgb_png(base + "_actual.png", w, h, actual.data());
    pngtest::write_xrgb_png(base + "_diff.png", w, h, diff.data());
    std::fprintf(stderr, "  wrote %s_{expected,actual,diff}.png\n", base.c_str());
}

static koi_ref::EffectFrame to_ref_effects(const koi::EffectFrame &src) {
    koi_ref::EffectFrame dst{};
    for (int f = 0; f < 3; f++) {
        dst.fish[f].active = src.fish[f].active;
        dst.fish[f].head = {src.fish[f].head.x, src.fish[f].head.y};
        for (int i = 0; i < koi::segments; i++)
            dst.fish[f].back[i] = {src.fish[f].back[i].x, src.fish[f].back[i].y};
        dst.fish[f].phase = src.fish[f].phase;
    }
    dst.count = src.count;
    for (int i = 0; i < src.count && i < koi::EffectFrame::capacity; i++) {
        dst.rings[i].centre = {src.rings[i].centre.x, src.rings[i].centre.y};
        dst.rings[i].radius = src.rings[i].radius;
        dst.rings[i].light = src.rings[i].light;
    }
    dst.musicEnabled = src.musicEnabled;
    dst.flash = src.flash;
    return dst;
}

static koi::EffectFrame make_rich_effects(int w, int h, double unit, double t) {
    koi::EffectFrame fx{};
    fx.musicEnabled = false;
    fx.flash = 0.72;
    // Active trails for all three fish, including fish crossing screen borders.
    const double hx[3] = {w * 0.03, w * 0.52, w * 0.98};
    const double hy[3] = {h * 0.18, h * 0.55, h * 0.91};
    const double ang0[3] = {0.45, 2.35, -1.95};
    for (int f = 0; f < 3; f++) {
        fx.fish[f].active = true;
        fx.fish[f].head = {hx[f], hy[f]};
        fx.fish[f].phase = 0.8 + 0.6 * f + 0.1 * t;
        for (int s = 0; s < koi::segments; s++) {
            double a = ang0[f] + 0.035 * s * (f == 1 ? -1.0 : 1.0);
            fx.fish[f].back[s] = {std::cos(a), std::sin(a)};
        }
    }
    fx.count = 48;
    for (int i = 0; i < fx.count; i++) {
        double px = koi::hash(i, 101) * w;
        double py = koi::hash(i, 211) * h;
        double rad = (16.0 + 210.0 * koi::hash(i, 307)) * unit;
        double light = 0.25 + 0.75 * koi::hash(i, 409);
        fx.rings[i] = {{px, py}, rad, light};
    }
    return fx;
}

static koi::EffectFrame make_max_ring_effects(int w, int h, double unit) {
    koi::EffectFrame fx{};
    fx.musicEnabled = true;
    fx.flash = 1.0;
    // Partial active fish trails: fish 0 and 2 steered, fish 1 on default route.
    for (int f : {0, 2}) {
        fx.fish[f].active = true;
        fx.fish[f].head = {f == 0 ? w * 0.22 : w * 0.78, f == 0 ? h * 0.04 : h * 0.96};
        fx.fish[f].phase = 1.25 * (f + 1);
        for (int s = 0; s < koi::segments; s++) {
            double a = (f == 0 ? 1.1 : -2.2) + 0.02 * s;
            fx.fish[f].back[s] = {std::cos(a), std::sin(a)};
        }
    }
    fx.count = koi::EffectFrame::capacity;
    for (int i = 0; i < fx.count; i++) {
        double px = koi::hash(i, 503) * w;
        double py = koi::hash(i, 607) * h;
        double rad = (12.0 + 180.0 * koi::hash(i, 709)) * unit;
        double light = 0.15 + 0.85 * koi::hash(i, 809);
        fx.rings[i] = {{px, py}, rad, light};
    }
    return fx;
}

static bool fail_scene(const std::string &scene, double t, int w, int h, const char *detail,
                       const std::vector<uint32_t> *expected_px = nullptr,
                       const std::vector<uint32_t> *actual_px = nullptr) {
    std::fprintf(stderr, "FAIL [%s] t=%.6g size=%dx%d: %s\n", scene.c_str(), t, w, h, detail);
    if (expected_px && actual_px && expected_px->size() == size_t(w) * size_t(h) &&
        actual_px->size() == expected_px->size())
        write_failure_images(scene, w, h, *expected_px, *actual_px);
    return false;
}

static uint64_t g_ref_digest = 14695981039346656037ull;

static uint64_t fnv1a_bytes(uint64_t h, const void *data, size_t bytes) {
    const auto *p = static_cast<const uint8_t *>(data);
    for (size_t i = 0; i < bytes; i++) {
        h ^= uint64_t(p[i]);
        h *= 1099511628211ull;
    }
    return h;
}

static bool compare_cells_and_pixels(koi::Pond &live, koi_ref::Pond &ref, double t,
                                     const uint32_t *colors, const std::string &scene,
                                     bool check_pixels = true, bool include_lilies = true) {
    live.compose(t, colors, include_lilies);
    ref.compose(t, colors, include_lilies);
    if (live.cols != ref.cols || live.rows != ref.rows || live.cw != ref.cw || live.ch != ref.ch) {
        char buf[160];
        std::snprintf(buf, sizeof buf, "grid dims mismatch: live=%dx%d (%dx%d) ref=%dx%d (%dx%d)",
                      live.cols, live.rows, live.cw, live.ch, ref.cols, ref.rows, ref.cw, ref.ch);
        return fail_scene(scene, t, live.w, live.h, buf);
    }
    if (live.grid.size() != ref.grid.size()) {
        return fail_scene(scene, t, live.w, live.h, "grid vector size mismatch");
    }
    int first_cell = -1;
    for (size_t i = 0; i < live.grid.size(); i++) {
        if (live.grid[i].bits() != ref.grid[i].bits()) {
            first_cell = int(i);
            break;
        }
    }
    if (first_cell >= 0) {
        int gx = first_cell % live.cols;
        int gy = first_cell / live.cols;
        auto e = ref.grid[size_t(first_cell)];
        auto a = live.grid[size_t(first_cell)];
        char buf[220];
        std::snprintf(buf, sizeof buf,
                      "first differing cell (%d,%d): expected ch=%d('%c') rgb=#%06x, actual ch=%d('%c') rgb=#%06x",
                      gx, gy, int(uint8_t(e.ch)), (e.ch >= 32 && e.ch < 127) ? e.ch : '?',
                      uint32_t(e.rgb), int(uint8_t(a.ch)), (a.ch >= 32 && a.ch < 127) ? a.ch : '?',
                      uint32_t(a.rgb));
        std::vector<uint32_t> exp_px(size_t(live.w) * size_t(live.h), 0);
        std::vector<uint32_t> act_px(size_t(live.w) * size_t(live.h), 0);
        if (include_lilies) {
            std::vector<koi_ref::Cell> rp;
            uint32_t rw = ~0u;
            ref.drawDamageWithState(t, colors, exp_px.data(), rp, rw, nullptr, true);
            std::vector<koi::Cell> lp;
            uint32_t lw = ~0u;
            live.drawDamageWithState(t, colors, act_px.data(), lp, lw, nullptr, true);
            return fail_scene(scene, t, live.w, live.h, buf, &exp_px, &act_px);
        }
        return fail_scene(scene, t, live.w, live.h, buf);
    }

    g_ref_digest = fnv1a_bytes(g_ref_digest, live.grid.data(), live.grid.size() * sizeof(koi::Cell));

    if (!check_pixels || !include_lilies)
        return true;

    std::vector<uint32_t> exp_px(size_t(live.w) * size_t(live.h), 0x5a5a5au);
    std::vector<uint32_t> act_px(size_t(live.w) * size_t(live.h), 0x5a5a5au);
    std::vector<koi_ref::Cell> ref_prev;
    std::vector<koi::Cell> live_prev;
    uint32_t ref_w = ~0u, live_w = ~0u;
    ref.drawDamageWithState(t, colors, exp_px.data(), ref_prev, ref_w, nullptr, true);
    live.drawDamageWithState(t, colors, act_px.data(), live_prev, live_w, nullptr, true);

    if (exp_px != act_px) {
        for (size_t i = 0; i < exp_px.size(); i++) {
            if (exp_px[i] != act_px[i]) {
                int px = int(i % size_t(live.w));
                int py = int(i / size_t(live.w));
                int gx = px / live.cw;
                int gy = py / live.ch;
                char buf[220];
                std::snprintf(buf, sizeof buf,
                              "cells matched but first differing pixel (%d,%d) in cell (%d,%d): "
                              "expected #%06x, actual #%06x",
                              px, py, gx, gy, exp_px[i] & 0xffffffu, act_px[i] & 0xffffffu);
                return fail_scene(scene, t, live.w, live.h, buf, &exp_px, &act_px);
            }
        }
    }
    g_ref_digest = fnv1a_bytes(g_ref_digest, act_px.data(), act_px.size() * sizeof(uint32_t));
    return true;
}

// Verify our test time set actually drives fish across all four screen edges.
static bool check_edge_crossings_covered(const std::vector<double> &times) {
    koi::Pond p(1920, 1080);
    bool left = false, right = false, top = false, bottom = false;
    for (double t : times) {
        for (int id = 0; id < 3; id++) {
            double L = koi::sizes[id] * p.unit;
            koi::Vec spine[koi::segments + 1], dir[koi::segments + 1];
            p.buildSpine(id, t, p.tailBeat(id, t), L, spine, dir);
            double pad = 0.28 * L;
            for (int i = 0; i <= koi::segments; i++) {
                if (spine[i].x - pad < 0) left = true;
                if (spine[i].x + pad >= p.w) right = true;
                if (spine[i].y - pad < 0) top = true;
                if (spine[i].y + pad >= p.h) bottom = true;
            }
        }
    }
    if (!(left && right && top && bottom)) {
        std::fprintf(stderr, "FAIL: chosen times did not cover all 4 edges (L=%d R=%d T=%d B=%d)\n",
                     left, right, top, bottom);
        return false;
    }
    return true;
}

// Deliverable 2a: live renderer vs frozen reference across times, sizes, weather, palettes, effects.
static bool run_reference_suite(bool exhaustive) {
    const std::vector<double> times = {0.0, 0.5, 4.25, 16.5, 29.6, 36.3, 47.5, 63.2, 1e5, 1e5 + 0.37};
    if (!check_edge_crossings_covered(times))
        return false;

    const std::vector<SizeSpec> sizes = {
        {1920, 1080, "1080p"},
        {2560, 1440, "1440p"},
        {3840, 2160, "4k"},
        {1366, 768, "1366x768"},
        {1080, 1920, "portrait"},
        {1919, 1079, "odd_1080p"},
        {1367, 769, "odd_laptop"},
        {503, 311, "nonmult_med"},
        {73, 59, "nonmult_small"},
        {64, 36, "tiny_64x36"},
        {32, 24, "tiny_32x24"},
        {17, 19, "tiny_17x19"},
    };

    const koi::Weather::Mode modes[] = {koi::Weather::Clear, koi::Weather::Rain,
                                        koi::Weather::Snow, koi::Weather::Breeze};
    const koi_ref::Weather::Mode ref_modes[] = {koi_ref::Weather::Clear, koi_ref::Weather::Rain,
                                                koi_ref::Weather::Snow, koi_ref::Weather::Breeze};
    const double densities[] = {0.25, 1.0, 2.0};

    int cases = 0;
    g_ref_digest = 14695981039346656037ull;

    // 1. All sizes (full grid + pixel equality).
    for (const auto &sz : sizes) {
        koi::Pond live(sz.w, sz.h);
        koi_ref::Pond ref(sz.w, sz.h);
        // Verify non-multiple sizes really test partial edge cells.
        if (std::strncmp(sz.label, "odd_", 4) == 0 || std::strncmp(sz.label, "nonmult_", 8) == 0) {
            if (sz.w % live.cw == 0 || sz.h % live.ch == 0) {
                std::fprintf(stderr, "FAIL: %s (%dx%d) is unexpectedly divisible by %dx%d\n",
                             sz.label, sz.w, sz.h, live.cw, live.ch);
                return false;
            }
        }
        std::vector<double> sz_times = exhaustive ? times : std::vector<double>{0.0, 16.5, 1e5};
        if (sz.w == 1920 && sz.h == 1080)
            sz_times = times;
        else if (!exhaustive && sz.w >= 2560)
            sz_times = {4.25, 1e5};

        for (double t : sz_times) {
            std::string tag = std::string("size_") + sz.label + "_t" + std::to_string(int(t));
            if (!compare_cells_and_pixels(live, ref, t, kPalRef, tag, true))
                return false;
            cases++;
        }
        // Also verify alternate palette + snow on non-1080p sizes.
        live.weather = {koi::Weather::Snow, 1.0};
        ref.weather = {koi_ref::Weather::Snow, 1.0};
        if (!compare_cells_and_pixels(live, ref, 22.4, kPalAlt,
                                      std::string("size_") + sz.label + "_snow_alt", true))
            return false;
        cases++;
    }

    // 2. All 4 weather modes x densities x palettes at 1920x1080 (and portrait in exhaustive).
    std::vector<SizeSpec> weather_sizes = exhaustive
        ? std::vector<SizeSpec>{{1920, 1080, "1080p"}, {1080, 1920, "portrait"}, {503, 311, "nonmult"}}
        : std::vector<SizeSpec>{{1920, 1080, "1080p"}};

    for (const auto &sz : weather_sizes) {
        koi::Pond live(sz.w, sz.h);
        koi_ref::Pond ref(sz.w, sz.h);
        for (int mi = 0; mi < 4; mi++) {
            for (double dens : densities) {
                if (mi == 0 && dens != 1.0)
                    continue;
                live.weather = {modes[mi], dens};
                ref.weather = {ref_modes[mi], dens};
                for (const auto &pal : kPalettes) {
                    if (!exhaustive && mi != 0 && dens == 0.25 && pal.colors == kPalAlt)
                        continue;
                    double t = 4.25 + mi * 13.7 + dens * 2.1;
                    std::string tag = std::string("weather_") + sz.label + "_" +
                                      koi::Weather::names[mi] + "_d" + std::to_string(int(dens * 100)) +
                                      "_" + pal.name;
                    bool px = (dens == 1.0 || mi == 0 || exhaustive);
                    if (!compare_cells_and_pixels(live, ref, t, pal.colors, tag, px))
                        return false;
                    cases++;
                }
            }
        }
    }

    // 3. EffectFrame scenarios: active fish trails, many rings (48 and 256), flash.
    {
        std::vector<SizeSpec> fx_sizes = {{1920, 1080, "1080p"}, {503, 311, "nonmult"}};
        for (const auto &sz : fx_sizes) {
            koi::Pond live(sz.w, sz.h);
            koi_ref::Pond ref(sz.w, sz.h);

            auto fx_rich = make_rich_effects(sz.w, sz.h, live.unit, 9.5);
            auto rfx_rich = to_ref_effects(fx_rich);
            live.effects = &fx_rich;
            ref.effects = &rfx_rich;
            live.weather = {koi::Weather::Breeze, 1.5};
            ref.weather = {koi_ref::Weather::Breeze, 1.5};
            if (!compare_cells_and_pixels(live, ref, 9.5, kPalRef,
                                          std::string("fx_rich_") + sz.label, true))
                return false;
            cases++;

            auto fx_max = make_max_ring_effects(sz.w, sz.h, live.unit);
            auto rfx_max = to_ref_effects(fx_max);
            live.effects = &fx_max;
            ref.effects = &rfx_max;
            live.weather = {koi::Weather::Rain, 2.0};
            ref.weather = {koi_ref::Weather::Rain, 2.0};
            if (!compare_cells_and_pixels(live, ref, 18.2, kPalAlt,
                                          std::string("fx_maxrings_") + sz.label, true))
                return false;
            cases++;

            // Also test include_lilies = false and terminal fixed CellSize.
            live.effects = nullptr;
            ref.effects = nullptr;
            live.weather = {koi::Weather::Clear, 1.0};
            ref.weather = {koi_ref::Weather::Clear, 1.0};
            if (!compare_cells_and_pixels(live, ref, 7.7, kPalRef,
                                          std::string("no_lilies_") + sz.label, false, false))
                return false;
            cases++;
        }

        // Overlapping steered fish (exercises fish 2 -> 1 -> 0 draw z-order).
        {
            koi::Pond live_ov(960, 540);
            koi_ref::Pond ref_ov(960, 540);
            koi::EffectFrame ov{};
            // Fish 1 swims left across (480, 270); fish 2 swims up across (480, 270);
            // fish 0 overlaps fish 1's tail to exercise both 2->1 and 1->0 ordering.
            const koi::Vec heads[3] = {{560.0, 210.0}, {410.0, 270.0}, {480.0, 200.0}};
            const koi::Vec backs[3] = {{0.0, 1.0}, {1.0, 0.0}, {0.0, 1.0}};
            for (int f = 0; f < 3; f++) {
                ov.fish[f].active = true;
                ov.fish[f].head = heads[f];
                ov.fish[f].phase = 0.5 * f;
                for (int s = 0; s < koi::segments; s++)
                    ov.fish[f].back[s] = backs[f];
            }
            auto rov = to_ref_effects(ov);
            live_ov.effects = &ov;
            ref_ov.effects = &rov;
            if (!compare_cells_and_pixels(live_ov, ref_ov, 3.0, kPalRef, "fx_overlap", true))
                return false;
            cases++;
        }

        // Fixed-point snow palette (Water == 0x487bb6, Wave == frost(pal)) switching
        // Clear -> Snow on the same Pond ensures resolveLilies() checks snow state.
        {
            uint32_t snow_fixed[koi::Eye + 1];
            std::memcpy(snow_fixed, kPalRef, sizeof snow_fixed);
            snow_fixed[koi::Water] = 0x487bb6;
            snow_fixed[koi::Wave] = koi::Weather::frost(snow_fixed);
            koi::Pond live_sp(640, 360);
            koi_ref::Pond ref_sp(640, 360);
            live_sp.weather = {koi::Weather::Clear, 1.0};
            ref_sp.weather = {koi_ref::Weather::Clear, 1.0};
            if (!compare_cells_and_pixels(live_sp, ref_sp, 1.0, snow_fixed, "snow_cache_clear", false))
                return false;
            live_sp.weather = {koi::Weather::Snow, 1.0};
            ref_sp.weather = {koi_ref::Weather::Snow, 1.0};
            if (!compare_cells_and_pixels(live_sp, ref_sp, 1.0, snow_fixed, "snow_cache_snow", false))
                return false;
            cases += 2;
        }

        // Fixed terminal cell size (6x12), 80x24 cells.
        koi::Pond live_term(80 * 6, 24 * 12, true, true, {6, 12});
        koi_ref::Pond ref_term(80 * 6, 24 * 12, true, true, {6, 12});
        if (!compare_cells_and_pixels(live_term, ref_term, 14.3, kPalRef, "terminal_80x24", true))
            return false;
        cases++;

        // Regression for zero-length spine direction (commit 218c719): must stay finite.
        koi::Pond live_deg(320, 180);
        koi::EffectFrame deg{};
        deg.fish[0].active = true;
        deg.fish[0].head = {160, 90};
        live_deg.effects = &deg;
        koi::Vec sp[koi::segments + 1], dir[koi::segments + 1];
        live_deg.buildSpine(0, 0.0, 0.0, koi::sizes[0] * live_deg.unit, sp, dir);
        for (int i = 1; i <= koi::segments; i++) {
            if (!std::isfinite(dir[i].x) || !std::isfinite(dir[i].y))
                return fail_scene("zero_dir_spine", 0.0, 320, 180, "non-finite spine direction");
        }
        live_deg.compose(0.0, kPalRef);
        cases++;
    }

    std::printf("[PASS] reference comparison (%d cases, hash=%016llx)\n", cases,
                static_cast<unsigned long long>(g_ref_digest));
    return true;
}

// Deliverable 2b: Wayland damage correctness (compositor screen model + buffer full-redraw check).
struct DamageSummary {
    int total_frames = 0;
};

struct DamageStep {
    double t;
    const uint32_t *pal;
    koi::Weather weather;
    int effects_kind; // 0 = none, 1 = rich, 2 = max_rings
    int slot;         // 0 or 1
    int resize_w = 0; // non-zero triggers resize before drawing
    int resize_h = 0;
    const char *label;
};

static bool run_damage_sequence(const std::string &seq_name, int init_w, int init_h,
                                const std::vector<DamageStep> &steps, DamageSummary &summary) {
    int w = init_w, h = init_h;
    auto pond = std::make_unique<koi::Pond>(w, h);
    auto full_pond = std::make_unique<koi::Pond>(w, h);

    std::vector<uint32_t> px[2];
    std::vector<koi::Cell> prev_grid[2];
    uint32_t prev_water[2] = {~0u, ~0u};
    std::vector<uint32_t> screen;
    std::vector<uint32_t> full_buf;
    std::vector<koi::DamageRect> damage;

    auto reset_size = [&](int nw, int nh) {
        w = nw;
        h = nh;
        pond = std::make_unique<koi::Pond>(w, h);
        full_pond = std::make_unique<koi::Pond>(w, h);
        for (int s = 0; s < 2; s++) {
            px[s].assign(size_t(w) * size_t(h), 0xdeadbeefu);
            prev_grid[s].clear();
            prev_water[s] = ~0u;
        }
        screen.assign(size_t(w) * size_t(h), 0x112233u);
        full_buf.assign(size_t(w) * size_t(h), 0x445566u);
    };
    reset_size(w, h);

    for (size_t idx = 0; idx < steps.size(); idx++) {
        const auto &st = steps[idx];
        if (st.resize_w > 0 && st.resize_h > 0)
            reset_size(st.resize_w, st.resize_h);

        pond->weather = st.weather;
        full_pond->weather = st.weather;

        koi::EffectFrame fx{};
        if (st.effects_kind == 1)
            fx = make_rich_effects(w, h, pond->unit, st.t);
        else if (st.effects_kind == 2)
            fx = make_max_ring_effects(w, h, pond->unit);
        pond->effects = st.effects_kind ? &fx : nullptr;
        full_pond->effects = st.effects_kind ? &fx : nullptr;

        int b = st.slot;
        bool force_full = prev_grid[b].empty();
        pond->drawDamageWithState(st.t, st.pal, px[b].data(), prev_grid[b], prev_water[b], &damage,
                                  force_full);

        if (std::strcmp(st.label, "identical") == 0 && !damage.empty()) {
            char buf[160];
            std::snprintf(buf, sizeof buf, "step %zu (identical): expected empty damage, got %zu rects",
                          idx, damage.size());
            return fail_scene(seq_name + "_identical", st.t, w, h, buf);
        }

        // 1. Validate every reported damage rectangle is strictly within the screen.
        for (size_t r = 0; r < damage.size(); r++) {
            const auto &d = damage[r];
            if (d.w <= 0 || d.h <= 0 || d.x < 0 || d.y < 0 || d.x + d.w > w || d.y + d.h > h) {
                char buf[200];
                std::snprintf(buf, sizeof buf,
                              "step %zu (%s): out-of-bounds damage rect[%zu] = {%d,%d,%d,%d} on %dx%d",
                              idx, st.label, r, d.x, d.y, d.w, d.h, w, h);
                return fail_scene(seq_name + "_" + st.label, st.t, w, h, buf);
            }
        }

        // 2. The incrementally updated buffer itself must always equal a fresh full redraw.
        std::vector<koi::Cell> dummy_prev;
        uint32_t dummy_water = ~0u;
        full_pond->drawDamageWithState(st.t, st.pal, full_buf.data(), dummy_prev, dummy_water,
                                       nullptr, true);
        if (px[b] != full_buf) {
            for (size_t i = 0; i < full_buf.size(); i++) {
                if (px[b][i] != full_buf[i]) {
                    int x = int(i % size_t(w)), y = int(i / size_t(w));
                    char buf[220];
                    std::snprintf(buf, sizeof buf,
                                  "step %zu (%s, slot %d): incremental buffer != full redraw at pixel (%d,%d) "
                                  "cell (%d,%d): expected #%06x actual #%06x",
                                  idx, st.label, b, x, y, x / pond->cw, y / pond->ch,
                                  full_buf[i] & 0xffffffu, px[b][i] & 0xffffffu);
                    return fail_scene(seq_name + "_buf_" + st.label, st.t, w, h, buf, &full_buf,
                                      &px[b]);
                }
            }
        }

        // 3. Compositor model: copy ONLY the reported damage rectangles into screen.
        for (const auto &d : damage) {
            for (int y = d.y; y < d.y + d.h; y++) {
                std::memcpy(&screen[size_t(y) * size_t(w) + size_t(d.x)],
                            &px[b][size_t(y) * size_t(w) + size_t(d.x)],
                            size_t(d.w) * sizeof(uint32_t));
            }
        }

        summary.total_frames++;
        long stale = 0;
        size_t first_bad = 0;
        for (size_t i = 0; i < screen.size(); i++) {
            if (screen[i] != px[b][i]) {
                if (stale == 0)
                    first_bad = i;
                stale++;
            }
        }
        if (stale > 0) {
            int x = int(first_bad % size_t(w)), y = int(first_bad / size_t(w));
            char buf[240];
            std::snprintf(buf, sizeof buf,
                          "step %zu (%s, slot %d): %ld stale screen pixels; first at (%d,%d) cell (%d,%d): "
                          "expected #%06x screen #%06x",
                          idx, st.label, b, stale, x, y, x / pond->cw, y / pond->ch,
                          px[b][first_bad] & 0xffffffu, screen[first_bad] & 0xffffffu);
            return fail_scene(seq_name + "_screen_" + st.label, st.t, w, h, buf, &px[b], &screen);
        }
    }
    return true;
}

static std::vector<DamageStep> build_rich_sequence(const std::vector<int> &slot_pattern,
                                                   bool include_resizes, int anim_frames) {
    std::vector<DamageStep> steps;
    auto slot_at = [&](size_t i) { return slot_pattern[i % slot_pattern.size()]; };
    size_t n = 0;

    // Sequential frames (clear)
    for (int f = 0; f < anim_frames; f++)
        steps.push_back({7.0 + f / 30.0, kPalRef, {koi::Weather::Clear, 1.0}, 0, slot_at(n++), 0, 0,
                         "clear_anim"});
    // Identical frame twice
    steps.push_back({7.0 + (anim_frames - 1) / 30.0, kPalRef, {koi::Weather::Clear, 1.0}, 0,
                     slot_at(n++), 0, 0, "identical"});
    // Skipped frames
    steps.push_back({12.4, kPalRef, {koi::Weather::Clear, 1.0}, 0, slot_at(n++), 0, 0, "skip_5s"});
    steps.push_back({45.9, kPalRef, {koi::Weather::Clear, 1.0}, 0, slot_at(n++), 0, 0, "skip_33s"});
    // Palette change (different water -> full redraw)
    steps.push_back({46.0, kPalAlt, {koi::Weather::Clear, 1.0}, 0, slot_at(n++), 0, 0, "pal_alt"});
    steps.push_back({46.0 + 1.0 / 30.0, kPalAlt, {koi::Weather::Clear, 1.0}, 0, slot_at(n++), 0, 0,
                     "pal_alt_next"});
    // Palette change with SAME water colour (non-full incremental update across all changed cells)
    steps.push_back({46.1, kPalRef, {koi::Weather::Clear, 1.0}, 0, slot_at(n++), 0, 0, "pal_ref"});
    steps.push_back({46.1, kPalSameWater, {koi::Weather::Clear, 1.0}, 0, slot_at(n++), 0, 0,
                     "pal_same_water"});
    steps.push_back({46.1 + 1.0 / 30.0, kPalRef, {koi::Weather::Clear, 1.0}, 0, slot_at(n++), 0, 0,
                     "pal_back_ref"});
    // Weather changes: Rain, Snow (modifies water tint), Breeze, density change, Clear
    for (int f = 0; f < anim_frames; f++)
        steps.push_back({20.0 + f / 30.0, kPalRef, {koi::Weather::Rain, 1.5}, 0, slot_at(n++), 0, 0,
                         "rain_anim"});
    for (int f = 0; f < 6; f++)
        steps.push_back({21.0 + f / 30.0, kPalRef, {koi::Weather::Snow, 1.2}, 0, slot_at(n++), 0, 0,
                         "snow_anim"});
    for (int f = 0; f < anim_frames; f++)
        steps.push_back({22.0 + f / 30.0, kPalRef, {koi::Weather::Breeze, 1.8}, 0, slot_at(n++), 0, 0,
                         "breeze_anim"});
    steps.push_back({22.5, kPalRef, {koi::Weather::Breeze, 0.25}, 0, slot_at(n++), 0, 0,
                     "breeze_low_dens"});
    steps.push_back({22.6, kPalRef, {koi::Weather::Clear, 1.0}, 0, slot_at(n++), 0, 0, "back_clear"});
    // Effects transitions
    steps.push_back({30.0, kPalRef, {koi::Weather::Clear, 1.0}, 1, slot_at(n++), 0, 0, "fx_rich_1"});
    steps.push_back({30.1, kPalRef, {koi::Weather::Clear, 1.0}, 1, slot_at(n++), 0, 0, "fx_rich_2"});
    steps.push_back({30.2, kPalRef, {koi::Weather::Rain, 1.0}, 2, slot_at(n++), 0, 0, "fx_max"});
    steps.push_back({30.3, kPalRef, {koi::Weather::Clear, 1.0}, 0, slot_at(n++), 0, 0, "fx_off"});

    if (include_resizes) {
        steps.push_back({31.0, kPalRef, {koi::Weather::Clear, 1.0}, 0, slot_at(n++), 1367, 769,
                         "resize_odd_laptop"});
        steps.push_back({31.1, kPalRef, {koi::Weather::Rain, 1.0}, 0, slot_at(n++), 0, 0,
                         "after_resize_1"});
        steps.push_back({31.2, kPalRef, {koi::Weather::Rain, 1.0}, 0, slot_at(n++), 0, 0,
                         "after_resize_2"});
        steps.push_back({32.0, kPalAlt, {koi::Weather::Snow, 1.0}, 1, slot_at(n++), 503, 311,
                         "resize_nonmult"});
        steps.push_back({32.1, kPalAlt, {koi::Weather::Breeze, 1.0}, 0, slot_at(n++), 0, 0,
                         "after_resize_3"});
        steps.push_back({32.2, kPalRef, {koi::Weather::Clear, 1.0}, 0, slot_at(n++), 1080, 1920,
                         "resize_portrait"});
        steps.push_back({32.3, kPalRef, {koi::Weather::Clear, 1.0}, 0, slot_at(n++), 0, 0,
                         "after_resize_4"});
    }
    return steps;
}

static bool run_damage_suite(bool exhaustive) {
    // tests/damage.cpp covers long steady playback across weather modes; keep
    // this suite focused on transitions (identical frames, skips, same-water
    // palette changes, effects, resizes, and non-multiple sizes).
    int anim_frames = exhaustive ? 20 : 4;

    // 1. Single buffer: MUST be 100% exact on both buffer and screen!
    DamageSummary single_sum;
    auto single_steps = build_rich_sequence({0}, true, anim_frames);
    if (!run_damage_sequence("dmg_single", 1920, 1080, single_steps, single_sum))
        return false;
    // Also single-buffer on a non-multiple size directly.
    auto odd_single = build_rich_sequence({0}, false, 8);
    if (!run_damage_sequence("dmg_single_odd", 503, 311, odd_single, single_sum))
        return false;
    std::printf("[PASS] single-buffer damage (%d frames, 0 stale pixels)\n", single_sum.total_frames);

    // 2. Two alternating buffers (0, 1, 0, 1, ...)
    DamageSummary multi_sum;
    auto alt_steps = build_rich_sequence({0, 1}, true, anim_frames);
    if (!run_damage_sequence("dmg_double_alt", 1920, 1080, alt_steps, multi_sum))
        return false;

    // 3. Irregular alternation (0, 1, 0, 0, 1, 1, 0)
    auto irreg_steps = build_rich_sequence({0, 1, 0, 0, 1, 1, 0}, true, anim_frames);
    if (!run_damage_sequence("dmg_double_irreg", 1920, 1080, irreg_steps, multi_sum))
        return false;

    // Damage is reported against the last frame shown, so the screen stays exact
    // whichever buffer is drawn.
    std::printf("[PASS] multi-buffer damage (%d frames, buffer exact, 0 stale screen pixels)\n",
                multi_sum.total_frames);
    return true;
}

// Deliverable 2c: guard pages & guard bands to catch any OOB write around pixel buffers.
struct GuardedBuffer {
    uint8_t *base = nullptr;
    size_t map_size = 0;
    size_t page_size = 0;
    uint32_t *pixels = nullptr;
    size_t pixel_bytes = 0;
    uint8_t *lead_band = nullptr;
    size_t lead_bytes = 0;
    uint8_t *trail_band = nullptr;
    size_t trail_bytes = 0;
    static constexpr uint8_t kCanary = 0xA5;

    bool init(int w, int h, bool align_end) {
        destroy();
        page_size = size_t(sysconf(_SC_PAGESIZE));
        pixel_bytes = size_t(w) * size_t(h) * sizeof(uint32_t);
        size_t data_pages = (pixel_bytes + page_size - 1) / page_size;
        size_t data_bytes = data_pages * page_size;
        map_size = (data_pages + 2) * page_size;
        void *p = mmap(nullptr, map_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED)
            return false;
        base = static_cast<uint8_t *>(p);
        // Protect leading and trailing guard pages.
        if (mprotect(base, page_size, PROT_NONE) != 0 ||
            mprotect(base + page_size + data_bytes, page_size, PROT_NONE) != 0) {
            destroy();
            return false;
        }
        uint8_t *rw = base + page_size;
        size_t slack = data_bytes - pixel_bytes;
        if (align_end) {
            // Buffer ends right at the trailing PROT_NONE page boundary.
            lead_band = rw;
            lead_bytes = slack;
            pixels = reinterpret_cast<uint32_t *>(rw + slack);
            trail_band = nullptr;
            trail_bytes = 0;
        } else {
            // Buffer starts right after the leading PROT_NONE page boundary.
            lead_band = nullptr;
            lead_bytes = 0;
            pixels = reinterpret_cast<uint32_t *>(rw);
            trail_band = rw + pixel_bytes;
            trail_bytes = slack;
        }
        if (lead_bytes)
            std::memset(lead_band, kCanary, lead_bytes);
        if (trail_bytes)
            std::memset(trail_band, kCanary, trail_bytes);
        return true;
    }

    bool verify_canaries(const char *label) const {
        for (size_t i = 0; i < lead_bytes; i++) {
            if (lead_band[i] != kCanary) {
                std::fprintf(stderr, "FAIL [%s]: leading guard band corrupted at byte %zu (got 0x%02x)\n",
                             label, i, lead_band[i]);
                return false;
            }
        }
        for (size_t i = 0; i < trail_bytes; i++) {
            if (trail_band[i] != kCanary) {
                std::fprintf(stderr, "FAIL [%s]: trailing guard band corrupted at byte %zu (got 0x%02x)\n",
                             label, i, trail_band[i]);
                return false;
            }
        }
        return true;
    }

    void destroy() {
        if (base) {
            munmap(base, map_size);
            base = nullptr;
        }
        pixels = nullptr;
    }
    ~GuardedBuffer() { destroy(); }
};

static bool run_guard_suite() {
    const SizeSpec sizes[] = {
        {1920, 1080, "1080p"},
        {1919, 1079, "odd_1080p"},
        {1367, 769, "odd_laptop"},
        {503, 311, "nonmult_med"},
        {73, 59, "nonmult_small"},
        {17, 19, "tiny_17x19"},
        {1080, 1920, "portrait"},
        {2560, 1440, "1440p"},
    };
    int checks = 0;
    for (const auto &sz : sizes) {
        koi::Pond pond(sz.w, sz.h);
        auto fx = make_rich_effects(sz.w, sz.h, pond.unit, 5.0);
        for (bool align_end : {true, false}) {
            GuardedBuffer gb;
            if (!gb.init(sz.w, sz.h, align_end)) {
                std::fprintf(stderr, "FAIL: mmap guard buffer failed for %s\n", sz.label);
                return false;
            }
            std::vector<koi::Cell> prev;
            uint32_t prev_w = ~0u;
            std::vector<koi::DamageRect> dmg;

            // Full draw with rain + rich effects
            pond.weather = {koi::Weather::Rain, 2.0};
            pond.effects = &fx;
            pond.drawDamageWithState(5.0, kPalRef, gb.pixels, prev, prev_w, &dmg, true);
            if (!gb.verify_canaries(sz.label))
                return false;

            // Incremental draw with snow + alt palette
            pond.weather = {koi::Weather::Snow, 2.0};
            pond.effects = nullptr;
            pond.drawDamageWithState(5.2, kPalAlt, gb.pixels, prev, prev_w, &dmg, false);
            if (!gb.verify_canaries(sz.label))
                return false;

            // Incremental draw with breeze (same palette -> partial update)
            pond.weather = {koi::Weather::Breeze, 2.0};
            pond.drawDamageWithState(5.4, kPalAlt, gb.pixels, prev, prev_w, &dmg, false);
            if (!gb.verify_canaries(sz.label))
                return false;

            checks++;
        }
    }
    std::printf("[PASS] guard-page & canary bounds (%d guarded runs)\n", checks);
    return true;
}

// Deliverable 3: Committed golden PNGs with cross-compiler/libm tolerance.
// All scenes use the baked 7x12 glyph atlas (fixed={7,12} on scaled sizes)
// so glyph rasterisation does not vary across host Cairo/FreeType versions.
struct GoldenPngCase {
    const char *filename;
    int w, h;
    koi::Pond::CellSize fixed;
    double t;
    const uint32_t *pal;
    koi::Weather weather;
    bool rich_effects;
};

static const GoldenPngCase kGoldenCases[] = {
    {"tests/golden/clear_1080p.png", 1920, 1080, {0, 0}, 4.25, kPalRef, {koi::Weather::Clear, 1.0}, false},
    {"tests/golden/rain_960x540.png", 960, 540, {7, 12}, 17.5, kPalRef, {koi::Weather::Rain, 1.5}, false},
    {"tests/golden/snow_portrait.png", 540, 960, {7, 12}, 31.0, kPalAlt, {koi::Weather::Snow, 1.2}, false},
    {"tests/golden/breeze_effects.png", 960, 540, {7, 12}, 52.3, kPalRef, {koi::Weather::Breeze, 1.0}, true},
};

static void render_golden_case(const GoldenPngCase &gc, std::vector<uint32_t> &out) {
    koi::Pond pond(gc.w, gc.h, true, true, gc.fixed);
    pond.weather = gc.weather;
    koi::EffectFrame fx{};
    if (gc.rich_effects) {
        fx = make_rich_effects(gc.w, gc.h, pond.unit, gc.t);
        pond.effects = &fx;
    }
    out.assign(size_t(gc.w) * size_t(gc.h), 0);
    std::vector<koi::Cell> prev;
    uint32_t prev_w = ~0u;
    pond.drawDamageWithState(gc.t, gc.pal, out.data(), prev, prev_w, nullptr, true);
}

static bool update_golden_pngs() {
    mkdir("tests/golden", 0755);
    for (const auto &gc : kGoldenCases) {
        std::vector<uint32_t> px;
        render_golden_case(gc, px);
        if (!pngtest::write_xrgb_png(gc.filename, gc.w, gc.h, px.data())) {
            std::fprintf(stderr, "FAIL: could not write %s\n", gc.filename);
            return false;
        }
        std::printf("wrote %s\n", gc.filename);
    }
    return true;
}

static bool run_golden_png_suite() {
    // Tolerance covers minor 1-ULP libm trig differences across glibc/GCC versions
    // (e.g. Ubuntu 24.04 GCC 13 vs GCC 16), while catching any visible change.
    constexpr double kMaxBadPixelFrac = 0.002; // <= 0.2% of pixels with >2 channel delta
    constexpr double kMaxMeanAbsDiff = 0.5;    // <= 0.5 mean per-channel delta

    int checked = 0;
    for (const auto &gc : kGoldenCases) {
        int w = 0, h = 0;
        std::vector<uint32_t> expected;
        if (!pngtest::read_xrgb_png(gc.filename, w, h, expected)) {
            std::fprintf(stderr, "FAIL: missing or invalid golden PNG %s (run --update-golden)\n",
                         gc.filename);
            return false;
        }
        if (w != gc.w || h != gc.h) {
            std::fprintf(stderr, "FAIL: %s dims %dx%d != expected %dx%d\n", gc.filename, w, h, gc.w,
                         gc.h);
            return false;
        }
        std::vector<uint32_t> actual;
        render_golden_case(gc, actual);

        size_t total = actual.size();
        size_t diff_any = 0, diff_gt2 = 0;
        int max_ch_diff = 0;
        uint64_t sum_abs = 0;
        size_t first_bad = total;
        for (size_t i = 0; i < total; i++) {
            uint32_t e = expected[i] & 0xffffffu;
            uint32_t a = actual[i] & 0xffffffu;
            if (e != a) {
                diff_any++;
                int dr = std::abs(int((e >> 16) & 255u) - int((a >> 16) & 255u));
                int dg = std::abs(int((e >> 8) & 255u) - int((a >> 8) & 255u));
                int db = std::abs(int(e & 255u) - int(a & 255u));
                int m = std::max({dr, dg, db});
                sum_abs += uint64_t(dr + dg + db);
                if (m > max_ch_diff)
                    max_ch_diff = m;
                if (m > 2) {
                    if (first_bad == total)
                        first_bad = i;
                    diff_gt2++;
                }
            }
        }
        double frac = double(diff_gt2) / double(total);
        double mean_abs = double(sum_abs) / double(total * 3);
        if (frac > kMaxBadPixelFrac || mean_abs > kMaxMeanAbsDiff) {
            int px = int(first_bad % size_t(w)), py = int(first_bad / size_t(w));
            char buf[260];
            std::snprintf(buf, sizeof buf,
                          "golden PNG mismatch (%s): diff_any=%zu diff_gt2=%zu (%.4f%% > %.2f%%) "
                          "mean_abs=%.4f max_ch=%d first_bad=(%d,%d)",
                          gc.filename, diff_any, diff_gt2, frac * 100.0, kMaxBadPixelFrac * 100.0,
                          mean_abs, max_ch_diff, px, py);
            return fail_scene(gc.filename, gc.t, w, h, buf, &expected, &actual);
        }
        checked++;
    }
    std::printf("[PASS] committed golden PNGs (%d images)\n", checked);
    return true;
}

} // namespace

int main(int argc, char **argv) {
    bool exhaustive = false;
    bool update_golden = false;
    for (int i = 1; i < argc; i++) {
        if (std::strcmp(argv[i], "--exhaustive") == 0)
            exhaustive = true;
        else if (std::strcmp(argv[i], "--update-golden") == 0)
            update_golden = true;
        else {
            std::fprintf(stderr, "Usage: %s [--exhaustive] [--update-golden]\n", argv[0]);
            return 2;
        }
    }

    if (update_golden)
        return update_golden_pngs() ? 0 : 1;

    if (!run_reference_suite(exhaustive))
        return 1;
    if (!run_damage_suite(exhaustive))
        return 1;
    if (!run_guard_suite())
        return 1;
    if (!run_golden_png_suite())
        return 1;
    return 0;
}
