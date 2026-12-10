#include <cassert>
#include <cmath>
#include <cstdint>
#include "../pitch_correction.hpp"

namespace {
constexpr unsigned frames = input_tune::PitchCorrection::block_frames;
constexpr double sample_rate = 44100.0, tau = 6.283185307179586;

int32_t level(double dbfs) { return static_cast<int32_t>(2147483647.0 * std::pow(10.0, dbfs / 20)); }

struct Rig {
    input_tune::PitchCorrection gate{};
    input_tune::Settings settings;
    uint32_t seed = 1;
    unsigned sample = 0;
    Rig() {
        gate.reset();
        gate.reset_gate();
        settings.strength = 0;   // Gate only: no retuning.
        settings.octave = 0;
        settings.gate_threshold = 2;
    }
    double noise() {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<int32_t>(seed) / 2147483648.0;
    }
    // Runs blocks of a sine (and optional noise); returns output/input RMS in dB over the last block.
    double run(unsigned blocks, double sine_dbfs, double hz, double noise_dbfs = -200, bool* exact = nullptr) {
        double in = 0, out = 0;
        for (unsigned b = 0; b < blocks; ++b) {
            int32_t audio[2 * frames], dry[2 * frames];
            for (unsigned i = 0; i < frames; ++i, ++sample) {
                const double v = level(sine_dbfs) * std::sin(tau * hz * sample / sample_rate) +
                                 level(noise_dbfs) * noise();
                audio[2 * i] = audio[2 * i + 1] = dry[2 * i] = dry[2 * i + 1] = static_cast<int32_t>(v);
            }
            gate.process(audio, settings);
            if (b + 1 == blocks) {
                in = out = 0;
                bool same = true;
                for (unsigned i = 0; i < 2 * frames; ++i) {
                    in += double(dry[i]) * dry[i];
                    out += double(audio[i]) * audio[i];
                    same &= audio[i] == dry[i];
                }
                if (exact) *exact = same;
            }
        }
        return in > 0 ? 10 * std::log10((out + 1e-9) / in) : 0;
    }
};

unsigned blocks(double ms) { return static_cast<unsigned>(ms * sample_rate / 1000 / frames + 0.5); }
}

int main() {
    // Auto: learns -60 dBFS room noise, then holds it 20 dB down.
    {
        Rig r;
        const double g = r.run(blocks(2000), -200, 0, -60);
        assert(std::abs(g + 20) < 0.5);
        // A voice at -20 dBFS opens within one block and then passes bit for bit.
        bool exact = false;
        assert(r.run(2, -20, 200, -200, &exact) > -0.5);
        r.run(1, -20, 200, -200, &exact);
        assert(exact);
        // After the voice stops: still open through the 60 ms hold.
        assert(r.run(blocks(40), -200, 0, -60) > -0.5);
        // Then down by the range once hold and 150 ms release have passed.
        assert(std::abs(r.run(blocks(60 + 150 + 30), -200, 0, -60) + 20) < 0.5);
    }
    // Loud room: the learned floor rises, so -45 dBFS noise stays gated.
    {
        Rig r;
        assert(r.run(blocks(8000), -200, 0, -45) < -19.5);
    }
    // Fixed -48 dBFS threshold with 4 dB hysteresis: no chatter between -52 and -48.
    {
        Rig r;
        r.settings.gate_threshold = 7;
        r.settings.gate_hold = 0;
        assert(r.run(blocks(500), -56, 300) < -19.5);   // Below: closed.
        assert(r.run(blocks(50), -45, 300) > -0.5);     // Above: open.
        assert(r.run(blocks(500), -50, 300) > -0.5);    // Between: stays open.
        assert(r.run(blocks(500), -55, 300) < -19.5);   // Below close: closes.
    }
    // The 150 Hz key filter ignores 40 Hz rumble that would open a plain gate.
    {
        Rig plain, keyed;
        plain.settings.gate_threshold = keyed.settings.gate_threshold = 7;
        plain.settings.gate_key = 0;
        assert(plain.run(blocks(500), -38, 40) > -0.5);
        assert(keyed.run(blocks(500), -38, 40) < -19.5);
    }
    // Mute range reaches silence; slow attack rises over about 15 ms.
    {
        Rig r;
        r.settings.gate_range = 4;
        r.settings.gate_attack = 2;
        assert(r.run(blocks(2000), -200, 0, -60) < -100);
        const double first = r.run(1, -20, 200);
        assert(first < -30);
        assert(r.run(blocks(20), -20, 200) > -0.5);
    }
    // Off: untouched.
    {
        Rig r;
        r.settings.gate_threshold = 0;
        bool exact = false;
        r.run(blocks(500), -200, 0, -60, &exact);
        assert(exact);
    }
    return 0;
}
