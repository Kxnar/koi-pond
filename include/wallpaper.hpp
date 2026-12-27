#pragma once
#include "local_weather.hpp"
#include "vk_renderer.hpp"
#include <malloc.h>
#include <memory>
#include <sys/mman.h>
#include <wayland-client.h>

extern "C" {
#define namespace namespace_
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace
#include "xdg-output-unstable-v1-client-protocol.h"
#include "cursor-shape-v1-client-protocol.h"
#include "hyprland-lock-notify-v1-client-protocol.h"
#include "linux-dmabuf-v1-client-protocol.h"
}

namespace koi {
struct ShmBuffer {
    wl_buffer *buffer = nullptr;
    uint32_t *pixels = nullptr;
    size_t size = 0;
    int width = 0;
    int height = 0;
    int dmabuf = -1; // Set if the compositor reads our memory directly.
    bool busy = false;
    std::vector<Cell> prev_grid;
    uint32_t prev_water = ~0u;

    void destroy() {
        if (buffer) {
            wl_buffer_destroy(buffer);
            buffer = nullptr;
        }
        if (pixels && pixels != MAP_FAILED) {
            munmap(pixels, size);
            pixels = nullptr;
        }
        if (dmabuf >= 0)
            close(dmabuf);
        dmabuf = -1;
        size = 0;
        width = height = 0;
        busy = false;
        prev_grid.clear();
        prev_grid.shrink_to_fit();
        prev_water = ~0u;
    }
    void access(bool begin) const;
    ~ShmBuffer() { destroy(); }
};

struct App;

struct Output {
    App *app = nullptr;
    uint32_t registry_name = 0;
    wl_output *wl_out = nullptr;
    zxdg_output_v1 *xdg_out = nullptr;
    wl_surface *surface = nullptr;
    zwlr_layer_surface_v1 *layer = nullptr;
    wl_callback *frame_cb = nullptr;

    std::string name;
    int logical_x = 0, logical_y = 0;
    int width = 0, height = 0;
    bool configured = false;
    bool frame_pending = false;
    bool needs_static_redraw = true;
    bool still = false; // Showing a frame that needs none of our buffers.
    int slot1_idle_frames = 0;

    ShmBuffer slots[2];
    vkpond::VkOutput vk_out;
    std::unique_ptr<Pond> pond;
    std::unique_ptr<Interactions> effects;
    bool accepts_pointer = false;

    void clear_effects() {
        if (pond)
            pond->effects = nullptr;
        effects.reset();
    }

    Interactions &interactions() {
        if (!effects)
            effects = std::make_unique<Interactions>();
        return *effects;
    }

    void update_effects(const EffectSettings &cfg, double t, double now) {
        interactions().update(*pond, cfg, t, now);
        pond->effects = &effects->frame;
    }

    std::vector<DamageRect> damage;

    void release_idle_buffers() {
        bool freed = false;
        for (auto &s : slots) {
            if (s.buffer && !s.busy) {
                s.destroy();
                freed = true;
            }
        }
        if (pond && !slots[0].buffer && !slots[1].buffer)
            pond->releaseScratch();
        if (freed)
            malloc_trim(0);
    }

    ~Output() {
        vk_out.destroy();
        if (frame_cb)
            wl_callback_destroy(frame_cb);
        if (layer)
            zwlr_layer_surface_v1_destroy(layer);
        if (surface)
            wl_surface_destroy(surface);
        if (xdg_out)
            zxdg_output_v1_destroy(xdg_out);
        if (wl_out) {
            if (wl_output_get_version(wl_out) >= WL_OUTPUT_RELEASE_SINCE_VERSION)
                wl_output_release(wl_out);
            else
                wl_output_destroy(wl_out);
        }
    }
};

struct App {
    std::string config_home;
    std::string settings_path;
    std::string themes_dir;
    std::string runtime_dir;
    std::string hypr_dir;
    std::string bin_dir;

    wl_display *display = nullptr;
    wl_registry *registry = nullptr;
    wl_compositor *compositor = nullptr;
    wl_shm *shm = nullptr;
    zwp_linux_dmabuf_v1 *dmabuf = nullptr;
    bool linear_format = false, known_gpu = false, direct_buffers = false;
    zwlr_layer_shell_v1 *layer_shell = nullptr;
    zxdg_output_manager_v1 *xdg_out_mgr = nullptr;
    hyprland_lock_notifier_v1 *lock_notifier = nullptr;
    hyprland_lock_notification_v1 *lock_notification = nullptr;

    std::vector<std::unique_ptr<Output>> outputs;
    vkpond::VkContext vk_ctx;
    bool vk_ready = false;
    bool vk_disabled = false;

    uint32_t seat_name = 0, seat_version = 0, shape_name = 0;
    wl_seat *seat = nullptr;
    wl_pointer *pointer = nullptr;
    wp_cursor_shape_device_v1 *cursor = nullptr;
    wl_surface *focus = nullptr;
    Vec point{};
    std::unique_ptr<Music> music;
    int lock_fd = -1;
    LocalWeather local;
    Config cfg;
    bool has_cfg = false;
    bool ac = false;
    double clock_elapsed = 0.0;
    double clock_mono = 0.0;
    double clock_speed = 0.0;
    double paused_at = 0.0;
    double hold_at = -1.0; // Wait at this moment for the lock screen, if set.
    bool session_locked = false;
    bool animating = false;

    // Monotonic time for the simulation. It stands still during a hold, but
    // never for long in case the locker failed to start.
    double pond_now() {
        double now = mono_now();
        if (hold_at < 0 || now < hold_at)
            return now;
        if (now < hold_at + 2)
            return hold_at;
        release_hold();
        return mono_now();
    }

    double current_t(double now) const {
        if (clock_speed <= 0.0)
            return clock_elapsed;
        return clock_elapsed + std::max(0.0, now - clock_mono) * clock_speed;
    }
    double current_t() { return current_t(pond_now()); }

    void release_hold() {
        if (hold_at < 0)
            return;
        double now = mono_now();
        if (now > hold_at) {
            clock_elapsed = current_t(hold_at);
            clock_mono = now;
            for (auto &o : outputs)
                if (o->effects)
                    o->effects->skip(now - hold_at);
        }
        hold_at = -1;
        publish_lock_clock();
    }

    void sync_clock() {
        release_hold();
        double now = mono_now();
        double speed = (has_cfg && ac && cfg.animate) ? cfg.speed : 0.0;
        clock_elapsed = current_t(now);
        if (clock_speed > 0 && speed <= 0)
            paused_at = now;
        else if (clock_speed <= 0 && speed > 0)
            for (auto &o : outputs)
                if (o->effects)
                    o->effects->skip(now - paused_at);
        clock_mono = now;
        clock_speed = speed;
    }

    // Hyprland covered / DPMS-off outputs
    std::vector<std::pair<int, int>> covered_coords;
    std::vector<std::string> covered_names;

    // Event loop fds
    int epfd = -1;
    int anim_tfd = -1;
    int reload_tfd = -1;
    int hypr_tfd = -1;
    int hypr_reconn_tfd = -1;
    int inotify_fd = -1;
    int hypr_sock2 = -1;
    int uevent_fd = -1;

    bool output_exposed(const Output &o) const {
        if (!o.name.empty() &&
            std::find(covered_names.begin(), covered_names.end(), o.name) != covered_names.end())
            return false;
        std::pair<int, int> xy{o.logical_x, o.logical_y};
        if (std::find(covered_coords.begin(), covered_coords.end(), xy) != covered_coords.end())
            return false;
        return true;
    }

    void arm_timer_ms(int tfd, int ms, bool periodic) {
        itimerspec its{};
        if (ms > 0) {
            its.it_value.tv_sec = ms / 1000;
            its.it_value.tv_nsec = (ms % 1000) * 1000000L;
            if (periodic)
                its.it_interval = its.it_value;
        }
        timerfd_settime(tfd, 0, &its, nullptr);
    }

    void arm_anim_timer() {
        itimerspec its{};
        if (animating) {
            long ns = std::lround(1e9 / cfg.fps);
            its.it_value.tv_sec = ns / 1000000000L;
            its.it_value.tv_nsec = ns % 1000000000L;
            its.it_interval = its.it_value;
        }
        timerfd_settime(anim_tfd, 0, &its, nullptr);
    }

    void bind_dmabuf(uint32_t name, uint32_t version);
    bool create_direct_buffer(ShmBuffer &buf, int w, int h);
    void settle(Output &o);
    bool ensure_vk(Output &o);
    bool render_output_shm(Output &o, bool is_animation);
    bool render_output(Output &o, bool is_animation);
    Output *focused();
    void motion(wl_fixed_t x, wl_fixed_t y);
    void release_pointer();
    void release_seat();
    void pointer_capabilities(uint32_t caps);
    void sync_inputs();
    void setup_output_surface(Output &o);
    void setup_xdg_output(Output &o);
    void setup_lock_socket(bool enabled, const std::string &dir);
    void lock_frame();
    void publish_lock();
    void publish_lock_clock();
    void setup_lock_notifier();
    void connect_hypr();
    void handle_hypr_event();
    void refresh_hypr_state();
    Beat music_beat(double now);
    void animate_effects();
    void schedule();
    void reload_config();
    void update_power();
    void redraw_all();
};

extern const wl_registry_listener kRegistryListener;
} // namespace koi
