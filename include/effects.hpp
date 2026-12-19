#pragma once
#include "beat.hpp"
#include "pond.hpp"

namespace koi {

struct SplashSettings {
    bool enabled;
    double radius, duration, intensity, cooldown;
};

struct EffectSettings {
    bool follow = false, chase = false;
    double followSpeed = 380, spread = 145, linger = 3;
    double interval = 35, duration = 8, chaseSpeed = 420, gap = 65;
    SplashSettings click{false, 260, 1.8, 1.5, .06};
    SplashSettings music{false, 265, 1.0, 1.25, .18};
    double sensitivity = 1;
    bool any() const { return follow || chase || click.enabled || music.enabled; }
};

// One small simulation per enabled output. It runs on existing frame ticks.
// Each fish has its own heading history, so a turn travels down the spine.
struct Interactions {
    EffectFrame frame{};
    Vec pointer{};
    double moved = -1e9, clicked = -1e9, last = -1, start = -1;
    struct Splash {
        Vec centre;
        double birth, strength;
        bool music;
        double size = 1;
    };
    std::array<Splash, EffectFrame::capacity> splashes{};
    int splashCount = 0;

    // Leave out time spent paused so chases, rings and steering carry on
    // from the pose on screen instead of catching up in one frame.
    void skip(double paused) {
        moved += paused;
        clicked += paused;
        if (last >= 0)
            last += paused;
        if (start >= 0)
            start += paused;
        for (int i = 0; i < splashCount; ++i)
            splashes[i].birth += paused;
    }

    void point(Vec pos, double now) {
        pointer = pos;
        moved = now;
    }

    void click(const EffectSettings &cfg, Vec pos, double now) {
        if (cfg.click.enabled && now - clicked >= cfg.click.cooldown) {
            clicked = now;
            splash({pos, now, 1, false});
        }
    }

    void splash(Splash s) {
        // At saturation let existing rings finish their fade.
        if (splashCount == EffectFrame::capacity)
            return;
        auto end = splashes.begin() + splashCount++;
        std::move_backward(splashes.begin(), end, end + 1);
        splashes.front() = s;
    }

    void music(const Pond &pond, double now, Beat beat) {
        // Repeated hits in a band form concentric waves in open water.
        static constexpr Vec origins[] = {{.5, .68}, {.31, .4}, {.71, .32}};
        static constexpr double sizes[] = {1, .83, .67};
        Vec pos = origins[beat.band];
        if (pond.w < pond.h)
            std::swap(pos.x, pos.y);
        double size = sizes[beat.band] * std::min(1., .55 + .3 * beat.strength);
        splash({{pos.x * pond.w, pos.y * pond.h}, now, beat.strength, true, size});
    }

    static Vec unit(Vec v) { return v * (1. / std::max(1e-9, v.length())); }

    struct Motion {
        double speed = 0, turn = 0;
        double waypoint = -1;
    };
    Motion motion[3]{};
    double lastT = 0;

    // Find a stretch of the fish's loop that lies ahead and runs in the
    // direction it is already swimming. Search only when leaving a pursuit.
    static double rejoin(const Route &path, const Trail &fish, double length) {
        Vec forward = fish.back[0] * -1;
        double best = 1e30, chosen = 0;
        int stride = std::max(1, int(.08 * length));
        for (int j = 0; j < int(path.samples.size()); j += stride) {
            Vec delta = path.samples[j] - fish.head;
            double distance = delta.length();
            if (distance < .5 * length)
                continue;
            Vec approach = delta * (1 / distance);
            Vec tangent = unit(path.at(j + stride) - path.at(j - stride));
            double cost = distance + length * (1.2 * (1 - forward.dot(approach)) +
                                               .7 * (1 - tangent.dot(approach)));
            if (cost < best) {
                best = cost;
                chosen = j;
            }
        }
        return chosen;
    }

    // Advance the aim point only as the fish approaches it. Nothing on the
    // route gets to move the fish's head or overwrite its heading history.
    static Vec cruise(const Route &path, const Trail &fish, Motion &m, double length) {
        if (m.waypoint < 0)
            m.waypoint = rejoin(path, fish, length);
        Vec target = path.at(m.waypoint);
        double ahead = length * .48;
        for (int i = 0; i < 16; ++i) {
            double gap = ahead - (target - fish.head).length();
            if (gap <= 0)
                break;
            m.waypoint += std::max(length * .025, gap);
            target = path.at(m.waypoint);
        }
        return target;
    }

    static void swim(const Pond &pond, Trail &fish, Motion &m, Vec target, double pace,
                     double length, double dt) {
        // Coast into and out of a sprint. Subdivide by distance so that
        // every turn travels from the head to the tail at swimming speed.
        double old = m.speed;
        m.speed += (pace - old) * (1 - std::exp(-dt / .42));
        double distance = dt * (m.speed + old) * .5;
        fish.phase += 7 * std::max(0., distance / length - .28 * dt);
        const double segment = length * .758 / segments;
        while (distance > 0) {
            double step = std::min(distance, segment);
            Vec forward = fish.back[0] * -1;
            Vec delta = target - fish.head;
            double angle = std::atan2(delta.dot(forward.normal()), delta.dot(forward));
            double radius = length * .36;
            // Ease into a bend rather than instantly switching between
            // straight swimming and the tightest possible turning circle.
            double turn = std::clamp(angle * 1.6, -1., 1.);
            auto clearance = [&](Vec p) {
                return std::min({p.x, p.y, pond.w - p.x, pond.h - p.y});
            };
            if (clearance(fish.head) < 2.3 * radius) {
                Vec side = forward.normal() * radius;
                double left = clearance(fish.head + side);
                double right = clearance(fish.head - side);
                if ((turn > 0 ? left : right) < radius * 1.32 &&
                    clearance(fish.head + forward * radius) < .8 * radius) {
                    turn = left > right ? 1 : -1;
                    radius = std::clamp(std::max(left, right) * .8, radius * .6, radius);
                }
            }
            m.turn += (turn / radius - m.turn) * (1 - std::exp(-step / (.085 * length)));
            double yaw = step * m.turn;
            forward = unit(forward * fcos(yaw) + forward.normal() * fsin(yaw));
            for (int j = segments - 1; j > 0; --j) {
                Vec v = fish.back[j];
                fish.back[j] = unit(v + (fish.back[j - 1] - v) * (step / segment));
            }
            fish.back[0] = forward * -1;
            fish.head = fish.head + forward * step;
            distance -= step;
        }
    }

    void steer(const Pond &pond, const EffectSettings &cfg, double t, double now, double dt) {
        double scale = pond.unit;
        bool follow = cfg.follow && now - moved < cfg.linger;
        double stage = (now - start) / cfg.interval;
        int round = int(stage);
        bool chase = cfg.chase && fract(stage) * cfg.interval < cfg.duration;
        int chaser = round % 3, leader = (chaser + 1 + (round / 3) % 2) % 3;
        auto route = [&](int id, double time) {
            return pond.routeDistance(id, time, time * (2.85 + id * .38) + id * 1.76);
        };
        double elapsed = last < 0 ? 0 : std::clamp(t - lastT, 0., 5 * dt);
        // Update the leader before its pursuer, regardless of draw order.
        for (int n = 1; n <= 3; ++n) {
            int i = (n + chaser) % 3;
            Trail &fish = frame.fish[i];
            bool pursuing = chase && i == chaser;
            if (!fish.active && !follow && !pursuing)
                continue;
            auto &m = motion[i];
            double length = sizes[i] * scale;
            const Route &path = pond.paths[i];
            double loopSpeed = path.samples.size() / (i ? 34. : 68.);
            if (!fish.active) {
                // Start from the last displayed pose, including its speed.
                double s = route(i, t - elapsed);
                fish.active = true;
                fish.head = path.at(s);
                fish.phase = 0;
                for (int j = 0; j < segments; ++j) {
                    double d = s - length * .758 * (j + .5) / segments;
                    fish.back[j] = unit(path.at(d - 3) - path.at(d + 3));
                }
                m = {};
                double travelled = std::remainder(route(i, t) - s, double(path.samples.size()));
                m.speed = dt > 0 ? std::max(0., travelled / dt) : loopSpeed;
            }
            Vec target;
            double pace;
            if (pursuing) {
                const Trail &other = frame.fish[leader];
                Vec heading;
                double leaderSpeed;
                if (other.active) {
                    target = other.head;
                    for (Vec v : other.back)
                        target = target + v * (sizes[leader] * scale * .758 / segments);
                    heading = other.back[segments - 1] * -1;
                    target = target - heading * ((sizes[leader] * .25 + cfg.gap) * scale);
                    leaderSpeed = motion[leader].speed;
                } else {
                    const Route &ahead = pond.paths[leader];
                    double tail = route(leader, t) - (sizes[leader] + cfg.gap) * scale;
                    target = ahead.at(tail);
                    heading = unit(ahead.at(tail + 5) - ahead.at(tail - 5));
                    leaderSpeed = ahead.samples.size() / (leader ? 34. : 68.);
                }
                // Approach the wake from behind. As the gap closes, match
                // the leader's speed and aim ahead along its direction.
                Vec delta = target - fish.head;
                double near = clamp(1 - delta.length() / length);
                double matching = leaderSpeed + 1.1 * delta.dot(heading)
                                  + .7 * std::abs(delta.dot(heading.normal()));
                double closing = 26 * scale + 1.7 * delta.length();
                pace = std::clamp(closing + near * (matching - closing), 50 * scale, cfg.chaseSpeed * scale);
                target = target + heading * (length * .38 * near);
            } else if (follow) {
                double angle = now * .55 + i * (two_pi / 3);
                target = pointer + Vec{fcos(angle), fsin(angle)} * (cfg.spread * scale);
                pace = std::min(cfg.followSpeed * scale, 26 * scale + 1.7 * (target - fish.head).length());
            } else {
                target = cruise(path, fish, m, length);
                double cruiseSpeed = loopSpeed * (1 + .18 * fsin(.7 * t + i));
                if (dt > 0)
                    swim(pond, fish, m, target, cruiseSpeed * elapsed / dt, length, dt);
                continue;
            }
            m.waypoint = -1;
            double margin = std::min(length * .34, std::min(pond.w, pond.h) * .25);
            target.x = std::clamp(target.x, margin, pond.w - margin);
            target.y = std::clamp(target.y, margin, pond.h - margin);
            swim(pond, fish, m, target, pace, length, dt);
        }
    }

    void update(const Pond &pond, const EffectSettings &cfg, double t, double now) {
        if (start < 0)
            start = now;
        if (cfg.follow || cfg.chase)
            steer(pond, cfg, t, now, last < 0 ? 0 : std::clamp(now - last, 0., .5));
        last = now;
        lastT = t;
        frame.count = 0;
        frame.musicEnabled = cfg.music.enabled;
        frame.flash = 0;
        for (int i = 0; i < splashCount; ++i) {
            const auto &s = splashes[i];
            const auto &style = s.music ? cfg.music : cfg.click;
            double progress = (now - s.birth) / style.duration;
            if (!s.strength || !style.enabled || progress >= 1)
                continue;
            double tail = 1 - progress;
            double light = style.intensity * s.strength * tail;
            double radius;
            if (s.music) {
                // Show the impact immediately, then let the wake spread out.
                radius = style.radius * s.size * (1 - .74 * tail * tail * tail);
                double attack = std::max(0., 1 - (now - s.birth) / .22);
                frame.flash = std::max(frame.flash, light * (.18 + .34 * attack * attack));
                light *= .5 + .5 * tail;
            } else {
                radius = 12 + (style.radius - 12) * progress * (1.55 - .55 * progress);
            }
            splashes[frame.count] = s;
            frame.rings[frame.count++] = {s.centre, radius * pond.unit, light};
        }
        splashCount = frame.count;
    }
};

} // namespace
