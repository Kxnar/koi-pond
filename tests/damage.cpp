// The compositor redraws only what it is told has changed. Play its part with a
// plain copy, and check that the screen always ends up equal to the buffer.
#include "pond.hpp"
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <malloc.h>
#include <random>
#include <thread>

using namespace koi;

static const uint32_t colors[] = {0x19191b, 0x304849, 0x496464, 0x203024, 0x467042, 0x619459,
                                  0x385c39, 0xb58acb, 0xebddf6, 0xefbb57, 0xe5ded5, 0xdf4834,
                                  0xa83a29, 0xefb449, 0xc88025, 0xa5a4a2, 0xb9b4ad, 0x100f13};

// The cheapest cover made of horizontal bands, found by trying every split.
static int bestCost(const DamageCover &cover) {
    const CellMask &mask = cover.mask;
    std::vector<int> best(mask.rows + 1, 1 << 30);
    std::vector<uint64_t> band(mask.words);
    best[0] = 0;
    for (int top = 0; top < mask.rows; top++) {
        std::fill(band.begin(), band.end(), 0);
        for (int y = top; y < mask.rows; y++) {
            for (int i = 0; i < mask.words; i++)
                band[i] |= mask.row(y)[i];
            best[y + 1] = std::min(best[y + 1], best[top] + cover.price(band.data(), y - top + 1));
        }
    }
    return best[mask.rows];
}

// Return the cost of the cover, after checking that it is complete and disjoint.
static int checkCover(DamageCover &cover) {
    const CellMask &mask = cover.mask;
    std::vector<int> hits(size_t(mask.cols) * mask.rows);
    int cost = 0;
    cover.cover([&](int x, int y, int w, int h) {
        assert(x >= 0 && y >= 0 && w > 0 && h > 0 && x + w <= mask.cols && y + h <= mask.rows);
        cost += cover.rect_cost + w * h;
        for (int j = y; j < y + h; j++)
            for (int i = x; i < x + w; i++)
                hits[size_t(j) * mask.cols + i]++;
    });
    for (int y = 0; y < mask.rows; y++)
        for (int x = 0; x < mask.cols; x++) {
            int n = hits[size_t(y) * mask.cols + x];
            assert(n <= 1);
            assert(n || !(mask.row(y)[x >> 6] >> (x & 63) & 1));
        }
    return cost;
}

static void randomMasks() {
    std::mt19937 random(7);
    for (int run = 0; run < 400; run++) {
        // Include widths that end on, just before and just after a word.
        int cols = run % 5 == 0 ? 64 * (1 + run % 3) : 1 + int(random() % 200), rows = 1 + int(random() % 24);
        std::vector<Cell> before(size_t(cols) * rows, Cell{0x19191b, ' '}), after = before;
        unsigned density = run % 4 == 0 ? 1 : 2 + random() % 60;
        for (auto &cell : after)
            if (random() % density == 0)
                cell.rgb = 0xffffff;
        DamageCover cover;
        cover.rect_cost = int(random() % 100);
        cover.mask.compare(before.data(), after.data(), cols, rows);
        for (int y = 0; y < rows; y++)
            for (int x = 0; x < cols; x++)
                assert((cover.mask.row(y)[x >> 6] >> (x & 63) & 1) == (after[size_t(y) * cols + x] != before[0]));
        assert(checkCover(cover) >= bestCost(cover));
    }
}

static void playback(int w, int h, const char *mode, const std::vector<int> &order) {
    Pond pond(w, h), whole(w, h);
    pond.weather.setMode(mode);
    whole.weather.setMode(mode);
    size_t size = size_t(w) * h;
    std::vector<uint32_t> buffer[2]{std::vector<uint32_t>(size), std::vector<uint32_t>(size)};
    std::vector<uint32_t> screen(size), redraw(size);
    std::vector<Cell> grids[2];
    uint32_t water[2]{~0u, ~0u}, palette[Eye + 1];
    std::copy_n(colors, Eye + 1, palette);
    std::vector<DamageRect> damage;
    double cost = 0, best = 0;
    for (int frame = 0; frame < 90; frame++) {
        int b = order[size_t(frame) % order.size()];
        if (frame == 40)
            palette[Scarlet] = 0x44aaff;
        if (frame == 60)
            palette[Water] = 0x101418;
        double t = 7 + frame / 30. + (frame > 70 ? 20 : 0);
        // The second buffer appears late, as it does on the desktop.
        pond.drawDamageWithState(t, palette, buffer[b].data(), grids[b], water[b], &damage);
        for (const auto &r : damage) {
            assert(r.x >= 0 && r.y >= 0 && r.w > 0 && r.h > 0 && r.x + r.w <= w && r.y + r.h <= h);
            for (int y = r.y; y < r.y + r.h; y++)
                std::copy_n(&buffer[b][size_t(y) * w + r.x], r.w, &screen[size_t(y) * w + r.x]);
        }
        assert(screen == buffer[b]);
        std::vector<Cell> none;
        uint32_t unset = ~0u;
        whole.drawDamageWithState(t, palette, redraw.data(), none, unset, nullptr);
        assert(redraw == buffer[b]);
        if (damage.size() > 1) {
            cost += checkCover(pond.cover);
            best += bestCost(pond.cover);
        }
    }
    assert(cost <= 1.08 * best);
    std::printf("%dx%d %-6s cover costs %.1f%% more than the best\n", w, h, mode, 100 * (cost / best - 1));
}

// The two overlapping stores must agree in the middle and stop at the
// edge, even when the last cell has fewer pixels than the width of a glyph.
static void narrowGlyphs() {
#if defined(__x86_64__)
    if (!useAvx2())
        return;
    constexpr uint32_t water = 0x912438, guard = 0xdeadbeef;
    for (int cw = 3; cw <= 9; ++cw) {
        for (int last = 1; last <= cw; ++last) {
            Pond pond(3 * cw + last, 12, false, false, {cw, 12});
            pond.prepareGlyphs(true);
            // Draw a full cell and a clipped one. Leave their neighbours untouched.
            const int changed[] = {1, 3};
            std::vector<uint32_t> pixels(pond.w * pond.h + 8, guard);
            for (int y = 0; y < pond.h; ++y)
                for (int x : changed)
                    std::fill_n(&pixels[y * pond.w + x * cw], x == 1 ? cw : last, water);
            auto expected = pixels;
            Cell prev[4]{}, next[4]{};
            for (int c = 33; c <= 127; ++c) {
                // Replace each mark with the next, then erase the last one.
                next[1] = next[3] = c == 127 ? Cell{} : Cell{0x38fed1, char(c)};
                for (int y = 0; y < pond.h; ++y) {
                    for (int x : changed) {
                        for (int i = 0; i < (x == 1 ? cw : last); ++i) {
                            const unsigned a = next[x].ch ? pond.glyphRow(next[x].ch, y)[i] : 0;
                            expected[y * pond.w + x * cw + i] = mix256(water, next[x].rgb, a + (a >> 7));
                        }
                    }
                }
                pond.blitRowCellsAvx2(pixels.data(), 0, pond.h, water, false, next, prev, changed, 2);
                assert(pixels == expected);
                prev[1] = prev[3] = next[1];
            }
        }
    }
#endif
}

// Rebuilding the same glyph size must not strand a fresh font cache on
// every resize. Measure live allocations after destroying each pond.
static void resizeGlyphs() {
    // A tiny font can have different hinting settings from a larger one.
    // It should look the same after a resize as it does on a cold start.
    Pond cold(800, 600, false, false), large(2560, 1440, false, false), small(800, 600, false, false);
    cold.prepareGlyphs();
    large.prepareGlyphs(true);
    small.prepareGlyphs(true);
    assert(cold.glyph_buf == small.glyph_buf);
#ifdef __GLIBC__
#if __GLIBC_PREREQ(2, 33)
    auto draw = [](int width) {
        Pond pond(width, 600, false, false);
        pond.prepareGlyphs(true);
    };
    draw(800);
    draw(801);
    const auto before = mallinfo2().uordblks;
    for (int i = 0; i < 48; ++i)
        draw(800 + i % 2);
    // Allow for lazy font setup and allocator caches after warmup.
    assert(mallinfo2().uordblks < before + 4 * 1024 * 1024);
#endif
#endif
}

int main() {
    resizeGlyphs();
    narrowGlyphs();
    randomMasks();
    std::vector<std::thread> modes;
    for (const char *mode : Weather::names)
        modes.emplace_back([mode] {
            playback(1920, 1080, mode, {0});
            playback(1366, 768, mode, {0, 1});
            playback(1080, 1920, mode, {0, 1, 0, 0, 1, 1, 0});
        });
    for (auto &mode : modes)
        mode.join();
}
