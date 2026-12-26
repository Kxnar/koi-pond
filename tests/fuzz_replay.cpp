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

    // Regression check: code_wrap.bin (weather_code = 2^32 + 71) must not wrap to snow.
    {
        std::string raw;
        if (!koi::read_file_str("tests/corpus/weather_reply/code_wrap.bin", raw) || raw.size() < 2) {
            std::fprintf(stderr, "FAIL: missing tests/corpus/weather_reply/code_wrap.bin\n");
            return 1;
        }
        koi::LocalWeather lw;
        lw.place = "Paris, FR";
        lw.coords = "latitude=48.85&longitude=2.35";
        lw.parseReply(raw.substr(1));
        if (lw.mode != koi::Weather::Clear || std::string(lw.status) != "unavailable") {
            std::fprintf(stderr, "FAIL: code_wrap.bin wrapped to mode=%s status=%s\n",
                         koi::Weather::names[lw.mode], lw.status);
            return 1;
        }
    }

    if (ok)
        std::printf("[PASS] fuzz corpus replay (%d total seeds)\n", total);
    return ok ? 0 : 1;
}
