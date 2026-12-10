#include <cassert>
#include <cmath>
#include <cstdint>
#include "../pitch_correction.hpp"

namespace {
constexpr unsigned frames = input_tune::PitchCorrection::block_frames;
constexpr double tau = 6.283185307179586;

// Output/input RMS in dB for a sine through air alone, after it settles.
bool wrapped;

double gain(double hz, uint8_t air, double dbfs = -12) {
    input_tune::PitchCorrection fx{};
    fx.reset();
    input_tune::Settings settings;
    settings.strength = 0;
    settings.octave = 0;
    settings.air = air;
    double in = 0, out = 0;
    for (unsigned b = 0, n = 0; b < 400; ++b) {
        int32_t audio[2 * frames], dry[2 * frames];
        for (unsigned i = 0; i < frames; ++i, ++n) {
            const double v = 2147483647.0 * std::pow(10.0, dbfs / 20) * std::sin(tau * hz * n / 44100.0);
            audio[2 * i] = audio[2 * i + 1] = dry[2 * i] = dry[2 * i + 1] = static_cast<int32_t>(v);
        }
        fx.process(audio, settings);
        // A wrap jumps nearly 2^32 between neighbouring samples; a 4 kHz sine moves under 1.2e9.
        for (unsigned i = 2; i < 2 * frames; ++i)
            if (std::abs(double(audio[i]) - double(audio[i - 2])) > 3.5e9) wrapped = true;
        if (b < 200) continue;
        for (unsigned i = 0; i < 2 * frames; ++i) {
            in += double(dry[i]) * dry[i];
            out += double(audio[i]) * audio[i];
        }
    }
    return 10 * std::log10(out / in);
}
}

int main() {
    // Low voice fundamentals pass almost untouched; the top lifts by about 2.9 dB
    // (more with the added harmonics); air 0 is bit-exact (checked in controls.cpp).
    assert(std::abs(gain(200, 40)) < 0.3);
    const double top = gain(9000, 40);
    assert(top > 2.0 && top < 4.5);
    assert(gain(9000, 100) > top);
    // Full-scale highs clip cleanly rather than wrapping.
    wrapped = false;
    gain(4000, 100, -0.5);  // Slow enough that a clipped wave never jumps rail to rail.
    assert(!wrapped);
    return 0;
}
