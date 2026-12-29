// Browser adapter for the same character grid the wallpaper composes.
#define KOI_TEXT_ONLY
#include "effects.hpp"
#include "glyph_atlas.hpp"
#include "palettes.hpp"
#include <memory>

using namespace koi;

namespace {
std::unique_ptr<Pond> pond;
Interactions input;
EffectSettings settings;
uint32_t colors[Eye + 1];
std::vector<uint32_t> pixels;
// Exposed as groups of four 32-bit coordinates in pond.js.
static_assert(sizeof(DamageRect) == 4 * sizeof(int32_t));
std::vector<DamageRect> dirty;

// Each bit selects a row of the atlas containing ink. Empty cells use mask zero.
constexpr auto inkRows() {
    std::array<unsigned, 128> rows{};
    for (int ch = 33; ch <= 126; ++ch)
        for (int j = 0; j < kAtlasH; ++j)
            for (int k = 0; k < kAtlasW; ++k)
                if (kGlyphAtlas7x12[((ch - 33) * kAtlasH + j) * kAtlasW + k])
                    rows[ch] |= 1u << j;
    return rows;
}
constexpr auto ink = inkRows();

uint32_t rgba(uint32_t rgb) {
    return 0xff000000 | ((rgb & 255) << 16) | (rgb & 0xff00) | (rgb >> 16);
}
} // namespace

extern "C" {
void resize(int width, int height) {
    pond = std::make_unique<Pond>(width, height, true, true, Pond::CellSize{kAtlasW, kAtlasH});
    input = {};
    settings.follow = settings.click.enabled = true;
    pond->effects = &input.frame;
    pixels.resize(pond->cols * kAtlasW * pond->rows * kAtlasH);
}

void configure(int palette, int weather, int light, bool chase) {
    pond->weather.mode = Weather::Mode(weather);
    if (settings.chase != chase)
        input.start = -1;
    settings.chase = chase;
    // Day uses the source palette verbatim. Optional lighting changes ink
    // before composition so reflections, snow and rings inherit the colours.
    constexpr uint32_t tint[] = {0, 0xffb895, 0xcc6993, 0x426ab9};
    constexpr uint32_t water[] = {0, 0x633945, 0x311932, 0x03091e};
    for (int i = 0; i <= Eye; ++i) {
        colors[i] = palettes[palette][i];
        if (light)
            colors[i] = i == Water ? mix(colors[i], water[light], .55)
                                   : mix(colors[i], tint[light], light == 3 ? .32 : .15);
    }
}

void pointer(double x, double y, double time, bool press) {
    input.point({x, y}, time);
    if (press)
        input.click(settings, {x, y}, time);
}

const Cell *frame(double time) {
    input.update(*pond, settings, time, time);
    pond->compose(time, colors);
    return pond->grid.data();
}

// A changed glyph can leave ink outside its replacement, including when
// a fish moves away. Redraw the union of their rows, even for an empty cell.
const uint32_t *paint() {
    const auto bg = pond->pal[Water];
    const auto water = rgba(bg);
    const int stride = pond->cols * kAtlasW;
    const bool full = pond->old_water != bg;
    pond->previous.resize(pond->grid.size());
    dirty.clear();
    if (full) {
        std::fill(pixels.begin(), pixels.end(), water);
        dirty.push_back({0, 0, stride, pond->rows * kAtlasH});
    }
    for (int y = 0; y < pond->rows; ++y) {
        // One Canvas call per span. Bridge small gaps to amortise the call,
        // then trim blank scanlines above and below the whole span.
        constexpr int maxGap = 5;
        int left = 0, end = 0;
        unsigned touched = 0;
        auto flush = [&] {
            if (!touched)
                return;
            int first = __builtin_ctz(touched);
            int last = 32 - __builtin_clz(touched);
            dirty.push_back({left * kAtlasW, y * kAtlasH + first, (end - left) * kAtlasW, last - first});
            touched = 0;
        };
        for (int x = 0; x < pond->cols; ++x) {
            const int i = y * pond->cols + x;
            const Cell cell = pond->grid[i], prev = pond->previous[i];
            if (!full && cell == prev)
                continue;
            pond->previous[i] = cell;
            auto *dst = pixels.data() + y * kAtlasH * stride + x * kAtlasW;
            const auto fg = rgba(cell.rgb);
            const unsigned rows = ink[unsigned(cell.ch)];
            unsigned clear = full ? 0 : ink[unsigned(prev.ch)] & ~rows;
            if (!full) {
                if (x - end > maxGap)
                    flush();
                if (!touched)
                    left = x;
                end = x + 1;
                touched |= rows | clear;
            }
            while (clear) {
                int j = __builtin_ctz(clear);
                clear &= clear - 1;
                std::fill_n(dst + j * stride, kAtlasW, water);
            }
            for (unsigned mask = rows; mask; mask &= mask - 1) {
                int j = __builtin_ctz(mask);
                auto *alpha = kGlyphAtlas7x12 + ((cell.ch - 33) * kAtlasH + j) * kAtlasW;
                for (int k = 0; k < kAtlasW; ++k) {
                    unsigned a = alpha[k];
                    dst[j * stride + k] = 0xff000000 | mix256(water, fg, a + (a >> 7));
                }
            }
        }
        flush();
    }
    pond->old_water = bg;
    return pixels.data();
}

const DamageRect *damage() { return dirty.data(); }
int damageCount() { return int(dirty.size()); }
}
