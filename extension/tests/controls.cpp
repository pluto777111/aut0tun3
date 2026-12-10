#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include "extension.cpp"

// The sequencer clock the tests drive (stopped unless a test starts it).
opxy::Transport test_clock{0, 0, false};
opxy::Transport opxy::live_input::transport() { return test_clock; }

namespace {
using namespace opxy;
using namespace opxy::extensions::aut0tun3;
constexpr unsigned frames = input_tune::PitchCorrection::block_frames;
constexpr double sample_rate = 44100.0;

// Level-exact checks of tuning and Drive run without the default compressor.
void prepare_plain(const live_input::Parameters& params) {
    full_bass = true;   // Level-exact: no low cut either.
    prepare_input(params);
    settings.comp_threshold = 0;
    full_bass = true;
}

double render_pitch(const live_input::Parameters& params, double input) {
    constexpr unsigned first = 800, end = 3000;
    constexpr double tau = 6.283185307179586;
    i32 audio[frames * 2];
    i32 previous = 0;
    unsigned crossings = 0;
    reset_input();
    prepare_input(params);
    for (unsigned block = 0; block < end; ++block) {
        for (unsigned i = 0; i < frames; ++i) {
            const double phase = tau * input * (frames * block + i) / sample_rate;
            audio[2*i] = audio[2*i + 1] =
                static_cast<i32>(800000 * (std::sin(phase) + 0.2 * std::sin(2 * phase)));
        }
        process_input(audio);
        if (block < first) continue;
        for (unsigned i = 0; i < frames; ++i) {
            const i32 current = audio[2*i];
            if (current >= 0 && previous < 0) ++crossings;
            previous = current;
        }
    }
    return crossings * sample_rate / (frames * (end - first));
}

void expect_pitch(const live_input::Parameters& params, double input, double expected) {
    const double measured = render_pitch(params, input);
    assert(std::abs(1200 * std::log2(measured / expected)) < 20);
}

void expect_smooth_octave_jump(int octave) {
    input_tune::PitchCorrection shifter{};
    shifter.reset();
    input_tune::Settings settings;
    settings.octave = octave;
    settings.retune_ms = 0;
    settings.note_hold_ms = 20;
    double phase = 0.0;
    double previous = 0.0;
    double largest_step = 0.0;
    constexpr unsigned blocks = 9 * 44100 / frames;
    constexpr double tau = 6.283185307179586;
    i32 audio[frames * 2];
    for (unsigned block = 0; block < blocks; ++block) {
        for (unsigned i = 0; i < frames; ++i) {
            const double t = (frames * block + i) / sample_rate;
            const double base = t < 3 ? 330 : t < 6 ? 447 : 390;
            const double pitch = base + 22 * std::sin(2 * t) + 8 * std::sin(30 * t);
            phase += tau * pitch / sample_rate;
            const double fade = std::min(1.0, 20 * t);
            audio[2*i] = audio[2*i + 1] = static_cast<i32>(fade * 850000000 *
                (std::sin(phase) + 0.25 * std::sin(2 * phase) + 0.11 * std::sin(3 * phase)));
        }
        shifter.process(audio, settings);
        for (unsigned i = 0; i < frames; ++i) {
            const double next = audio[2*i] / 2147483648.0;
            largest_step = std::max(largest_step, std::abs(next - previous));
            previous = next;
        }
    }
    // With an abrupt change in tap spacing this signal produced steps of
    // 0.51 down and 0.38 up. Keep both below this conservative threshold.
    assert(largest_step < 0.14);
}

void expect_octave_during_detector_dropout(int octave) {
    input_tune::PitchCorrection shifter{};
    shifter.reset();
    input_tune::Settings settings;
    settings.octave = octave;
    settings.retune_ms = 0;
    constexpr double tau = 6.283185307179586;
    constexpr unsigned first = 1000, end = 2400;
    unsigned crossings = 0;
    i32 previous = 0;
    i32 audio[frames * 2];
    for (unsigned block = 0; block < end; ++block) {
        // A quiet tail remains audible below the pitch detector's threshold.
        const double amplitude = block < 600 ? 700000000.0 : 2500000.0;
        for (unsigned i = 0; i < frames; ++i) {
            const double phase = tau * 220 * (frames * block + i) / sample_rate;
            audio[2*i] = audio[2*i + 1] = static_cast<i32>(amplitude * std::sin(phase));
        }
        shifter.process(audio, settings);
        if (block < first) continue;
        for (unsigned i = 0; i < frames; ++i) {
            if (audio[2*i] >= 0 && previous < 0) ++crossings;
            previous = audio[2*i];
        }
    }
    const double measured = crossings * sample_rate / (frames * (end - first));
    const double expected = octave > 0 ? 440 : 110;
    assert(std::abs(measured - expected) < 3);
}

void expect_guard_after_source_reset(int octave) {
    input_tune::PitchCorrection shifter{};
    input_tune::Settings settings;
    settings.octave = octave;
    settings.retune_ms = 0;
    constexpr double tau = 6.283185307179586;
    constexpr double input = sample_rate / 256;
    constexpr unsigned first = 256, end = 768;
    i32 audio[frames * 2];
    for (unsigned take = 0; take < 2; ++take) {
        shifter.reset();
        unsigned crossings = 0;
        i32 previous = 0;
        for (unsigned block = 0; block < end; ++block) {
            // Stay below the detector's level threshold for the entire take.
            for (unsigned i = 0; i < frames; ++i) {
                const double phase = tau * input * (frames * block + i) / sample_rate;
                audio[2*i] = audio[2*i + 1] = static_cast<i32>(2500000.0 * std::sin(phase));
            }
            shifter.process(audio, settings);
            if (block < 8) {
                assert(std::all_of(audio, audio + 2*frames, [](i32 sample) { return sample == 0; }));
            }
            if (block < first) continue;
            for (unsigned i = 0; i < frames; ++i) {
                if (audio[2*i] >= 0 && previous < 0) ++crossings;
                previous = audio[2*i];
            }
        }
        const double measured = crossings * sample_rate / (frames * (end - first));
        assert(std::abs(measured - (octave > 0 ? 2 * input : input / 2)) < 3);
    }
}
}

int main() {
    static_assert(live_input::valid_controls(input_controls), "invalid knob layout");
    static_assert(input_controls.rows[mode].initial == heartless, "808S is the default mode");
    {
        // The audio side starts every detail setting at its declared choice.
        live_input::Parameters defaults{{0, 0, 0, 2, 1, unity_out, base_6}, 0, {}};
        defaults.extras[note_hold] = 1;
        for (unsigned i = 0; i < live_input::extra_count; ++i)
            defaults.extras[i] = input_extras.pages[i / 4].rows[i % 4].initial;
        prepare_input(defaults);
        assert(settings.gate_threshold == 1 && settings.gate_range == 4 && settings.gate_hold == 0 &&
               settings.gate_release == 0 && settings.gate_attack == 0 && settings.gate_key == 3 &&
               settings.gate_voice);
        assert(settings.comp_threshold == 3 && settings.comp_ratio == 3 && settings.comp_attack == 3 &&
               settings.comp_release == 2 && settings.comp_knee == 1 && settings.comp_makeup == 0 &&
               settings.comp_mix == 0);
        defaults.extras[comp_threshold] = 0;
        defaults.extras[gate_threshold] = 7;
        defaults.extras[comp_speed] = 0;
        prepare_input(defaults);
        assert(settings.comp_threshold == 0 && settings.gate_threshold == 7 &&
               settings.comp_attack == 1 && settings.comp_release == 1); // Speed: Fast
    }
    expect_smooth_octave_jump(-1);
    expect_smooth_octave_jump(1);
    expect_octave_during_detector_dropout(-1);
    expect_octave_during_detector_dropout(1);
    expect_guard_after_source_reset(-1);
    expect_guard_after_source_reset(1);
    live_input::Parameters params{{0, chromatic_scale, 0, 2, 1, unity_out, base_6}, 0, {}, 0};
    params.extras[note_hold] = 1;
    params.extras[tune_strength] = 2;
    expect_pitch(params, 214.4, 220);
    params.choices[mode] = natural;
    expect_pitch(params, 214.4, 218.8);
    params.choices[mode] = heartless;
    expect_pitch(params, 214.4, 220);
    params.choices[mode] = tight;
    expect_pitch(params, 220.7, 220);
    params.choices[mode] = lean;
    expect_pitch(params, 214.4, 220);
    params.choices[mode] = base_6;
    params.choices[1] = major_scale;
    expect_pitch(params, 422, 440);
    params.choices[1] = minor_scale;
    expect_pitch(params, 322, 311.127);
    params.choices[1] = chromatic_scale;
    params.choices[4] = 0;
    expect_pitch(params, 214.4, 110);
    params.choices[4] = 2;
    expect_pitch(params, 214.4, 440);
    params.choices[4] = 1;

    i32 audio[frames * 2], dry[frames * 2];
    for (unsigned i = 0; i < frames * 2; ++i) {
        audio[i] = dry[i] = (static_cast<i32>(i / 2) - 32) * 65536; // The same on both sides (mono input).
    }
    reset_input();
    prepare_plain(params);
    process_input(audio);
    assert(std::equal(audio, audio + frames * 2, dry));
    for (unsigned level = 1; level <= 10; ++level) {
        params.choices[drive] = level;
        std::copy(dry, dry + frames * 2, audio);
        prepare_plain(params);
        process_input(audio);
        assert(std::is_sorted(audio, audio + frames * 2));
        assert(audio[96] > dry[96]);
        assert(audio[64] == 0);
    }
    params.choices[drive] = 0;

    // Mono input: only the left channel is used, on both sides.
    {
        i32 first[frames * 2], second[frames * 2];
        params.choices[mode] = base_6;
        reset_input();
        prepare_plain(params);
        for (unsigned block = 0; block < 200; ++block) {
            for (unsigned i = 0; i < frames; ++i) {
                const double phase = 6.283185307179586 * 214.4 * (frames * block + i) / sample_rate;
                first[2*i] = second[2*i] = static_cast<i32>(800000 * std::sin(phase));
                first[2*i + 1] = static_cast<i32>(300000 * std::sin(3.7 * phase));
                second[2*i + 1] = -first[2*i + 1];
            }
            process_input(first);
            for (unsigned i = 0; i < frames; ++i) assert(first[2*i] == first[2*i + 1]);
        }
        reset_input();
        prepare_plain(params);
        i32 again[frames * 2];
        for (unsigned block = 0; block < 200; ++block) {
            for (unsigned i = 0; i < frames; ++i) {
                const double phase = 6.283185307179586 * 214.4 * (frames * block + i) / sample_rate;
                again[2*i] = static_cast<i32>(800000 * std::sin(phase));
                again[2*i + 1] = -static_cast<i32>(300000 * std::sin(3.7 * phase));
            }
            process_input(again);
        }
        // A different right channel changes nothing.
        assert(std::equal(first, first + frames * 2, again));
        // Input: Right (M2 page 2, encoder 4) takes the other side instead.
        live_input::Parameters right = params;
        right.extras[input_side] = 1;
        reset_input();
        prepare_plain(right);
        i32 swapped[frames * 2];
        for (unsigned block = 0; block < 200; ++block) {
            for (unsigned i = 0; i < frames; ++i) {
                const double phase = 6.283185307179586 * 214.4 * (frames * block + i) / sample_rate;
                swapped[2*i + 1] = static_cast<i32>(800000 * std::sin(phase));
                swapped[2*i] = 12345;
            }
            process_input(swapped);
        }
        assert(std::equal(first, first + frames * 2, swapped));
        prepare_plain(params);
        (void)second;
    }

    // Note Grid (M2 page 4, encoder 4): a change sung mid-step waits for the next line.
    {
        static_assert(input_extras.pages[3].rows[0].count == 10, "Note Hold: four times, six grids");
        live_input::Parameters grid{{0, chromatic_scale, 0, 2, 1, unity_out, base_6}, 0, {}};
        grid.extras[note_hold] = 1;
        for (unsigned i = 0; i < live_input::extra_count; ++i) {
            grid.extras[i] = input_extras.pages[i / 4].rows[i % 4].initial;
        }
        // At 120 BPM a tick is 44100 / 192 frames; a 1/16 step (24 ticks) is 5512.5 frames.
        auto run = [&](unsigned grid_choice, unsigned from, unsigned to) {
            grid.extras[note_hold] = grid_choice;
            reset_input();
            prepare_plain(grid);
            constexpr double tau = 6.283185307179586;
            // Step 20 starts at block 1722.7; block 1748 is 30 % in, past the early window.
            const unsigned change = 1748;
            double phase = 0;
            unsigned crossings = 0, first = 0, last = 0;
            i32 previous = 0, audio[frames * 2];
            for (unsigned block = 0; block < to; ++block) {
                test_clock = opxy::Transport{1200, static_cast<u32>(block * frames * 192.0 / sample_rate), true};
                prepare_plain(grid);   // As the device does, every block.
                const double hz = block < change ? 220.0 : 246.94;
                for (unsigned i = 0; i < frames; ++i) {
                    phase += tau * hz / sample_rate;
                    audio[2*i] = audio[2*i + 1] = static_cast<i32>(800000 * std::sin(phase));
                }
                process_input(audio);
                for (unsigned i = 0; i < frames; ++i) {
                    if (block >= from && previous < 0 && audio[2*i] >= 0) {
                        const unsigned at = block * frames + i;
                        if (!crossings++) first = at; else last = at;
                    }
                    previous = audio[2*i];
                }
            }
            test_clock = opxy::Transport{0, 0, false};
            return (crossings - 1) * sample_rate / (last - first);
        };
        // Step 21 starts at block 21 * 5512.5 / 64 = 1808.8.
        // Without the grid the tuner reaches the new note by about block 1785.
        // Note Hold 1/16 (choice 6) against 20 ms (choice 1).
        const double held = run(6, 1790, 1806), free = run(1, 1790, 1806);
        const double stepped = run(6, 1830, 1900);
        assert(std::abs(held - 220) < 6);
        assert(std::abs(free - 246.94) < 6);
        assert(std::abs(stepped - 246.94) < 6);
        // Stopped, a grid choice holds for the time nearest its step at the tempo:
        // at 120 BPM 1/32 (62.5 ms) and 1/16T (83 ms) hold 60 ms, 1/16 and longer 120 ms.
        test_clock = opxy::Transport{1200, 0, false};
        const uint8_t expected[] = {60, 60, 120, 120, 120, 120};
        for (unsigned choice = 4; choice < 10; ++choice) {
            grid.extras[note_hold] = choice;
            prepare_plain(grid);
            assert(settings.grid_ticks == 0 && settings.note_hold_ms == expected[choice - 4]);
        }
        test_clock = opxy::Transport{0, 0, false};   // No tempo: 20 ms.
        prepare_plain(grid);
        assert(settings.note_hold_ms == 20);
        // Running, the grid alone decides, whatever the mode adds (Steady: +40 ms).
        test_clock = opxy::Transport{1200, 5, true};
        grid.choices[mode] = steady;
        prepare_plain(grid);
        assert(settings.grid_ticks == 96 && settings.note_hold_ms == 0);
        test_clock = opxy::Transport{0, 0, false};
    }

    // Low cut (on unless encoder 3 has been clicked): about -11 dB at 40 Hz,
    // under 1 dB at 214 Hz and 1 kHz; Full bass passes the input untouched.
    {
        live_input::Parameters plain{{0, chromatic_scale, 0, 0, 1, unity_out, saturation}, 0, {}, 0};
        plain.extras[note_hold] = 1;
        plain.extras[tune_strength] = 2;
        auto gain_db = [&](double hz, u32 toggled) {
            plain.toggled = toggled;
            reset_input();
            prepare_input(plain);
            settings.comp_threshold = settings.gate_threshold = 0;
            constexpr double tau = 6.283185307179586;
            double in = 0, out = 0;
            bool untouched = true;
            i32 audio[frames * 2];
            for (unsigned block = 0; block < 2000; ++block) {
                for (unsigned i = 0; i < frames; ++i) {
                    audio[2*i] = audio[2*i + 1] = static_cast<i32>(400000 * std::sin(tau * hz * (frames * block + i) / sample_rate));
                }
                i32 dry[frames * 2];
                std::copy(audio, audio + frames * 2, dry);
                process_input(audio);
                untouched = untouched && std::equal(audio, audio + frames * 2, dry);
                if (block >= 1000) for (unsigned i = 0; i < frames; ++i) {
                    in += double(dry[2*i]) * dry[2*i];
                    out += double(audio[2*i]) * audio[2*i];
                }
            }
            if (toggled) assert(untouched);
            return 10 * std::log10(out / in);
        };
        assert(std::abs(gain_db(40, 0) + 11.2) < 0.6);
        assert(std::abs(gain_db(214, 0) + 0.8) < 0.3);
        assert(gain_db(1000, 0) > -0.3);
        assert(gain_db(40, 1) == 0);
    }

    // Out level (M1 page 2): the last stage. Unity by default; -6 dB halves
    // the output, +6 dB doubles it, with all else off.
    {
        static_assert(input_controls.rows[out].initial == unity_out, "Out level starts at 0 dB");
        live_input::Parameters quiet{{0, chromatic_scale, 0, 0, 1, unity_out, saturation}, 0, {}, 1};
        quiet.extras[note_hold] = 1;
        quiet.extras[tune_strength] = 2;
        auto level = [&](unsigned choice) {
            quiet.choices[out] = choice;
            reset_input();
            prepare_input(quiet);
            settings.comp_threshold = settings.gate_threshold = 0;
            i32 audio[frames * 2], dry[frames * 2];
            for (unsigned i = 0; i < frames * 2; ++i) audio[i] = dry[i] = (static_cast<i32>(i / 2) - 32) * 60000;
            process_input(audio);
            double ratio = 0;
            for (unsigned i = 0; i < frames * 2; ++i) if (dry[i]) ratio = double(audio[i]) / dry[i];
            for (unsigned i = 0; i < frames * 2; ++i)
                assert(std::abs(audio[i] - double(dry[i]) * out_gain_q14[choice] / 16384) <= 1);
            return ratio;
        };
        assert(level(unity_out) == 1);
        assert(std::abs(level(6) - 0.50118) < 0.0005);   // -6 dB
        assert(std::abs(level(9) - 1.41254) < 0.001);    // +3 dB
        assert(std::abs(level(0) - 0.06310) < 0.0005);   // -24 dB
    }

    // Scale defaults to Brain: the Brain's pitch classes replace Root and Scale.
    static_assert(input_controls.rows[scale].initial == brain_key, "Brain key is the default");
    {
        // Root reads "-" while Scale is Brain (the Brain's key is the root).
        u32 shown[live_input::row_count] = {4, brain_key, 0, 0, 1, 1, heartless};
        assert(!std::strcmp(choice_caption(root, shown), "-"));
        assert(!choice_caption(scale, shown));
        shown[scale] = major_scale;
        assert(!choice_caption(root, shown));
    }
    live_input::Parameters keyed{{0, brain_key, 0, 2, 1, unity_out, base_6}, 0x091, {}}; // C, E, G
    keyed.extras[note_hold] = 1;
    keyed.extras[tune_strength] = 2;
    prepare_plain(keyed);
    assert(settings.pitch_mask == 0x091);
    expect_pitch(keyed, 214.4, 196);    // Nearest allowed: G3, not A3.
    keyed.choices[1] = major_scale;     // A manual scale ignores the Brain.
    prepare_plain(keyed);
    assert(settings.pitch_mask == 0);
    expect_pitch(keyed, 214.4, 220);
    keyed.brain = 0;                    // No Brain key yet: chromatic.
    keyed.choices[1] = brain_key;
    prepare_plain(keyed);
    assert(settings.pitch_mask == 0 && settings.scale == input_tune::Scale::chromatic);
    expect_pitch(keyed, 214.4, 220);

    // HNNH: snaps like 808S, holds notes 20 ms longer, adds 40 % air. TRVS is TSCT renamed.
    assert(!std::strcmp(input_controls.rows[mode].labels[hnnh], "HNNH") &&
           !std::strcmp(input_controls.rows[mode].labels[tight], "TRVS"));
    live_input::Parameters glassy{{9, 0, 0, 2, 1, unity_out, hnnh}, 0, {}};
    glassy.extras[note_hold] = 1;
    glassy.extras[tune_strength] = 2;
    prepare_plain(glassy);
    assert(settings.enabled && settings.retune_ms == 0 && settings.tolerance_shift == 15 &&
           settings.note_hold_ms == 40 && settings.air == 40);
    expect_pitch(glassy, 214.4, 220);

    // FUTR replaces Oct Guard: instant, maximum correction, no note hold.
    assert(!std::strcmp(input_controls.rows[mode].labels[future], "FUTR"));
    live_input::Parameters futr{{9, 0, 0, 2, 1, unity_out, future}, 0, {}};
    futr.extras[note_hold] = 3;
    futr.extras[tune_strength] = 2;
    prepare_plain(futr);
    assert(settings.enabled && settings.retune_ms == 0 && settings.note_hold_ms == 0 &&
           settings.tolerance_shift == 15);
    expect_pitch(futr, 214.4, 220);
    // The octave stays fully wet in an ordinary mode (expect_guard_after_source_reset
    // and the dropout checks above use no mode flag).
    futr.choices[octave] = 2;
    expect_pitch(futr, 214.4, 440);
}
