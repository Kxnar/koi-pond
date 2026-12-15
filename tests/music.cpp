#include "../spectrum.hpp"
#include <cassert>
#include <vector>

static double wave(double t, double hz) {
    return std::sin(6.283185307179586 * hz * t);
}

// Simulate audio server fragments that don't line up with FFT windows.
static int hits(double pitch, int band, double volume, double period, double cooldown) {
    std::vector<int16_t> pcm(8 * Spectrum::rate);
    for (size_t i = 0; i < pcm.size(); ++i) {
        double t = double(i) / Spectrum::rate;
        double chord = .08 * (wave(t, 352) + wave(t, 440) + wave(t, 528));
        double age = std::fmod(t, period);
        double drum = t < .5 ? 0 : .06 * wave(age, pitch) * std::exp(-age * 24);
        pcm[i] = int16_t(32767 * volume * (chord + drum));
    }
    SpectrumAnalyser analyser;
    BeatDetector detector;
    int count = 0, hops = 0;
    for (size_t offset = 0; offset < pcm.size(); offset += 173) {
        analyser.push(pcm.data() + offset, std::min(size_t(173), pcm.size() - offset),
                      [&](const Spectrum &s) {
            double t = ++hops * double(Spectrum::hop) / Spectrum::rate;
            Beat hit = detector.feed(s, 1, cooldown);
            if (t < .25 || !hit.strength)
                return;
            assert(hit.band == band);
            assert(std::fmod(t, period) < .065);
            count++;
        });
    }
    return count;
}

int main() {
    assert(hits(65, Spectrum::Bass, 1, .5, .18) == 15);
    assert(hits(65, Spectrum::Bass, .05, .5, .18) == 15);
    assert(hits(650, Spectrum::Mid, 1, .5, .18) == 15);
    assert(hits(2500, Spectrum::High, 1, .5, .18) == 15);
    assert(hits(65, Spectrum::Bass, 1, .25, .18) == 30);
    assert(hits(65, Spectrum::Bass, 1, .25, .35) == 15);
    assert(hits(0, Spectrum::Mid, 1, .5, .18) == 0);
    assert(hits(0, Spectrum::Mid, 0, .5, .18) == 0);
}
