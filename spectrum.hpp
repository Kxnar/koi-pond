#pragma once

#include "beat.hpp"
#include <fftw3.h>
#include <cstdint>

// A 32 ms Hann window with 50% overlap keeps the response prompt without
// mistaking the phase of a held note for a fresh attack.
class SpectrumAnalyser {
    static constexpr int hop = Spectrum::hop, size = 2 * hop;
    float samples[size]{}, window[size], input[size], previous[hop]{};
    fftwf_complex bins[hop + 1];
    fftwf_plan plan = fftwf_plan_dft_r2c_1d(size, input, bins, FFTW_ESTIMATE);
    int filled = 0;

    Spectrum analyse() {
        for (int i = 0; i < size; ++i)
            input[i] = samples[i] * window[i];
        fftwf_execute(plan);
        Spectrum s;
        for (int i = 1; i < hop; ++i) {
            // Bin spacing is 31.25 Hz. Ignore DC.
            int band = i <= 5 ? Spectrum::Bass : i <= 32 ? Spectrum::Mid : Spectrum::High;
            float re = bins[i][0], im = bins[i][1];
            float power = re * re + im * im;
            float mag = std::sqrt(power);
            float delta = std::max(0.f, mag - previous[i]);
            previous[i] = mag;
            s.level[band] += power;
            s.rise[band] += delta * delta;
        }
        for (int b = 0; b < Spectrum::Count; ++b) {
            s.level[b] = std::sqrt(s.level[b]);
            s.rise[b] = std::sqrt(s.rise[b]);
        }
        return s;
    }

public:
    SpectrumAnalyser() {
        for (int i = 0; i < size; ++i)
            window[i] = float((1 - std::cos(6.283185307179586 * i / size)) /
                              (32768 * size * std::sqrt(.75)));
    }
    SpectrumAnalyser(const SpectrumAnalyser &) = delete;
    SpectrumAnalyser &operator=(const SpectrumAnalyser &) = delete;
    ~SpectrumAnalyser() { fftwf_destroy_plan(plan); }

    template<class Emit>
    void push(const int16_t *pcm, size_t count, Emit emit) {
        for (size_t i = 0; i < count; ++i) {
            samples[hop + filled++] = pcm ? pcm[i] : 0;
            if (filled == hop) {
                emit(analyse());
                std::copy_n(samples + hop, hop, samples);
                filled = 0;
            }
        }
    }
};
