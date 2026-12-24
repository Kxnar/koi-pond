#include "wallpaper.hpp"
#include "power.hpp"
#include <sys/inotify.h>

namespace koi {
static volatile sig_atomic_t g_running = 1;
static void on_signal(int) {
    g_running = 0;
}

Beat App::music_beat(double now) {
    if (!cfg.effects.music.enabled)
        return {};
    if (!music)
        music = std::make_unique<Music>(bin_dir);
    return music->tick(now, cfg.effects);
}

void App::animate_effects() {
    double now = pond_now();
    Beat beat = music_beat(now);
    for (auto &o : outputs) {
        if (o->pond && output_exposed(*o)) {
            if (beat.strength > 0)
                o->interactions().music(*o->pond, now, beat);
            o->update_effects(cfg.effects, current_t(now), now);
        }
    }
}

void App::schedule() {
    bool any_exposed = false;
    for (auto &o : outputs) {
        if (output_exposed(*o))
            any_exposed = true;
    }
    bool should_anim = has_cfg && ac && cfg.animate && any_exposed && !outputs.empty();
    if (should_anim != animating) {
        animating = should_anim;
        if (animating) {
            for (auto &o : outputs) {
                if (o->frame_cb) {
                    wl_callback_destroy(o->frame_cb);
                    o->frame_cb = nullptr;
                }
                o->frame_pending = false;
            }
        }
        arm_anim_timer();
    } else if (animating) {
        arm_anim_timer();
    }

    sync_inputs();
    local.sync(epfd, cfg, animating);
    if (has_cfg)
        local.publish(runtime_dir, cfg);

    // Release idle Vulkan swapchains -> commit 1 static SHM frame -> release SHM on wl_buffer.release
    bool any_vk_left = false;
    for (auto &o : outputs) {
        if (!animating || !output_exposed(*o)) {
            if (o->vk_out.swapchain) {
                o->vk_out.destroy();
                render_output(*o, false);
                if (display)
                    wl_display_flush(display);
            }
            o->release_idle_buffers();
        } else if (o->vk_out.swapchain) {
            any_vk_left = true;
        }
    }
    if (!animating && !any_vk_left && vk_ready) {
        vk_ctx.destroy();
        vk_ready = false;
        malloc_trim(0);
    }

    if (has_cfg) {
        const char *state = animating ? "swimming" : (any_exposed ? "still" : "fullscreen");
        std::printf("%s %s %s %s\n", cfg.theme.c_str(), cfg.palette.c_str(), ac ? "AC" : "battery", state);
        std::fflush(stdout);
    }
}

void App::reload_config() {
    Config next;
    std::string err;
    if (!load_config(settings_path, themes_dir, next, err)) {
        if (!has_cfg) {
            std::fprintf(stderr, "Config error: %s\n", err.c_str());
            std::exit(1);
        }
        std::printf("Keeping last valid palette. %s\n", err.c_str());
        std::fflush(stdout);
        return;
    }
    for (auto &o : outputs) {
        if (!o->effects)
            continue;
        auto &state = *o->effects;
        if (cfg.effects.chase != next.effects.chase)
            state.start = -1;
        if (cfg.effects.follow != next.effects.follow)
            state.moved = -1e9;
        if (!next.effects.chase && !next.effects.follow)
            for (auto &fish : state.frame.fish)
                fish.active = false;
        if (cfg.effects.click.enabled != next.effects.click.enabled ||
            cfg.effects.music.enabled != next.effects.music.enabled) {
            for (auto &s : state.splashes)
                if (!(s.music ? next.effects.music.enabled : next.effects.click.enabled))
                    s = {};
            state.frame.count = 0;
            state.frame.musicEnabled = next.effects.music.enabled;
            state.frame.flash = 0;
        }
    }
    cfg = std::move(next);
    has_cfg = true;
    sync_clock();
    schedule();
    redraw_all();
    publish_lock();
}

void App::update_power() {
    bool online = is_plugged_in();
    if (online != ac) {
        ac = online;
        sync_clock();
        schedule();
        publish_lock();
    }
}

static void drain_timerfd(int tfd) {
    uint64_t exp = 0;
    while (read(tfd, &exp, sizeof(exp)) > 0) {
    }
}
} // namespace koi

using namespace koi;

int main(int, char **argv) {
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    std::signal(SIGPIPE, SIG_IGN);

    App app;
    std::string home = get_env("HOME");
    app.config_home = get_env("XDG_CONFIG_HOME", home + "/.config");
    app.settings_path = app.config_home + "/koi-pond/pond.toml";
    app.themes_dir = app.config_home + "/desktop-theme";
    app.runtime_dir = get_env("XDG_RUNTIME_DIR");
    {
        char exe[4096];
        ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
        std::string self_path = (n > 0) ? std::string(exe, size_t(n)) : std::string(argv[0]);
        size_t slash = self_path.find_last_of('/');
        app.bin_dir = (slash == std::string::npos) ? "." : self_path.substr(0, slash);
    }
    std::string hypr_sig = get_env("HYPRLAND_INSTANCE_SIGNATURE");
    if (!hypr_sig.empty() && !app.runtime_dir.empty())
        app.hypr_dir = app.runtime_dir + "/hypr/" + hypr_sig;

    app.display = wl_display_connect(nullptr);
    if (!app.display) {
        std::fprintf(stderr, "Start koi-wallpaper inside a Wayland session, or run koi in a terminal.\n");
        return 1;
    }
    app.registry = wl_display_get_registry(app.display);
    wl_registry_add_listener(app.registry, &kRegistryListener, &app);
    wl_display_roundtrip(app.display);

    if (!app.compositor || !app.shm || !app.layer_shell) {
        std::fprintf(stderr, "Koi Pond needs a Wayland compositor with wlr-layer-shell (e.g. Sway or "
                             "Hyprland). Try koi in a terminal.\n");
        return 1;
    }

    // Bind xdg_output and layer surfaces for outputs seen before globals arrived
    for (auto &o : app.outputs) {
        app.setup_xdg_output(*o);
        app.setup_output_surface(*o);
    }
    wl_display_roundtrip(app.display);

    app.epfd = epoll_create1(EPOLL_CLOEXEC);
    app.anim_tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    app.reload_tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    app.hypr_tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    app.hypr_reconn_tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);

    int wl_fd = wl_display_get_fd(app.display);
    add_epoll(app.epfd, wl_fd);
    add_epoll(app.epfd, app.anim_tfd);
    add_epoll(app.epfd, app.reload_tfd);
    add_epoll(app.epfd, app.hypr_tfd);
    add_epoll(app.epfd, app.hypr_reconn_tfd);

    // inotify for settings & desktop-theme
    app.inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (app.inotify_fd >= 0) {
        uint32_t mask = IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE | IN_ATTRIB;
        inotify_add_watch(app.inotify_fd, (app.config_home + "/koi-pond").c_str(), mask);
        inotify_add_watch(app.inotify_fd, app.themes_dir.c_str(), mask);
        inotify_add_watch(app.inotify_fd, (app.themes_dir + "/palettes").c_str(), mask);
        add_epoll(app.epfd, app.inotify_fd);
    }

    app.uevent_fd = open_power_monitor();
    add_epoll(app.epfd, app.uevent_fd);
    app.ac = is_plugged_in();
    // Default to minimal CPU-SHM renderer (~10 MB RSS, 0 GPU/LLVM overhead).
    // Opt into Vulkan compute renderer with KOI_RENDERER=vulkan.
    app.vk_disabled = (get_env("KOI_RENDERER") != "vulkan");
    app.connect_hypr();
    app.reload_config();

    epoll_event events[16];
    while (g_running) {
        while (wl_display_prepare_read(app.display) != 0)
            wl_display_dispatch_pending(app.display);
        if (wl_display_flush(app.display) < 0 && errno != EAGAIN) {
            wl_display_cancel_read(app.display);
            break;
        }
        int n = epoll_wait(app.epfd, events, 16, -1);
        if (n < 0) {
            wl_display_cancel_read(app.display);
            if (errno == EINTR)
                continue;
            break;
        }
        bool wl_ready = false;
        for (int i = 0; i < n; i++) {
            if (events[i].data.fd == wl_fd)
                wl_ready = true;
        }
        if (wl_ready) {
            if (wl_display_read_events(app.display) < 0)
                break;
            wl_display_dispatch_pending(app.display);
            // Release idle buffers as soon as wl_buffer.release arrives
            if (!app.animating) {
                for (auto &o : app.outputs)
                    o->release_idle_buffers();
            }
        } else {
            wl_display_cancel_read(app.display);
        }

        for (int i = 0; i < n; i++) {
            int fd = events[i].data.fd;
            if (fd == wl_fd)
                continue;
            if (fd == app.anim_tfd) {
                drain_timerfd(app.anim_tfd);
                if (app.animating) {
                    if (app.cfg.effects.any())
                        app.animate_effects();
                    bool rendered = false;
                    for (auto &o : app.outputs) {
                        if (app.output_exposed(*o))
                            rendered |= app.render_output(*o, true);
                    }
                    if (rendered)
                        wl_display_flush(app.display);
                } else {
                    // Last visible lock frame expired over a fullscreen app.
                    app.music.reset();
                }
            } else if (fd == app.local.timer || fd == app.local.fetch.fd) {
                if (fd == app.local.timer)
                    drain_timerfd(fd);
                else
                    app.local.finish();
                auto previous = app.cfg.weather.mode;
                app.local.sync(app.epfd, app.cfg, app.animating);
                app.local.publish(app.runtime_dir, app.cfg);
                if (previous != app.cfg.weather.mode)
                    app.redraw_all();
                app.publish_lock();
            } else if (fd == app.lock_fd) {
                app.lock_frame();
            } else if (fd == app.inotify_fd) {
                alignas(inotify_event) char ibuf[4096];
                bool trigger = false;
                bool immediate = false;
                for (;;) {
                    ssize_t r = read(app.inotify_fd, ibuf, sizeof(ibuf));
                    if (r <= 0)
                        break;
                    for (ssize_t off = 0; off < r;) {
                        auto *ev = reinterpret_cast<inotify_event *>(ibuf + off);
                        if (ev->len > 0) {
                            std::string fn(ev->name);
                            if (fn == "pond.toml" && (ev->mask & IN_MOVED_TO)) {
                                trigger = true;
                                immediate = true;
                            } else if (fn == "current" || fn == "pond.toml" ||
                                       (fn.size() >= 5 && fn.compare(fn.size() - 5, 5, ".toml") == 0)) {
                                trigger = true;
                            }
                        }
                        off += sizeof(inotify_event) + ev->len;
                    }
                }
                if (immediate) {
                    app.arm_timer_ms(app.reload_tfd, 0, false);
                    app.reload_config();
                } else if (trigger) {
                    app.arm_timer_ms(app.reload_tfd, 100, false);
                }
            } else if (fd == app.reload_tfd) {
                drain_timerfd(app.reload_tfd);
                app.reload_config();
            } else if (fd == app.uevent_fd) {
                if (power_changed(fd))
                    app.update_power();
            } else if (fd == app.hypr_sock2) {
                app.handle_hypr_event();
            } else if (fd == app.hypr_tfd) {
                drain_timerfd(app.hypr_tfd);
                app.refresh_hypr_state();
            } else if (fd == app.hypr_reconn_tfd) {
                drain_timerfd(app.hypr_reconn_tfd);
                app.connect_hypr();
            }
        }
    }

    if (!app.runtime_dir.empty())
        unlink((app.runtime_dir + "/koi-pond/weather.state").c_str());
    app.release_seat();
    app.setup_lock_socket(false, app.runtime_dir + "/koi-pond");
    app.outputs.clear();
    app.vk_ctx.destroy();
    if (app.uevent_fd >= 0)
        close(app.uevent_fd);
    if (app.hypr_sock2 >= 0)
        close(app.hypr_sock2);
    if (app.inotify_fd >= 0)
        close(app.inotify_fd);
    close(app.anim_tfd);
    close(app.reload_tfd);
    close(app.hypr_tfd);
    close(app.hypr_reconn_tfd);
    close(app.epfd);
    if (app.lock_notification)
        hyprland_lock_notification_v1_destroy(app.lock_notification);
    if (app.lock_notifier)
        hyprland_lock_notifier_v1_destroy(app.lock_notifier);
    if (app.xdg_out_mgr)
        zxdg_output_manager_v1_destroy(app.xdg_out_mgr);
    if (app.layer_shell)
        zwlr_layer_shell_v1_destroy(app.layer_shell);
    if (app.shm)
        wl_shm_destroy(app.shm);
    if (app.compositor)
        wl_compositor_destroy(app.compositor);
    if (app.registry)
        wl_registry_destroy(app.registry);
    if (app.display)
        wl_display_disconnect(app.display);
    return 0;
}
