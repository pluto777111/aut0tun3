#include <opxy/extension.hpp>
#include <opxy/live_input.hpp>
#include "pitch_correction.hpp"

namespace opxy { namespace extensions { namespace aut0tun3 {

extern constexpr Hooks hooks = Hooks();

namespace {
constexpr const char* roots[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
// Brain follows the key the OP-XY's Brain is set to (Root is then unused).
constexpr const char* scales[] = {"Brain", "Chromatic", "Major", "Minor"};
enum ScaleChoice { brain_key, chromatic_scale, major_scale, minor_scale };
enum Mode { base_snap, base_6, base_25, base_80, natural, tight, steady,
            heartless, lean, future, fixed, saturation, hnnh };
constexpr const char* modes[] = {"Base Snap", "Base 6 ms", "Base 25 ms", "Base 80 ms",
    "OKLO", "TRVS", "Steady", "808S", "Lean", "FUTR", "Oct Only", "Drive Only", "HNNH"};
// Encoder 4's click is the total bypass, so Strength has no Bypass choice.
constexpr const char* strengths[] = {"35%", "70%", "100%"};
constexpr const char* octaves[] = {"-1", "0", "+1"};
// Note Hold: a time, or a grid that note changes snap to while the sequencer
// runs (stopped, a grid uses the time nearest its step at the project tempo).
constexpr const char* holds[] = {"0 ms", "20 ms", "60 ms", "120 ms",
                                 "1/32", "1/16T", "1/16", "1/8T", "1/8", "1/4"};
constexpr unsigned timed_holds = 4;
constexpr const char* drive_levels[] = {"Off", "10%", "20%", "30%", "40%", "50%", "60%", "70%", "80%", "90%", "100%"};

constexpr uint8_t speed_ms[] = {0, 6, 25, 80};
constexpr uint8_t strength_percent[] = {35, 70, 100};
constexpr uint8_t hold_ms[] = {0, 20, 60, 120};

// Drive is on page one (encoder 4) and Mode on page two (encoder 4).
enum Choice { root, scale, drive, strength, octave, out, mode };

// M2 detail pages (double press M2 on External Audio). Values match the
// gate and compressor tables in pitch_correction.hpp.
constexpr const char* gate_thresholds[] = {"Off", "Auto +6", "Auto +10", "Auto +14", "Auto +18",
                                           "-60 dB", "-54 dB", "-48 dB", "-42 dB", "-36 dB"};
constexpr const char* gate_ranges[] = {"-10 dB", "-20 dB", "-30 dB", "-40 dB", "Mute"};
constexpr const char* gate_holds[] = {"10 ms", "30 ms", "60 ms", "120 ms", "250 ms"};
constexpr const char* releases[] = {"40 ms", "80 ms", "150 ms", "300 ms", "600 ms"};
constexpr const char* gate_attacks[] = {"Fast", "5 ms", "15 ms"};
constexpr const char* gate_keys[] = {"Off", "80 Hz", "150 Hz", "250 Hz"};
constexpr const char* off_on[] = {"Off", "On"};
constexpr const char* input_sides[] = {"Left", "Right"};
// Out level (M1 page two, Note Hold's old place): the last stage, after Drive.
// -24 to +3 dB in 3 dB steps; ten choices, like Note Hold had, so saved
// settings words keep decoding. Gains are round(16384 * 10^(dB/20)), within
// 0.003 dB (Wolfram-checked).
constexpr const char* out_levels[] = {"-24 dB", "-21 dB", "-18 dB", "-15 dB", "-12 dB",
                                      "-9 dB", "-6 dB", "-3 dB", "0 dB", "+3 dB"};
constexpr i32 out_gain_q14[] = {1034, 1460, 2063, 2914, 4115, 5813, 8211, 11599, 16384, 23143};
constexpr unsigned unity_out = 8;
// Note Grid steps, in 96-per-quarter ticks: Off, 1/32, 1/16T, 1/16, 1/8T, 1/8, 1/4.
// Note Hold's grid steps in 96-per-quarter ticks: 1/32, 1/16T, 1/16, 1/8T, 1/8, 1/4.
constexpr uint8_t grid_steps[] = {12, 16, 24, 32, 48, 96};
constexpr const char* comp_thresholds[] = {"Off", "-40 dB", "-36 dB", "-32 dB", "-28 dB",
                                           "-24 dB", "-20 dB", "-16 dB", "-12 dB"};
constexpr const char* ratios[] = {"1.5:1", "2:1", "3:1", "4:1", "6:1", "10:1"};
// Speed sets attack and release together: Fast 3/80 ms, Medium 10/150 ms,
// Slow 30/300 ms (indices into the compressor's attack and release tables).
constexpr const char* comp_speeds[] = {"Fast", "Medium", "Slow"};
constexpr uint8_t speed_attack[] = {1, 3, 4}, speed_release[] = {1, 2, 3};
constexpr const char* makeups[] = {"Auto", "0 dB", "+3 dB", "+6 dB", "+9 dB", "+12 dB"};

// Setting index = page * 4 + row.
enum Extra { gate_threshold = 0, gate_range, gate_hold, gate_release,
             gate_attack = 4, gate_key, gate_voice, input_side,
             comp_threshold = 8, comp_ratio, comp_speed, comp_makeup,
             note_hold = 12, tune_strength };

extern constexpr live_input::Extras input_extras = {{
    // Defaults tuned on a device: gate Auto +6, mute,
    // 10 ms hold, 40 ms release, fast attack, 250 Hz key; compressor -32 dB,
    // 4:1, 10 ms attack, 150 ms release (Medium). Knee 6 dB and mix 100%.
    {{{"Gate", gate_thresholds, 10, 1}, {"Range", gate_ranges, 5, 4},
      {"Hold", gate_holds, 5, 0}, {"Release", releases, 5, 0}}},
    {{{"Gate atk", gate_attacks, 3, 0}, {"Gate key", gate_keys, 4, 3},
      {"Voice hold", off_on, 2, 1}, {"Input", input_sides, 2, 0}}},
    {{{"Comp", comp_thresholds, 9, 3}, {"Ratio", ratios, 6, 3},
      {"Speed", comp_speeds, 3, 1}, {"Makeup", makeups, 6, 0}}},
    {{{"Note Hold", holds, 10, 1}, {"Strength", strengths, 3, 2}, {}, {}}},
}, "M2: More", "M2: Close",
   "Low cut", "Full bass"}; // Encoder 3's click: the input low cut, on by default.

input_tune::PitchCorrection tuner;
input_tune::Settings settings;
constexpr unsigned block_words = 2 * input_tune::PitchCorrection::block_frames;
i32 normalized[block_words];
unsigned input_channel; // 0 left (input 1), 1 right (input 2): M2 page 2, encoder 4

constexpr i32 input_scale = 512; // The stock mixer supplies nine bits of headroom.
constexpr i32 maximum_input = 0x7fffffff / input_scale;
constexpr i32 minimum_input = (-0x7fffffff - 1) / input_scale;

i32 normalize(i32 value) {
    if (value > maximum_input) return 0x7fffffff;
    if (value < minimum_input) return -0x7fffffff - 1;
    return value * input_scale;
}

// Low cut on the input, before the gate, tuner and compressor, so the lows
// neither drive the compressor nor reach the mix. Two one-pole high-passes at
// 64.4 Hz: -3 dB at 102 Hz, -11 dB at 40 Hz, -0.8 dB at 214 Hz, 12 dB/octave
// below. k = 1 - exp(-2 pi 64.4 / 44100) = 598 / 65536. A sample within
// +/-2^22 is worked at 2^6 times, its products split so they stay in 32 bits.
constexpr i32 low_cut_k = 598;
i32 out_gain; // Q14; zero-initialised, so unity until the first prepare
i32 low_cut_state[2];
bool full_bass; // Zero-initialised: the low cut is on until encoder 3 is clicked.

i32 cut_lows(i32 raw) {
    i32 x = (raw > maximum_input ? maximum_input : raw < minimum_input ? minimum_input : raw) * 64;
    for (i32& low : low_cut_state) {
        const i32 difference = x - low;
        low += (difference >> 16) * low_cut_k + (((difference & 0xffff) * low_cut_k) >> 16);
        x -= low;
    }
    return x >> 6;
}

// The Note Hold time nearest a grid step at the project tempo, which lasts
// ticks * 6250 / bpm_x10 ms (96 ticks per quarter).
uint8_t nearest_hold(u32 ticks, u32 bpm_x10) {
    if (bpm_x10 == 0) return hold_ms[1];
    const u32 step = ticks * 6250 / bpm_x10;
    uint8_t best = hold_ms[0];
    for (uint8_t time : hold_ms) {
        const u32 gap = step > time ? step - time : time - step;
        const u32 best_gap = step > best ? step - best : best - step;
        if (gap < best_gap) best = time;
    }
    return best;
}
}

extern constexpr live_input::Controls input_controls = {{
    {"Root", roots, 12, 0},
    {"Scale", scales, 4, brain_key},
    {"Drive", drive_levels, 11, 0},
    {}, // Strength moved to M2 page 4 so Note Hold's grids fit the settings word.
    {"Octave", octaves, 3, 1},
    {"Out level", out_levels, 10, unity_out},
    {"Mode", modes, 13, heartless}, // 808S by default
}, "Shft: Close", "Shft: More"}; // Page two's hint, then page one's: a Shift tap moves on.
static_assert(live_input::valid_extras(input_controls, input_extras), "M2 pages fit the packet");

void reset_input() {
    tuner.reset();
    tuner.reset_gate();
    tuner.reset_compressor();
    low_cut_state[0] = low_cut_state[1] = 0;
}

void prepare_input(const live_input::Parameters& params) {
    const auto* choices = params.choices;
    settings.root = choices[root];
    // Brain: the Brain's pitch classes; chromatic until a project supplies them.
    settings.scale = choices[scale] == brain_key ? input_tune::Scale::chromatic
                   : static_cast<input_tune::Scale>(choices[scale] - 1);
    settings.pitch_mask = choices[scale] == brain_key ? static_cast<uint16_t>(params.brain & 0x0fff) : 0;
    const u32 selected = choices[mode];
    settings.retune_ms = selected <= base_80 ? speed_ms[selected] : 6;
    settings.strength = strength_percent[params.extras[tune_strength] < 3 ? params.extras[tune_strength] : 2];
    settings.octave = static_cast<i32>(choices[octave]) - 1;
    // Note Hold: a grid while the sequencer runs; otherwise a time, for a grid
    // the time nearest its step at the project tempo (20 ms with no tempo).
    const opxy::Transport clock = live_input::transport();
    settings.clock_running = clock.playing && clock.bpm_x10 != 0;
    settings.clock_ticks = clock.ticks96;
    settings.grid_ticks = 0;
    const u32 hold_choice = params.extras[note_hold] < 10 ? params.extras[note_hold] : 1;
    if (hold_choice < timed_holds) {
        settings.note_hold_ms = hold_ms[hold_choice];
    } else if (settings.clock_running) {
        settings.grid_ticks = grid_steps[hold_choice - timed_holds];
    } else {
        settings.note_hold_ms = nearest_hold(grid_steps[hold_choice - timed_holds], clock.bpm_x10);
    }
    full_bass = params.toggled != 0;
    settings.drive = choices[drive] * 10;
    settings.enabled = true;
    settings.air = 0;
    settings.tracking = input_tune::Tracking::standard;
    settings.tolerance_shift = 8;
    // Gate before tuning and compressor after it, from the M2 pages (defaults
    // at input_extras).
    const auto* extra = params.extras;
    settings.gate_threshold = extra[gate_threshold];
    settings.gate_range = extra[gate_range];
    settings.gate_hold = extra[gate_hold];
    settings.gate_release = extra[gate_release];
    settings.gate_attack = extra[gate_attack];
    settings.gate_key = extra[gate_key];
    settings.gate_voice = extra[gate_voice] != 0;
    settings.comp_threshold = extra[comp_threshold];
    settings.comp_ratio = extra[comp_ratio];
    const u32 speed = extra[comp_speed] < 3 ? extra[comp_speed] : 1;
    settings.comp_attack = speed_attack[speed];
    settings.comp_release = speed_release[speed];
    settings.comp_knee = 1;
    settings.comp_makeup = extra[comp_makeup];
    settings.comp_mix = 0;
    input_channel = extra[input_side] == 1 ? 1 : 0;
    out_gain = out_gain_q14[choices[out] < 10 ? choices[out] : unity_out];
    switch (selected) {
    case natural:
        settings.retune_ms = 18;
        settings.strength = (settings.strength * 78 + 50) / 100;
        settings.tolerance_shift = 7;
        break;
    case tight:
        settings.retune_ms = 3;
        settings.tolerance_shift = 11;
        break;
    case steady:
        settings.retune_ms = 0;
        settings.note_hold_ms += 40;
        settings.tolerance_shift = 10;
        break;
    case heartless:
        settings.retune_ms = 0;
        settings.note_hold_ms /= 2;
        settings.tolerance_shift = 15;
        break;
    case lean:
        settings.tracking = input_tune::Tracking::lean;
        break;
    case future:
        // Future (engineer Seth Firkins tracked him through Auto-Tune by
        // default): instant, maximum correction with no note hold, so slurred
        // runs flip between scale steps with the warble of his melodic rap.
        settings.retune_ms = 0;
        settings.note_hold_ms = 0;
        settings.tolerance_shift = 15;
        break;
    case fixed:
        settings.tracking = input_tune::Tracking::fixed_octave;
        settings.strength = 0;
        break;
    case saturation:
        settings.strength = 0;
        settings.octave = 0;
        break;
    case hnnh:
        // Glassy, pristine pop: instant snaps held steady so every note lands
        // as a clean step, then a crystalline air lift on top.
        settings.retune_ms = 0;
        settings.tolerance_shift = 15;
        settings.note_hold_ms += 20;
        settings.air = 40;
        break;
    }
    // On a grid the step alone decides when a note changes, whatever the mode.
    if (settings.grid_ticks != 0) settings.note_hold_ms = 0;
}

void process_input(i32* stereo) {
    const bool trimmed = out_gain != 0 && out_gain != out_gain_q14[unity_out];
    if (!settings.enabled || (!trimmed && full_bass && settings.strength == 0 && settings.octave == 0 && settings.drive == 0 &&
                              settings.gate_threshold == 0 && settings.comp_threshold == 0 &&
                              settings.air == 0)) {
        tuner.process(stereo, settings);
        return;
    }
    // Work at the tuner's usual full scale. Preserve the original mixer
    // samples on dry blocks, including unusually loud signals.
    // One voice, one channel: while aut0tun3 is active it takes one input
    // (left by default) on both sides, so a mic on one side of the stereo
    // input is centred and the other side's noise or bleed is not processed.
    for (unsigned i = 0; i < block_words; i += 2) {
        const i32 raw = stereo[i + input_channel];
        normalized[i] = normalized[i + 1] = normalize(full_bass ? raw : cut_lows(raw));
    }
    tuner.process(normalized, settings);
    for (unsigned i = 0; i < block_words; ++i) {
        if (normalized[i] != normalize(stereo[i])) stereo[i] = normalized[i] >> 9;
    }
    // Out level, after everything else. A sample within +/-2^22 is split so
    // both products stay in 32 bits.
    if (trimmed) {
        for (unsigned i = 0; i < block_words; ++i) {
            const i32 v = stereo[i];
            stereo[i] = (v >> 14) * out_gain + (((v & 0x3fff) * out_gain) >> 14);
        }
    }
}

// With Scale on Brain the Brain's key is the root, so Root shows a dash.
const char* choice_caption(u32 row, const u32* choices) {
    return row == root && choices[scale] == brain_key ? "-" : nullptr;
}

}}} // namespace opxy::extensions::aut0tun3
