#pragma once
#include <stdint.h>

namespace input_tune {

enum class Scale : uint8_t { chromatic, major, minor };
enum class Tracking : uint8_t { standard, lean, fixed_octave };

struct Settings {
    uint8_t root = 0;             // C through B
    // Nonzero: the allowed pitch classes (bit 0 = C), in place of root and scale.
    uint16_t pitch_mask = 0;
    Scale scale = Scale::chromatic;
    uint8_t retune_ms = 6;
    uint8_t strength = 100;
    int8_t octave = 0;
    uint8_t note_hold_ms = 10;
    // Note Grid: while the sequencer runs, a note change waits for the next
    // line of a grid this many 96-per-quarter ticks apart (0 is off). A change
    // in the first quarter of a step, before any other change there, is taken
    // at once so a slightly late note is not pushed back a whole step.
    uint8_t grid_ticks = 0;
    bool clock_running = false;
    uint32_t clock_ticks = 0;
    uint8_t drive = 0;
    bool enabled = true;
    Tracking tracking = Tracking::standard;
    uint8_t tolerance_shift = 8;
    // Noise gate before tuning. Threshold 0 is off; 1-4 follow the learned
    // noise floor by +6/+10/+14/+18 dB; 5-9 are fixed at -60/-54/-48/-42/-36 dBFS.
    uint8_t gate_threshold = 0;
    uint8_t gate_range = 1;     // -10, -20, -30, -40 dB, or mute
    uint8_t gate_hold = 2;      // 10, 30, 60, 120, 250 ms
    uint8_t gate_release = 2;   // 40, 80, 150, 300, 600 ms to the range
    uint8_t gate_attack = 0;    // one block (1.45 ms), 5 ms, 15 ms from the range
    uint8_t gate_key = 2;       // detector high-pass: off, 80, 150, 250 Hz
    bool gate_voice = true;     // stay open while the tuner holds a note
    // Compressor after tuning, before Drive. Threshold 0 is off; 1-8 are
    // -40 to -12 dBFS in 4 dB steps.
    uint8_t comp_threshold = 0;
    uint8_t comp_ratio = 2;     // 1.5, 2, 3, 4, 6, 10 : 1
    uint8_t comp_attack = 2;    // 1, 3, 5, 10, 30 ms
    uint8_t comp_release = 2;   // 40, 80, 150, 300, 600 ms
    uint8_t comp_knee = 1;      // hard, 6 dB, 12 dB
    uint8_t comp_makeup = 0;    // auto, 0, +3, +6, +9, +12 dB
    uint8_t comp_mix = 0;       // 100, 75, 50 % (parallel)
    // Air: a high-passed copy above 3.5 kHz, given even harmonics, added back
    // after the compressor (0-100 %). HNNH uses it for a crystalline top.
    uint8_t air = 0;
};

class PitchCorrection {
public:
    static constexpr unsigned block_frames = 64;

    void reset() {
        write_ = analysis_write_ = filled_ = hop_ = next_lag_ = 0;
        energy_ = phase_ = fade_ = sum_ = dc_ = 0;
        target_step_ = step_ = correction_step_ = previous_period_ = 0;
        grain_ = 0;
        active_grain_ = 0;
        decimation_ = unvoiced_hops_ = octave_hops_ = grain_fade_ = 0;
        held_note_ = pending_note_ = -1;
        pending_hops_ = 0;
        scale_mask_ = 0;
        retune_ms_ = -1;
        octave_ = 0;
        tuning_ = false;
        fixed_octave_ = lean_scan_ = false;
        guarded_octave_ = false;
        prime_remaining_ = 0;
        change_cell_ = no_cell;
    }

    // A source change: the gate starts open so the first syllable is never cut.
    void reset_gate() {
        gate_gain_ = gate_unity;
        gate_open_ = true;
        gate_hold_ = 0;
        gate_low_ = 0;
        gate_floor_q8_ = gate_start_floor << 8;
    }

    void reset_compressor() {
        comp_reduction_q12_ = 0;
        comp_gain_ = gate_unity;
    }

    void process(int32_t* audio, const Settings& settings = Settings{}) {
        if (settings.enabled && settings.gate_threshold != 0) gate(audio, settings);
        else if (gate_gain_ != gate_unity) reset_gate();
        if (!settings.enabled || (settings.strength == 0 && settings.octave == 0)) {
            if (tuning_) reset();
        } else {
            const bool fixed_octave = settings.tracking == Tracking::fixed_octave;
            // An octave shift is always fully wet, as a separate octave effect
            // is: the dry voice (in the wrong octave) never fills a dropout.
            const bool guarded_octave = settings.octave != 0;
            if (fixed_octave != fixed_octave_ || guarded_octave != guarded_octave_) reset();
            tuning_ = true;
            fixed_octave_ = fixed_octave;
            guarded_octave_ = guarded_octave;
            configure(settings);
            if (fixed_octave) process_tune<false>(audio);
            else process_tune<true>(audio);
        }
        if (settings.enabled && settings.comp_threshold != 0) compress(audio, settings);
        else if (comp_gain_ != gate_unity || comp_reduction_q12_ != 0) reset_compressor();
        if (settings.enabled && settings.air != 0) excite(audio, (settings.air > 100 ? 100 : settings.air) * 256 / 100);
        else air_low_[0] = air_low_[1] = 0;
        if (settings.enabled && settings.drive != 0) soft_clip(audio, percent_q8(settings.drive));
    }

private:
    // Gate constants, verified in Wolfram: levels are block peaks of the
    // detector signal, full scale 2^18; one block is 64 samples (1.4512 ms).
    static constexpr uint32_t gate_unity = 65536;
    static constexpr int32_t gate_floor_min = 66, gate_floor_max = 8290; // -72, -30 dBFS
    static constexpr int32_t gate_start_floor = 523;                      // -54 dBFS
    static constexpr int32_t gate_close_q8 = 162;                         // closes 4 dB lower

    static int32_t gate_scale(int32_t sample, uint32_t gain) {
        return (sample >> 16) * static_cast<int32_t>(gain) +
               static_cast<int32_t>((static_cast<uint32_t>(sample & 0xffff) * gain) >> 16);
    }

    void gate(int32_t* audio, const Settings& settings) {
        // Local tables: the firmware compiler is C++14.
        static constexpr uint16_t gate_margin_q8[4] = {511, 810, 1283, 2033}; // +6, +10, +14, +18 dB
        static constexpr int32_t gate_fixed[5] = {262, 523, 1044, 2082, 4155};
        static constexpr uint16_t gate_range_q16[5] = {20724, 6554, 2072, 655, 0};
        static constexpr uint8_t gate_hold_blocks[5] = {7, 21, 41, 83, 172};
        // Per-block fall to the range in the release time (a mute falls at the -60 dB rate).
        static constexpr uint16_t gate_release_q16[5][5] = {
            {62855, 64181, 64810, 65172, 65354}, {60284, 62855, 64092, 64810, 65172},
            {57817, 61556, 63382, 64450, 64991}, {55452, 60284, 62680, 64092, 64810},
            {51008, 57817, 61299, 63382, 64450}};
        // Per-block rise from the range to unity in 5 or 15 ms.
        static constexpr uint32_t gate_attack_q16[5][2] = {
            {91539, 73258}, {127858, 81890}, {178589, 91539}, {249447, 102324}, {486663, 127858}};
        static constexpr int16_t gate_key_q15[4] = {0, 371, 693, 1147};    // 1 - exp(-2 pi f / fs)

        const unsigned key = settings.gate_key < 4 ? settings.gate_key : 0;
        const int32_t coefficient = gate_key_q15[key];
        int32_t peak = 0;
        for (unsigned i = 0; i < block_frames; ++i) {
            int32_t level = (audio[2 * i] >> 14) + (audio[2 * i + 1] >> 14);
            if (coefficient != 0) {
                gate_low_ += ((level - gate_low_) * coefficient) >> 15;
                level -= gate_low_;
            }
            level = magnitude(level);
            if (level > peak) peak = level;
        }

        const bool voiced = settings.gate_voice && tuning_ && held_note_ >= 0 && unvoiced_hops_ == 0;
        // The floor falls toward quieter blocks in about 11 ms and rises 2.9 dB/s.
        // While open it rises only on unpitched sound within 18 dB of it, so a
        // loud room is learned but a held note never drags the floor up.
        if ((peak << 8) < gate_floor_q8_) {
            gate_floor_q8_ -= (gate_floor_q8_ - (peak << 8)) >> 3;
        } else if (!gate_open_ || (!voiced && peak < ((gate_floor_q8_ >> 8) * gate_margin_q8[3] >> 8))) {
            gate_floor_q8_ += gate_floor_q8_ >> 11;
        }
        if (gate_floor_q8_ < (gate_floor_min << 8)) gate_floor_q8_ = gate_floor_min << 8;
        if (gate_floor_q8_ > (gate_floor_max << 8)) gate_floor_q8_ = gate_floor_max << 8;
        const unsigned threshold = settings.gate_threshold < 10 ? settings.gate_threshold : 2;
        const int32_t open = threshold <= 4 ? ((gate_floor_q8_ >> 8) * gate_margin_q8[threshold - 1]) >> 8
                                            : gate_fixed[threshold - 5];
        const int32_t close = (open * gate_close_q8) >> 8;
        const unsigned hold = gate_hold_blocks[settings.gate_hold < 5 ? settings.gate_hold : 2];
        if (peak >= open) {
            gate_open_ = true;
            gate_hold_ = hold;
        } else if (gate_open_ && (peak >= close || voiced)) {
            gate_hold_ = hold;
        } else if (gate_hold_ != 0) {
            --gate_hold_;
        } else {
            gate_open_ = false;
        }

        const unsigned range = settings.gate_range < 5 ? settings.gate_range : 1;
        const uint32_t bottom = gate_range_q16[range];
        uint32_t target;
        if (gate_open_) {
            const unsigned attack = settings.gate_attack < 3 ? settings.gate_attack : 0;
            if (attack == 0) {
                target = gate_unity;
            } else {
                const uint32_t from = gate_gain_ < 66 ? 66 : gate_gain_;
                const uint64_t raised = (static_cast<uint64_t>(from) * gate_attack_q16[range][attack - 1]) >> 16;
                target = raised > gate_unity ? gate_unity : static_cast<uint32_t>(raised);
            }
        } else {
            const unsigned release = settings.gate_release < 5 ? settings.gate_release : 2;
            target = (gate_gain_ * gate_release_q16[range][release]) >> 16;
            if (target < bottom) target = bottom;
            if (bottom == 0 && target < 66) target = 0;
        }

        const uint32_t start = gate_gain_;
        gate_gain_ = target;
        if (start == gate_unity && target == gate_unity) return; // Open: bit-exact.
        const int32_t span = static_cast<int32_t>(target) - static_cast<int32_t>(start);
        for (unsigned i = 0; i < block_frames; ++i) {
            const uint32_t gain = static_cast<uint32_t>(static_cast<int32_t>(start) + ((span * static_cast<int32_t>(i + 1)) >> 6));
            audio[2 * i] = gate_scale(audio[2 * i], gain);
            audio[2 * i + 1] = gate_scale(audio[2 * i + 1], gain);
        }
    }

    // log2 of a positive level, Q8, relative to 2^31 (0 dBFS): 0 down to -7936.
    static int32_t log2_q8(uint32_t value) {
        static constexpr uint8_t table[33] = {
            0, 11, 22, 33, 44, 54, 63, 73, 82, 92, 100, 109, 118, 126, 134, 142, 150,
            157, 165, 172, 179, 186, 193, 200, 207, 213, 220, 226, 232, 238, 244, 250, 0};
        if (value == 0) return -31 * 256;
        const int top = 31 - __builtin_clz(value);
        const uint32_t mantissa = value << (31 - top); // 1.xxx in Q31
        const unsigned index = (mantissa >> 26) & 31;
        const int32_t step = (index == 31 ? 256 : table[index + 1]) - table[index];
        return (top - 31) * 256 + table[index] + ((step * static_cast<int32_t>((mantissa >> 18) & 0xff)) >> 8);
    }

    // 2^(x / 256) in Q16 for x from -16*256 to +2*256.
    static uint32_t exp2_q16(int32_t x) {
        static constexpr uint16_t table[33] = {
            32768, 33486, 34219, 34968, 35734, 36516, 37316, 38133, 38968, 39821, 40693,
            41584, 42495, 43425, 44376, 45348, 46341, 47356, 48393, 49452, 50535, 51642,
            52773, 53928, 55109, 56316, 57549, 58809, 60097, 61413, 62757, 64132, 65535};
        const int32_t whole = x >> 8;           // floor
        const unsigned fraction = x & 0xff;
        const unsigned index = fraction >> 3;
        const uint32_t base = table[index] + (((table[index + 1] - table[index]) * (fraction & 7)) >> 3);
        const uint32_t q16 = base << 1;         // 2^fraction in Q16
        return whole >= 0 ? q16 << whole : q16 >> -whole;
    }

    // sample * gain / 65536, saturated, for gain below 4.0. 32-bit only: the
    // product is formed at a quarter of full scale, then checked and restored.
    static int32_t saturate_gain(int32_t sample, uint32_t gain) {
        const int32_t s = sample >> 2;
        const int32_t quarter = (s >> 16) * static_cast<int32_t>(gain) +
            static_cast<int32_t>((static_cast<uint32_t>(s & 0xffff) * (gain >> 2)) >> 14);
        if (quarter > 0x1fffffff) return 0x7fffffff;
        if (quarter < -0x20000000) return -0x7fffffff - 1;
        return quarter * 4;
    }

    // Constants verified in Wolfram. Levels are log2 Q8 (1 = 0.0235 dB); the
    // detector is the block's stereo peak, smoothed per block in the log domain.
    void compress(int32_t* audio, const Settings& settings) {
        static constexpr int16_t threshold_q8[8] = {-1701, -1531, -1361, -1191, -1020, -850, -680, -510};
        static constexpr uint8_t slope_q8[6] = {85, 128, 171, 192, 213, 230};  // 1 - 1/ratio
        static constexpr int16_t knee_q8[3] = {0, 255, 510};
        static constexpr int16_t makeup_q8[5] = {0, 128, 255, 383, 510};
        static constexpr uint16_t attack_q15[5] = {25091, 12568, 8255, 4426, 1547};  // 1 - e^(-T/tau)
        static constexpr uint16_t release_q15[5] = {1168, 589, 316, 158, 79};
        static constexpr uint8_t mix_q8[3] = {0, 64, 128};                          // dry share

        uint32_t peak = 0;
        for (unsigned i = 0; i < block_frames * 2; ++i) {
            const uint32_t level = static_cast<uint32_t>(magnitude(audio[i]));
            if (level > peak) peak = level;
        }
        const int32_t threshold = threshold_q8[settings.comp_threshold <= 8 ? settings.comp_threshold - 1 : 4];
        const int32_t slope = slope_q8[settings.comp_ratio < 6 ? settings.comp_ratio : 2];
        const int32_t knee = knee_q8[settings.comp_knee < 3 ? settings.comp_knee : 1];
        const int32_t over = log2_q8(peak) - threshold;
        int32_t reduction = 0;                   // Q8
        if (2 * over >= knee) {
            reduction = (over * slope) >> 8;
        } else if (2 * over > -knee) {
            const int32_t into = over + knee / 2;
            reduction = (into * into * slope / (2 * knee)) >> 8;
        }
        const int32_t target = reduction << 4;   // Q12
        const int32_t coefficient = target > comp_reduction_q12_
            ? attack_q15[settings.comp_attack < 5 ? settings.comp_attack : 2]
            : release_q15[settings.comp_release < 5 ? settings.comp_release : 2];
        comp_reduction_q12_ += ((target - comp_reduction_q12_) * coefficient) >> 15;

        // Auto makeup restores half the reduction a 0 dBFS peak would get, up to +12 dB.
        int32_t makeup = settings.comp_makeup == 0 || settings.comp_makeup > 5
            ? (-threshold * slope) >> 9 : makeup_q8[settings.comp_makeup - 1];
        if (makeup > 510) makeup = 510;
        int32_t gain_log = makeup - (comp_reduction_q12_ >> 4);
        if (gain_log < -16 * 256) gain_log = -16 * 256;
        const uint32_t start = comp_gain_;
        const uint32_t end = exp2_q16(gain_log);
        comp_gain_ = end;

        const int32_t dry_share = mix_q8[settings.comp_mix < 3 ? settings.comp_mix : 0];
        const int32_t span = static_cast<int32_t>(end) - static_cast<int32_t>(start);
        for (unsigned i = 0; i < block_frames; ++i) {
            const uint32_t gain = static_cast<uint32_t>(static_cast<int32_t>(start) + ((span * static_cast<int32_t>(i + 1)) >> 6));
            for (unsigned c = 0; c < 2; ++c) {
                const int32_t dry = audio[2 * i + c];
                const int32_t wet = saturate_gain(dry, gain);
                audio[2 * i + c] = dry_share == 0 ? wet
                    : wet - (wet >> 8) * dry_share + (dry >> 8) * dry_share;
            }
        }
    }

    // Verified in Wolfram: 12867 = 32768 (1 - e^(-2 pi 3500 / 44100)), a
    // 3.5 kHz one-pole split; air 40 % lifts the top by 2.9 dB before harmonics.
    void excite(int32_t* audio, int32_t amount_q8) {
        constexpr int32_t split_q15 = 12867;
        for (unsigned i = 0; i < block_frames * 2; ++i) {
            int32_t& low = air_low_[i & 1];
            const int32_t x = audio[i] >> 16;
            low += ((x - low) * split_q15) >> 15;
            const int32_t high = x - low;
            const int32_t shaped = high + (((high >> 1) * (magnitude(high) >> 1)) >> 13);
            int32_t sum = (audio[i] >> 8) + shaped * amount_q8;
            if (sum > 0x7fffff) sum = 0x7fffff;
            if (sum < -0x800000) sum = -0x800000;
            audio[i] = sum * 256;
        }
    }

    static int32_t percent_q8(unsigned value) {
        return static_cast<int32_t>((value > 100 ? 100 : value) * 256 + 50) / 100;
    }

    // The Drive knob controls both up to 3x input gain and the blend into a
    // continuous quadratic knee. The channels clip independently.
    static void soft_clip(int32_t* audio, int32_t mix) {
        constexpr int32_t knee = 24576;
        constexpr int32_t limit = 32767;
        const int32_t gain = 256 + 2 * mix;
        for (unsigned i = 0; i < block_frames * 2; ++i) {
            const int32_t dry = audio[i];
            const int32_t input = ((dry >> 16) * gain) >> 8;
            const int32_t level = magnitude(input);
            const int32_t excess = level - knee;
            int32_t shaped = level;
            if (excess >= 16384) shaped = limit;
            else if (excess > 0) {
                shaped = level - ((excess * excess) >> 15);
                if (shaped > limit) shaped = limit;
            }
            if (input < 0) shaped = -shaped;
            audio[i] = dry - (dry >> 8) * mix + shaped * mix * 256;
        }
    }

    void configure(const Settings& settings) {
        const unsigned root = settings.root < 12 ? settings.root : 0;
        const unsigned base = settings.scale == Scale::major ? 0x0ab5u
                            : settings.scale == Scale::minor ? 0x05adu : 0x0fffu;
        const unsigned mask = (settings.pitch_mask & 0x0fff) != 0 ? settings.pitch_mask & 0x0fffu
                            : ((base << root) | (base >> (12 - root))) & 0x0fff;
        if (mask != scale_mask_) {
            scale_mask_ = mask;
            held_note_ = pending_note_ = -1;
            pending_hops_ = 0;
        }
        if (retune_ms_ != settings.retune_ms) {
            retune_ms_ = settings.retune_ms;
            retune_q14_ = 16384 / (1 + 441 * retune_ms_ / 10);
        }
        strength_q8_ = percent_q8(settings.strength);
        const int32_t octave = settings.octave < 0 ? -1 : settings.octave > 0 ? 1 : 0;
        if (octave != octave_) {
            octave_ = octave;
            if (grain_ != 0) target_step_ = shift_step(correction_step_);
        }
        if (guarded_octave_ && grain_ == 0) {
            // A source reset clears pitch tracking, but the user's octave
            // remains selected. Prime both taps before letting that audio out.
            grain_ = fixed_period_samples * 256;
            inverse_period_ = (1u << 24) / fixed_period_samples;
            target_step_ = shift_step(0);
            prime_remaining_ = fixed_warm_samples;
        }
        grid_ticks_ = settings.clock_running ? settings.grid_ticks : 0;
        clock_ticks_ = settings.clock_ticks;
        standard_hold_ = (settings.note_hold_ms + 5) / 10;
        lean_hold_ = (settings.note_hold_ms + 10) / 20;
        lean_requested_ = settings.tracking == Tracking::lean;
        tolerance_shift_ = settings.tolerance_shift > 15 ? 15 : settings.tolerance_shift;
    }

    template<bool detect>
    void process_tune(int32_t* audio) {
        for (unsigned i = 0; i < block_frames; ++i) {
            int32_t* frame = audio + 2 * i;
            const int32_t mono = (frame[0] >> 18) + (frame[1] >> 18);
            delay_[write_] = static_cast<int16_t>(mono);
            if (detect) {
                sum_ += mono;
                if (++decimation_ == 8) {
                    const int32_t average = sum_ >> 3;
                    dc_ += (average * 16 - dc_) >> 5;
                    analyze(static_cast<int16_t>((average - (dc_ >> 4)) >> 4));
                    decimation_ = 0;
                    sum_ = 0;
                }
            } else if (filled_ < fixed_warm_samples && ++filled_ == fixed_warm_samples) {
                grain_ = fixed_period_samples * 256;
                inverse_period_ = (1u << 24) / fixed_period_samples;
                target_step_ = shift_step(0);
            }

            if (prime_remaining_ != 0) {
                --prime_remaining_;
                frame[0] = frame[1] = 0;
                write_ = (write_ + 1) & (delay_size - 1);
                continue;
            }

            if (fade_ == 0 && grain_ != 0) {
                active_grain_ = grain_;
                active_inverse_ = inverse_period_;
                phase_ = 0;
                step_ = 0;
                grain_fade_ = 0;
            }
            if (target_step_ != 0) {
                if (fade_ < 256) ++fade_;
            } else if (fade_ != 0) {
                --fade_;
            }

            if (fade_ != 0) {
                const int32_t error = (target_step_ - step_) * retune_q14_;
                step_ += (error + (error > 0 ? 16383 : 0)) >> 14;
                const int32_t period = active_grain_ * 256;
                phase_ = advance(phase_, step_, period);
                const bool first_half = phase_ < period;
                const int32_t offset = first_half ? phase_ : phase_ - period;
                int32_t wet = grain_sample(offset, period, active_inverse_);
                if (grain_fade_ != 0) {
                    old_phase_ = advance(old_phase_, step_, old_period_);
                    const int32_t old_offset = old_phase_ < old_period_ ? old_phase_ : old_phase_ - old_period_;
                    const int32_t old = grain_sample(old_offset, old_period_, old_inverse_);
                    const int32_t mix = smoothstep(2 * (grain_fade_samples - grain_fade_));
                    wet = old + (((wet - old) * mix) >> 8);
                    --grain_fade_;
                }
                const int32_t mix = smoothstep(fade_);
                const int32_t wet_scaled = wet * mix * 512;
                for (unsigned channel = 0; channel < 2; ++channel) {
                    const int32_t dry = guarded_octave_ ? 0 : frame[channel];
                    frame[channel] = dry - (dry >> 8) * mix + wet_scaled;
                }

                // The dominant tap still jumps when the grain spacing changes.
                // Keep the old taps running during the grain crossfade.
                const int32_t difference = (grain_ - active_grain_) * 256;
                if (grain_fade_ == 0 && offset < 131072 && difference != 0 && target_step_ != 0) {
                    old_phase_ = phase_;
                    old_period_ = period;
                    old_inverse_ = active_inverse_;
                    grain_fade_ = grain_fade_samples;
                    if (!first_half) phase_ += difference;
                    active_grain_ = grain_;
                    active_inverse_ = inverse_period_;
                }
            }
            write_ = (write_ + 1) & (delay_size - 1);
        }
    }

    static constexpr unsigned delay_size = 2048;
    static constexpr unsigned analysis_size = 256;
    static constexpr unsigned window = 96;
    static constexpr unsigned first_lag = 9;
    static constexpr unsigned last_lag = 70;
    static constexpr unsigned history = window + last_lag;
    static constexpr unsigned hop_size = 56;
    static constexpr unsigned grain_fade_samples = 128;
    static constexpr unsigned fixed_period_samples = 256;
    static constexpr unsigned fixed_warm_samples = 2 * fixed_period_samples + 2;
    static constexpr int32_t unity = 65536;
    static constexpr int32_t first_note = 39;

    static int32_t magnitude(int32_t value) { return value < 0 ? -value : value; }

    static int32_t smoothstep(unsigned position) {
        return static_cast<int32_t>(position * position * (768 - 2 * position) >> 16);
    }

    static int32_t advance(int32_t phase, int32_t step, int32_t period) {
        phase += step;
        const int32_t span = 2 * period;
        if (phase < 0) phase += span;
        if (phase >= span) phase -= span;
        return phase;
    }

    int32_t grain_sample(int32_t offset, int32_t period, unsigned inverse) const {
        static constexpr int16_t hann[] = {
#include "hann_weights.inc"
        };
        const unsigned position = static_cast<unsigned>(offset) >> 16;
        const unsigned index = (position * inverse) >> 18;
        const int32_t weight = hann[index > 64 ? 64 : index];
        const int32_t a = read(offset >> 8);
        const int32_t b = read((offset + period) >> 8);
        return (weight * a + (256 - weight) * b) >> 8;
    }

    int32_t read(int32_t distance) const {
        // Phase is in units of 1/256 sample. The paired taps are one period apart.
        const unsigned behind = (static_cast<unsigned>(distance) >> 8) + 1;
        const unsigned index = (write_ - behind) & (delay_size - 1);
        const int32_t first = delay_[index];
        const int32_t second = delay_[(index - 1) & (delay_size - 1)];
        return first + (((second - first) * (distance & 255)) >> 8);
    }

    void analyze(int16_t sample) {
        analysis_[analysis_write_] = sample;
        analysis_write_ = (analysis_write_ + 1) & (analysis_size - 1);
        if (filled_ < history) {
            ++filled_;
            return;
        }

        if (hop_ == 0) {
            lean_scan_ = lean_requested_;
            const unsigned start = analysis_write_ - history;
            energy_ = 0;
            for (unsigned i = 0; i < history; ++i) {
                const int16_t value = analysis_[(start + i) & (analysis_size - 1)];
                snapshot_[i] = value;
                if (i >= last_lag) energy_ += value * value;
            }
            next_lag_ = first_lag;
        }

        if (energy_ >= 800 && (!lean_scan_ || (hop_ & 1) == 1)) {
            const unsigned tick = lean_scan_ ? hop_ >> 1 : hop_;
            score_lag();
            // Six extra lags spread over the analysis interval.
            if ((tick & 7) == 7 && tick < 48) score_lag();
        }
        if (++hop_ == (lean_scan_ ? 2 * hop_size : hop_size)) {
            update_target();
            hop_ = 0;
        }
    }

    void score_lag() {
        const unsigned lag = next_lag_++;
        int32_t sum = 0;
        for (unsigned i = last_lag; i < history; ++i) {
            // A squared-difference minimum is a correlation peak when the
            // two windows have similar energy. It avoids a per-lag square root.
            const int32_t difference = snapshot_[i] - snapshot_[i - lag];
            sum += difference * difference;
        }
        scores_[lag - first_lag] = sum;
    }

    int32_t estimate_period() const {
        if (energy_ < 800) return 0;

        int32_t best = energy_;
        for (unsigned i = 1; i < last_lag - first_lag; ++i) {
            const int32_t score = scores_[i];
            if (score < best && score <= scores_[i - 1] && score < scores_[i + 1]) best = score;
        }
        if (best > (energy_ >> 2)) return 0;

        // A lag rounded to the analysis grid can score worse at a high
        // fundamental than at its exact multiple. Prefer the first strong dip.
        const int32_t threshold = best + (energy_ >> 3);
        unsigned peak = 1;
        for (; peak < last_lag - first_lag; ++peak) {
            const int32_t score = scores_[peak];
            if (score <= threshold && score <= scores_[peak - 1] && score < scores_[peak + 1]) break;
        }
        if (peak == last_lag - first_lag) return 0;

        const int32_t middle = scores_[peak];
        const int32_t left = scores_[peak - 1] - middle;
        const int32_t right = scores_[peak + 1] - middle;
        const unsigned total = static_cast<unsigned>(left) + right;
        const unsigned precision_shift = total > (1u << 20) ? 11 : 0;
        // The two neighboring differences bound the interpolation to half a bin.
        const int32_t fraction = (((left - right) >> precision_shift) * 1024)
                                 / static_cast<int32_t>((total >> precision_shift) + 1);
        const int32_t period = static_cast<int32_t>(peak + first_lag) * 2048 + fraction;
        return (period >= 18816 && period <= 141120) ? period : 0;
    }

    void update_target() {
        int32_t period = estimate_period();
        if (period == 0) {
            pending_note_ = -1;
            pending_hops_ = 0;
            const bool octave_active = octave_ != 0 && grain_ != 0;
            if (unvoiced_hops_ < 3 && (energy_ >= 800 || octave_active)) {
                ++unvoiced_hops_;
                return;
            }
            // Like the NTS-3 octave builds, release the correction without
            // pitching the voice back to unity when the detector loses lock.
            correction_step_ = previous_period_ = 0;
            target_step_ = octave_active ? shift_step(0) : 0;
            held_note_ = -1;
            octave_hops_ = 0;
            return;
        }
        unvoiced_hops_ = 0;
        // The fast tracker lets a suspected subharmonic settle for three hops.
        if (previous_period_ && 3 * period > 5 * previous_period_ && octave_hops_ < 3) {
            ++octave_hops_;
            period = previous_period_;
        } else {
            octave_hops_ = 0;
        }
        static constexpr int32_t notes[] = {
#include "note_periods.inc"
        };
        constexpr int32_t note_count = sizeof(notes) / sizeof(notes[0]);
        int32_t higher = 0;
        while (higher < note_count && notes[higher] > period) ++higher;
        int32_t lower = higher - 1;
        while (lower >= 0 && !allows(lower)) --lower;
        while (higher < note_count && !allows(higher)) ++higher;
        int32_t note = higher;
        if (higher == note_count || (lower >= 0 &&
            distance_q12(notes[lower], period) < distance_q12(notes[higher], period))) note = lower;
        if (held_note_ >= 0 && held_note_ != note) {
            const int32_t new_distance = distance_q12(notes[note], period);
            const int32_t old_distance = distance_q12(notes[held_note_], period);
            const int32_t movement = note > held_note_ ? previous_period_ - period
                                                       : period - previous_period_;
            const bool fast = movement > period / 49
                              && old_distance * 4096 > new_distance * 4108;
            const bool keep = !fast && old_distance * 4096 <= new_distance * 4153;
            if (pending_note_ != note) {
                pending_note_ = note;
                pending_hops_ = 0;
            }
            const bool confirm = pending_hops_ < (lean_scan_ ? lean_hold_ : standard_hold_);
            if (confirm) ++pending_hops_;
            if (keep || confirm) note = held_note_;
            if (note != held_note_ && grid_ticks_ != 0) {
                const uint32_t cell = clock_ticks_ / grid_ticks_;
                if (cell == change_cell_ || 4 * (clock_ticks_ % grid_ticks_) >= grid_ticks_) {
                    note = held_note_;
                } else {
                    change_cell_ = cell;
                }
            }
        } else {
            // A note starting from silence is taken at once; the next change waits for a new step.
            if (held_note_ < 0 && grid_ticks_ != 0) change_cell_ = clock_ticks_ / grid_ticks_;
            pending_note_ = -1;
            pending_hops_ = 0;
        }
        held_note_ = note;
        previous_period_ = period;

        const int32_t delta = notes[note] - period;
        // Reduce the numerator and denominator by the same factor to keep
        // their quotient calculation within 32 bits.
        int32_t correction = magnitude(delta) < (period >> tolerance_shift_)
            ? 0 : (delta * 2048) / (notes[note] >> 5);
        if (correction > unity / 8) correction = unity / 8;
        if (correction < -unity / 8) correction = -unity / 8;
        correction_step_ = (correction * strength_q8_) >> 8;
        target_step_ = shift_step(correction_step_);
        grain_ = period;
        inverse_period_ = (1u << 24) / static_cast<unsigned>(period >> 8);
    }

    int32_t shift_step(int32_t correction) const {
        int32_t ratio = unity - correction;
        if (octave_ > 0) ratio *= 2;
        if (octave_ < 0) ratio >>= 1;
        return unity - ratio;
    }

    static int32_t distance_q12(int32_t note, int32_t period) {
        const int32_t smaller = note < period ? note : period;
        return 4096 + 4096 * magnitude(note - period) / smaller;
    }

    bool allows(int32_t note) const {
        return (scale_mask_ & (1u << ((first_note + note) % 12))) != 0;
    }

    int16_t delay_[delay_size];
    int16_t analysis_[analysis_size];
    int16_t snapshot_[history];
    int32_t scores_[last_lag - first_lag + 1];
    unsigned write_, analysis_write_, filled_, hop_, next_lag_, fade_, decimation_;
    unsigned inverse_period_, active_inverse_, unvoiced_hops_, octave_hops_;
    int32_t energy_, phase_, sum_, dc_, target_step_, step_, correction_step_, grain_, active_grain_;
    unsigned grain_fade_, old_inverse_, prime_remaining_;
    int32_t old_phase_, old_period_;
    int32_t previous_period_, held_note_, pending_note_;
    unsigned pending_hops_, standard_hold_, lean_hold_, tolerance_shift_;
    static constexpr uint32_t no_cell = 0xffffffffu;
    uint32_t grid_ticks_, clock_ticks_, change_cell_; // Set by reset() and configure(): no static constructor.
    unsigned scale_mask_;
    int32_t retune_ms_, retune_q14_, strength_q8_, octave_;
    bool tuning_, fixed_octave_, lean_scan_, lean_requested_, guarded_octave_;
    uint32_t gate_gain_, comp_gain_;
    int32_t air_low_[2];
    int32_t comp_reduction_q12_;
    int32_t gate_floor_q8_, gate_low_;
    unsigned gate_hold_;
    bool gate_open_;
};

} // namespace input_tune
