#include "wallpaper.hpp"
#include "json.hpp"
#include <sys/socket.h>
#include <sys/un.h>

namespace koi {

void App::connect_hypr() {
    if (hypr_dir.empty())
        return;
    if (hypr_sock2 >= 0) {
        epoll_ctl(epfd, EPOLL_CTL_DEL, hypr_sock2, nullptr);
        close(hypr_sock2);
        hypr_sock2 = -1;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
        return;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::string path = hypr_dir + "/.socket2.sock";
    if (path.size() >= sizeof(addr.sun_path)) {
        close(fd);
        return;
    }
    std::strcpy(addr.sun_path, path.c_str());
    if (connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0 && errno != EINPROGRESS) {
        close(fd);
        arm_timer_ms(hypr_reconn_tfd, 2000, false);
        return;
    }
    hypr_sock2 = fd;
    epoll_event ev{};
    ev.events = EPOLLIN | EPOLLHUP | EPOLLERR;
    ev.data.fd = hypr_sock2;
    epoll_ctl(epfd, EPOLL_CTL_ADD, hypr_sock2, &ev);
    arm_timer_ms(hypr_tfd, 50, false);
}

void App::handle_hypr_event() {
    char hbuf[8192];
    ssize_t r = recv(hypr_sock2, hbuf, sizeof(hbuf), 0);
    if (r <= 0) {
        epoll_ctl(epfd, EPOLL_CTL_DEL, hypr_sock2, nullptr);
        close(hypr_sock2);
        hypr_sock2 = -1;
        arm_timer_ms(hypr_reconn_tfd, 1000, false);
    } else {
        static const char *prefixes[] = {
            "fullscreen",  "workspace",  "activespecial", "monitor",        "openwindow",
            "closewindow", "movewindow", "moveworkspace", "configreloaded", "swapactiveworkspaces",
            "dpms"};
        bool relevant = false;
        const char *p = hbuf, *end = hbuf + r;
        while (p < end && !relevant) {
            const char *nl = static_cast<const char *>(std::memchr(p, '\n', size_t(end - p)));
            size_t len = nl ? size_t(nl - p) : size_t(end - p);
            for (const char *pre : prefixes) {
                size_t plen = std::strlen(pre);
                if (len >= plen && std::memcmp(p, pre, plen) == 0) {
                    relevant = true;
                    break;
                }
            }
            p = nl ? nl + 1 : end;
        }
        if (relevant)
            arm_timer_ms(hypr_tfd, 50, false);
    }
}

void App::refresh_hypr_state() {
    if (hypr_dir.empty())
        return;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return;
    timeval tv{0, 300000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::string path = hypr_dir + "/.socket.sock";
    if (path.size() >= sizeof(addr.sun_path)) {
        close(fd);
        return;
    }
    std::strcpy(addr.sun_path, path.c_str());
    if (connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        close(fd);
        arm_timer_ms(hypr_tfd, 2000, false);
        return;
    }
    const char cmd[] = "[[BATCH]]j/monitors;j/clients";
    if (send(fd, cmd, sizeof(cmd) - 1, 0) < 0) {
        close(fd);
        return;
    }
    std::string data;
    char buf[16384];
    for (;;) {
        ssize_t n = recv(fd, buf, sizeof(buf), 0);
        if (n <= 0)
            break;
        data.append(buf, size_t(n));
    }
    close(fd);
    size_t sep = data.find("\n\n\n");
    if (sep == std::string::npos)
        return;
    Json mons, clients;
    if (!parse_json(data.substr(0, sep), mons) || !parse_json(data.substr(sep + 3), clients))
        return;
    if (mons.type != Json::Arr || clients.type != Json::Arr)
        return;

    std::vector<std::string> fs_spaces;
    auto has_fs = [&](const std::string &s) {
        return std::find(fs_spaces.begin(), fs_spaces.end(), s) != fs_spaces.end();
    };
    for (const auto &c : clients.arr) {
        if (c.boolean("mapped") && !c.boolean("hidden") && c.integer("fullscreen") == 2) {
            if (const Json *ws = c.get("workspace")) {
                std::string wn = ws->str("name");
                if (!has_fs(wn))
                    fs_spaces.push_back(std::move(wn));
            }
        }
    }
    std::vector<std::pair<int, int>> next_coords;
    std::vector<std::string> next_names;
    for (const auto &m : mons.arr) {
        bool covered = false;
        if (!m.boolean("dpmsStatus", true) || m.boolean("disabled", false))
            covered = true;
        if (const Json *aw = m.get("activeWorkspace"))
            if (has_fs(aw->str("name")))
                covered = true;
        if (const Json *sw = m.get("specialWorkspace"))
            if (!sw->str("name").empty() && has_fs(sw->str("name")))
                covered = true;
        if (covered) {
            next_coords.emplace_back(m.integer("x"), m.integer("y"));
            std::string mname = m.str("name");
            if (!mname.empty())
                next_names.push_back(std::move(mname));
        }
    }
    std::sort(next_coords.begin(), next_coords.end());
    next_coords.erase(std::unique(next_coords.begin(), next_coords.end()), next_coords.end());
    std::sort(next_names.begin(), next_names.end());
    next_names.erase(std::unique(next_names.begin(), next_names.end()), next_names.end());
    if (next_coords != covered_coords || next_names != covered_names) {
        covered_coords = std::move(next_coords);
        covered_names = std::move(next_names);
        schedule();
    }
}
} // namespace koi
