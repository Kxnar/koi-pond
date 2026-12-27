// libFuzzer target for weather API reply parsing (include/local_weather.hpp).
#define KOI_TEXT_ONLY
#include "local_weather.hpp"
#include <cstddef>
#include <cstdint>
#include <string>

void fuzz_weather_reply(const uint8_t *data, size_t size) {
    if (size == 0)
        return;
    // Use the first byte to select which fetch stage is being parsed.
    uint8_t mode = data[0] % 3;
    std::string body(reinterpret_cast<const char *>(data + 1), size - 1);

    koi::LocalWeather lw;
    if (mode == 0) {
        lw.place = "@nearby";
    } else if (mode == 1) {
        lw.place = "Paris, FR";
    } else {
        lw.place = "Paris, FR";
        lw.coords = "latitude=48.85&longitude=2.35";
    }
    lw.parseReply(body);
}

#ifndef KOI_FUZZ_REPLAY
extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    fuzz_weather_reply(data, size);
    return 0;
}
#endif
