// Time or check the renderer's real per-frame path, built against any ref's headers.
// Usage: frames time|check SCENE BUFFERS SEGMENTS FRAMES CPU [WIDTH HEIGHT]
#if __has_include("pond.hpp")
#include "pond.hpp"
#else
#include "pond.cpp" // Before the split into include/ and src/
#endif
#if __has_include("effects.hpp")
#include "effects.hpp"
#define HAVE_EFFECTS
#endif
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <linux/perf_event.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace koi {} // Missing before the split
using namespace koi;

static constexpr double fps = 30;
// The reference palette from pond.toml.
static const uint32_t colors[] = {0x19191b, 0x304849, 0x496464, 0x203024, 0x467042, 0x619459,
                                  0x385c39, 0xb58acb, 0xebddf6, 0xefbb57, 0xe5ded5, 0xdf4834,
                                  0xa83a29, 0xefb449, 0xc88025, 0xa5a4a2, 0xb9b4ad, 0x100f13};

struct Slot {
    uint32_t *pixels;
    std::vector<Cell> grid;
    uint32_t water = ~0u;
};

// The only call into the code being measured. If its signature changes, adapt it here
// and keep the old form working, so that old refs can still be compared.
static void draw(Pond &pond, double t, Slot &slot, std::vector<DamageRect> &damage) {
    pond.drawDamageWithState(t, colors, slot.pixels, slot.grid, slot.water, &damage, false);
}

static int counter(uint64_t config, int group) {
    perf_event_attr attr{};
    attr.type = PERF_TYPE_HARDWARE;
    attr.size = sizeof attr;
    attr.config = config;
    attr.disabled = group < 0;
    attr.exclude_kernel = attr.exclude_hv = 1;
    return int(syscall(SYS_perf_event_open, &attr, 0, -1, group, 0));
}
static uint64_t value(int fd) {
    uint64_t v = 0;
    return fd >= 0 && read(fd, &v, sizeof v) == sizeof v ? v : 0;
}
static int64_t cpu_ns() {
    timespec t;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return t.tv_sec * 1000000000LL + t.tv_nsec;
}
static uint64_t digest(const uint32_t *pixels, int count) {
    uint64_t h = 0x9e3779b97f4a7c15, v;
    for (int i = 0; i + 1 < count; i += 2) {
        std::memcpy(&v, pixels + i, 8);
        h = (h ^ v) * 0xff51afd7ed558ccd;
        h ^= h >> 32;
    }
    if (count & 1)
        h = (h ^ pixels[count - 1]) * 0xff51afd7ed558ccd;
    return h;
}

int main(int argc, char **argv) {
    if (argc != 7 && argc != 9)
        return 2;
    const int W = argc == 9 ? std::atoi(argv[7]) : 1920;
    const int H = argc == 9 ? std::atoi(argv[8]) : 1080;
    if (W < 8 || H < 8 || W > 8192 || H > 8192)
        return 2;
    const bool check = !std::strcmp(argv[1], "check");
    const char *scene = argv[2];
    const int buffers = std::atoi(argv[3]), segments_n = std::atoi(argv[4]), frames = std::atoi(argv[5]);
    if (int cpu = std::atoi(argv[6]); cpu >= 0) {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(cpu, &set);
        if (sched_setaffinity(0, sizeof set, &set) != 0) {
            std::perror("sched_setaffinity");
            return 1;
        }
    }
    if (buffers < 1 || buffers > 2)
        return 2;
    const bool interactive = !std::strcmp(scene, "effects");

    Pond pond(W, H);
#if __has_include("weather.hpp")
    if (!interactive && !pond.weather.setMode(scene))
        return 2;
#else
    if (std::strcmp(scene, "clear"))
        return 3;
#endif
    // Shared mappings, like the wallpaper's own buffers.
    Slot slots[2];
    for (int i = 0; i < buffers; i++) {
        slots[i].pixels = static_cast<uint32_t *>(
            mmap(nullptr, W * H * 4, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0));
        if (slots[i].pixels == MAP_FAILED)
            return 1;
    }
    std::vector<uint32_t> screen, old;
    std::vector<uint8_t> covered;
    if (check) {
        covered.resize(W * H);
        screen.resize(W * H);
        old.resize(W * H);
    }
    std::vector<DamageRect> damage;
    const int instructions = counter(PERF_COUNT_HW_INSTRUCTIONS, -1);
    const int cycles = counter(PERF_COUNT_HW_CPU_CYCLES, instructions);

#ifdef HAVE_EFFECTS
    EffectSettings settings;
    settings.follow = settings.chase = settings.click.enabled = settings.music.enabled = true;
    std::unique_ptr<Interactions> fx;
    // A cursor circling the pond, a click every 0.4 s and a beat every 0.25 s.
    auto interact = [&](int tick, double t) {
        fx->point({W * (.5 + .3 * cos(t * .8)), H * (.5 + .3 * sin(t * .8))}, t);
        if (tick % 12 == 0)
            fx->click(settings, {W * hash(tick, 3), H * hash(tick, 5)}, t);
        if (tick % 8 == 0) {
            Beat beat;
            beat.strength = 1;
            beat.band = tick / 8 % 3;
            fx->music(pond, t, beat);
        }
        fx->update(pond, settings, t, t);
        pond.effects = &fx->frame;
    };
#else
    if (interactive)
        return 3;
#endif

    for (int s = 0; s < segments_n; s++) {
        // Spread the segments over one 68 s lap of the slowest fish.
        const double start = 5 + s * 68. / segments_n;
        constexpr int warmup = 4;
        int tick = 0;
#ifdef HAVE_EFFECTS
        // Let rings and pursuits build up before drawing anything.
        if (interactive) {
            fx = std::make_unique<Interactions>();
            for (; tick < 90; tick++)
                interact(tick, start + tick / fps);
        }
#endif
        for (int f = -warmup; f < frames; f++, tick++) {
            const double t = start + tick / fps;
            Slot &slot = slots[(f + warmup) % buffers];
            if (check)
                std::memcpy(old.data(), slot.pixels, W * H * 4);
            ioctl(instructions, PERF_EVENT_IOC_ENABLE, PERF_IOC_FLAG_GROUP);
            const int64_t begin = cpu_ns();
#ifdef HAVE_EFFECTS
            if (interactive)
                interact(tick, t);
#endif
            draw(pond, t, slot, damage);
            const int64_t end = cpu_ns();
            ioctl(instructions, PERF_EVENT_IOC_DISABLE, PERF_IOC_FLAG_GROUP);
            if (f < 0)
                ioctl(instructions, PERF_EVENT_IOC_RESET, PERF_IOC_FLAG_GROUP);
            if (!check) {
                if (f >= 0)
                    std::printf("%lld ", static_cast<long long>(end - begin));
                if (f == frames - 1)
                    std::printf("%llu %llu\n", static_cast<unsigned long long>(value(instructions)),
                                static_cast<unsigned long long>(value(cycles)));
                continue;
            }

            // Keep the picture a compositor would show if it copied only the damage.
            int64_t area = 0;
            std::fill(covered.begin(), covered.end(), 0);
            for (const auto &r : damage) {
                area += int64_t(r.w) * r.h;
                for (int y = r.y; y < r.y + r.h; y++) {
                    const size_t at = size_t(y) * W + r.x;
                    std::memcpy(&screen[at], slot.pixels + at, size_t(r.w) * 4);
                    std::memset(&covered[at], 1, size_t(r.w));
                }
            }
            if (f < 0)
                continue;
            int cells = 0, stale = 0, touched = 0;
            for (int row = 0; row < H; row += pond.ch)
                for (int col = 0; col < W; col += pond.cw) {
                    bool changed = false;
                    for (int y = row; y < std::min(H, row + pond.ch) && !changed; y++)
                        changed = std::memcmp(&old[size_t(y) * W + col], slot.pixels + size_t(y) * W + col,
                                              size_t(std::min(W - col, pond.cw)) * 4) != 0;
                    cells += changed;
                }
            for (int i = 0; i < W * H; i++) {
                stale += screen[i] != slot.pixels[i];
                touched += covered[i];
            }
            std::printf("%016llx %lld %d %zu %d %d\n", static_cast<unsigned long long>(digest(slot.pixels, W * H)),
                        static_cast<long long>(area), touched, damage.size(), cells, stale);
        }
    }
}
