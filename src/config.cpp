#include "config.hpp"
#include "files.hpp"

namespace koi {
static bool parse_double(const std::string &s, double &out) {
    if (s.empty())
        return false;
    char *end = nullptr;
    double v = std::strtod(s.c_str(), &end);
    if (end == s.c_str() || *end != '\0' || !std::isfinite(v))
        return false;
    out = v;
    return true;
}

// --- Minimal TOML parser for pond.toml & desktop-theme palettes ---
struct TomlDoc {
    struct Entry {
        std::string section, key, val;
    };
    std::vector<Entry> entries;

    const std::string *find(const std::string &section, const std::string &key) const {
        for (auto it = entries.rbegin(); it != entries.rend(); ++it)
            if (it->section == section && it->key == key)
                return &it->val;
        return nullptr;
    }
    bool has_section(const std::string &section) const {
        for (const auto &e : entries)
            if (e.section == section)
                return true;
        return false;
    }
    std::string get(const std::string &section, const std::string &key) const {
        const std::string *p = find(section, key);
        return p ? *p : std::string();
    }
};

static std::string strip_toml_comment(const std::string &line) {
    bool in_dq = false, in_sq = false;
    for (size_t i = 0; i < line.size(); i++) {
        char c = line[i];
        if (c == '"' && !in_sq && (i == 0 || line[i - 1] != '\\'))
            in_dq = !in_dq;
        else if (c == '\'' && !in_dq)
            in_sq = !in_sq;
        else if (c == '#' && !in_dq && !in_sq)
            return line.substr(0, i);
    }
    return line;
}

static bool parse_toml(const std::string &text, TomlDoc &doc) {
    doc.entries.clear();
    std::string section;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t nl = text.find('\n', pos);
        size_t end = (nl == std::string::npos) ? text.size() : nl;
        std::string line = text.substr(pos, end - pos);
        pos = (nl == std::string::npos) ? text.size() + 1 : nl + 1;
        std::string s = trim(strip_toml_comment(line));
        if (s.empty())
            continue;
        if (s.front() == '[' && s.back() == ']') {
            section = trim(s.substr(1, s.size() - 2));
            continue;
        }
        size_t eq = s.find('=');
        if (eq == std::string::npos)
            return false;
        std::string key = trim(s.substr(0, eq));
        std::string val = trim(s.substr(eq + 1));
        if (key.empty() || val.empty() || doc.find(section, key))
            return false;
        doc.entries.push_back({section, std::move(key), std::move(val)});
    }
    return true;
}

static bool unquote_toml_str(const std::string &raw, std::string &out) {
    if (raw.size() >= 2 &&
        ((raw.front() == '"' && raw.back() == '"') || (raw.front() == '\'' && raw.back() == '\''))) {
        out = raw.substr(1, raw.size() - 2);
        return true;
    }
    return false;
}

const char *const kRoles[Eye + 1] = {"water",  "wave",   "glint", "pad_dark", "pad",   "rim",
                                     "vein",   "violet", "pearl", "pollen",   "ivory", "scarlet",
                                     "copper", "gold",   "honey", "fin",      "silk",  "eye"};

static bool parse_hex6(const std::string &s, uint32_t &out) {
    if (s.size() != 7 || s[0] != '#')
        return false;
    uint32_t v = 0;
    for (int i = 1; i < 7; i++) {
        char c = s[i];
        int d = -1;
        if (c >= '0' && c <= '9')
            d = c - '0';
        else if (c >= 'a' && c <= 'f')
            d = 10 + (c - 'a');
        else if (c >= 'A' && c <= 'F')
            d = 10 + (c - 'A');
        else
            return false;
        v = (v << 4) | uint32_t(d);
    }
    out = v;
    return true;
}

bool load_config(const std::string &path, const std::string &themes_dir, Config &out, std::string &err) {
    std::string text;
    if (!read_file_str(path, text)) {
        err = "Cannot read " + path;
        return false;
    }
    return parse_config(text, themes_dir, out, err);
}

bool parse_config(const std::string &raw_settings, const std::string &themes_dir, Config &out,
                  std::string &err) {
    std::string raw_theme, raw_palette;
    TomlDoc cfg_doc, pal_doc;
    if (!parse_toml(raw_settings, cfg_doc)) {
        err = "Malformed pond.toml";
        return false;
    }
    Config c;
    if (const std::string *hl = cfg_doc.find("", "hyprlock")) {
        if (*hl != "true" && *hl != "false") {
            err = "Invalid hyprlock";
            return false;
        }
        c.hyprlock = (*hl == "true");
    }
    std::string anim_s = cfg_doc.get("", "animate");
    if (anim_s == "true")
        c.animate = true;
    else if (anim_s == "false")
        c.animate = false;
    else {
        err = "Invalid animate";
        return false;
    }
    if (!parse_double(cfg_doc.get("", "fps"), c.fps) || !parse_double(cfg_doc.get("", "speed"), c.speed)) {
        err = "Invalid fps or speed";
        return false;
    }
    if (!(c.fps >= 1.0 && c.fps <= 60.0) || !(c.speed >= 0.05 && c.speed <= 5.0)) {
        err = "Out-of-range fps or speed";
        return false;
    }
    if (!unquote_toml_str(cfg_doc.get("", "palette"), c.palette)) {
        err = "Invalid palette";
        return false;
    }
    std::string preset = c.palette;
    c.theme = "Original";
    if (preset == "auto")
        preset = "desktop";
    if (preset == "desktop") {
        if (read_file_str(themes_dir + "/current", raw_theme) &&
            read_file_str(themes_dir + "/palettes/" + trim(raw_theme) + ".toml", raw_palette) &&
            parse_toml(raw_palette, pal_doc) && pal_doc.has_section("colors")) {
            c.theme = trim(raw_theme);
        } else {
            preset = "reference";
            pal_doc.entries.clear();
        }
    }
    if (preset != "reference" && preset != "desktop") {
        err = "Expected auto, reference or desktop";
        return false;
    }

    // Parse desktop colors
    auto desktop_color = [&](const std::string &name) -> std::string {
        if (const std::string *raw = pal_doc.find("colors", name)) {
            std::string v;
            if (unquote_toml_str(*raw, v))
                return v;
        }
        return name;
    };

    uint32_t water_rgb = 0;
    for (int i = 0; i <= Eye; i++) {
        const char *role = kRoles[i];
        const std::string *raw_spec = cfg_doc.find("overrides", role);
        if (!raw_spec)
            raw_spec = cfg_doc.find(preset, role);
        if (!raw_spec) {
            err = std::string("Missing role ") + role;
            return false;
        }
        std::string spec;
        if (!unquote_toml_str(*raw_spec, spec)) {
            err = std::string("Invalid string for ") + role;
            return false;
        }
        // Split spec into 1 or 2 whitespace-separated tokens
        size_t p = 0, n = spec.size();
        auto next_tok = [&](std::string &tok) -> bool {
            while (p < n && std::isspace(static_cast<unsigned char>(spec[p])))
                p++;
            size_t a = p;
            while (p < n && !std::isspace(static_cast<unsigned char>(spec[p])))
                p++;
            if (p == a)
                return false;
            tok = spec.substr(a, p - a);
            return true;
        };
        std::string name, amt_str, extra;
        if (!next_tok(name) || (next_tok(amt_str) && next_tok(extra))) {
            err = std::string("Invalid spec for ") + role;
            return false;
        }
        double weight = 1.0;
        if (!amt_str.empty()) {
            if (!parse_double(amt_str, weight)) {
                err = std::string("Invalid intensity for ") + role;
                return false;
            }
            if (!(weight >= 0.0 && weight <= 1.0)) {
                err = std::string("Out-of-range intensity for ") + role;
                return false;
            }
        }
        std::string hex_val = desktop_color(name);
        uint32_t target = 0;
        if (!parse_hex6(hex_val, target)) {
            err = std::string("Invalid colour for ") + role + ": " + hex_val;
            return false;
        }
        uint32_t base = (i == 0) ? 0u : water_rgb;
        uint32_t blended = 0;
        for (int shift : {0, 8, 16}) {
            int bg = int((base >> shift) & 255);
            int fg = int((target >> shift) & 255);
            int v = int(std::lround(bg + (fg - bg) * weight));
            blended |= uint32_t(std::clamp(v, 0, 255)) << shift;
        }
        c.colors[i] = blended;
        if (i == 0)
            water_rgb = blended;
    }
    // Missing sections retain opt-out defaults on older installations.
    auto &fx = c.effects;
    auto toggle = [&](const char *section, bool &enabled) {
        const std::string *v = cfg_doc.find(section, "enabled");
        if (!v)
            return;
        if (*v != "true" && *v != "false")
            err = std::string("Invalid ") + section + ".enabled";
        enabled = (*v == "true");
    };
    auto number = [&](const char *section, const char *key, double &value, double lo, double hi) {
        const std::string *v = cfg_doc.find(section, key);
        if (!v)
            return;
        double n = 0;
        if (!parse_double(*v, n) || !(n >= lo && n <= hi))
            err = std::string("Invalid ") + section + "." + key;
        else
            value = n;
    };
    toggle("follow", fx.follow);
    number("follow", "speed", fx.followSpeed, 60, 1000);
    number("follow", "spread", fx.spread, 30, 400);
    number("follow", "linger", fx.linger, .2, 60);
    toggle("chase", fx.chase);
    number("chase", "interval", fx.interval, 2, 600);
    number("chase", "duration", fx.duration, 1, 60);
    number("chase", "speed", fx.chaseSpeed, 60, 1000);
    number("chase", "gap", fx.gap, 0, 400);
    auto splash = [&](const char *section, SplashSettings &style, double minDelay) {
        toggle(section, style.enabled);
        number(section, "radius", style.radius, 40, 700);
        number(section, "duration", style.duration, .2, 8);
        number(section, "intensity", style.intensity, .1, 4);
        number(section, "cooldown", style.cooldown, minDelay, 5);
    };
    splash("click", fx.click, 0);
    splash("music", fx.music, .1);
    number("music", "sensitivity", fx.sensitivity, .1, 10);
    if (const std::string *mode_raw = cfg_doc.find("weather", "mode")) {
        std::string name;
        if (!unquote_toml_str(*mode_raw, name))
            err = "Invalid weather.mode";
        else if (name == "nearby")
            c.place = "@nearby";
        else if (name == "auto") {
            const std::string *city = cfg_doc.find("weather", "city");
            if (!city || !unquote_toml_str(*city, c.place) || trim(c.place).empty() || c.place.size() > 120 ||
                c.place == "@nearby")
                err = "Set weather.city before enabling auto weather";
        } else if (!c.weather.setMode(name.c_str()))
            err = "Invalid weather.mode";
    }
    number("weather", "density", c.weather.density, .25, 2);
    if (!err.empty())
        return false;
    out = std::move(c);
    return true;
}
} // namespace koi
