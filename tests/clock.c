// Preloaded into the wallpaper by tests/buffers.sh, which then decides what
// time it is by writing milliseconds to $KOI_TEST_CLOCK.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

int clock_gettime(clockid_t id, struct timespec *t) {
    static int (*real)(clockid_t, struct timespec *);
    static int file = -1;
    static long ms;
    if (!real) {
        real = (int (*)(clockid_t, struct timespec *))dlsym(RTLD_NEXT, "clock_gettime");
        file = open(getenv("KOI_TEST_CLOCK"), O_RDONLY | O_CLOEXEC);
    }
    if (id != CLOCK_MONOTONIC)
        return real(id, t);
    char text[24];
    ssize_t n = pread(file, text, sizeof text - 1, 0);
    if (n > 0 && text[n - 1] == '\n') { // Otherwise it is being written.
        text[n] = 0;
        ms = atol(text);
    }
    t->tv_sec = 1000 + ms / 1000;
    t->tv_nsec = ms % 1000 * 1000000;
    return 0;
}
