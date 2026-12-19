// Native event-driven Wayland wallpaper daemon for Koi Pond.
// Zero Python/GTK overhead, tight damage tracking, idle SHM buffer release,
// event-driven power (udev), config/theme (inotify), and Hyprland fullscreen/DPMS IPC.

#define KOI_EMBEDDED
#include "pond.cpp"
#include "png_min.hpp"
#include "effects.hpp"
#include "lock_effects.hpp"
#include "vk_renderer.hpp"

#include <cctype>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <linux/netlink.h>
#include <malloc.h>
#include <memory>
#include <poll.h>
#include <spawn.h>
#include <string>
#include <sys/epoll.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <vector>
#include <wayland-client.h>

extern "C" {
#define namespace namespace_
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace
#include "xdg-output-unstable-v1-client-protocol.h"
#include "cursor-shape-v1-client-protocol.h"
}

namespace {

static volatile sig_atomic_t g_running = 1;
static void on_signal(int) {
    g_running = 0;
}

static double mono_now() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static std::string get_env(const char *name, const std::string &fallback = "") {
    const char *v = std::getenv(name);
    return (v && *v) ? std::string(v) : fallback;
}

static std::string trim(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a])))
        a++;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
        b--;
    return s.substr(a, b - a);
}

static bool read_file_str(const std::string &path, std::string &out) {
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    out.clear();
    char buf[4096];
    for (;;) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            close(fd);
            return false;
        }
        if (n == 0)
            break;
        out.append(buf, size_t(n));
    }
    close(fd);
    return true;
}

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

static bool write_file_atomic(const std::string &path, const void *data, size_t len) {
    std::string tmp = path + ".tmp." + std::to_string(getpid());
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0)
        return false;
    const uint8_t *p = static_cast<const uint8_t *>(data);
    size_t left = len;
    while (left > 0) {
        ssize_t n = write(fd, p, left);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            close(fd);
            unlink(tmp.c_str());
            return false;
        }
        p += n;
        left -= size_t(n);
    }
    close(fd);
    if (rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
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
        if (key.empty() || val.empty())
            return false;
        doc.entries.push_back({section, std::move(key), std::move(val)});
    }
    return true;
}

static bool unquote_toml_str(const std::string &raw, std::string &out) {
    if (raw.size() >= 2 && ((raw.front() == '"' && raw.back() == '"') ||
                            (raw.front() == '\'' && raw.back() == '\''))) {
        out = raw.substr(1, raw.size() - 2);
        return true;
    }
    return false;
}

static const char *kRoles[Eye + 1] = {
    "water", "wave",   "glint",  "pad_dark", "pad",   "rim",   "vein",  "violet", "pearl",
    "pollen", "ivory", "scarlet", "copper",  "gold",  "honey", "fin",   "silk",   "eye"};

struct Config {
    EffectSettings effects;
    Weather weather;
    std::string place;
    bool animate = true;
    bool hyprlock = true; // Older configs always published lock artwork.
    double fps = 30.0;
    double speed = 1.0;
    std::string palette = "desktop";
    std::string theme;
    uint32_t colors[Eye + 1]{};
};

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

static bool load_config(const std::string &settings_path, const std::string &themes_dir,
                        Config &out, std::string &err) {
    std::string raw_settings, raw_theme, raw_palette;
    if (!read_file_str(settings_path, raw_settings)) {
        err = "Cannot read " + settings_path;
        return false;
    }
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
    if (!parse_double(cfg_doc.get("", "fps"), c.fps) ||
        !parse_double(cfg_doc.get("", "speed"), c.speed)) {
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
    if (preset == "desktop" || preset == "auto") {
        if (read_file_str(themes_dir + "/current", raw_theme) &&
            read_file_str(themes_dir + "/palettes/" + trim(raw_theme) + ".toml", raw_palette) &&
            parse_toml(raw_palette, pal_doc) && pal_doc.has_section("colors")) {
            c.theme = trim(raw_theme);
            if (preset == "auto")
                preset = c.theme == "caelus" ? "reference" : "desktop";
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
            if (!city || !unquote_toml_str(*city, c.place) || trim(c.place).empty() ||
                c.place.size() > 120 || c.place == "@nearby")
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

// --- Power supply check ---
static bool is_plugged_in() {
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

// --- Minimal JSON parser for Hyprland IPC (j/monitors;j/clients) ---
struct Json {
    enum Type { Null, Bool, Num, Str, Arr, Obj } type = Null;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<Json> arr;
    std::vector<std::pair<std::string, Json>> obj;

    const Json *get(const char *k) const {
        if (type != Obj)
            return nullptr;
        for (const auto &kv : obj)
            if (kv.first == k)
                return &kv.second;
        return nullptr;
    }
    std::string str(const char *k, const std::string &def = "") const {
        const Json *v = get(k);
        return (v && v->type == Str) ? v->s : def;
    }
    int integer(const char *k, int def = 0) const {
        const Json *v = get(k);
        return (v && v->type == Num) ? int(std::lround(v->n)) : def;
    }
    bool boolean(const char *k, bool def = false) const {
        const Json *v = get(k);
        return (v && v->type == Bool) ? v->b : def;
    }
};

struct JsonParser {
    const char *p;
    const char *end;
    void ws() {
        while (p < end && std::isspace(static_cast<unsigned char>(*p)))
            p++;
    }
    bool parse_str(std::string &out) {
        if (p >= end || *p != '"')
            return false;
        p++;
        out.clear();
        while (p < end) {
            char c = *p++;
            if (c == '"')
                return true;
            if (c == '\\' && p < end) {
                char e = *p++;
                if (e == 'n')
                    out += '\n';
                else if (e == 't')
                    out += '\t';
                else if (e == 'r')
                    out += '\r';
                else if (e == 'u' && p + 4 <= end) {
                    p += 4;
                    out += '?';
                } else
                    out += e;
            } else {
                out += c;
            }
        }
        return false;
    }
    bool parse(Json &v) {
        ws();
        if (p >= end)
            return false;
        char c = *p;
        if (c == '"') {
            v.type = Json::Str;
            return parse_str(v.s);
        }
        if (c == '{') {
            v.type = Json::Obj;
            p++;
            ws();
            if (p < end && *p == '}') {
                p++;
                return true;
            }
            while (p < end) {
                ws();
                std::string k;
                if (!parse_str(k))
                    return false;
                ws();
                if (p >= end || *p != ':')
                    return false;
                p++;
                Json child;
                if (!parse(child))
                    return false;
                v.obj.emplace_back(std::move(k), std::move(child));
                ws();
                if (p < end && *p == ',') {
                    p++;
                    continue;
                }
                if (p < end && *p == '}') {
                    p++;
                    return true;
                }
                return false;
            }
            return false;
        }
        if (c == '[') {
            v.type = Json::Arr;
            p++;
            ws();
            if (p < end && *p == ']') {
                p++;
                return true;
            }
            while (p < end) {
                Json child;
                if (!parse(child))
                    return false;
                v.arr.push_back(std::move(child));
                ws();
                if (p < end && *p == ',') {
                    p++;
                    continue;
                }
                if (p < end && *p == ']') {
                    p++;
                    return true;
                }
                return false;
            }
            return false;
        }
        if (c == 't' && end - p >= 4 && std::memcmp(p, "true", 4) == 0) {
            v.type = Json::Bool;
            v.b = true;
            p += 4;
            return true;
        }
        if (c == 'f' && end - p >= 5 && std::memcmp(p, "false", 5) == 0) {
            v.type = Json::Bool;
            v.b = false;
            p += 5;
            return true;
        }
        if (c == 'n' && end - p >= 4 && std::memcmp(p, "null", 4) == 0) {
            v.type = Json::Null;
            p += 4;
            return true;
        }
        char *next = nullptr;
        v.n = std::strtod(p, &next);
        if (next == p)
            return false;
        v.type = Json::Num;
        p = next;
        return true;
    }
};

static bool parse_json(const std::string &s, Json &out) {
    JsonParser jp{s.data(), s.data() + s.size()};
    return jp.parse(out);
}

// --- SHM buffer ---
struct ShmBuffer {
    wl_buffer *buffer = nullptr;
    uint32_t *pixels = nullptr;
    size_t size = 0;
    int width = 0;
    int height = 0;
    bool busy = false;
    std::vector<Cell> prev_grid;
    uint32_t prev_water = ~0u;

    void destroy() {
        if (buffer) {
            wl_buffer_destroy(buffer);
            buffer = nullptr;
        }
        if (pixels && pixels != MAP_FAILED) {
            munmap(pixels, size);
            pixels = nullptr;
        }
        size = 0;
        width = height = 0;
        busy = false;
        prev_grid.clear();
        prev_grid.shrink_to_fit();
        prev_water = ~0u;
    }
    ~ShmBuffer() { destroy(); }
};

static void shm_buf_release(void *data, wl_buffer *) {
    auto *buf = static_cast<ShmBuffer *>(data);
    buf->busy = false;
}
static const wl_buffer_listener kBufListener = {shm_buf_release};

static bool create_shm_buffer(wl_shm *shm, ShmBuffer &buf, int w, int h) {
    buf.destroy();
    size_t stride = size_t(w) * 4;
    size_t sz = stride * size_t(h);
    int fd = memfd_create("koi-pond", MFD_CLOEXEC);
    if (fd < 0)
        return false;
    if (ftruncate(fd, off_t(sz)) != 0) {
        close(fd);
        return false;
    }
    void *mem = mmap(nullptr, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mem == MAP_FAILED) {
        close(fd);
        return false;
    }
    wl_shm_pool *pool = wl_shm_create_pool(shm, fd, int(sz));
    close(fd);
    if (!pool) {
        munmap(mem, sz);
        return false;
    }
    wl_buffer *wbuf = wl_shm_pool_create_buffer(pool, 0, w, h, int(stride), WL_SHM_FORMAT_XRGB8888);
    wl_shm_pool_destroy(pool);
    if (!wbuf) {
        munmap(mem, sz);
        return false;
    }
    buf.buffer = wbuf;
    buf.pixels = static_cast<uint32_t *>(mem);
    buf.size = sz;
    buf.width = w;
    buf.height = h;
    buf.busy = false;
    buf.prev_grid.clear();
    buf.prev_water = ~0u;
    wl_buffer_add_listener(wbuf, &kBufListener, &buf);
    return true;
}

struct App;

struct Output {
    App *app = nullptr;
    uint32_t registry_name = 0;
    wl_output *wl_out = nullptr;
    zxdg_output_v1 *xdg_out = nullptr;
    wl_surface *surface = nullptr;
    zwlr_layer_surface_v1 *layer = nullptr;
    wl_callback *frame_cb = nullptr;

    std::string name;
    int logical_x = 0, logical_y = 0;
    int width = 0, height = 0;
    bool configured = false;
    bool frame_pending = false;
    bool needs_static_redraw = true;
    double last_frame_time = 0.0;
    int last_slot = -1;
    int slot1_idle_frames = 0;

    ShmBuffer slots[2];
    vkpond::VkOutput vk_out;
    std::unique_ptr<Pond> pond;
    std::unique_ptr<Interactions> effects;
    bool accepts_pointer = false;

    void clear_effects() {
        if (pond)
            pond->effects = nullptr;
        effects.reset();
    }

    Interactions &interactions() {
        if (!effects)
            effects = std::make_unique<Interactions>();
        return *effects;
    }

    void update_effects(const EffectSettings &cfg, double t, double now) {
        interactions().update(*pond, cfg, t, now);
        pond->effects = &effects->frame;
    }

    std::vector<DamageRect> damage;

    void release_idle_buffers() {
        bool freed = false;
        for (auto &s : slots) {
            if (s.buffer && !s.busy) {
                s.destroy();
                freed = true;
            }
        }
        if (!slots[0].buffer && !slots[1].buffer) {
            last_slot = -1;
            if (pond)
                pond->releaseScratch();
        }
        if (freed)
            malloc_trim(0);
    }

    ~Output() {
        vk_out.destroy();
        if (frame_cb)
            wl_callback_destroy(frame_cb);
        if (layer)
            zwlr_layer_surface_v1_destroy(layer);
        if (surface)
            wl_surface_destroy(surface);
        if (xdg_out)
            zxdg_output_v1_destroy(xdg_out);
        if (wl_out)
            wl_output_destroy(wl_out);
    }
};

struct ChildPipe {
    pid_t pid = -1;
    int fd = -1;
    ~ChildPipe() { stop(); }

    void stop() {
        if (fd >= 0)
            close(fd);
        if (pid > 0) {
            kill(pid, SIGTERM);
            while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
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

static void add_epoll(int epfd, int fd);

#include "local_weather.hpp"

struct App {
    std::string config_home;
    std::string settings_path;
    std::string themes_dir;
    std::string runtime_dir;
    std::string hypr_dir;
    std::string bin_dir;

    wl_display *display = nullptr;
    wl_registry *registry = nullptr;
    wl_compositor *compositor = nullptr;
    wl_shm *shm = nullptr;
    zwlr_layer_shell_v1 *layer_shell = nullptr;
    zxdg_output_manager_v1 *xdg_out_mgr = nullptr;

    std::vector<std::unique_ptr<Output>> outputs;
    vkpond::VkContext vk_ctx;
    bool vk_ready = false;
    bool vk_disabled = false;

    uint32_t seat_name = 0, seat_version = 0, shape_name = 0;
    wl_seat *seat = nullptr;
    wl_pointer *pointer = nullptr;
    wp_cursor_shape_device_v1 *cursor = nullptr;
    wl_surface *focus = nullptr;
    Vec point{};
    std::unique_ptr<Music> music;
    int lock_fd = -1;
    LocalWeather local;
    Config cfg;
    bool has_cfg = false;
    bool ac = false;
    double clock_elapsed = 0.0;
    double clock_mono = 0.0;
    double clock_speed = 0.0;
    double paused_at = 0.0;
    bool animating = false;

    double current_t(double now = -1.0) const {
        if (clock_speed <= 0.0)
            return clock_elapsed;
        if (now < 0.0)
            now = mono_now();
        return clock_elapsed + std::max(0.0, now - clock_mono) * clock_speed;
    }

    void sync_clock() {
        double now = mono_now();
        double speed = (has_cfg && ac && cfg.animate) ? cfg.speed : 0.0;
        clock_elapsed = current_t(now);
        if (clock_speed > 0 && speed <= 0)
            paused_at = now;
        else if (clock_speed <= 0 && speed > 0)
            for (auto &o : outputs)
                if (o->effects)
                    o->effects->skip(now - paused_at);
        clock_mono = now;
        clock_speed = speed;
    }

    // Hyprland covered / DPMS-off outputs
    std::vector<std::pair<int, int>> covered_coords;
    std::vector<std::string> covered_names;

    // Event loop fds
    int epfd = -1;
    int anim_tfd = -1;
    int reload_tfd = -1;
    int hypr_tfd = -1;
    int hypr_reconn_tfd = -1;
    int inotify_fd = -1;
    int hypr_sock2 = -1;
    int uevent_fd = -1;

    bool output_exposed(const Output &o) const {
        if (!o.name.empty() &&
            std::find(covered_names.begin(), covered_names.end(), o.name) != covered_names.end())
            return false;
        std::pair<int, int> xy{o.logical_x, o.logical_y};
        if (std::find(covered_coords.begin(), covered_coords.end(), xy) != covered_coords.end())
            return false;
        return true;
    }

    void arm_timer_ms(int tfd, int ms, bool periodic) {
        itimerspec its{};
        if (ms > 0) {
            its.it_value.tv_sec = ms / 1000;
            its.it_value.tv_nsec = (ms % 1000) * 1000000L;
            if (periodic)
                its.it_interval = its.it_value;
        }
        timerfd_settime(tfd, 0, &its, nullptr);
    }

    void arm_anim_timer() {
        itimerspec its{};
        if (animating) {
            long ns = std::lround(1e9 / cfg.fps);
            its.it_value.tv_sec = ns / 1000000000L;
            its.it_value.tv_nsec = ns % 1000000000L;
            its.it_interval = its.it_value;
        }
        timerfd_settime(anim_tfd, 0, &its, nullptr);
    }

    bool ensure_vk(Output &o) {
        if (vk_disabled)
            return false;
        if (!vk_ready) {
            vk_ready = vk_ctx.init();
            if (!vk_ready) {
                vk_disabled = true;
                return false;
            }
        }
        if (o.vk_out.swapchain && o.vk_out.width == o.width && o.vk_out.height == o.height)
            return true;
        // Free CPU SHM slots before attaching Vulkan swapchain
        for (auto &s : o.slots)
            s.destroy();
        o.last_slot = -1;
        if (!o.vk_out.init(&vk_ctx, display, o.surface, o.width, o.height, *o.pond)) {
            vk_disabled = true;
            return false;
        }
        o.pond->releaseScratch();
        malloc_trim(0);
        return true;
    }

    bool render_output_shm(Output &o, bool is_animation) {
        if (!o.configured || o.width < 8 || o.height < 8 || !has_cfg)
            return false;
        if (is_animation && o.frame_pending)
            return false;

        int slot_idx = -1;
        if (!o.slots[0].busy) {
            slot_idx = 0;
            if (o.slots[1].buffer && !o.slots[1].busy && ++o.slot1_idle_frames >= 60) {
                o.slots[1].destroy();
                o.slot1_idle_frames = 0;
                malloc_trim(0);
            }
        } else if (!o.slots[1].busy) {
            slot_idx = 1;
            o.slot1_idle_frames = 0;
        } else {
            return false; // Both busy; drop frame cleanly
        }

        ShmBuffer &buf = o.slots[slot_idx];
        bool newly_created = false;
        if (!buf.buffer || buf.width != o.width || buf.height != o.height) {
            if (!create_shm_buffer(shm, buf, o.width, o.height))
                return false;
            newly_created = true;
        }
        bool force_full = newly_created || buf.prev_grid.empty();
        o.pond->drawDamageWithState(current_t(), cfg.colors, buf.pixels, buf.prev_grid,
                                    buf.prev_water, &o.damage, force_full);
        o.last_slot = slot_idx;
        o.needs_static_redraw = false;

        if (is_animation) {
            if (o.frame_cb)
                wl_callback_destroy(o.frame_cb);
            o.frame_cb = wl_surface_frame(o.surface);
            o.frame_pending = true;
            static const wl_callback_listener kFrameCb = {
                [](void *data, wl_callback *cb, uint32_t) {
                    auto *out = static_cast<Output *>(data);
                    if (out->frame_cb == cb) {
                        wl_callback_destroy(cb);
                        out->frame_cb = nullptr;
                    }
                    out->frame_pending = false;
                }};
            wl_callback_add_listener(o.frame_cb, &kFrameCb, &o);
        }

        buf.busy = true;
        wl_surface_attach(o.surface, buf.buffer, 0, 0);
        if (force_full || o.damage.empty()) {
            wl_surface_damage_buffer(o.surface, 0, 0, o.width, o.height);
        } else {
            for (const auto &r : o.damage)
                wl_surface_damage_buffer(o.surface, r.x, r.y, r.w, r.h);
        }
        wl_surface_commit(o.surface);
        return true;
    }

    bool render_output(Output &o, bool is_animation) {
        if (!o.configured || o.width < 8 || o.height < 8 || !has_cfg)
            return false;
        if (!o.pond || o.pond->w != o.width || o.pond->h != o.height)
            o.pond = std::make_unique<Pond>(o.width, o.height, true);
        o.pond->weather = cfg.weather;
        if (is_animation && ensure_vk(o)) {
            if (o.vk_out.render(current_t(), cfg.colors, *o.pond)) {
                o.needs_static_redraw = false;
                return true;
            }
            // Retry once on swapchain out-of-date
            o.vk_out.destroy();
            if (ensure_vk(o) && o.vk_out.render(current_t(), cfg.colors, *o.pond)) {
                o.needs_static_redraw = false;
                return true;
            }
            o.vk_out.destroy();
        }
        if (o.vk_out.swapchain) {
            if (o.vk_out.render(current_t(), cfg.colors, *o.pond)) {
                o.needs_static_redraw = false;
                return true;
            }
            o.vk_out.destroy();
        }
        return render_output_shm(o, is_animation);
    }

    Output *focused() {
        for (auto &o : outputs)
            if (o->surface == focus && o->accepts_pointer)
                return o.get();
        return nullptr;
    }

    void motion(wl_fixed_t x, wl_fixed_t y) {
        point = {wl_fixed_to_double(x), wl_fixed_to_double(y)};
        if (cfg.effects.follow)
            if (auto *o = focused())
                o->interactions().point(point, mono_now());
    }

    void release_pointer() {
        if (cursor)
            wp_cursor_shape_device_v1_destroy(cursor);
        if (pointer) {
            if (seat_version >= WL_POINTER_RELEASE_SINCE_VERSION)
                wl_pointer_release(pointer);
            else
                wl_pointer_destroy(pointer);
        }
        pointer = nullptr;
        cursor = nullptr;
        focus = nullptr;
    }

    void release_seat() {
        release_pointer();
        if (seat) {
            if (seat_version >= WL_SEAT_RELEASE_SINCE_VERSION)
                wl_seat_release(seat);
            else
                wl_seat_destroy(seat);
        }
        seat = nullptr;
    }

    void pointer_capabilities(uint32_t caps) {
        if (!(caps & WL_SEAT_CAPABILITY_POINTER)) {
            release_pointer();
            return;
        }
        if (pointer)
            return;
        pointer = wl_seat_get_pointer(seat);
        if (shape_name) {
            auto *mgr = static_cast<wp_cursor_shape_manager_v1 *>(
                wl_registry_bind(registry, shape_name, &wp_cursor_shape_manager_v1_interface, 1));
            cursor = wp_cursor_shape_manager_v1_get_pointer(mgr, pointer);
            wp_cursor_shape_manager_v1_destroy(mgr);
        }
        static const wl_pointer_listener listener = [] {
            wl_pointer_listener l{};
            l.enter = [](void *d, wl_pointer *, uint32_t serial, wl_surface *s, wl_fixed_t x, wl_fixed_t y) {
                auto *app = static_cast<App *>(d);
                app->focus = s;
                if (app->cursor)
                    wp_cursor_shape_device_v1_set_shape(app->cursor, serial, WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
                app->motion(x, y);
            };
            l.leave = [](void *d, wl_pointer *, uint32_t, wl_surface *) {
                static_cast<App *>(d)->focus = nullptr;
            };
            l.motion = [](void *d, wl_pointer *, uint32_t, wl_fixed_t x, wl_fixed_t y) {
                static_cast<App *>(d)->motion(x, y);
            };
            l.button = [](void *d, wl_pointer *, uint32_t, uint32_t, uint32_t, uint32_t state) {
                auto *app = static_cast<App *>(d);
                if (state == WL_POINTER_BUTTON_STATE_PRESSED && app->cfg.effects.click.enabled)
                    if (auto *o = app->focused())
                        o->interactions().click(app->cfg.effects, app->point, mono_now());
            };
            l.axis = [](void *, wl_pointer *, uint32_t, uint32_t, wl_fixed_t) {};
            l.frame = [](void *, wl_pointer *) {};
            l.axis_source = [](void *, wl_pointer *, uint32_t) {};
            l.axis_stop = [](void *, wl_pointer *, uint32_t, uint32_t) {};
            l.axis_discrete = [](void *, wl_pointer *, uint32_t, int32_t) {};
            return l;
        }();
        wl_pointer_add_listener(pointer, &listener, this);
    }

    void sync_inputs() {
        const auto &fx = cfg.effects;
        bool want = animating && (fx.follow || fx.click.enabled);
        if (want && seat_name && !seat) {
            seat = static_cast<wl_seat *>(wl_registry_bind(registry, seat_name, &wl_seat_interface,
                                                          seat_version));
            static const wl_seat_listener listener = {
                [](void *d, wl_seat *, uint32_t caps) { static_cast<App *>(d)->pointer_capabilities(caps); },
                [](void *, wl_seat *, const char *) {}};
            wl_seat_add_listener(seat, &listener, this);
        } else if (!want && seat) {
            release_seat();
        }
        if (!animating || !fx.music.enabled)
            music.reset();
        for (auto &o : outputs) {
            bool visible = animating && output_exposed(*o);
            // Keep the last pose during a manual or battery freeze.
            if (!fx.any() || (clock_speed > 0 && !visible))
                o->clear_effects();
            bool active = want && visible;
            if (o->accepts_pointer == active || !o->surface)
                continue;
            o->accepts_pointer = active;
            wl_region *region = active ? nullptr : wl_compositor_create_region(compositor);
            wl_surface_set_input_region(o->surface, region);
            if (region)
                wl_region_destroy(region);
            wl_surface_commit(o->surface);
        }
    }

    Beat music_beat(double now) {
        if (!cfg.effects.music.enabled)
            return {};
        if (!music)
            music = std::make_unique<Music>(bin_dir);
        return music->tick(now, cfg.effects);
    }

    void animate_effects() {
        double now = mono_now();
        Beat beat = music_beat(now);
        for (auto &o : outputs) {
            if (o->pond && output_exposed(*o)) {
                if (beat.strength > 0)
                    o->interactions().music(*o->pond, now, beat);
                o->update_effects(cfg.effects, current_t(now), now);
            }
        }
    }

    void setup_lock_socket(bool enabled, const std::string &dir) {
        if (enabled == (lock_fd >= 0))
            return;
        std::string path = dir + "/effects.sock";
        if (!enabled) {
            close(lock_fd);
            lock_fd = -1;
            unlink(path.c_str());
            return;
        }
        sockaddr_un addr{};
        if (!socketAddress(addr, path))
            return;
        lock_fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (lock_fd < 0)
            return;
        unlink(path.c_str());
        if (bind(lock_fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) < 0) {
            close(lock_fd);
            lock_fd = -1;
            return;
        }
        add_epoll(epfd, lock_fd);
    }

    void lock_frame() {
        LockRequest req{};
        sockaddr_un client{};
        socklen_t len = sizeof client;
        if (recvfrom(lock_fd, &req, sizeof req, 0, reinterpret_cast<sockaddr *>(&client), &len)
                != sizeof req || outputs.empty() || !ac || !cfg.animate)
            return;
        // Hyprlock has one 1920x1080 label. Use the output under its pointer,
        // falling back to the first display for a keyboard-only session.
        Output *out = outputs.front().get();
        Vec pos{};
        bool found = false;
        if (req.hasPoint) {
            for (auto &o : outputs) {
                Vec local{double(req.x) - o->logical_x, double(req.y) - o->logical_y};
                if (local.x >= 0 && local.y >= 0 && local.x < o->width && local.y < o->height) {
                    out = o.get();
                    pos = local;
                    found = true;
                    break;
                }
            }
        }
        if (!out->pond)
            return;
        auto &state = out->interactions();
        double now = mono_now();
        if (req.kind == LockRequest::Click) {
            if (found)
                state.click(cfg.effects, pos, now);
            return;
        }
        if (req.kind == LockRequest::Frame) {
            if (found && cfg.effects.follow && (pos - state.pointer).length() >= 1)
                state.point(pos, now);
            if (!animating && cfg.effects.music.enabled) {
                // A visible lock can cover a fullscreen app. Sample only
                // while its existing label requests keep arriving.
                Beat beat = music_beat(now);
                if (beat.strength > 0)
                    state.music(*out->pond, now, beat);
                arm_timer_ms(anim_tfd, std::max(500, int(2000 / cfg.fps)), false);
            }
        }
        out->update_effects(cfg.effects, current_t(now), now);
        EffectFrame result = state.frame;
        if (out->width != 1920 || out->height != 1080) {
            auto scale = [&](Vec v) { return Vec{v.x * 1920 / out->width, v.y * 1080 / out->height}; };
            for (auto &fish : result.fish)
                fish.head = scale(fish.head);
            for (int i = 0; i < result.count; i++) {
                result.rings[i].centre = scale(result.rings[i].centre);
                result.rings[i].radius /= out->pond->unit;
            }
        }
        sendto(lock_fd, &result, sizeof result, MSG_NOSIGNAL, reinterpret_cast<sockaddr *>(&client), len);
    }

    void schedule() {
        bool any_exposed = false;
        for (auto &o : outputs) {
            if (output_exposed(*o))
                any_exposed = true;
        }
        bool should_anim = has_cfg && ac && cfg.animate && any_exposed && !outputs.empty();
        if (should_anim != animating) {
            animating = should_anim;
            if (animating) {
                for (auto &o : outputs) {
                    if (o->frame_cb) {
                        wl_callback_destroy(o->frame_cb);
                        o->frame_cb = nullptr;
                    }
                    o->frame_pending = false;
                }
            }
            arm_anim_timer();
        } else if (animating) {
            arm_anim_timer();
        }

        sync_inputs();
        local.sync(epfd, cfg, animating);

        // Release idle Vulkan swapchains -> commit 1 static SHM frame -> release SHM on wl_buffer.release
        bool any_vk_left = false;
        for (auto &o : outputs) {
            if (!animating || !output_exposed(*o)) {
                if (o->vk_out.swapchain) {
                    o->vk_out.destroy();
                    render_output(*o, false);
                    if (display)
                        wl_display_flush(display);
                }
                o->release_idle_buffers();
            } else if (o->vk_out.swapchain) {
                any_vk_left = true;
            }
        }
        if (!animating && !any_vk_left && vk_ready) {
            vk_ctx.destroy();
            vk_ready = false;
            malloc_trim(0);
        }

        if (has_cfg) {
            const char *state = animating ? "swimming" : (any_exposed ? "still" : "fullscreen");
            std::printf("%s %s %s %s\n", cfg.theme.c_str(), cfg.palette.c_str(),
                        ac ? "AC" : "battery", state);
            std::fflush(stdout);
        }
    }

    void redraw_all() {
        for (auto &o : outputs) {
            if (o->configured)
                render_output(*o, false);
            else
                o->needs_static_redraw = true;
        }
        if (display)
            wl_display_flush(display);
    }

    void publish_lock() {
        if (!has_cfg || !cfg.hyprlock || runtime_dir.empty())
            return;
        std::string koi_rt = runtime_dir + "/koi-pond";
        mkdir(koi_rt.c_str(), 0700);
        chmod(koi_rt.c_str(), 0700);

        bool moving = ac && cfg.animate;
        double speed = moving ? cfg.speed : 0.0;
        std::string st_s;
        st_s.reserve(256);
        char buf[128];
        int n = std::snprintf(buf, sizeof buf, "%.12g %.12g %.12g\n", clock_elapsed, clock_mono, speed);
        st_s.append(buf, size_t(n));
        for (int i = 0; i <= Eye; i++) {
            n = std::snprintf(buf, sizeof buf, "%s%06x", i ? " " : "", cfg.colors[i]);
            st_s.append(buf, size_t(n));
        }
        bool interactive = moving && cfg.effects.any();
        setup_lock_socket(interactive, koi_rt);
        if (interactive) {
            n = std::snprintf(buf, sizeof buf, "\nfx %d %d", int(cfg.effects.follow),
                              int(cfg.effects.click.enabled));
            st_s.append(buf, size_t(n));
        }
        if (cfg.weather.mode != Weather::Clear) {
            n = std::snprintf(buf, sizeof buf, "\nweather %s %.6g", Weather::names[cfg.weather.mode],
                              cfg.weather.density);
            st_s.append(buf, size_t(n));
        }
        if (!cfg.place.empty()) {
            n = std::snprintf(buf, sizeof buf, "\nlocal %s %s", Weather::names[cfg.weather.mode],
                              local.status);
            st_s.append(buf, size_t(n));
        }
        write_file_atomic(koi_rt + "/lock.state", st_s.data(), st_s.size());

        if (moving) {
            pngmin::write_solid_png_atomic(koi_rt + "/still.png", 16, 9, cfg.colors[Water]);
        } else {
            Pond tmp_pond(1920, 1080, true);
            tmp_pond.weather = cfg.weather;
            if (!outputs.empty() && outputs.front()->width == tmp_pond.w &&
                outputs.front()->height == tmp_pond.h && outputs.front()->effects)
                tmp_pond.effects = &outputs.front()->effects->frame;
            pngmin::write_pond_png_atomic(koi_rt + "/still.png", tmp_pond, current_t(), cfg.colors);
        }
        malloc_trim(0);

        std::string layout;
        layout.reserve(512);
        layout += "# Managed by Koi Pond\nanimations {\n    enabled = false\n}\nimage {\n    path = ";
        layout += koi_rt;
        layout += "/still.png\n    size = 1080\n    rounding = 0\n    border_size = 0\n    reload_time = ";
        layout += moving ? "1" : "-1";
        layout += "\n    zindex = 0\n}\n";
        if (moving) {
            int interval = std::max(66, int(std::lround(1000.0 / cfg.fps)));
            layout += "label {\n    text = cmd[update:";
            layout += std::to_string(interval);
            layout += "] exec ";
            layout += bin_dir;
            layout += "/koi-lock\n";
            if (cfg.effects.click.enabled) {
                layout += "    onclick = ";
                layout += bin_dir;
                layout += "/koi-lock --click\n";
            }
            layout += "    text_align = left\n    halign = left\n    valign = top\n"
                      "    position = 0, 1\n    font_family = DejaVu Sans Mono Bold\n"
                      "    font_size = 9\n    zindex = 1\n}\n";
        }
        std::string conf_path = config_home + "/koi-pond/hyprlock.conf";
        std::string existing;
        if (!read_file_str(conf_path, existing) || existing != layout)
            write_file_atomic(conf_path, layout.data(), layout.size());
    }

    void reload_config() {
        Config next;
        std::string err;
        if (!load_config(settings_path, themes_dir, next, err)) {
            if (!has_cfg) {
                std::fprintf(stderr, "Config error: %s\n", err.c_str());
                std::exit(1);
            }
            std::printf("Keeping last valid palette. %s\n", err.c_str());
            std::fflush(stdout);
            return;
        }
        for (auto &o : outputs) {
            if (!o->effects)
                continue;
            auto &state = *o->effects;
            if (cfg.effects.chase != next.effects.chase)
                state.start = -1;
            if (cfg.effects.follow != next.effects.follow)
                state.moved = -1e9;
            if (!next.effects.chase && !next.effects.follow)
                for (auto &fish : state.frame.fish)
                    fish.active = false;
            if (cfg.effects.click.enabled != next.effects.click.enabled ||
                cfg.effects.music.enabled != next.effects.music.enabled) {
                for (auto &s : state.splashes)
                    if (!(s.music ? next.effects.music.enabled : next.effects.click.enabled))
                        s = {};
                state.frame.count = 0;
                state.frame.musicEnabled = next.effects.music.enabled;
                state.frame.flash = 0;
            }
        }
        cfg = std::move(next);
        has_cfg = true;
        sync_clock();
        schedule();
        redraw_all();
        publish_lock();
    }

    void update_power() {
        bool online = is_plugged_in();
        if (online != ac) {
            ac = online;
            sync_clock();
            schedule();
            publish_lock();
        }
    }

    // --- Hyprland IPC ---
    void connect_hypr() {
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
        if (connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0 &&
            errno != EINPROGRESS) {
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

    void refresh_hypr_state() {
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

    void setup_output_surface(Output &o) {
        if (!compositor || !layer_shell || o.surface)
            return;
        o.surface = wl_compositor_create_surface(compositor);
        wl_region *empty = wl_compositor_create_region(compositor);
        wl_surface_set_input_region(o.surface, empty);
        wl_region_destroy(empty);

        o.layer = zwlr_layer_shell_v1_get_layer_surface(
            layer_shell, o.surface, o.wl_out, ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND, "koi-pond");
        zwlr_layer_surface_v1_set_anchor(o.layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                                                      ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                                      ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                                                      ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
        zwlr_layer_surface_v1_set_exclusive_zone(o.layer, -1);
        zwlr_layer_surface_v1_set_keyboard_interactivity(
            o.layer, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);

        static const zwlr_layer_surface_v1_listener kLayerListener = {
            [](void *data, zwlr_layer_surface_v1 *ls, uint32_t serial, uint32_t w, uint32_t h) {
                auto *out = static_cast<Output *>(data);
                zwlr_layer_surface_v1_ack_configure(ls, serial);
                bool size_changed = (out->width != int(w) || out->height != int(h));
                if (size_changed)
                    out->clear_effects();
                out->width = int(w);
                out->height = int(h);
                out->configured = true;
                if (out->app->compositor && w > 0 && h > 0) {
                    wl_region *op = wl_compositor_create_region(out->app->compositor);
                    wl_region_add(op, 0, 0, int(w), int(h));
                    wl_surface_set_opaque_region(out->surface, op);
                    wl_region_destroy(op);
                }
                if (out->app->has_cfg && (size_changed || out->needs_static_redraw)) {
                    out->app->render_output(*out, false);
                    wl_display_flush(out->app->display);
                }
                out->app->schedule();
            },
            [](void *data, zwlr_layer_surface_v1 *) {
                auto *out = static_cast<Output *>(data);
                out->configured = false;
            }};
        zwlr_layer_surface_v1_add_listener(o.layer, &kLayerListener, &o);
        wl_surface_commit(o.surface);
    }

    void setup_xdg_output(Output &o) {
        if (!xdg_out_mgr || !o.wl_out || o.xdg_out)
            return;
        o.xdg_out = zxdg_output_manager_v1_get_xdg_output(xdg_out_mgr, o.wl_out);
        static const zxdg_output_v1_listener kXdgOutListener = {
            [](void *data, zxdg_output_v1 *, int32_t x, int32_t y) {
                auto *out = static_cast<Output *>(data);
                out->logical_x = x;
                out->logical_y = y;
            },
            [](void *, zxdg_output_v1 *, int32_t, int32_t) {},
            [](void *data, zxdg_output_v1 *) {
                auto *out = static_cast<Output *>(data);
                out->app->schedule();
            },
            [](void *data, zxdg_output_v1 *, const char *name) {
                auto *out = static_cast<Output *>(data);
                out->name = name ? name : "";
            },
            [](void *, zxdg_output_v1 *, const char *) {}};
        zxdg_output_v1_add_listener(o.xdg_out, &kXdgOutListener, &o);
    }
};

static const wl_registry_listener kRegistryListener = {
    [](void *data, wl_registry *reg, uint32_t name, const char *iface, uint32_t ver) {
        auto *app = static_cast<App *>(data);
        if (std::strcmp(iface, wl_compositor_interface.name) == 0) {
            app->compositor = static_cast<wl_compositor *>(
                wl_registry_bind(reg, name, &wl_compositor_interface, std::min(ver, 4u)));
        } else if (std::strcmp(iface, wl_shm_interface.name) == 0) {
            app->shm = static_cast<wl_shm *>(
                wl_registry_bind(reg, name, &wl_shm_interface, 1));
        } else if (std::strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
            app->layer_shell = static_cast<zwlr_layer_shell_v1 *>(
                wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, std::min(ver, 4u)));
        } else if (std::strcmp(iface, zxdg_output_manager_v1_interface.name) == 0) {
            app->xdg_out_mgr = static_cast<zxdg_output_manager_v1 *>(
                wl_registry_bind(reg, name, &zxdg_output_manager_v1_interface, std::min(ver, 3u)));
        } else if (std::strcmp(iface, wl_seat_interface.name) == 0 && !app->seat_name) {
            app->seat_name = name;
            app->seat_version = std::min(ver, 5u);
            if (app->animating)
                app->sync_inputs();
        } else if (std::strcmp(iface, wp_cursor_shape_manager_v1_interface.name) == 0) {
            app->shape_name = name;
        } else if (std::strcmp(iface, wl_output_interface.name) == 0) {
            auto out = std::make_unique<Output>();
            out->app = app;
            out->registry_name = name;
            out->wl_out = static_cast<wl_output *>(
                wl_registry_bind(reg, name, &wl_output_interface, std::min(ver, 4u)));
            Output *raw = out.get();
            app->outputs.push_back(std::move(out));
            app->setup_xdg_output(*raw);
            app->setup_output_surface(*raw);
        }
    },
    [](void *data, wl_registry *, uint32_t name) {
        auto *app = static_cast<App *>(data);
        if (name == app->seat_name) {
            app->release_seat();
            app->seat_name = 0;
        }
        if (name == app->shape_name)
            app->shape_name = 0;
        for (auto it = app->outputs.begin(); it != app->outputs.end(); ++it) {
            if ((*it)->registry_name == name) {
                if (app->focus == (*it)->surface)
                    app->focus = nullptr;
                app->outputs.erase(it);
                app->schedule();
                break;
            }
        }
    }};

static void add_epoll(int epfd, int fd) {
    if (fd < 0)
        return;
    epoll_event ev{};
    ev.events = EPOLLIN;
    ev.data.fd = fd;
    epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev);
}

static void drain_timerfd(int tfd) {
    uint64_t exp = 0;
    while (read(tfd, &exp, sizeof(exp)) > 0) {
    }
}

} // namespace

int main(int, char **argv) {
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    std::signal(SIGPIPE, SIG_IGN);

    App app;
    std::string home = get_env("HOME");
    app.config_home = get_env("XDG_CONFIG_HOME", home + "/.config");
    app.settings_path = app.config_home + "/koi-pond/pond.toml";
    app.themes_dir = app.config_home + "/desktop-theme";
    app.runtime_dir = get_env("XDG_RUNTIME_DIR");
    {
        char exe[4096];
        ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
        std::string self_path = (n > 0) ? std::string(exe, size_t(n)) : std::string(argv[0]);
        size_t slash = self_path.find_last_of('/');
        app.bin_dir = (slash == std::string::npos) ? "." : self_path.substr(0, slash);
    }
    std::string hypr_sig = get_env("HYPRLAND_INSTANCE_SIGNATURE");
    if (!hypr_sig.empty() && !app.runtime_dir.empty())
        app.hypr_dir = app.runtime_dir + "/hypr/" + hypr_sig;

    app.display = wl_display_connect(nullptr);
    if (!app.display) {
        std::fprintf(stderr, "Failed to connect to Wayland display.\n");
        return 1;
    }
    app.registry = wl_display_get_registry(app.display);
    wl_registry_add_listener(app.registry, &kRegistryListener, &app);
    wl_display_roundtrip(app.display);

    if (!app.compositor || !app.shm || !app.layer_shell) {
        std::fprintf(stderr, "Missing required Wayland globals (compositor/shm/layer-shell).\n");
        return 1;
    }

    // Bind xdg_output and layer surfaces for outputs seen before globals arrived
    for (auto &o : app.outputs) {
        app.setup_xdg_output(*o);
        app.setup_output_surface(*o);
    }
    wl_display_roundtrip(app.display);

    app.epfd = epoll_create1(EPOLL_CLOEXEC);
    app.anim_tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    app.reload_tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    app.hypr_tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    app.hypr_reconn_tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);

    int wl_fd = wl_display_get_fd(app.display);
    add_epoll(app.epfd, wl_fd);
    add_epoll(app.epfd, app.anim_tfd);
    add_epoll(app.epfd, app.reload_tfd);
    add_epoll(app.epfd, app.hypr_tfd);
    add_epoll(app.epfd, app.hypr_reconn_tfd);

    // inotify for settings & desktop-theme
    app.inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (app.inotify_fd >= 0) {
        uint32_t mask = IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE | IN_ATTRIB;
        inotify_add_watch(app.inotify_fd, (app.config_home + "/koi-pond").c_str(), mask);
        inotify_add_watch(app.inotify_fd, app.themes_dir.c_str(), mask);
        inotify_add_watch(app.inotify_fd, (app.themes_dir + "/palettes").c_str(), mask);
        add_epoll(app.epfd, app.inotify_fd);
    }

    // Kernel netlink monitor for power_supply uevents (replaces libudev).
    app.uevent_fd = socket(AF_NETLINK, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, NETLINK_KOBJECT_UEVENT);
    if (app.uevent_fd >= 0) {
        sockaddr_nl nl{};
        nl.nl_family = AF_NETLINK;
        nl.nl_groups = 1; // kernel uevents
        if (bind(app.uevent_fd, reinterpret_cast<sockaddr *>(&nl), sizeof nl) == 0) {
            add_epoll(app.epfd, app.uevent_fd);
        } else {
            close(app.uevent_fd);
            app.uevent_fd = -1;
        }
    }

    app.ac = is_plugged_in();
    // Default to minimal CPU-SHM renderer (~10 MB RSS, 0 GPU/LLVM overhead).
    // Opt into Vulkan compute renderer with KOI_RENDERER=vulkan.
    app.vk_disabled = (get_env("KOI_RENDERER") != "vulkan");
    app.connect_hypr();
    app.reload_config();

    epoll_event events[16];
    while (g_running) {
        while (wl_display_prepare_read(app.display) != 0)
            wl_display_dispatch_pending(app.display);
        if (wl_display_flush(app.display) < 0 && errno != EAGAIN) {
            wl_display_cancel_read(app.display);
            break;
        }
        int n = epoll_wait(app.epfd, events, 16, -1);
        if (n < 0) {
            wl_display_cancel_read(app.display);
            if (errno == EINTR)
                continue;
            break;
        }
        bool wl_ready = false;
        for (int i = 0; i < n; i++) {
            if (events[i].data.fd == wl_fd)
                wl_ready = true;
        }
        if (wl_ready) {
            if (wl_display_read_events(app.display) < 0)
                break;
            wl_display_dispatch_pending(app.display);
            // Release idle buffers as soon as wl_buffer.release arrives
            if (!app.animating) {
                for (auto &o : app.outputs)
                    o->release_idle_buffers();
            }
        } else {
            wl_display_cancel_read(app.display);
        }

        for (int i = 0; i < n; i++) {
            int fd = events[i].data.fd;
            if (fd == wl_fd)
                continue;
            if (fd == app.anim_tfd) {
                drain_timerfd(app.anim_tfd);
                if (app.animating) {
                    if (app.cfg.effects.any())
                        app.animate_effects();
                    bool rendered = false;
                    for (auto &o : app.outputs) {
                        if (app.output_exposed(*o))
                            rendered |= app.render_output(*o, true);
                    }
                    if (rendered)
                        wl_display_flush(app.display);
                } else {
                    // Last visible lock frame expired over a fullscreen app.
                    app.music.reset();
                }
            } else if (fd == app.local.timer || fd == app.local.fetch.fd) {
                if (fd == app.local.timer)
                    drain_timerfd(fd);
                else
                    app.local.finish();
                auto previous = app.cfg.weather.mode;
                app.local.sync(app.epfd, app.cfg, app.animating);
                if (previous != app.cfg.weather.mode)
                    app.redraw_all();
                app.publish_lock();
            } else if (fd == app.lock_fd) {
                app.lock_frame();
            } else if (fd == app.inotify_fd) {
                alignas(inotify_event) char ibuf[4096];
                bool trigger = false;
                bool immediate = false;
                for (;;) {
                    ssize_t r = read(app.inotify_fd, ibuf, sizeof(ibuf));
                    if (r <= 0)
                        break;
                    for (ssize_t off = 0; off < r;) {
                        auto *ev = reinterpret_cast<inotify_event *>(ibuf + off);
                        if (ev->len > 0) {
                            std::string fn(ev->name);
                            if (fn == "pond.toml" && (ev->mask & IN_MOVED_TO)) {
                                trigger = true;
                                immediate = true;
                            } else if (fn == "current" || fn == "pond.toml" ||
                                       (fn.size() >= 5 &&
                                        fn.compare(fn.size() - 5, 5, ".toml") == 0)) {
                                trigger = true;
                            }
                        }
                        off += sizeof(inotify_event) + ev->len;
                    }
                }
                if (immediate) {
                    app.arm_timer_ms(app.reload_tfd, 0, false);
                    app.reload_config();
                } else if (trigger) {
                    app.arm_timer_ms(app.reload_tfd, 100, false);
                }
            } else if (fd == app.reload_tfd) {
                drain_timerfd(app.reload_tfd);
                app.reload_config();
            } else if (fd == app.uevent_fd) {
                char ubuf[4096];
                bool power_event = false;
                for (;;) {
                    ssize_t r = recv(app.uevent_fd, ubuf, sizeof ubuf - 1, 0);
                    if (r <= 0)
                        break;
                    ubuf[r] = '\0';
                    const char *p = ubuf, *end = ubuf + r;
                    while (p < end) {
                        if (std::strcmp(p, "SUBSYSTEM=power_supply") == 0)
                            power_event = true;
                        p += std::strlen(p) + 1;
                    }
                }
                if (power_event)
                    app.update_power();
            } else if (fd == app.hypr_sock2) {
                char hbuf[8192];
                ssize_t r = recv(app.hypr_sock2, hbuf, sizeof(hbuf), 0);
                if (r <= 0) {
                    epoll_ctl(app.epfd, EPOLL_CTL_DEL, app.hypr_sock2, nullptr);
                    close(app.hypr_sock2);
                    app.hypr_sock2 = -1;
                    app.arm_timer_ms(app.hypr_reconn_tfd, 1000, false);
                } else {
                    static const char *prefixes[] = {
                        "fullscreen",   "workspace",       "activespecial",       "monitor",
                        "openwindow",   "closewindow",     "movewindow",          "moveworkspace",
                        "configreloaded", "swapactiveworkspaces", "dpms"};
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
                        app.arm_timer_ms(app.hypr_tfd, 50, false);
                }
            } else if (fd == app.hypr_tfd) {
                drain_timerfd(app.hypr_tfd);
                app.refresh_hypr_state();
            } else if (fd == app.hypr_reconn_tfd) {
                drain_timerfd(app.hypr_reconn_tfd);
                app.connect_hypr();
            }
        }
    }

    app.release_seat();
    app.setup_lock_socket(false, app.runtime_dir + "/koi-pond");
    app.outputs.clear();
    app.vk_ctx.destroy();
    if (app.uevent_fd >= 0)
        close(app.uevent_fd);
    if (app.hypr_sock2 >= 0)
        close(app.hypr_sock2);
    if (app.inotify_fd >= 0)
        close(app.inotify_fd);
    close(app.anim_tfd);
    close(app.reload_tfd);
    close(app.hypr_tfd);
    close(app.hypr_reconn_tfd);
    close(app.epfd);
    if (app.xdg_out_mgr)
        zxdg_output_manager_v1_destroy(app.xdg_out_mgr);
    if (app.layer_shell)
        zwlr_layer_shell_v1_destroy(app.layer_shell);
    if (app.shm)
        wl_shm_destroy(app.shm);
    if (app.compositor)
        wl_compositor_destroy(app.compositor);
    if (app.registry)
        wl_registry_destroy(app.registry);
    if (app.display)
        wl_display_disconnect(app.display);
    return 0;
}
