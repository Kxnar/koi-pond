#pragma once
// Choose which rectangles of a frame to report as changed.
#include "scene.hpp"
#ifdef __SSE2__
#include <emmintrin.h>
#endif

namespace koi {
struct DamageRect {
    int x, y, w, h;
};

// One bit per cell that differs, with each row padded to whole words.
struct CellMask {
    int cols = 0, rows = 0, words = 0;
    std::vector<uint64_t> bits;

    uint64_t *row(int y) { return bits.data() + size_t(y) * words; }
    const uint64_t *row(int y) const { return bits.data() + size_t(y) * words; }

    void compare(const Cell *a, const Cell *b, int width, int height) {
        cols = width;
        rows = height;
        words = (cols + 63) / 64;
        bits.assign(size_t(words) * rows, 0);
        for (int y = 0; y < rows; y++, a += cols, b += cols) {
            uint64_t *out = row(y);
            int x = 0;
#ifdef __SSE2__
            for (; x + 16 <= cols; x += 16) {
                auto same = [&](int i) {
                    return _mm_cmpeq_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i *>(a + x + i)),
                                           _mm_loadu_si128(reinterpret_cast<const __m128i *>(b + x + i)));
                };
                __m128i all = _mm_packs_epi16(_mm_packs_epi32(same(0), same(4)),
                                              _mm_packs_epi32(same(8), same(12)));
                out[x >> 6] |= uint64_t(~_mm_movemask_epi8(all) & 0xffff) << (x & 63);
            }
#endif
            for (; x < cols; x++)
                out[x >> 6] |= uint64_t(a[x] != b[x]) << (x & 63);
        }
    }
};

// Compositors copy and redraw damaged areas rectangle by rectangle, so a cover
// has two costs: its area, and a fixed price for every rectangle. Overlapping
// rectangles are split into horizontal bands on arrival, which multiplies their
// number, so build bands here instead. Within a band, joining two spans is worth
// it when filling the gap costs less than another rectangle.
struct DamageCover {
    struct Span {
        int x0, x1;
    };

    // Price of one rectangle, in cells of area. See bench/README.md.
    int rect_cost = 46;
    CellMask mask;
    std::vector<uint64_t> band, wider;

    // Call emit(x0, x1) for each span of a band and return its total cost.
    template <class Emit> int spans(const uint64_t *row, int height, Emit emit) const {
        int cost = 0, x0 = -1, x1 = -1;
        auto finish = [&] {
            if (x0 >= 0) {
                cost += rect_cost + (x1 - x0) * height;
                emit(x0, x1);
            }
        };
        for (int i = 0; i < mask.words; i++) {
            for (uint64_t m = row[i]; m;) {
                int start = __builtin_ctzll(m);
                uint64_t rest = ~(m >> start); // Zero only for a full word.
                int len = std::min(64 - start, rest ? __builtin_ctzll(rest) : 64);
                int a = i * 64 + start, b = a + len;
                if (x0 >= 0 && (a - x1) * height <= rect_cost) {
                    x1 = b;
                } else {
                    finish();
                    x0 = a;
                    x1 = b;
                }
                m = start + len == 64 ? 0 : m & (~0ull << (start + len));
            }
        }
        finish();
        return cost;
    }
    int price(const uint64_t *row, int height) const {
        return spans(row, height, [](int, int) {});
    }

    // Cover every set bit of the mask. Extend a band by the next row while that
    // costs no more than starting a new one. This stays within a few percent of
    // the best banded cover (tests/damage.cpp) at a small fraction of its price.
    template <class Emit> void cover(Emit emit) {
        band.assign(mask.words, 0);
        wider.resize(mask.words);
        int top = 0, height = 0, cost = 0;
        auto finish = [&] {
            if (height)
                spans(band.data(), height, [&](int x0, int x1) { emit(x0, top, x1 - x0, height); });
            height = 0;
        };
        for (int y = 0; y < mask.rows; y++) {
            const uint64_t *row = mask.row(y);
            int alone = price(row, 1);
            if (!alone) {
                finish();
                continue;
            }
            if (height) {
                for (int i = 0; i < mask.words; i++)
                    wider[i] = band[i] | row[i];
                int joined = price(wider.data(), height + 1);
                if (joined <= cost + alone) {
                    band.swap(wider);
                    cost = joined;
                    height++;
                    continue;
                }
                finish();
            }
            band.assign(row, row + mask.words);
            top = y;
            height = 1;
            cost = alone;
        }
        finish();
    }
};
} // namespace koi
