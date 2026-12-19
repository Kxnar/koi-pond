#pragma once
#include <ctime>
#include <sys/epoll.h>

namespace koi {
inline double mono_now() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

inline void add_epoll(int epfd, int fd) {
    if (fd < 0)
        return;
    epoll_event ev{};
    ev.events = EPOLLIN;
    ev.data.fd = fd;
    epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev);
}
} // namespace koi
