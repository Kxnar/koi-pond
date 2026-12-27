#include "wallpaper.hpp"

namespace koi {
static void shm_buf_release(void *data, wl_buffer *) {
    auto *buf = static_cast<ShmBuffer *>(data);
    buf->busy = false;
}
static const wl_buffer_listener kBufListener = {shm_buf_release};

static bool create_shm_buffer(wl_shm *shm, ShmBuffer &buf, int w, int h) {
    buf.destroy();
    size_t stride = size_t(w) * 4;
    size_t sz = stride * size_t(h);
    int fd = memfd_create("koi-pond", MFD_CLOEXEC);
    if (fd < 0)
        return false;
    if (ftruncate(fd, off_t(sz)) != 0) {
        close(fd);
        return false;
    }
    void *mem = mmap(nullptr, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mem == MAP_FAILED) {
        close(fd);
        return false;
    }
    wl_shm_pool *pool = wl_shm_create_pool(shm, fd, int(sz));
    close(fd);
    if (!pool) {
        munmap(mem, sz);
        return false;
    }
    wl_buffer *wbuf = wl_shm_pool_create_buffer(pool, 0, w, h, int(stride), WL_SHM_FORMAT_XRGB8888);
    wl_shm_pool_destroy(pool);
    if (!wbuf) {
        munmap(mem, sz);
        return false;
    }
    buf.buffer = wbuf;
    buf.pixels = static_cast<uint32_t *>(mem);
    buf.size = sz;
    buf.width = w;
    buf.height = h;
    buf.busy = false;
    buf.prev_grid.clear();
    buf.prev_water = ~0u;
    return true;
}

bool App::ensure_vk(Output &o) {
    if (vk_disabled)
        return false;
    if (!vk_ready) {
        vk_ready = vk_ctx.init();
        if (!vk_ready) {
            vk_disabled = true;
            return false;
        }
    }
    if (o.vk_out.swapchain && o.vk_out.width == o.width && o.vk_out.height == o.height)
        return true;
    // Free CPU SHM slots before attaching Vulkan swapchain
    for (auto &s : o.slots)
        s.destroy();
    if (!o.vk_out.init(&vk_ctx, display, o.surface, o.width, o.height, *o.pond)) {
        vk_disabled = true;
        return false;
    }
    o.pond->releaseScratch();
    malloc_trim(0);
    return true;
}

bool App::render_output_shm(Output &o, bool is_animation) {
    if (!o.configured || o.width < 8 || o.height < 8 || !has_cfg)
        return false;
    if (is_animation && o.frame_pending)
        return false;

    int slot_idx = -1;
    if (!o.slots[0].busy) {
        slot_idx = 0;
        if (o.slots[1].buffer && !o.slots[1].busy && ++o.slot1_idle_frames >= 60) {
            o.slots[1].destroy();
            o.slot1_idle_frames = 0;
            malloc_trim(0);
        }
    } else if (!o.slots[1].busy) {
        slot_idx = 1;
        o.slot1_idle_frames = 0;
    } else {
        // Animation gets another tick. A paused resize or palette change
        // has to wait for a buffer release and the next call to settle().
        if (!is_animation)
            o.needs_static_redraw = true;
        return false;
    }

    ShmBuffer &buf = o.slots[slot_idx];
    // Drivers want rows that start on 256-byte boundaries. A still frame goes
    // through shared memory, which the compositor copies and hands back.
    bool direct = direct_buffers && animating && output_exposed(o) && o.width % 64 == 0;
    bool newly_created = false;
    if (!buf.buffer || buf.width != o.width || buf.height != o.height || direct != (buf.dmabuf >= 0)) {
        if (!(direct && create_direct_buffer(buf, o.width, o.height)) &&
            !create_shm_buffer(shm, buf, o.width, o.height))
            return false;
        wl_buffer_add_listener(buf.buffer, &kBufListener, &buf);
        newly_created = true;
    }
    bool force_full = newly_created || buf.prev_grid.empty();
    buf.access(true);
    o.pond->drawDamageWithState(current_t(), cfg.colors, buf.pixels, buf.prev_grid, buf.prev_water, &o.damage,
                                force_full);
    buf.access(false);
    o.needs_static_redraw = false;
    if (!newly_created && o.damage.empty())
        return false; // The screen already shows this frame.
    o.still = buf.dmabuf < 0;

    if (is_animation) {
        if (o.frame_cb)
            wl_callback_destroy(o.frame_cb);
        o.frame_cb = wl_surface_frame(o.surface);
        o.frame_pending = true;
        static const wl_callback_listener kFrameCb = {[](void *data, wl_callback *cb, uint32_t) {
            auto *out = static_cast<Output *>(data);
            if (out->frame_cb == cb) {
                wl_callback_destroy(cb);
                out->frame_cb = nullptr;
            }
            out->frame_pending = false;
        }};
        wl_callback_add_listener(o.frame_cb, &kFrameCb, &o);
    }

    buf.busy = true;
    wl_surface_attach(o.surface, buf.buffer, 0, 0);
    if (newly_created) {
        wl_surface_damage_buffer(o.surface, 0, 0, o.width, o.height);
    } else {
        for (const auto &r : o.damage)
            wl_surface_damage_buffer(o.surface, r.x, r.y, r.w, r.h);
    }
    wl_surface_commit(o.surface);
    return true;
}

bool App::render_output(Output &o, bool is_animation) {
    if (!o.configured || o.width < 8 || o.height < 8 || !has_cfg)
        return false;
    if (!o.pond || o.pond->w != o.width || o.pond->h != o.height) {
        o.pond = std::make_unique<Pond>(o.width, o.height, true);
        o.pond->prepareGlyphs(true);
    }
    o.pond->weather = cfg.weather;
    if (is_animation && ensure_vk(o)) {
        if (o.vk_out.render(current_t(), cfg.colors, *o.pond)) {
            o.needs_static_redraw = false;
            return true;
        }
        // Retry once on swapchain out-of-date
        o.vk_out.destroy();
        if (ensure_vk(o) && o.vk_out.render(current_t(), cfg.colors, *o.pond)) {
            o.needs_static_redraw = false;
            return true;
        }
        o.vk_out.destroy();
    }
    if (o.vk_out.swapchain) {
        if (o.vk_out.render(current_t(), cfg.colors, *o.pond)) {
            o.needs_static_redraw = false;
            return true;
        }
        o.vk_out.destroy();
    }
    return render_output_shm(o, is_animation);
}

// Leave a still frame behind in ordinary shared memory, so that everything the
// animation needed can be freed.
void App::settle(Output &o) {
    if (o.vk_out.swapchain || !o.still || o.needs_static_redraw) {
        o.vk_out.destroy();
        render_output(o, false);
        if (display)
            wl_display_flush(display);
    }
    o.release_idle_buffers();
}

void App::redraw_all() {
    for (auto &o : outputs) {
        if (o->configured)
            render_output(*o, false);
        else
            o->needs_static_redraw = true;
    }
    if (display)
        wl_display_flush(display);
}
} // namespace koi
