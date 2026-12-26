// The lock and both desktop backends sample this same, stateless weather layer.
#define KOI_TEXT_ONLY
#include "pond.hpp"
#include <cassert>

using namespace koi;

static constexpr uint32_t colors[Eye + 1] = {
    0x19191b, 0x304849, 0x496464, 0x203024, 0x467042, 0x619459, 0x385c39, 0xb58acb, 0xebddf6,
    0xefbb57, 0xe5ded5, 0xdf4834, 0xa83a29, 0xefb449, 0xc88025, 0xa5a4a2, 0xb9b4ad, 0x100f13};

static void checkLayer(int cols, int rows) {
    auto layer = [&](Weather weather, double t) {
        std::vector<Cell> cells(cols * rows);
        weather.draw(t, cols, rows, colors, [&](int idx, Cell c) {
            assert(idx >= 0 && idx < cols * rows);
            assert(c.ch >= 33 && c.ch < 127 && c.rgb <= 0xffffff);
            cells[idx] = c;
        });
        return cells;
    };
    assert(layer({}, 0) == std::vector<Cell>(cols * rows));
    for (auto mode : {Weather::Rain, Weather::Snow, Weather::Breeze}) {
        Weather weather{mode, 2};
        auto first = layer(weather, .5);
        assert(first != layer(weather, 1.5));
        assert(first == layer(weather, .5));
        assert(first != layer({mode, .25}, .5));
    }
}

// Compare successive frames against a fresh scalar pond. Change each wave
// color separately so a stale blend table cannot pass on both paths.
static void checkWaves(int w, int h) {
    Pond pond(w, h);
    uint32_t palette[Eye + 1];
    std::copy_n(colors, Eye + 1, palette);
    constexpr uint32_t pairs[][2] = {{colors[Water], colors[Wave]}, {colors[Water], 0xff0055},
                                     {0xf0ff01, 0xff0055}, {colors[Water], colors[Wave]}};
    for (const auto &[water, wave] : pairs) {
        palette[Water] = water;
        palette[Wave] = wave;
        Pond scalar(w, h);
        for (double t : {0., .5, 16.5, 47.5}) {
            pond.compose(t, palette);
            forcePortableDispatch() = true;
            scalar.compose(t, palette);
            forcePortableDispatch() = false;
            assert(pond.grid == scalar.grid);
        }
    }
}

int main() {
    checkWaves(1919, 1079);
    checkWaves(503, 311);
    checkLayer(275, 90);
    checkLayer(155, 160);
    Pond pond(1920, 1080);
    assert(pond.weather.mode == Weather::Clear && !pond.weather.setMode("invalid"));
    pond.compose(.5, colors);
    auto clear = pond.grid;

    assert(pond.weather.setMode("snow"));
    pond.compose(.5, colors);
    assert(pond.pal[Water] != colors[Water]);
    size_t frosted = 0;
    for (auto &s : pond.lily_specs) {
        if (s.role_b == Pollen || s.role_b == Pearl || s.role_b == Violet)
            assert(pond.grid[s.idx].ch == clear[s.idx].ch);
        else if (pond.grid[s.idx] != clear[s.idx])
            ++frosted;
    }
    assert(frosted > pond.lily_specs.size() / 2);

    // Rain leaves the lilies untouched and doesn't compete for splash slots.
    EffectFrame fx{};
    fx.musicEnabled = true;
    fx.count = 4;
    for (int i = 0; i < fx.count; ++i)
        fx.rings[i] = {{960, 540}, 50. + i * 30, 1};
    pond.effects = &fx;
    assert(pond.weather.setMode("rain"));
    pond.compose(.5, colors);
    for (auto &s : pond.lily_specs)
        assert(pond.grid[s.idx] == clear[s.idx]);
    for (int i = 0; i < fx.count; ++i)
        assert(pond.waterRing(i, .5).radius == fx.rings[i].radius);
    assert(std::count_if(pond.grid.begin(), pond.grid.end(), [](Cell c) { return c.ch == '('; }) > 30);

    pond.effects = nullptr;
    assert(pond.weather.setMode("clear"));
    pond.compose(.5, colors);
    assert(pond.grid == clear);
}
