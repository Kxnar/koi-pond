#pragma once

#include "beat.hpp"
#include <cstdint>

// A 32 ms Hann window with 50% overlap keeps the response prompt without
// mistaking the phase of a held note for a fresh attack.
// Uses a self-contained 256-point radix-2 FFT (zero FFTW dependency).
class SpectrumAnalyser {
    static constexpr int hop = Spectrum::hop, size = 2 * hop;
    float samples[size]{}, window[size], previous[hop]{};
    float tw_re[hop], tw_im[hop];
    int filled = 0;

    Spectrum analyse() {
        float re[size], im[size];
        // Bit-reversed copy of windowed real input (size = 256 = 2^8).
        for (int i = 0; i < size; ++i) {
            unsigned r = unsigned(i);
            r = ((r & 0xf0u) >> 4) | ((r & 0x0fu) << 4);
            r = ((r & 0xccu) >> 2) | ((r & 0x33u) << 2);
            r = ((r & 0xaau) >> 1) | ((r & 0x55u) << 1);
            re[r] = samples[i] * window[i];
            im[r] = 0.f;
        }
        // In-place radix-2 Cooley-Tukey FFT.
        for (int half = 1, step = hop; half < size; half <<= 1, step >>= 1) {
            int len = half << 1;
            for (int base = 0; base < size; base += len) {
                for (int j = 0; j < half; ++j) {
                    int idx = j * step;
                    float wr = tw_re[idx], wi = tw_im[idx];
                    int a = base + j, b = a + half;
                    float tr = wr * re[b] - wi * im[b];
                    float ti = wr * im[b] + wi * re[b];
                    re[b] = re[a] - tr;
                    im[b] = im[a] - ti;
                    re[a] += tr;
                    im[a] += ti;
                }
            }
        }
        Spectrum s;
        for (int i = 1; i < hop; ++i) {
            // Bin spacing is 31.25 Hz. Ignore DC.
            int band = i <= 5 ? Spectrum::Bass : i <= 32 ? Spectrum::Mid : Spectrum::High;
            float power = re[i] * re[i] + im[i] * im[i];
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
        constexpr double two_pi = 6.283185307179586;
        for (int i = 0; i < size; ++i)
            window[i] = float((1 - std::cos(two_pi * i / size)) /
                              (32768 * size * std::sqrt(.75)));
        for (int i = 0; i < hop; ++i) {
            double ang = -two_pi * i / size;
            tw_re[i] = float(std::cos(ang));
            tw_im[i] = float(std::sin(ang));
        }
    }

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
