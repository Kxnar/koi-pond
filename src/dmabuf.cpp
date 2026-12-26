// Buffers which the compositor can draw from directly.
//
// A shared-memory buffer has to be copied into a texture, and with a moving
// scene that copy costs the compositor more than drawing the pond costs us. The
// kernel's udmabuf driver wraps ordinary memory as a dmabuf instead. We still
// draw with the CPU, and the GPU then reads the same pages.
#include "wallpaper.hpp"
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <linux/udmabuf.h>
#include <sys/ioctl.h>

namespace koi {
constexpr uint32_t xrgb8888 = 0x34325258; // DRM_FORMAT_XRGB8888, "XR24"

void App::bind_dmabuf(uint32_t name, uint32_t version) {
    // Version 3 lists formats one at a time. Later ones need a shared table.
    if (version < 3 || get_env("KOI_BUFFERS") == "shm" || access("/dev/udmabuf", R_OK | W_OK) != 0)
        return;
    dmabuf = static_cast<zwp_linux_dmabuf_v1 *>(
        wl_registry_bind(registry, name, &zwp_linux_dmabuf_v1_interface, 3));
    static const zwp_linux_dmabuf_v1_listener listener = {
        [](void *, zwp_linux_dmabuf_v1 *, uint32_t) {},
        [](void *data, zwp_linux_dmabuf_v1 *, uint32_t format, uint32_t high, uint32_t low) {
            if (format == xrgb8888 && high == 0 && low == 0) // Plain rows of pixels.
                static_cast<App *>(data)->direct_buffers = true;
        }};
    zwp_linux_dmabuf_v1_add_listener(dmabuf, &listener, this);
}

// Wrap the memory and offer it to the compositor. Either may refuse.
static wl_buffer *import(App &app, int fd, int w, int h) {
    // Wait for the answer on a queue of its own, so that no other event is
    // handled in the middle of a frame.
    wl_event_queue *queue = wl_display_create_queue(app.display);
    auto *factory = static_cast<zwp_linux_dmabuf_v1 *>(wl_proxy_create_wrapper(app.dmabuf));
    wl_proxy_set_queue(reinterpret_cast<wl_proxy *>(factory), queue);
    auto *params = zwp_linux_dmabuf_v1_create_params(factory);
    wl_proxy_wrapper_destroy(factory);
    wl_buffer *buffer = nullptr;
    static const zwp_linux_buffer_params_v1_listener listener = {
        [](void *data, zwp_linux_buffer_params_v1 *, wl_buffer *made) {
            *static_cast<wl_buffer **>(data) = made;
        },
        [](void *, zwp_linux_buffer_params_v1 *) {}};
    zwp_linux_buffer_params_v1_add_listener(params, &listener, &buffer);
    zwp_linux_buffer_params_v1_add(params, fd, 0, 0, uint32_t(w) * 4, 0, 0);
    zwp_linux_buffer_params_v1_create(params, w, h, xrgb8888, 0);
    wl_display_roundtrip_queue(app.display, queue);
    if (buffer)
        wl_proxy_set_queue(reinterpret_cast<wl_proxy *>(buffer), nullptr);
    zwp_linux_buffer_params_v1_destroy(params);
    wl_event_queue_destroy(queue);
    return buffer;
}

bool App::create_direct_buffer(ShmBuffer &buf, int w, int h) {
    buf.destroy();
    size_t page = size_t(sysconf(_SC_PAGESIZE));
    size_t size = (size_t(w) * 4 * size_t(h) + page - 1) / page * page;
    int memory = memfd_create("koi-pond", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    int driver = open("/dev/udmabuf", O_RDWR | O_CLOEXEC);
    void *pixels = MAP_FAILED;
    // The driver insists that the memory can never shrink.
    if (memory >= 0 && driver >= 0 && ftruncate(memory, off_t(size)) == 0 &&
        fcntl(memory, F_ADD_SEALS, F_SEAL_SHRINK) == 0) {
        udmabuf_create request{};
        request.memfd = uint32_t(memory);
        request.flags = UDMABUF_FLAGS_CLOEXEC;
        request.size = size;
        buf.dmabuf = ioctl(driver, UDMABUF_CREATE, &request);
        if (buf.dmabuf >= 0)
            pixels = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, memory, 0);
    }
    if (driver >= 0)
        close(driver);
    if (memory >= 0)
        close(memory);
    if (pixels != MAP_FAILED) {
        buf.pixels = static_cast<uint32_t *>(pixels);
        buf.size = size;
        buf.buffer = import(*this, buf.dmabuf, w, h);
    }
    if (!buf.buffer) {
        direct_buffers = false; // Use shared memory from now on.
        buf.destroy();
        return false;
    }
    buf.width = w;
    buf.height = h;
    return true;
}

// Wait for the GPU to finish with the last frame drawn from these pages, and
// keep the two views of the memory coherent.
void ShmBuffer::access(bool begin) const {
    if (dmabuf < 0)
        return;
    dma_buf_sync sync{};
    sync.flags = (begin ? DMA_BUF_SYNC_START : DMA_BUF_SYNC_END) | DMA_BUF_SYNC_WRITE;
    while (ioctl(dmabuf, DMA_BUF_IOCTL_SYNC, &sync) < 0 && (errno == EINTR || errno == EAGAIN)) {
    }
}
} // namespace koi
