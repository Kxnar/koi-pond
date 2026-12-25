// libFuzzer target for koi::parse_json and Json accessors (include/json.hpp).
#include "json.hpp"
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>

// integer() must round in-range numbers and fall back to the default otherwise.
// lround() of 1e300 or 2^32+71 used to give 0 or 71.
static void check_integer(const koi::Json &obj, const koi::Json &v, const char *key) {
    int got = obj.integer(key, -7);
    if (v.type != koi::Json::Num || !std::isfinite(v.n) || std::round(v.n) < double(INT_MIN) ||
        std::round(v.n) > double(INT_MAX)) {
        if (got != -7)
            std::abort();
    } else if (double(got) != std::round(v.n)) {
        std::abort();
    }
}

static void walk_json(const koi::Json &v, int depth = 0) {
    if (depth > 64)
        return;
    if (v.type == koi::Json::Obj) {
        (void)v.str("name");
        (void)v.integer("fullscreen");
        (void)v.integer("x");
        (void)v.integer("y");
        (void)v.integer("weather_code", -1);
        (void)v.boolean("mapped");
        for (const auto &kv : v.obj) {
            // get() returns the first match, so only check keys seen first.
            if (v.get(kv.first.c_str()) == &kv.second)
                check_integer(v, kv.second, kv.first.c_str());
            walk_json(kv.second, depth + 1);
        }
    } else if (v.type == koi::Json::Arr) {
        for (const auto &el : v.arr)
            walk_json(el, depth + 1);
    }
}

void fuzz_json(const uint8_t *data, size_t size) {
    std::string raw(reinterpret_cast<const char *>(data), size);
    koi::Json doc;
    if (koi::parse_json(raw, doc))
        walk_json(doc);
}

#ifndef KOI_FUZZ_REPLAY
extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    fuzz_json(data, size);
    return 0;
}
#endif
