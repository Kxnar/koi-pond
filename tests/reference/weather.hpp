// Frozen scalar reference renderer from commit 581a892.
// Test-only: never ship in any binary or modify when optimising the live renderer.
#pragma once
#include "scene.hpp"

// Sample the pond clock directly. A paused pond, a new lock process and a
// settings preview can all draw the same scene without a particle history.
namespace koi_ref {
struct Weather {
    enum Mode { Clear, Rain, Snow, Breeze } mode = Clear;
    double density = 1;

    static constexpr const char *names[] = {"clear", "rain", "snow", "breeze"};
    bool setMode(const char *name) {
        for (int i = Clear; i <= Breeze; ++i)
            if (!std::strcmp(name, names[i])) {
                mode = Mode(i);
                return true;
            }
        return false;
    }

    static uint32_t frost(const uint32_t *pal) { return mix(pal[Pearl], 0xcceaff, .68); }

    // Keep the flower, leaf slit and veins legible through a drift. The baked
    // shading faces the light, so snow gathers on top and breaks up at the lip.
    static Cell snowCap(Cell leaf, Ink role, double shade, int x, int y, const uint32_t *pal) {
        if (role != Pad && role != Vein && role != Rim)
            return leaf;
        double grain = hash(x, y);
        double cover = shade + .13 * fsin(x * .59 + y * .84) + .18 * (grain - .5);
        if (role == Vein)
            return {mix(leaf.rgb, frost(pal), .52 * cover), leaf.ch};
        if (role == Rim)
            return {mix(leaf.rgb, frost(pal), clamp((cover - .58) * 2.2)), 'o'};
        if (cover < .115)
            return leaf;
        double light = clamp((cover - .06) * 1.32);
        char mark = grain > .88 ? '*' : ":+ooOO%@"[int(7 * light)];
        return {mix(leaf.rgb, frost(pal), .36 + .64 * light), mark};
    }

    template<class Plot>
    void draw(double t, int cols, int rows, const uint32_t *pal, Plot plot) const {
        if (mode == Clear)
            return;
        // Work in cells. Cap unusually wide displays and very small previews.
        double amount = density * std::clamp(double(cols) * rows / (275 * 90), .1, 2.);
        auto put = [&](int x, int y, char mark, uint32_t color, double light) {
            if (x >= 0 && x < cols && y >= 0 && y < rows)
                plot(y * cols + x, Cell{mix(pal[Water], color, light), mark});
        };
        switch (mode) {
        case Rain: rain(t, cols, rows, pal, int(125 * amount), put); break;
        case Snow: snow(t, cols, rows, pal, int(310 * amount), put); break;
        case Breeze: breeze(t, cols, rows, pal, int(12 * amount) + 1, put); break;
        case Clear: break;
        }
    }

    template<class Put>
    static void rain(double t, int cols, int rows, const uint32_t *pal, int count, Put put) {
        uint32_t silver = mix(pal[Glint], frost(pal), .52);
        for (int i = 0; i < count; ++i) {
            // A streak and the ripple it makes share one landing point.
            double cycle = t / (1.05 + .45 * hash(i, 8)) + hash(i, 77);
            int seed = int(std::fmod(cycle, 1e8));
            int x = int(cols * hash(i, seed + 35));
            int y = int(rows * hash(i, seed + 87));
            double age = (fract(cycle) - .36) / .64;
            double strength = .54 + .46 * hash(i, seed + 9);
            if (age < 0) {
                int dy = int(-age * 56);
                for (int j = 0; j < 3; ++j)
                    put(x + dy + j, y - dy - j, '/', silver, strength * (.94 - .31 * j));
                continue;
            }
            if (age < .085) {
                put(x, y, 'v', silver, strength);
                put(x - 1, y, '\'', silver, .7 * strength);
                put(x + 1, y, '\'', silver, .7 * strength);
                continue;
            }
            // Trace just the two arcs of each ring. A fainter second crest
            // follows larger drops as the first crest spreads out.
            double r = .8 + (3.4 + 2.8 * strength) * age * (1.5 - .5 * age);
            double light = strength * (1 - age * age);
            int edge = int(r + .5);
            auto ring = [&](int k, double brightness) {
                put(x - k, y, '(', silver, brightness);
                put(x + k, y, ')', silver, brightness);
                for (int dx = 1 - k; dx < k; ++dx) {
                    double v = .31 * std::sqrt(k * k - dx * dx);
                    int dy = std::max(1, int(v + .5));
                    bool tip = abs(dx) == k - 1 || v < dy - .38;
                    put(x + dx, y - dy, tip ? '.' : '-', silver, .76 * brightness);
                    put(x + dx, y + dy, tip ? '\'' : '-', silver, brightness);
                }
            };
            if (edge >= 5 && strength > .75)
                ring(edge - 3, .45 * light);
            ring(edge, light);
        }
    }

    template<class Put>
    static void snow(double t, int cols, int rows, const uint32_t *pal, int count, Put put) {
        uint32_t ice = frost(pal);
        // Six-sided crystals along the banks, with moving highlights at the tips.
        constexpr int dx[] = {2, 1, -1, -2, -1, 1}, dy[] = {0, 1, 1, 0, -1, -1};
        constexpr char arms[] = "-\\/-\\/";
        constexpr int bankX[] = {3, 22, 0, 37}, bankY[] = {1, 4, 14, 0};
        for (int corner = 0; corner < 4; ++corner) {
            for (int k = 0; k < 4; ++k) {
                int radius = k == 0 ? 9 : 3 + int(4 * hash(corner, k));
                int x = corner & 1 ? cols - 1 - bankX[k] : bankX[k];
                int y = corner & 2 ? rows - 1 - bankY[k] : bankY[k];
                double light = .16 + .2 * hash(corner + 5, k);
                for (int a = 0; a < 6; ++a) {
                    int u = x, v = y;
                    for (int j = 1; j <= radius; ++j) {
                        if (!dy[a])
                            put(u + dx[a] / 2, v, '-', ice, light);
                        u += dx[a];
                        v += dy[a];
                        put(u, v, arms[a], ice, light);
                        if (j == radius / 2 || j == radius - 2)
                            for (int b : {(a + 1) % 6, (a + 5) % 6})
                                put(u + dx[b], v + dy[b], arms[b], ice, light * .86);
                    }
                    put(u, v, '*', ice, light + .12 * fsin(t * 1.2 + a + k));
                }
                put(x, y, '*', ice, light + .2);
            }
        }
        for (int i = 0; i < count; ++i) {
            double depth = hash(i, 20);
            double phase = t * (.62 + .55 * depth) + i * 3.2;
            double y = fract(hash(i, 32) + t * (2.1 + depth * 5) / rows) * rows;
            double x = hash(i, 31) * cols + t * (1.1 + depth) + 3 * fsin(phase) + 4 * fsin(t * .33);
            int gx = int(fract(x / cols) * cols), gy = int(y);
            char mark = depth < .44 ? '.' : depth < .68 ? '+' : '*';
            double light = .35 + .54 * depth + .1 * fsin(phase * 2);
            put(gx, gy, mark, ice, light);
            if (depth > .97) {
                put(gx - 1, gy, '-', ice, .5 * light);
                put(gx + 1, gy, '-', ice, .5 * light);
                put(gx, gy - 1, '.', ice, .7 * light);
                put(gx, gy + 1, '\'', ice, .7 * light);
            }
        }
    }

    template<class Put>
    static void breeze(double t, int cols, int rows, const uint32_t *pal, int count, Put put) {
        // Leaves roll edge-on as the gust lifts them. A short wake trails each one.
        double gust = 4 * fsin(t * 1.2);
        for (int i = 0; i < count; ++i) {
            double phase = t * (1.2 + hash(i, 93)) + i * 17;
            double travel = t * (8 + 12 * hash(i, 62)) + gust;
            double pass = fract(.618034 * i + .39) + travel / (cols + 34);
            int x = int(fract(pass) * (cols + 34)) - 10;
            int y = int(hash(i, 12 + int(std::fmod(pass, 1e8))) * rows +
                        2 * fsin(phase) + 2.6 * fsin(.55 * t + i));
            for (int j = 5; j < 23; ++j) {
                double v = 1.7 * (fsin(phase - j * .12) - fsin(phase));
                put(x - j, y + int(v), j % 5 ? '~' : '-', pal[Glint], .85 * (1 - j / 23.));
            }
            double angle = 1.12 * fsin(phase * .7 + i);
            Vec vein{fcos(angle), fsin(angle)};
            double len = 5.2 + 2 * hash(i, 64), width = len * (.21 + .32 * abs(fcos(phase)));
            uint32_t leaf = mix(pal[i % 3 == 0 ? Rim : i % 3 == 1 ? Gold : Scarlet], pal[Honey], .24);
            for (int b = -5; b <= 5; ++b)
                for (int a = -10; a <= 8; ++a) {
                    Vec p{double(a), b * 1.75};
                    double u = p.dot(vein) / len, v = p.dot(vein.normal()) / width;
                    if (u > -1.35 && u <= 1 && abs(v * width) < .6)
                        put(x + a, y + b, stroke(vein), pal[Honey], .72);
                    else if (abs(v) < 1 - u * u)
                        put(x + a, y + b, abs(v) < .6 ? 'O' : 'o', leaf, .82 - .32 * v);
                }
        }
    }
};
} // namespace
