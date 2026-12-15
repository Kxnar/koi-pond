#include "power.hpp"
#include "files.hpp"
#include <cstring>
#include <dirent.h>
#include <linux/netlink.h>
#include <sys/socket.h>

namespace koi {
bool is_plugged_in() {
    std::string dir_path = get_env("KOI_POWER_SUPPLY_DIR", "/sys/class/power_supply");
    DIR *d = opendir(dir_path.c_str());
    if (!d)
        return true;
    bool on_battery = false;
    while (dirent *ent = readdir(d)) {
        if (ent->d_name[0] == '.')
            continue;
        std::string base = dir_path + "/" + ent->d_name;
        std::string type, value;
        if (!read_file_str(base + "/type", type))
            continue;
        if (trim(type) == "Battery") {
            if (read_file_str(base + "/scope", value) && trim(value) == "Device")
                continue;
            if (read_file_str(base + "/status", value) && trim(value) == "Discharging")
                on_battery = true;
        }
    }
    closedir(d);
    return !on_battery;
}

int open_power_monitor() {
    int fd = socket(AF_NETLINK, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, NETLINK_KOBJECT_UEVENT);
    if (fd < 0)
        return -1;
    sockaddr_nl addr{};
    addr.nl_family = AF_NETLINK;
    addr.nl_groups = 1;
    if (bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) == 0)
        return fd;
    close(fd);
    return -1;
}

bool power_changed(int fd) {
    bool changed = false;
    char buf[4096];
    for (;;) {
        ssize_t size = recv(fd, buf, sizeof buf - 1, 0);
        if (size <= 0)
            return changed;
        buf[size] = '\0';
        for (const char *p = buf; p < buf + size; p += std::strlen(p) + 1)
            if (std::strcmp(p, "SUBSYSTEM=power_supply") == 0)
                changed = true;
    }
}
} // namespace koi
