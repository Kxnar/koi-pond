#pragma once
#include "effects.hpp"
#include <string>

namespace koi {
extern const char *const kRoles[Eye + 1];

struct Config {
    EffectSettings effects;
    Weather weather;
    std::string place;
    bool animate = true;
    bool hyprlock = true; // Older configs always published lock artwork.
    double fps = 30.0;
    double speed = 1.0;
    std::string palette = "reference";
    std::string theme;
    uint32_t colors[Eye + 1]{};
};

bool parse_config(const std::string &text, const std::string &themes_dir, Config &out, std::string &err);
bool load_config(const std::string &path, const std::string &themes_dir, Config &out, std::string &err);
} // namespace koi
