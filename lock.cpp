// Hyprlock has its own text renderer. Reuse the pond's grid before rasterization.
#define KOI_EMBEDDED
#include <png.h>
#include "pond.cpp"
#include <cstdio>
#include <ctime>
#include <dirent.h>
#include <string>
#include <unistd.h>

static inline bool closeColor(uint32_t a, uint32_t b) {
    return abs(int(a & 255) - int(b & 255)) <= 22 &&
           abs(int((a >> 8) & 255) - int((b >> 8) & 255)) <= 22 &&
           abs(int((a >> 16) & 255) - int((b >> 16) & 255)) <= 22;
}

static inline void appendColorSpan(std::string &out, uint32_t rgb) {
    static constexpr char hex[] = "0123456789abcdef";
    char tag[24] = "<span color=\"#000000\">";
    tag[14] = hex[(rgb >> 20) & 15];
    tag[15] = hex[(rgb >> 16) & 15];
    tag[16] = hex[(rgb >> 12) & 15];
    tag[17] = hex[(rgb >> 8) & 15];
    tag[18] = hex[(rgb >> 4) & 15];
    tag[19] = hex[rgb & 15];
    out.append(tag, 22);
}

static std::string markup(const Pond &pond) {
    // Cover the startup image completely, including empty cells behind moving fish.
    char tag[80];
    std::snprintf(tag, sizeof tag, "<span line_height=\"12288\" background=\"#%06x\">", pond.pal[Water]);
    std::string out = tag;
    out.reserve(48000);
    uint32_t last = ~0u;
    for (int y = 0; y < pond.rows; y++) {
        if (y)
            out += '\n';
        const Cell *row = &pond.grid[y * pond.cols];
        for (int x = 0; x < pond.cols; x++) {
            Cell cell = row[x];
            if (!cell.ch) {
                out += ' ';
                continue;
            }
            if (last == ~0u || !closeColor(cell.rgb, last)) {
                if (last != ~0u)
                    out += "</span>";
                appendColorSpan(out, cell.rgb);
                last = cell.rgb;
            }
            switch (cell.ch) {
            case '&':
                out += "&amp;";
                break;
            case '<':
                out += "&lt;";
                break;
            case '>':
                out += "&gt;";
                break;
            default:
                out += cell.ch;
            }
        }
    }
    if (last != ~0u)
        out += "</span>";
    // The label is shifted up one pixel to match the wallpaper baseline.
    out += '\n';
    out.append(pond.cols, ' ');
    out += "</span>";
    return out;
}

static bool allDisplaysAsleep() {
    DIR *d = opendir("/sys/class/drm");
    if (!d)
        return false;
    int connected = 0, disabled = 0;
    while (dirent *ent = readdir(d)) {
        if (std::strncmp(ent->d_name, "card", 4) != 0 || !std::strchr(ent->d_name, '-'))
            continue;
        std::string base = std::string("/sys/class/drm/") + ent->d_name;
        if (FILE *st = fopen((base + "/status").c_str(), "r")) {
            int c = fgetc(st);
            fclose(st);
            if (c != 'c') // "connected"
                continue;
            connected++;
            if (FILE *en = fopen((base + "/enabled").c_str(), "r")) {
                if (fgetc(en) == 'd') // "disabled"
                    disabled++;
                fclose(en);
            }
        }
    }
    closedir(d);
    return connected > 0 && disabled == connected;
}

// Hyprlock can preload images, but starts label commands only after locking.
// Render from the shared clock without ever sampling the desktop.
static bool firstFrame(Pond &pond, double t, const uint32_t *colors, const std::string &dir) {
    std::vector<uint32_t> pixels(pond.w * pond.h);
    pond.draw(t, colors, pixels.data());
    for (auto &pixel : pixels)
        pixel |= 0xff000000u;
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    image.width = pond.w;
    image.height = pond.h;
    image.format = PNG_FORMAT_BGRA;
    image.flags = PNG_IMAGE_FLAG_FAST;
    const std::string tmp = dir + "/first.png.tmp." + std::to_string(getpid());
    if (png_image_write_to_file(&image, tmp.c_str(), 0, pixels.data(), 0, nullptr) &&
        rename(tmp.c_str(), (dir + "/still.png").c_str()) == 0)
        return true;
    unlink(tmp.c_str());
    return false;
}

int main(int argc, char **argv) {
    const bool preload = argc == 2 && !std::strcmp(argv[1], "--first-frame");
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    if (!runtime)
        return 1;
    std::string rt_dir = std::string(runtime) + "/koi-pond";
    auto state = fopen((rt_dir + "/lock.state").c_str(), "r");
    if (!state)
        return 1;
    double elapsed, start, speed;
    uint32_t colors[Eye + 1];
    if (fscanf(state, "%lf %lf %lf", &elapsed, &start, &speed) != 3) {
        fclose(state);
        return 1;
    }
    for (auto &c : colors) {
        if (fscanf(state, "%x", &c) != 1 || c > 0xffffff) {
            fclose(state);
            return 1;
        }
    }
    fclose(state);
    // Avoid composing a full text layer while all panels are asleep or the
    // still image is in use. The surrounding tag preserves a blank glyph.
    if (preload && speed == 0)
        return 0; // The daemon already published a complete static frame.
    bool asleep = !preload && allDisplaysAsleep();
    // Keep the last pose during the image widget's one-second reload window.
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    double age = std::max(0., now.tv_sec + now.tv_nsec * 1e-9 - start);
    if (asleep || (speed == 0 && age > 1.05)) {
        fputs("<span> </span>", stdout);
        return 0;
    }
    // Aim at presentation, not the keypress. Hyprlock 0.9.7 takes a 100 ms
    // resource poll plus PNG encoding and startup before its first commit.
    constexpr double startupSeconds = 0.17;
    double t = elapsed + (age + (preload ? startupSeconds : 0.0)) * speed;
    if (!std::isfinite(t) || t < 0 || t > 1e10)
        return 1;
    Pond pond(1920, 1080, false, false);
    std::string cache_path = rt_dir + "/lock-cache-1920x1080.bin";
    bool loaded_cache = false;
    if (FILE *rf = fopen(cache_path.c_str(), "rb")) {
        uint32_t magic = 0, npaths = 0, nlilies = 0;
        if (fread(&magic, 4, 1, rf) == 1 && magic == 0x4b4f4932u &&
            fread(&npaths, 4, 1, rf) == 1 && npaths == 3) {
            pond.paths.reserve(npaths);
            loaded_cache = true;
            for (uint32_t i = 0; i < npaths; i++) {
                uint32_t n = 0;
                if (fread(&n, 4, 1, rf) != 1 || n == 0 || n > 100000) {
                    loaded_cache = false;
                    break;
                }
                Route r;
                r.samples.resize(n);
                if (fread(r.samples.data(), sizeof(Vec), n, rf) != n) {
                    loaded_cache = false;
                    break;
                }
                pond.paths.push_back(std::move(r));
            }
            if (loaded_cache && fread(&nlilies, 4, 1, rf) == 1 && nlilies <= 50000) {
                pond.lily_specs.resize(nlilies);
                if (fread(pond.lily_specs.data(), sizeof(Pond::LilySpec), nlilies, rf) != nlilies)
                    loaded_cache = false;
            } else {
                loaded_cache = false;
            }
        }
        fclose(rf);
    }
    if (!loaded_cache) {
        pond.paths.clear();
        pond.prepareRoutes();
        pond.prepareLilies();
        std::string tmp = cache_path + ".tmp." + std::to_string(getpid());
        if (FILE *wf = fopen(tmp.c_str(), "wb")) {
            uint32_t magic = 0x4b4f4932u, npaths = uint32_t(pond.paths.size());
            fwrite(&magic, 4, 1, wf);
            fwrite(&npaths, 4, 1, wf);
            for (const auto &r : pond.paths) {
                uint32_t n = uint32_t(r.samples.size());
                fwrite(&n, 4, 1, wf);
                fwrite(r.samples.data(), sizeof(Vec), n, wf);
            }
            uint32_t nlilies = uint32_t(pond.lily_specs.size());
            fwrite(&nlilies, 4, 1, wf);
            fwrite(pond.lily_specs.data(), sizeof(Pond::LilySpec), nlilies, wf);
            fclose(wf);
            rename(tmp.c_str(), cache_path.c_str());
        }
    }
    if (preload)
        return firstFrame(pond, t, colors, rt_dir) ? 0 : 1;
    pond.compose(t, colors, true);
    auto text = markup(pond);
    fwrite(text.data(), 1, text.size(), stdout);
}
