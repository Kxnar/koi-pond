#include "wallpaper.hpp"

namespace koi {
Output *App::focused() {
    for (auto &o : outputs)
        if (o->surface == focus && o->accepts_pointer)
            return o.get();
    return nullptr;
}

void App::motion(wl_fixed_t x, wl_fixed_t y) {
    point = {wl_fixed_to_double(x), wl_fixed_to_double(y)};
    if (cfg.effects.follow)
        if (auto *o = focused())
            o->interactions().point(point, pond_now());
}

void App::release_pointer() {
    if (cursor)
        wp_cursor_shape_device_v1_destroy(cursor);
    if (pointer) {
        if (seat_version >= WL_POINTER_RELEASE_SINCE_VERSION)
            wl_pointer_release(pointer);
        else
            wl_pointer_destroy(pointer);
    }
    pointer = nullptr;
    cursor = nullptr;
    focus = nullptr;
}

void App::release_seat() {
    release_pointer();
    if (seat) {
        if (seat_version >= WL_SEAT_RELEASE_SINCE_VERSION)
            wl_seat_release(seat);
        else
            wl_seat_destroy(seat);
    }
    seat = nullptr;
}

void App::pointer_capabilities(uint32_t caps) {
    if (!(caps & WL_SEAT_CAPABILITY_POINTER)) {
        release_pointer();
        return;
    }
    if (pointer)
        return;
    pointer = wl_seat_get_pointer(seat);
    if (shape_name) {
        auto *mgr = static_cast<wp_cursor_shape_manager_v1 *>(
            wl_registry_bind(registry, shape_name, &wp_cursor_shape_manager_v1_interface, 1));
        cursor = wp_cursor_shape_manager_v1_get_pointer(mgr, pointer);
        wp_cursor_shape_manager_v1_destroy(mgr);
    }
    static const wl_pointer_listener listener = [] {
        wl_pointer_listener l{};
        l.enter = [](void *d, wl_pointer *, uint32_t serial, wl_surface *s, wl_fixed_t x, wl_fixed_t y) {
            auto *app = static_cast<App *>(d);
            app->focus = s;
            if (app->cursor)
                wp_cursor_shape_device_v1_set_shape(app->cursor, serial,
                                                    WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
            app->motion(x, y);
        };
        l.leave = [](void *d, wl_pointer *, uint32_t, wl_surface *) {
            static_cast<App *>(d)->focus = nullptr;
        };
        l.motion = [](void *d, wl_pointer *, uint32_t, wl_fixed_t x, wl_fixed_t y) {
            static_cast<App *>(d)->motion(x, y);
        };
        l.button = [](void *d, wl_pointer *, uint32_t, uint32_t, uint32_t, uint32_t state) {
            auto *app = static_cast<App *>(d);
            if (state == WL_POINTER_BUTTON_STATE_PRESSED && app->cfg.effects.click.enabled)
                if (auto *o = app->focused())
                    o->interactions().click(app->cfg.effects, app->point, app->pond_now());
        };
        l.axis = [](void *, wl_pointer *, uint32_t, uint32_t, wl_fixed_t) {};
        l.frame = [](void *, wl_pointer *) {};
        l.axis_source = [](void *, wl_pointer *, uint32_t) {};
        l.axis_stop = [](void *, wl_pointer *, uint32_t, uint32_t) {};
        l.axis_discrete = [](void *, wl_pointer *, uint32_t, int32_t) {};
        return l;
    }();
    wl_pointer_add_listener(pointer, &listener, this);
}

void App::sync_inputs() {
    const auto &fx = cfg.effects;
    bool want = animating && (fx.follow || fx.click.enabled);
    if (want && seat_name && !seat) {
        seat =
            static_cast<wl_seat *>(wl_registry_bind(registry, seat_name, &wl_seat_interface, seat_version));
        static const wl_seat_listener listener = {
            [](void *d, wl_seat *, uint32_t caps) { static_cast<App *>(d)->pointer_capabilities(caps); },
            [](void *, wl_seat *, const char *) {}};
        wl_seat_add_listener(seat, &listener, this);
    } else if (!want && seat) {
        release_seat();
    }
    if (!animating || !fx.music.enabled)
        music.reset();
    for (auto &o : outputs) {
        bool visible = animating && output_exposed(*o);
        // Keep the last pose during a manual or battery freeze.
        if (!fx.any() || (clock_speed > 0 && !visible))
            o->clear_effects();
        bool active = want && visible;
        if (o->accepts_pointer == active || !o->surface)
            continue;
        o->accepts_pointer = active;
        wl_region *region = active ? nullptr : wl_compositor_create_region(compositor);
        wl_surface_set_input_region(o->surface, region);
        if (region)
            wl_region_destroy(region);
        wl_surface_commit(o->surface);
    }
}

void App::setup_output_surface(Output &o) {
    if (!compositor || !layer_shell || o.surface)
        return;
    o.surface = wl_compositor_create_surface(compositor);
    wl_region *empty = wl_compositor_create_region(compositor);
    wl_surface_set_input_region(o.surface, empty);
    wl_region_destroy(empty);

    o.layer = zwlr_layer_shell_v1_get_layer_surface(layer_shell, o.surface, o.wl_out,
                                                    ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND, "koi-pond");
    zwlr_layer_surface_v1_set_anchor(
        o.layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                     ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_exclusive_zone(o.layer, -1);
    zwlr_layer_surface_v1_set_keyboard_interactivity(o.layer,
                                                     ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);

    static const zwlr_layer_surface_v1_listener kLayerListener = {
        [](void *data, zwlr_layer_surface_v1 *ls, uint32_t serial, uint32_t w, uint32_t h) {
            auto *out = static_cast<Output *>(data);
            zwlr_layer_surface_v1_ack_configure(ls, serial);
            bool size_changed = (out->width != int(w) || out->height != int(h));
            if (size_changed)
                out->clear_effects();
            out->width = int(w);
            out->height = int(h);
            out->configured = true;
            if (out->app->compositor && w > 0 && h > 0) {
                wl_region *op = wl_compositor_create_region(out->app->compositor);
                wl_region_add(op, 0, 0, int(w), int(h));
                wl_surface_set_opaque_region(out->surface, op);
                wl_region_destroy(op);
            }
            if (out->app->has_cfg && (size_changed || out->needs_static_redraw)) {
                out->app->render_output(*out, false);
                wl_display_flush(out->app->display);
            }
            out->app->schedule();
        },
        [](void *data, zwlr_layer_surface_v1 *) {
            auto *out = static_cast<Output *>(data);
            out->configured = false;
        }};
    zwlr_layer_surface_v1_add_listener(o.layer, &kLayerListener, &o);
    wl_surface_commit(o.surface);
}

void App::setup_xdg_output(Output &o) {
    if (!xdg_out_mgr || !o.wl_out || o.xdg_out)
        return;
    o.xdg_out = zxdg_output_manager_v1_get_xdg_output(xdg_out_mgr, o.wl_out);
    static const zxdg_output_v1_listener kXdgOutListener = {
        [](void *data, zxdg_output_v1 *, int32_t x, int32_t y) {
            auto *out = static_cast<Output *>(data);
            out->logical_x = x;
            out->logical_y = y;
        },
        [](void *, zxdg_output_v1 *, int32_t, int32_t) {},
        [](void *data, zxdg_output_v1 *) {
            auto *out = static_cast<Output *>(data);
            out->app->schedule();
        },
        [](void *data, zxdg_output_v1 *, const char *name) {
            auto *out = static_cast<Output *>(data);
            out->name = name ? name : "";
        },
        [](void *, zxdg_output_v1 *, const char *) {}};
    zxdg_output_v1_add_listener(o.xdg_out, &kXdgOutListener, &o);
}

const wl_registry_listener kRegistryListener = {
    [](void *data, wl_registry *reg, uint32_t name, const char *iface, uint32_t ver) {
        auto *app = static_cast<App *>(data);
        if (std::strcmp(iface, wl_compositor_interface.name) == 0) {
            app->compositor = static_cast<wl_compositor *>(
                wl_registry_bind(reg, name, &wl_compositor_interface, std::min(ver, 4u)));
        } else if (std::strcmp(iface, wl_shm_interface.name) == 0) {
            app->shm = static_cast<wl_shm *>(wl_registry_bind(reg, name, &wl_shm_interface, 1));
        } else if (std::strcmp(iface, zwp_linux_dmabuf_v1_interface.name) == 0) {
            app->bind_dmabuf(name, ver);
        } else if (std::strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
            app->layer_shell = static_cast<zwlr_layer_shell_v1 *>(
                wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, std::min(ver, 4u)));
        } else if (std::strcmp(iface, zxdg_output_manager_v1_interface.name) == 0) {
            app->xdg_out_mgr = static_cast<zxdg_output_manager_v1 *>(
                wl_registry_bind(reg, name, &zxdg_output_manager_v1_interface, std::min(ver, 3u)));
        } else if (std::strcmp(iface, hyprland_lock_notifier_v1_interface.name) == 0) {
            app->lock_notifier = static_cast<hyprland_lock_notifier_v1 *>(
                wl_registry_bind(reg, name, &hyprland_lock_notifier_v1_interface, 1));
            app->setup_lock_notifier();
        } else if (std::strcmp(iface, wl_seat_interface.name) == 0 && !app->seat_name) {
            app->seat_name = name;
            app->seat_version = std::min(ver, 5u);
            if (app->animating)
                app->sync_inputs();
        } else if (std::strcmp(iface, wp_cursor_shape_manager_v1_interface.name) == 0) {
            app->shape_name = name;
        } else if (std::strcmp(iface, wl_output_interface.name) == 0) {
            auto out = std::make_unique<Output>();
            out->app = app;
            out->registry_name = name;
            out->wl_out = static_cast<wl_output *>(
                wl_registry_bind(reg, name, &wl_output_interface, std::min(ver, 4u)));
            Output *raw = out.get();
            app->outputs.push_back(std::move(out));
            app->setup_xdg_output(*raw);
            app->setup_output_surface(*raw);
        }
    },
    [](void *data, wl_registry *, uint32_t name) {
        auto *app = static_cast<App *>(data);
        if (name == app->seat_name) {
            app->release_seat();
            app->seat_name = 0;
        }
        if (name == app->shape_name)
            app->shape_name = 0;
        for (auto it = app->outputs.begin(); it != app->outputs.end(); ++it) {
            if ((*it)->registry_name == name) {
                if (app->focus == (*it)->surface)
                    app->focus = nullptr;
                app->outputs.erase(it);
                app->schedule();
                break;
            }
        }
    }};
} // namespace koi
