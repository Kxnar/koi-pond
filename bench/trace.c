// Preloaded into the wallpaper by live.py. It notes when each frame is committed, which
// buffer it uses, how much of it is damaged and when the compositor releases the buffer.
// The records go to shared memory, so nothing is written or printed while measuring.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client-core.h>

// live.py supplies the headless output dimensions at compile time.
enum { COMMIT = 1, RELEASE = 2, CAPACITY = 1 << 16 };
struct record {
    int64_t time;
    uint64_t object, buffer, area;
    uint32_t rects, kind;
};
static struct {
    _Atomic uint64_t count;
    struct record records[CAPACITY];
} *trace;

typedef struct wl_proxy *(*marshal_fn)(struct wl_proxy *, uint32_t, const struct wl_interface *, uint32_t,
                                       uint32_t, union wl_argument *);
typedef int (*listen_fn)(struct wl_proxy *, void (**)(void), void *);
typedef const char *(*class_fn)(struct wl_proxy *);
static marshal_fn real_marshal;
static listen_fn real_listen;
static class_fn get_class;

static void load(void) {
    if (real_marshal)
        return;
    // Python loads libwayland privately, where RTLD_NEXT can't find it.
    void *lib = dlopen("libwayland-client.so.0", RTLD_LAZY);
    get_class = (class_fn)dlsym(lib, "wl_proxy_get_class");
    real_listen = (listen_fn)dlsym(lib, "wl_proxy_add_listener");
    const char *path = getenv("KOI_BENCH_TRACE");
    int fd = path ? open(path, O_RDWR | O_CLOEXEC) : -1;
    if (fd >= 0) {
        trace = mmap(NULL, sizeof *trace, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (trace == MAP_FAILED)
            trace = NULL;
        close(fd);
    }
    real_marshal = (marshal_fn)dlsym(lib, "wl_proxy_marshal_array_flags");
}

static void note(struct record r) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    r.time = t.tv_sec * 1000000000LL + t.tv_nsec;
    if (trace) {
        uint64_t i = atomic_load(&trace->count);
        if (i < CAPACITY) {
            trace->records[i] = r;
            atomic_store(&trace->count, i + 1);
        }
    }
}

static int clip(int64_t start, int64_t size, int limit) {
    int64_t end = start + size;
    if (start < 0)
        start = 0;
    if (end > limit)
        end = limit;
    return end > start ? (int)(end - start) : 0;
}

// Every request passes through here, including those from libraries and from Mesa.
struct wl_proxy *wl_proxy_marshal_array_flags(struct wl_proxy *proxy, uint32_t opcode,
                                              const struct wl_interface *interface, uint32_t version,
                                              uint32_t flags, union wl_argument *args) {
    static struct record next;
    load();
    if (!strcmp(get_class(proxy), "wl_surface")) {
        if (next.object != (uint64_t)(uintptr_t)proxy)
            next = (struct record){.object = (uint64_t)(uintptr_t)proxy, .kind = COMMIT};
        if (opcode == 1) { // attach
            next.buffer = (uint64_t)(uintptr_t)args[0].o;
        } else if (opcode == 2 || opcode == 9) { // damage, damage_buffer
            next.rects++;
            next.area += (uint64_t)clip(args[0].i, args[2].i, WIDTH) * (uint64_t)clip(args[1].i, args[3].i, HEIGHT);
        } else if (opcode == 6) { // commit
            note(next);
            next = (struct record){.object = next.object, .kind = COMMIT};
        }
    }
    return real_marshal(proxy, opcode, interface, version, flags, args);
}

static struct {
    void *buffer;
    void (*release)(void *, void *);
} listeners[64];

static void released(void *data, void *buffer) {
    note((struct record){.buffer = (uint64_t)(uintptr_t)buffer, .kind = RELEASE});
    for (int i = 0; i < 64; i++)
        if (listeners[i].buffer == buffer) {
            if (listeners[i].release)
                listeners[i].release(data, buffer);
            return;
        }
}

int wl_proxy_add_listener(struct wl_proxy *proxy, void (**implementation)(void), void *data) {
    static void (*wrapper[])(void) = {(void (*)(void))released};
    load();
    if (!strcmp(get_class(proxy), "wl_buffer")) {
        int slot = -1;
        for (int i = 0; i < 64; i++) {
            if (listeners[i].buffer == proxy) {
                slot = i; // The address of a destroyed buffer has been reused
                break;
            }
            if (slot < 0 && !listeners[i].buffer)
                slot = i;
        }
        if (slot >= 0) {
            listeners[slot].buffer = proxy;
            listeners[slot].release = (void (*)(void *, void *))implementation[0];
            return real_listen(proxy, wrapper, data);
        }
    }
    return real_listen(proxy, implementation, data);
}
