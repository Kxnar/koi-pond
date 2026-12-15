#include "wallpaper.hpp"
#include "lock_effects.hpp"
#include "png_min.hpp"
#include <sys/stat.h>

namespace koi {
void App::setup_lock_socket(bool enabled, const std::string &dir) {
    if (enabled == (lock_fd >= 0))
        return;
    std::string path = dir + "/effects.sock";
    if (!enabled) {
        close(lock_fd);
        lock_fd = -1;
        unlink(path.c_str());
        return;
    }
    sockaddr_un addr{};
    if (!socketAddress(addr, path))
        return;
    lock_fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (lock_fd < 0)
        return;
    unlink(path.c_str());
    if (bind(lock_fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) < 0) {
        close(lock_fd);
        lock_fd = -1;
        return;
    }
    add_epoll(epfd, lock_fd);
}

void App::lock_frame() {
    LockRequest req{};
    sockaddr_un client{};
    socklen_t len = sizeof client;
    if (recvfrom(lock_fd, &req, sizeof req, 0, reinterpret_cast<sockaddr *>(&client), &len) != sizeof req ||
        outputs.empty() || !ac || !cfg.animate)
        return;
    // Hyprlock has one 1920x1080 label. Use the output under its pointer,
    // falling back to the first display for a keyboard-only session.
    Output *out = outputs.front().get();
    Vec pos{};
    bool found = false;
    if (req.hasPoint) {
        for (auto &o : outputs) {
            Vec local{double(req.x) - o->logical_x, double(req.y) - o->logical_y};
            if (local.x >= 0 && local.y >= 0 && local.x < o->width && local.y < o->height) {
                out = o.get();
                pos = local;
                found = true;
                break;
            }
        }
    }
    if (!out->pond)
        return;
    auto &state = out->interactions();
    double now = mono_now();
    if (req.kind == LockRequest::Click) {
        if (found)
            state.click(cfg.effects, pos, now);
        return;
    }
    if (req.kind == LockRequest::Frame) {
        if (found && cfg.effects.follow && (pos - state.pointer).length() >= 1)
            state.point(pos, now);
        if (!animating && cfg.effects.music.enabled) {
            // A visible lock can cover a fullscreen app. Sample only
            // while its existing label requests keep arriving.
            Beat beat = music_beat(now);
            if (beat.strength > 0)
                state.music(*out->pond, now, beat);
            arm_timer_ms(anim_tfd, std::max(500, int(2000 / cfg.fps)), false);
        }
    }
    out->update_effects(cfg.effects, current_t(now), now);
    EffectFrame result = state.frame;
    if (out->width != 1920 || out->height != 1080) {
        auto scale = [&](Vec v) { return Vec{v.x * 1920 / out->width, v.y * 1080 / out->height}; };
        for (auto &fish : result.fish)
            fish.head = scale(fish.head);
        for (int i = 0; i < result.count; i++) {
            result.rings[i].centre = scale(result.rings[i].centre);
            result.rings[i].radius /= out->pond->unit;
        }
    }
    sendto(lock_fd, &result, sizeof result, MSG_NOSIGNAL, reinterpret_cast<sockaddr *>(&client), len);
}

void App::publish_lock() {
    if (!has_cfg || runtime_dir.empty())
        return;
    std::string koi_rt = runtime_dir + "/koi-pond";
    if (!cfg.hyprlock) {
        setup_lock_socket(false, koi_rt);
        return;
    }
    mkdir(koi_rt.c_str(), 0700);
    chmod(koi_rt.c_str(), 0700);

    bool moving = ac && cfg.animate;
    double speed = moving ? cfg.speed : 0.0;
    std::string st_s;
    st_s.reserve(256);
    char buf[128];
    int n = std::snprintf(buf, sizeof buf, "%.12g %.12g %.12g\n", clock_elapsed, clock_mono, speed);
    st_s.append(buf, size_t(n));
    for (int i = 0; i <= Eye; i++) {
        n = std::snprintf(buf, sizeof buf, "%s%06x", i ? " " : "", cfg.colors[i]);
        st_s.append(buf, size_t(n));
    }
    bool interactive = moving && cfg.effects.any();
    setup_lock_socket(interactive, koi_rt);
    if (interactive) {
        n = std::snprintf(buf, sizeof buf, "\nfx %d %d", int(cfg.effects.follow),
                          int(cfg.effects.click.enabled));
        st_s.append(buf, size_t(n));
    }
    if (cfg.weather.mode != Weather::Clear) {
        n = std::snprintf(buf, sizeof buf, "\nweather %s %.6g", Weather::names[cfg.weather.mode],
                          cfg.weather.density);
        st_s.append(buf, size_t(n));
    }
    write_file_atomic(koi_rt + "/lock.state", st_s.data(), st_s.size());

    if (moving) {
        pngmin::write_solid_png_atomic(koi_rt + "/still.png", 16, 9, cfg.colors[Water]);
    } else {
        Pond tmp_pond(1920, 1080, true);
        tmp_pond.weather = cfg.weather;
        if (!outputs.empty() && outputs.front()->width == tmp_pond.w &&
            outputs.front()->height == tmp_pond.h && outputs.front()->effects)
            tmp_pond.effects = &outputs.front()->effects->frame;
        pngmin::write_pond_png_atomic(koi_rt + "/still.png", tmp_pond, current_t(), cfg.colors);
    }
    malloc_trim(0);

    std::string layout;
    layout.reserve(512);
    layout += "# Managed by Koi Pond\nanimations {\n    enabled = false\n}\nimage {\n    path = ";
    layout += koi_rt;
    layout += "/still.png\n    size = 1080\n    rounding = 0\n    border_size = 0\n    reload_time = ";
    layout += moving ? "1" : "-1";
    layout += "\n    zindex = 0\n}\n";
    if (moving) {
        // The label and click action both run as shell commands.
        std::string helper = "'";
        for (char c : bin_dir) {
            if (c == '\'')
                helper += "'\\''";
            else
                helper += c;
        }
        helper += "/koi-lock'";
        int interval = std::max(66, int(std::lround(1000.0 / cfg.fps)));
        layout += "label {\n    text = cmd[update:";
        layout += std::to_string(interval);
        layout += "] exec ";
        layout += helper + "\n";
        if (cfg.effects.click.enabled) {
            layout += "    onclick = ";
            layout += helper + " --click\n";
        }
        layout += "    text_align = left\n    halign = left\n    valign = top\n"
                  "    position = 0, 1\n    font_family = DejaVu Sans Mono Bold\n"
                  "    font_size = 9\n    zindex = 1\n}\n";
    }
    std::string conf_path = config_home + "/koi-pond/hyprlock.conf";
    std::string existing;
    if (!read_file_str(conf_path, existing) || existing != layout)
        write_file_atomic(conf_path, layout.data(), layout.size());
}
} // namespace koi
