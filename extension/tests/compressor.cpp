#include <cassert>
#include <cmath>
#include <cstdint>
#include "../pitch_correction.hpp"

namespace {
constexpr unsigned frames = input_tune::PitchCorrection::block_frames;
constexpr double sample_rate = 44100.0, tau = 6.283185307179586;

struct Rig {
    input_tune::PitchCorrection comp{};
    input_tune::Settings settings;
    unsigned sample = 0;
    bool wrapped = false;
    Rig() {
        comp.reset();
        comp.reset_gate();
        comp.reset_compressor();
        settings.strength = 0;
        settings.octave = 0;
        settings.comp_threshold = 5;   // -24 dBFS
        settings.comp_ratio = 2;       // 3:1
        settings.comp_knee = 0;
        settings.comp_makeup = 1;      // 0 dB
    }
    // Gain in dB of the last block for a sine at the given peak level.
    double run(unsigned blocks, double dbfs, double hz = 220) {
        double in = 0, out = 0;
        for (unsigned b = 0; b < blocks; ++b) {
            int32_t audio[2 * frames], dry[2 * frames];
            for (unsigned i = 0; i < frames; ++i, ++sample) {
                const double v = 2147483647.0 * std::pow(10.0, dbfs / 20) * std::sin(tau * hz * sample / sample_rate);
                audio[2 * i] = audio[2 * i + 1] = dry[2 * i] = dry[2 * i + 1] = static_cast<int32_t>(v);
            }
            comp.process(audio, settings);
            in = out = 0;
            for (unsigned i = 0; i < 2 * frames; ++i) {
                in += double(dry[i]) * dry[i];
                out += double(audio[i]) * audio[i];
                if (dry[i] > 1000000 && audio[i] < 0) wrapped = true;
                if (dry[i] < -1000000 && audio[i] > 0) wrapped = true;
            }
        }
        return 10 * std::log10(out / in);
    }
};

unsigned blocks(double ms) { return static_cast<unsigned>(ms * sample_rate / 1000 / frames + 0.5); }
bool near(double a, double b, double tolerance = 0.3) { return std::abs(a - b) < tolerance; }
}

int main() {
    // Static curve, -24 dBFS at 3:1: -6 dBFS peaks come out at -18, i.e. -12 dB.
    { Rig r; assert(near(r.run(blocks(500), -6), -12)); }
    { Rig r; assert(near(r.run(blocks(500), -40), 0)); }
    { Rig r; r.settings.comp_ratio = 5; assert(near(r.run(blocks(500), -4), -18)); }   // 10:1
    { Rig r; r.settings.comp_ratio = 0; assert(near(r.run(blocks(500), -6), -6)); }    // 1.5:1
    // Soft knee: 6 dB knee at the threshold takes 0.5 dB off; hard knee none.
    { Rig r; assert(near(r.run(blocks(500), -24), 0, 0.15)); }
    { Rig r; r.settings.comp_knee = 1; assert(near(r.run(blocks(500), -24), -0.5, 0.15)); }
    // Auto makeup: half the reduction at 0 dBFS, +8 dB here.
    { Rig r; r.settings.comp_makeup = 0; assert(near(r.run(blocks(500), -40), 8)); }
    // Manual makeup.
    { Rig r; r.settings.comp_makeup = 3; assert(near(r.run(blocks(500), -40), 6)); }
    // Attack: a jump from -40 to -6 dBFS reaches ~63% of the -12 dB within 10 ms (attack 10).
    {
        Rig r;
        r.settings.comp_attack = 3;
        r.run(blocks(300), -40);
        const double early = r.run(blocks(10), -6);
        assert(early < -6.5 && early > -9.0);
        assert(near(r.run(blocks(100), -6), -12));
    }
    // Release: back to -40 dBFS recovers ~63% within 150 ms.
    {
        Rig r;
        r.run(blocks(300), -6);
        const double mid = r.run(blocks(150), -40);
        assert(mid < -3.5 && mid > -5.5);
        assert(near(r.run(blocks(1500), -40), 0));
    }
    // Makeup past full scale saturates instead of wrapping.
    {
        Rig r;
        r.settings.comp_threshold = 8;  // -12
        r.settings.comp_ratio = 0;
        r.settings.comp_makeup = 5;     // +12
        r.run(blocks(300), -1);
        assert(!r.wrapped);
    }
    // 50% parallel mix: -12 dB wet plus dry is about -4.4 dB.
    { Rig r; r.settings.comp_mix = 2; assert(near(r.run(blocks(500), -6), -4.4, 0.4)); }
    // Off: untouched.
    {
        Rig r;
        r.settings.comp_threshold = 0;
        assert(r.run(blocks(100), -6) == 0);
    }
    return 0;
}
