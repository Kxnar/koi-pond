#pragma once
#include "effects.hpp"
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <spawn.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>

namespace koi {
struct ChildPipe {
    pid_t pid = -1;
    int fd = -1;
    ~ChildPipe() { stop(); }

    void stop() {
        if (fd >= 0)
            close(fd);
        if (pid > 0) {
            kill(pid, SIGTERM);
            while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {
            }
        }
        fd = -1;
        pid = -1;
    }

    bool start(char **argv) {
        int pipefd[2];
        if (pipe2(pipefd, O_CLOEXEC | O_NONBLOCK) < 0)
            return false;
        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_adddup2(&actions, pipefd[1], STDOUT_FILENO);
        int error = posix_spawnp(&pid, argv[0], &actions, nullptr, argv, environ);
        posix_spawn_file_actions_destroy(&actions);
        close(pipefd[1]);
        if (error) {
            std::fprintf(stderr, "Cannot start %s: %s\n", argv[0], std::strerror(error));
            close(pipefd[0]);
            pid = -1;
            return false;
        }
        fd = pipefd[0];
        return true;
    }
};

struct Music : ChildPipe {
    std::string path;
    BeatDetector detector;
    double retry = 0;
    explicit Music(const std::string &bin) : path(bin + "/build/koi-music") {}

    // Process each audio hop once, even when several arrive in one frame.
    Beat tick(double now, const EffectSettings &cfg) {
        if (now < retry)
            return {};
        char *argv[] = {path.data(), nullptr};
        if (fd < 0 && !start(argv)) {
            retry = now + 5;
            return {};
        }
        Spectrum levels[128];
        ssize_t bytes = read(fd, levels, sizeof levels);
        if (bytes < 0 && (errno == EAGAIN || errno == EINTR))
            return {};
        if (bytes <= 0) {
            stop();
            detector = {};
            retry = now + 3;
            return {};
        }
        Beat beat;
        for (size_t i = 0; i < size_t(bytes) / sizeof(Spectrum); i++) {
            Beat hit = detector.feed(levels[i], cfg.sensitivity, cfg.music.cooldown);
            if (hit.strength > beat.strength)
                beat = hit;
        }
        return beat;
    }
};
} // namespace koi
