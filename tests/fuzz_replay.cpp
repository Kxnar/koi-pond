// Deterministic corpus replay for all libFuzzer targets.
// Runs in `make test` and `make sanitize` with g++ (no clang required).
#define KOI_FUZZ_REPLAY
#include "fuzz_config.cpp"
#include "fuzz_json.cpp"
#include "fuzz_weather_reply.cpp"

#include <algorithm>
#include <cstdio>
#include <dirent.h>
#include <string>
#include <vector>

namespace {

using FuzzFn = void (*)(const uint8_t *, size_t);

static bool replay_dir(const char *name, const std::string &dir, FuzzFn fn, int &files_run) {
    DIR *d = opendir(dir.c_str());
    if (!d) {
        std::fprintf(stderr, "FAIL: missing corpus directory %s\n", dir.c_str());
        return false;
    }
    std::vector<std::string> names;
    while (dirent *ent = readdir(d)) {
        if (ent->d_name[0] == '.')
            continue;
        names.emplace_back(ent->d_name);
    }
    closedir(d);
    std::sort(names.begin(), names.end());
    if (names.empty()) {
        std::fprintf(stderr, "FAIL: empty corpus directory %s\n", dir.c_str());
        return false;
    }
    // Always include empty input.
    fn(nullptr, 0);
    for (const auto &n : names) {
        std::string path = dir + "/" + n;
        std::string bytes;
        if (!koi::read_file_str(path, bytes)) {
            std::fprintf(stderr, "FAIL: cannot read %s\n", path.c_str());
            return false;
        }
        fn(reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size());
        files_run++;
    }
    std::printf("[PASS] fuzz replay %-14s (%zu seeds)\n", name, names.size());
    return true;
}

} // namespace

int main() {
    int total = 0;
    bool ok = true;
    ok &= replay_dir("config", "tests/corpus/config", fuzz_config, total);
    ok &= replay_dir("json", "tests/corpus/json", fuzz_json, total);
    ok &= replay_dir("weather_reply", "tests/corpus/weather_reply", fuzz_weather_reply, total);

    // Semantic checks on the weather reply seeds (covers WMO codes, geocoding, and wrap rejection).
    auto check_weather_seed = [](const char *file, const char *place, const char *coords,
                                 const char *want_status, koi::Weather::Mode want_mode,
                                 const char *want_coords) -> bool {
        std::string raw;
        if (!koi::read_file_str(std::string("tests/corpus/weather_reply/") + file, raw) ||
            raw.size() < 2) {
            std::fprintf(stderr, "FAIL: missing weather seed %s\n", file);
            return false;
        }
        koi::LocalWeather lw;
        lw.place = place;
        lw.coords = coords;
        lw.parseReply(raw.substr(1));
        if (std::string(lw.status) != want_status || lw.mode != want_mode ||
            (want_coords && lw.coords != want_coords)) {
            std::fprintf(stderr,
                         "FAIL: %s parsed mode=%s status=%s coords=%s (expected %s %s)\n", file,
                         koi::Weather::names[lw.mode], lw.status, lw.coords.c_str(),
                         koi::Weather::names[want_mode], want_status);
            return false;
        }
        return true;
    };
    ok &= check_weather_seed("nearby_ok.bin", "@nearby", "", "waiting", koi::Weather::Clear,
                             "latitude=48.86&longitude=2.35");
    ok &= check_weather_seed("geocode_ok.bin", "Paris, FR", "", "waiting", koi::Weather::Clear,
                             "latitude=48.85&longitude=2.35");
    ok &= check_weather_seed("geocode_empty.bin", "Nowhere", "", "unknown-city",
                             koi::Weather::Clear, "");
    ok &= check_weather_seed("forecast_snow.bin", "Paris, FR", "latitude=48.85&longitude=2.35",
                             "updated", koi::Weather::Snow, nullptr);
    ok &= check_weather_seed("forecast_breeze.bin", "Paris, FR", "latitude=48.85&longitude=2.35",
                             "updated", koi::Weather::Breeze, nullptr);
    ok &= check_weather_seed("code_wrap.bin", "Paris, FR", "latitude=48.85&longitude=2.35",
                             "unavailable", koi::Weather::Clear, nullptr);

    if (ok)
        std::printf("[PASS] fuzz corpus replay (%d total seeds)\n", total);
    return ok ? 0 : 1;
}
