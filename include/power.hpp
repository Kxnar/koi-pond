#pragma once

namespace koi {
bool is_plugged_in();
int open_power_monitor();
bool power_changed(int fd);
} // namespace koi
