// Hyprlock has its own text renderer. Reuse the pond's grid before rasterization.
#define KOI_TEXT_ONLY
#include "pond.cpp"
#include <cstdio>
#include <ctime>
#include <string>

static bool closeColor(uint32_t a, uint32_t b) {
    for (int shift : {0, 8, 16})
        if (abs(int((a >> shift) & 255) - int((b >> shift) & 255)) > 22)
            return false;
    return true;
}

static std::string markup(const Pond &pond) {
    std::string out = "<span line_height=\"12288\">";
    out.reserve(54000);
    uint32_t last = ~0u;
    for (int y = 0; y < pond.rows; y++) {
        if (y)
            out += '\n';
        int n = pond.cols;
        // Keep one complete row to fix the origin when fish leave the edges.
        if (y)
            while (n && !pond.grid[y * pond.cols + n - 1].ch)
                --n;
        if (!n)
            out += ' ';
        for (int x = 0; x < n; x++) {
            Cell cell = pond.grid[y * pond.cols + x];
            if (!cell.ch) {
                out += ' ';
                continue;
            }
            if (last == ~0u || !closeColor(cell.rgb, last)) {
                if (last != ~0u)
                    out += "</span>";
                char tag[32];
                snprintf(tag, sizeof tag, "<span color=\"#%06x\">", cell.rgb);
                out += tag;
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
    out += "</span>";
    return out;
}

int main() {
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    if (!runtime)
        return 1;
    auto state = fopen((std::string(runtime) + "/koi-pond/lock.state").c_str(), "r");
    if (!state)
        return 1;
    double elapsed, start, speed;
    uint32_t colors[Eye + 1];
    if (fscanf(state, "%lf %lf %lf", &elapsed, &start, &speed) != 3)
        return 1;
    for (auto &c : colors)
        if (fscanf(state, "%x", &c) != 1 || c > 0xffffff)
            return 1;
    fclose(state);
    // Avoid composing a full text layer while the panel is asleep or the
    // still image is in use. The surrounding tag preserves a blank glyph.
    bool asleep = false;
    if (auto panel = fopen("/sys/class/drm/card1-eDP-1/enabled", "r")) {
        asleep = fgetc(panel) == 'd';
        fclose(panel);
    }
    // Keep the last pose during the image widget's one-second reload window.
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    double age = std::max(0., now.tv_sec + now.tv_nsec * 1e-9 - start);
    if (asleep || (speed == 0 && age > 1.05)) {
        fputs("<span> </span>", stdout);
        return 0;
    }
    double t = elapsed + age * speed;
    if (!std::isfinite(t) || t < 0 || t > 1e10)
        return 1;
    Pond pond(1920, 1080);
    pond.compose(t, colors);
    auto text = markup(pond);
    fwrite(text.data(), 1, text.size(), stdout);
}
