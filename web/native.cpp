// Independent reference: the normal CPU renderer, with desktop glyphs and
// native dispatch. Emit the displayed grid and occasional complete bitmaps.
#include "effects.hpp"
#include "palettes.hpp"
#include <cstdio>

int main() {
    int w, h;
    if (std::scanf("%d%d", &w, &h) != 2)
        return 1;
    koi::Pond pond(w, h, true, true, {koi::kAtlasW, koi::kAtlasH});
    koi::Interactions input;
    koi::EffectSettings settings;
    settings.follow = settings.click.enabled = true;
    pond.effects = &input.frame;
    std::vector<uint32_t> pixels(w * h);
    double t;
    int palette, weather, chase, x, y, press, bitmap;
    while (std::scanf("%lf%d%d%d%d%d%d%d", &t, &palette, &weather, &chase, &x, &y, &press, &bitmap) == 8) {
        pond.weather.mode = koi::Weather::Mode(weather);
        if (settings.chase != chase)
            input.start = -1;
        settings.chase = chase;
        if (x >= 0)
            input.point({double(x), double(y)}, t);
        if (press)
            input.click(settings, {double(x), double(y)}, t);
        input.update(pond, settings, t, t);
        pond.draw(t, palettes[palette], pixels.data());
        std::fwrite(pond.previous.data(), sizeof(koi::Cell), pond.previous.size(), stdout);
        if (bitmap)
            std::fwrite(pixels.data(), sizeof(uint32_t), pixels.size(), stdout);
    }
    return std::ferror(stdout);
}
