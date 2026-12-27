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

// ImageData is RGBA. Reuse the desktop's atlas and blend arithmetic, writing
// only changed cells, including those vacated since the last frame.
const uint32_t *paint() {
    const auto bg = pond->pal[Water];
    const int stride = pond->cols * kAtlasW;
    const bool full = pond->old_water != bg;
    pond->previous.resize(pond->grid.size());
    for (int y = 0; y < pond->rows; ++y) {
        for (int x = 0; x < pond->cols; ++x) {
            const int i = y * pond->cols + x;
            const Cell cell = pond->grid[i];
            if (!full && cell == pond->previous[i])
                continue;
            pond->previous[i] = cell;
            auto *dst = pixels.data() + y * kAtlasH * stride + x * kAtlasW;
            if (!cell.ch) {
                for (int j = 0; j < kAtlasH; ++j)
                    std::fill_n(dst + j * stride, kAtlasW, rgba(bg));
                continue;
            }
            auto *mask = kGlyphAtlas7x12 + (cell.ch - 33) * kAtlasW * kAtlasH;
            for (int j = 0; j < kAtlasH; ++j)
                for (int k = 0; k < kAtlasW; ++k) {
                    unsigned a = *mask++;
                    dst[j * stride + k] = rgba(mix256(bg, cell.rgb, a + (a >> 7)));
                }
        }
    }
    pond->old_water = bg;
    return pixels.data();
}
}
