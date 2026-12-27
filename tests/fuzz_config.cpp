// libFuzzer target for koi::parse_config (src/config.cpp).
#define KOI_TEXT_ONLY
#include "config.hpp"
#include <cstddef>
#include <cstdint>
#include <string>

void fuzz_config(const uint8_t *data, size_t size) {
    std::string raw(reinterpret_cast<const char *>(data), size);
    koi::Config cfg;
    std::string err;
    koi::parse_config(raw, "tests/corpus/theme", cfg, err);
}

#ifndef KOI_FUZZ_REPLAY
extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    fuzz_config(data, size);
    return 0;
}
#endif
