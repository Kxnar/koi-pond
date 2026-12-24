#pragma once
#include "pond.hpp"
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <string>

namespace {
// Private runtime socket. The label can only request geometry or report a
// pond click. It never passes arbitrary commands, text or keyboard events.
struct LockRequest {
    enum Kind : int { Frame, Click, Preload } kind;
    int hasPoint;
    int x, y;
};

// Pose and pond time to draw. A Preload reply is a prediction which the
// wallpaper then waits at until the lock screen appears.
struct LockReply {
    koi::EffectFrame frame;
    double t;
};

static bool socketAddress(sockaddr_un &addr, const std::string &path) {
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof(addr.sun_path))
        return false;
    std::strcpy(addr.sun_path, path.c_str());
    return true;
}
} // namespace
