#pragma once

#include <algorithm>
#include <cmath>

// Only aggregate levels cross the audio helper's pipe. Each hop represents
// 16 ms of audio, independently of server fragment size and wallpaper FPS.
struct Spectrum {
    static constexpr int rate = 8000, hop = 128;
    enum Band { Bass, Mid, High, Count };
    float level[Count]{}, rise[Count]{};
};

struct Beat {
    double strength = 0;
    int band = Spectrum::Bass;
};

struct BeatDetector {
    Spectrum mean{};
    double sinceHit = 10, previousLevel = 0;
    Beat pending{};

    Beat feed(const Spectrum &s, double sensitivity, double cooldown) {
        // Compare new spectral energy with the recent activity of each band.
        // Keep a contribution from the whole mix so quiet hiss doesn't win.
        double mix = std::max({mean.level[0], mean.level[1], mean.level[2]});
        double best = 0, level = 0;
        int band = 0;
        for (int b = 0; b < Spectrum::Count; ++b) {
            double floor = .0006 + .105 * std::max<double>(mean.level[b], .4 * mix);
            double threshold = floor + 1.95 * mean.rise[b];
            level += s.level[b] * s.level[b];
            double score = s.rise[b] / threshold;
            if (b == Spectrum::Bass)
                score *= 1.25;
            if (score > best) {
                best = score;
                band = b;
            }
            mean.level[b] += .04f * (s.level[b] - mean.level[b]);
            mean.rise[b] += .06f * (s.rise[b] - mean.rise[b]);
        }
        sinceHit += double(Spectrum::hop) / Spectrum::rate;
        // A hard cut can spread a fading tone across FFT bins. Ignore
        // that edge, and use one hop to find the crest of the attack.
        if (level < previousLevel)
            best *= std::max(0., 1 - 8 * (previousLevel - level) / previousLevel);
        previousLevel = level;
        Beat peak = pending;
        pending = {best, band};
        if (sinceHit < cooldown || peak.strength < best || peak.strength * std::sqrt(sensitivity) < 1)
            return {};
        sinceHit = 0;
        pending = {};
        peak.strength = std::clamp(.45 + .32 * peak.strength, .55, 1.6);
        return peak;
    }
};
