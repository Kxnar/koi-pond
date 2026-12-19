// No compositor, audio server, input device or live lock required.
#include "pond.hpp"
#include "effects.hpp"
#include <cassert>

using namespace koi;

// Measure what the renderer draws, including the tail wave and the switch
// from scripted to steered movement. Test several changes of leader.
// Pausing, even often, must not change how the fish move.
static void chaseMotion(int fps, int width, int height, double pause = 0) {
    Pond pond(width, height);
    EffectSettings cfg;
    cfg.chase = true;
    Interactions fx;
    pond.effects = &fx.frame;
    Vec previous[3]{};
    double speed[3]{};
    double paused = 0;
    for (int f = 0; f < 6 * cfg.interval * fps; ++f) {
        double t = double(f) / fps;
        if (pause && f % 47 == 46) {
            fx.skip(pause);
            paused += pause;
        }
        fx.update(pond, cfg, t, t + paused);
        for (int id = 0; id < 3; ++id) {
            Vec spine[segments + 1], directions[segments + 1];
            pond.buildSpine(id, t, pond.tailBeat(id, t), sizes[id] * pond.unit, spine, directions);
            Vec travel = spine[0] - previous[id];
            double pace = travel.length() * fps;
            if (f > 1) {
                // The nose points opposite to the first spine segment.
                assert(travel.dot(directions[1]) < -.98 * travel.length());
                assert(pace <= cfg.chaseSpeed * pond.unit + .1);
                assert(std::abs(pace - speed[id]) * fps < 1000 * pond.unit);
            }
            previous[id] = spine[0];
            speed[id] = pace;
        }
    }
}

// Check packed colour arithmetic against independent channel interpolation.
static void checkBlend() {
    for (uint32_t a : {0x000000u, 0xffffffu, 0xff00ffu, 0x782193u}) {
        for (uint32_t b : {0x000000u, 0xffffffu, 0x00ff00u, 0x129762u}) {
            for (unsigned t = 0; t <= 256; ++t) {
                uint32_t rgb = mix256(a, b, t);
                for (int shift : {0, 8, 16}) {
                    unsigned from = (a >> shift) & 255, to = (b >> shift) & 255;
                    assert(((rgb >> shift) & 255) == (from * (256 - t) + to * t) / 256);
                }
            }
        }
    }
}

int main() {
    checkBlend();
    chaseMotion(30, 1920, 1080);
    chaseMotion(15, 1080, 1920);
    chaseMotion(30, 1920, 1080, .4);
    chaseMotion(30, 1920, 1080, 600);
    Pond pond(1920, 1080);
    EffectSettings cfg;
    assert(!cfg.any());
    Interactions fx;
    fx.point({960, 540}, 0);
    fx.click(cfg, {55, 66}, 0);
    fx.update(pond, cfg, 0, 0);
    assert(!fx.frame.count);
    for (auto &fish : fx.frame.fish)
        assert(!fish.active);

    cfg.click.enabled = true;
    fx.click(cfg, {55, 66}, 1);
    fx.click(cfg, {70, 90}, 1.01);
    fx.update(pond, cfg, 1, 1);
    assert(fx.frame.count == 1);
    pond.effects = &fx.frame;
    Ring first = pond.waterRing(0, 1);
    assert(first.centre.x == 55 && first.centre.y == 66);
    fx.update(pond, cfg, 1.5, 1.5);
    Ring next = pond.waterRing(0, 1.5);
    assert(next.radius > first.radius && next.light < first.light);
    for (int i = 1; i <= 8; ++i)
        fx.click(cfg, {55, 66}, 1 + i * .07);
    fx.update(pond, cfg, 1.58, 1.58);
    assert(pond.waterRingCount() == 9);
    assert(pond.waterRing(8, 1.58).radius > next.radius);
    cfg.music.enabled = true;
    for (int i = 0; i < 20; i++)
        fx.music(pond, 1.6, {.8, Spectrum::Bass});
    fx.update(pond, cfg, 1.6, 1.6);
    assert(pond.waterRingCount() == 29);
    assert(pond.waterRing(28, 1.6).radius > next.radius);
    Ring bass = pond.waterRing(0, 1.6);
    assert(bass.radius > 40 && bass.centre.x == pond.waterRing(1, 1.6).centre.x);
    double flash = fx.frame.flash;
    fx.update(pond, cfg, 1.8, 1.8);
    assert(fx.frame.flash < flash && fx.frame.rings[0].radius > bass.radius);
    fx.music(pond, 1.9, {.8, Spectrum::High});
    fx.update(pond, cfg, 1.9, 1.9);
    assert(fx.frame.rings[0].centre.x != bass.centre.x && fx.frame.rings[0].radius < bass.radius);
    fx.update(pond, cfg, 5, 5);
    assert(!fx.frame.count && !fx.frame.flash);
    assert(pond.waterRing(0, 0).radius == 0); // No unrelated rings in silence.
    cfg.music.enabled = false;
    fx.update(pond, cfg, 6, 6);
    assert(pond.waterRing(0, 0).radius > 0);

    cfg = {};
    cfg.follow = true;
    Vec target{960, 540};
    fx = Interactions();
    fx.point(target, 0);
    for (int i = 0; i < 90; i++)
        fx.update(pond, cfg, i / 30., i / 30.);
    for (auto &fish : fx.frame.fish) {
        assert(fish.active && (target - fish.head).length() < 500);
        for (Vec v : fish.back)
            assert(std::abs(v.length() - 1) < .0001);
    }

    cfg = {};
    cfg.chase = true;
    cfg.interval = 25;
    cfg.duration = 4;
    fx = Interactions();
    for (int i = 0; i <= 75 * 30; i++) {
        double t = i / 30.;
        fx.update(pond, cfg, t, t);
        if (i % 750 == 0)
            assert(fx.frame.fish[(i / 750) % 3].active);
        for (auto &fish : fx.frame.fish) {
            assert(fish.head.x >= 0 && fish.head.x <= pond.w);
            assert(fish.head.y >= 0 && fish.head.y <= pond.h);
        }
    }
}
