// C interface shared by the terminal player and settings preview.
#include "config.hpp"
#include "power.hpp"
#include <cstdio>

using namespace koi;

#pragma GCC visibility push(default)
extern "C" {
bool pond_plugged_in() {
    return is_plugged_in();
}
const char *pond_role(int index) {
    return index >= 0 && index <= Eye ? kRoles[index] : nullptr;
}

// Validate the exact text being previewed or saved, even during an atomic edit.
bool pond_config(const char *text, const char *themes, uint32_t *colors, char *message, size_t capacity) {
    Config cfg;
    std::string error;
    bool valid = parse_config(text, themes, cfg, error);
    if (valid)
        std::copy_n(cfg.colors, Eye + 1, colors);
    std::snprintf(message, capacity, "%s", valid ? cfg.theme.c_str() : error.c_str());
    return valid;
}

Pond *pond_new(int w, int h) {
    return new Pond(w, h);
}
Pond *pond_terminal(int cols, int rows) {
    constexpr Pond::CellSize cell{6, 12};
    return new Pond(cols * cell.width, rows * cell.height, true, true, cell);
}
void pond_cells(Pond *pond, double t, const uint32_t *colors, uint32_t *cells) {
    pond->compose(t, colors);
    for (const Cell &cell : pond->grid)
        *cells++ = (uint32_t(cell.ch) << 24) | cell.rgb;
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
#pragma GCC visibility pop
