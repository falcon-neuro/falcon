#pragma once
#include <sys/prctl.h>
#include <x86intrin.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include "../core/engine.cpp"

// SignalGenerator: stands in for acquisition hardware when testing. It outputs a sine wave, a
// square wave, a train of spike-shaped pulses or bursts of a ripple-band oscillation in µV on every
// channel at the output stream's rate, optionally on top of a slow LFP sine, so a filter's effect
// can be seen. As an input it runs alone
// on its core, so it may block that core's thread: it sleeps until shortly before each sample is
// due, then busy-spins to the exact time. Sleeping alone wakes too late for a 33 µs period, and
// spinning alone keeps the core at 100%. The spin adapts: it lasts the minimum plus the worst
// recent wake-up delay, so after a late wake-up the generator sleeps less for a while, and stops
// sleeping if wake-ups take a whole period.

enum class Waveform : std::uint8_t { Sine, Square, SpikeTrain, RippleBursts };

struct SignalGeneratorOptions {
    /// The first channel of the stream, counted from 0. It can't be negative.
    int first_channel = 0;
    /// The last channel of the stream: the stream has every channel from the first to the last.
    /// It can't be before the first.
    int last_channel = 31;
    /// The stream's sampling rate, in Hz. It must be above 0.
    double sampling_rate = 30000;
    /// The shape of the signal: a sine wave, a square wave, a train of spike-shaped pulses, or
    /// bursts of a ripple-band oscillation.
    Waveform waveform = Waveform::Sine;
    /// How often the shape repeats, in Hz: the wave's frequency, for a spike train the spikes per
    /// second, for ripple bursts the bursts per second. It must be above 0 and below half the
    /// stream's rate.
    double frequency = 10;
    /// The signal's size, in µV from zero to peak: for a spike train the depth of each trough, for
    /// ripple bursts the oscillation's amplitude at a burst's peak. It can't be negative.
    double amplitude = 100;
    /// How far each channel is shifted against the one before it, in radians, so that channels can
    /// be told apart in a viewer. 0 gives every channel the same signal.
    double phase_step_per_channel = 1;
    /// The frequency of a slow LFP wave added under the signal, in Hz. It counts only when that
    /// wave's amplitude is above 0, and must then be above 0 and below half the stream's rate.
    double lfp_frequency = 0;
    /// The size of that slow LFP wave, in µV from zero to peak. 0 adds none; it can't be negative.
    double lfp_amplitude = 0;
    /// For ripple bursts only: the frequency of the oscillation inside the bursts, in Hz. The
    /// oscillation never stops; its amplitude swells within each burst. It must be above 0 and
    /// below half the stream's rate.
    double ripple_frequency = 180;
    /// For ripple bursts only: how long a burst lasts from its start to its end, in milliseconds.
    /// It must be above 0, and short enough that bursts don't overlap.
    double ripple_burst_duration_milliseconds = 80;
    /// For ripple bursts only: the oscillation's amplitude between bursts, in µV from zero to peak.
    /// It can't be negative or above the amplitude at a burst's peak.
    double ripple_background_amplitude = 10;
    /// The shortest time before each sample is due at which the generator stops sleeping and waits
    /// actively, in microseconds. A larger value keeps the samples on time at the price of a busier
    /// core. It can't be negative.
    double minimum_busy_spin_microseconds = 10;
};

/// Stands in for acquisition hardware when testing: it makes a signal on every channel at the
/// stream's rate, a sine wave, a square wave, a train of spike-shaped pulses or bursts of a ripple-
/// band oscillation, optionally on top of a slow LFP wave. It keeps the samples on time itself, so
/// it needs a core of its own.
template <typename OutputStreamInfo, SignalGeneratorOptions options>
struct SignalGenerator : NeedsItsOwnCore {
    static_assert(options.first_channel >= 0, "the first channel can't be negative");
    static_assert(options.last_channel >= options.first_channel,
                  "the last channel can't be before the first");
    static_assert(options.last_channel - options.first_channel + 1 == OutputStreamInfo::channels,
                  "the first and the last channel must span exactly as many channels as the "
                  "stream has");
    static_assert(options.sampling_rate > 0, "the sampling rate must be above 0");
    static_assert(options.sampling_rate == OutputStreamInfo::rate,
                  "the sampling rate must equal the rate of the stream");
    static_assert(options.frequency > 0, "the frequency must be above 0");
    static_assert(options.frequency < OutputStreamInfo::rate / 2,
                  "the wave must be below the Nyquist frequency, or it aliases");
    static_assert(options.amplitude >= 0, "the amplitude can't be negative");
    static_assert(options.lfp_amplitude >= 0, "the LFP wave's amplitude can't be negative");
    static_assert(options.lfp_amplitude == 0 ||
                      (options.lfp_frequency > 0 &&
                       options.lfp_frequency < OutputStreamInfo::rate / 2),
                  "the LFP needs a frequency above 0 and below the Nyquist frequency");
    static_assert(options.waveform != Waveform::RippleBursts ||
                      (options.ripple_frequency > 0 &&
                       options.ripple_frequency < OutputStreamInfo::rate / 2),
                  "the ripple needs a frequency above 0 and below the Nyquist frequency");
    static_assert(options.waveform != Waveform::RippleBursts ||
                      (options.ripple_burst_duration_milliseconds > 0 &&
                       options.frequency * options.ripple_burst_duration_milliseconds < 1000),
                  "bursts this frequent would overlap");
    static_assert(options.waveform != Waveform::RippleBursts ||
                      (options.ripple_background_amplitude >= 0 &&
                       options.ripple_background_amplitude <= options.amplitude),
                  "a burst swells up from the background's amplitude, so its peak can't be below "
                  "it");
    static_assert(options.minimum_busy_spin_microseconds >= 0,
                  "the time of active waiting can't be negative");

    struct Connections {
        /// The generated signal: one sample at a time at the stream's rate, the same shape on every
        /// channel, each shifted by the phase step.
        SampleOutputBuffer<OutputStreamInfo> output;
    };

    // Runs on the core's own thread, so it sets that thread's timer slack: Linux lets a normal
    // thread's sleep end up to 50 µs late, longer than a whole period at 30 kHz.
    explicit SignalGenerator(ProcessorName processor_name) : name(processor_name, this) {
        if (prctl(PR_SET_TIMERSLACK, 1UL) != 0) {
            fail(name, "can't set the thread's timer slack");
        }
    }

    RegisteredName name;

    void process(Connections connections) {
        using std::chrono::steady_clock;
        if (!has_started_) {
            start_time_ = steady_clock::now();
            has_started_ = true;
        }
        // A late pass sleeps and spins not at all; the samples it missed follow one per pass, like
        // a burst from hardware.
        const steady_clock::time_point due = due_time();
        const steady_clock::time_point busy_spin_start = due - busy_spin_duration();
        if (steady_clock::now() < busy_spin_start) {
            // A pass that ends before the sample is due gives none, as an input does that has
            // received nothing.
            if (!sleep_until_or_stop(busy_spin_start)) {
                return;
            }
            record_wake_up_delay(steady_clock::now() - busy_spin_start);
        }
        while (steady_clock::now() < due) {
            _mm_pause();
        }
        worst_wake_up_delay_nanoseconds_ *= wake_up_delay_decay_per_sample_;

        // Kept within one period, so the phase doesn't lose precision as sample_number_ grows.
        const double time = static_cast<double>(sample_number_) / OutputStreamInfo::rate;
        const double wave_cycle_fraction = std::fmod(options.frequency * time, 1.0);
        const SampleShape shape{
            .wave_cycle_fraction = static_cast<float>(wave_cycle_fraction),
            .lfp_cycle_fraction = static_cast<float>(std::fmod(options.lfp_frequency * time, 1.0)),
            .ripple_cycle_fraction =
                static_cast<float>(std::fmod(options.ripple_frequency * time, 1.0)),
            .ripple_amplitude =
                options.waveform == Waveform::RippleBursts
                    ? static_cast<float>(ripple_amplitude(wave_cycle_fraction / options.frequency))
                    : 0.0F,
        };

        for (int simd_vector_index = 0; simd_vector_index < OutputStreamInfo::simd_vectors;
             ++simd_vector_index) {
            connections.output.store(simd_vector_index,
                                     channel_values<SimdVector>(shape, simd_vector_index));
        }

        // Stamped only once every channel is computed, as a hardware sample arrives only once its
        // packet is complete, so the latency log counts none of the generation.
        connections.output.set_header({
            .sample_number = sample_number_,
            .device_timestamp = sample_number_,
            .arrival_tsc = __rdtsc(),
            .lost_sample_count = 0,
        });

        ++sample_number_;
    }

private:
    static constexpr auto minimum_busy_spin = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::duration<double, std::micro>(options.minimum_busy_spin_microseconds));

    bool has_started_ = false;
    std::chrono::steady_clock::time_point start_time_;
    u64 sample_number_ = 0;
    // Jumps up at once with a late wake-up and halves every second, so one slow wake-up makes the
    // generator sleep less for a while instead of being late again on the next sample.
    double worst_wake_up_delay_nanoseconds_ = 0;
    const double wake_up_delay_decay_per_sample_ = std::exp2(-1.0 / OutputStreamInfo::rate);

    [[nodiscard]] std::chrono::nanoseconds busy_spin_duration() const {
        return minimum_busy_spin +
               std::chrono::nanoseconds(static_cast<std::chrono::nanoseconds::rep>(
                   std::llround(worst_wake_up_delay_nanoseconds_)));
    }

    void record_wake_up_delay(std::chrono::steady_clock::duration wake_up_delay) {
        const auto wake_up_delay_nanoseconds = static_cast<double>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(wake_up_delay).count());
        worst_wake_up_delay_nanoseconds_ =
            std::max(worst_wake_up_delay_nanoseconds_, wake_up_delay_nanoseconds);
    }

    // On a fixed schedule from the first pass, so the samples don't drift.
    [[nodiscard]] std::chrono::steady_clock::time_point due_time() const {
        return start_time_ + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                 std::chrono::duration<double>(static_cast<double>(sample_number_) /
                                                               OutputStreamInfo::rate));
    }

    // One spike, shaped like an extracellular spike: a sharp trough 0.3 ms after it starts, then a
    // smaller, slower positive rebound. Its whole shape fits in 2 ms.
    struct GaussianPulse {
        double center = 0;  // s after the spike starts
        double width = 0;   // s, the Gaussian's sigma
    };
    static constexpr GaussianPulse spike_trough{.center = 0.3e-3, .width = 0.1e-3};
    static constexpr GaussianPulse spike_rebound{.center = 0.7e-3, .width = 0.25e-3};
    static constexpr double spike_rebound_height = 0.3;  // of the trough's depth
    static constexpr double spike_duration = 2e-3;       // s
    static_assert(options.waveform != Waveform::SpikeTrain ||
                      options.frequency * spike_duration < 1,
                  "spikes this frequent would overlap");

    static constexpr double ripple_burst_duration =
        options.ripple_burst_duration_milliseconds / 1000.0;  // s

    // The oscillation's amplitude a given time after a burst started: a raised cosine from the
    // background's amplitude up to the burst's peak and back, so a burst starts and ends smoothly
    // and at a known sample.
    [[nodiscard]] static double ripple_amplitude(double time_since_burst_start) {
        if (time_since_burst_start >= ripple_burst_duration) {
            return options.ripple_background_amplitude;
        }
        const double swell = 0.5 * (1.0 - std::cos(2.0 * std::numbers::pi * time_since_burst_start /
                                                   ripple_burst_duration));
        return options.ripple_background_amplitude +
               ((options.amplitude - options.ripple_background_amplitude) * swell);
    }

    // What every channel of one sample shares. A cycle fraction is where the sample falls within
    // that wave's period, from 0 to 1.
    struct SampleShape {
        float wave_cycle_fraction = 0;
        float lfp_cycle_fraction = 0;
        float ripple_cycle_fraction = 0;
        float ripple_amplitude = 0;  // µV, for ripple bursts only
    };

    // Each channel's phase shift as a fraction of a cycle. A float holds it to 1e-7 of a cycle,
    // where it would hold the shift in radians, about 10,000 on the last of 10,000 channels, only
    // to 1e-3 rad. Padding channels get 0.
    [[nodiscard]] static std::array<float, OutputStreamInfo::padded_channels>
    cycle_offsets_of_channels() {
        std::array<float, OutputStreamInfo::padded_channels> cycle_offsets{};
        for (int channel = 0; channel < OutputStreamInfo::channels; ++channel) {
            cycle_offsets[static_cast<std::size_t>(channel)] = static_cast<float>(
                std::fmod(options.phase_step_per_channel * static_cast<double>(channel) /
                              (2.0 * std::numbers::pi),
                          1.0));
        }
        return cycle_offsets;
    }

    alignas(64) std::array<float, OutputStreamInfo::padded_channels> channel_cycle_offsets_ =
        cycle_offsets_of_channels();

    // sin(2π·x) = Σ (−1)^k·(2π·x)^(2k+1) / (2k+1)!, as coefficients of x^(2k+1).
    static constexpr std::size_t sine_coefficient_count = 6;
    static constexpr std::array<float, sine_coefficient_count> sine_coefficients = [] {
        std::array<float, sine_coefficient_count> coefficients{};
        const double two_pi = 2.0 * std::numbers::pi;
        double coefficient = two_pi;
        for (std::size_t index = 0; index < sine_coefficient_count; ++index) {
            coefficients[index] = static_cast<float>(coefficient);
            const auto power = static_cast<double>((2 * index) + 1);
            coefficient *= -two_pi * two_pi / ((power + 1.0) * (power + 2.0));
        }
        return coefficients;
    }();

    // sin(2π·cycles) in every lane: std::sin, one channel at a time, takes longer than a sample's
    // period at 40 kHz on 10,000 channels. A lane is taken to within a quarter cycle of 0 by
    // subtracting the nearest half cycle, which flips the sine's sign when the half cycles are
    // odd; there the Taylor series up to x^11 is within 6e-8 of the sine.
    template <typename FloatVector>
    [[nodiscard]] static FloatVector sine_of_cycles(FloatVector cycles) {
        constexpr int round_to_nearest = _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC;
        if constexpr (std::same_as<FloatVector, __m512>) {
            const __m512 half_cycles =
                _mm512_roundscale_ps(_mm512_add_ps(cycles, cycles), round_to_nearest);
            const __m512 within_quarter_cycle =
                _mm512_fnmadd_ps(half_cycles, _mm512_set1_ps(0.5F), cycles);
            const __m512 squared = _mm512_mul_ps(within_quarter_cycle, within_quarter_cycle);
            __m512 polynomial = _mm512_set1_ps(sine_coefficients[sine_coefficient_count - 1]);
            for (std::size_t index = sine_coefficient_count - 1; index > 0; --index) {
                polynomial = _mm512_fmadd_ps(polynomial, squared,
                                             _mm512_set1_ps(sine_coefficients[index - 1]));
            }
            const __m512 sine = _mm512_mul_ps(polynomial, within_quarter_cycle);
            const __m512i sign_flips = _mm512_slli_epi32(_mm512_cvtps_epi32(half_cycles), 31);
            return _mm512_castsi512_ps(_mm512_xor_si512(_mm512_castps_si512(sine), sign_flips));
        } else {
            static_assert(std::same_as<FloatVector, __m256>);
            const __m256 half_cycles =
                _mm256_round_ps(_mm256_add_ps(cycles, cycles), round_to_nearest);
            const __m256 within_quarter_cycle =
                _mm256_fnmadd_ps(half_cycles, _mm256_set1_ps(0.5F), cycles);
            const __m256 squared = _mm256_mul_ps(within_quarter_cycle, within_quarter_cycle);
            __m256 polynomial = _mm256_set1_ps(sine_coefficients[sine_coefficient_count - 1]);
            for (std::size_t index = sine_coefficient_count - 1; index > 0; --index) {
                polynomial = _mm256_fmadd_ps(polynomial, squared,
                                             _mm256_set1_ps(sine_coefficients[index - 1]));
            }
            const __m256 sine = _mm256_mul_ps(polynomial, within_quarter_cycle);
            const __m256i sign_flips = _mm256_slli_epi32(_mm256_cvtps_epi32(half_cycles), 31);
            return _mm256_xor_ps(sine, _mm256_castsi256_ps(sign_flips));
        }
    }

    // e^x = Σ x^k / k!, its first eight coefficients.
    static constexpr std::size_t exponential_coefficient_count = 8;
    static constexpr std::array<float, exponential_coefficient_count> exponential_coefficients =
        [] {
            std::array<float, exponential_coefficient_count> coefficients{};
            double coefficient = 1.0;
            for (std::size_t index = 0; index < exponential_coefficient_count; ++index) {
                coefficients[index] = static_cast<float>(coefficient);
                coefficient /= static_cast<double>(index + 1);
            }
            return coefficients;
        }();

    // e^exponents in every lane, for exponents from −87 to 0; a lower one gives e^−87, about
    // 2e-38, since 2^n below needs n ≥ −126. A lane is split into n·ln 2 + r, n whole and
    // |r| ≤ ln 2 / 2, where the Taylor series up to r^7 is within 6e-9 of e^r; 2^n is put into
    // the float's exponent bits.
    template <typename FloatVector>
    [[nodiscard]] static FloatVector exponential(FloatVector exponents) {
        constexpr int round_to_nearest = _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC;
        constexpr float lowest_exponent = -87.0F;
        constexpr int float_exponent_bias = 127;
        constexpr int float_mantissa_bits = 23;
        if constexpr (std::same_as<FloatVector, __m512>) {
            const __m512 clamped = _mm512_max_ps(exponents, _mm512_set1_ps(lowest_exponent));
            const __m512 powers_of_two = _mm512_roundscale_ps(
                _mm512_mul_ps(clamped, _mm512_set1_ps(std::numbers::log2e_v<float>)),
                round_to_nearest);
            const __m512 remainder = _mm512_fnmadd_ps(
                powers_of_two, _mm512_set1_ps(std::numbers::ln2_v<float>), clamped);
            __m512 polynomial =
                _mm512_set1_ps(exponential_coefficients[exponential_coefficient_count - 1]);
            for (std::size_t index = exponential_coefficient_count - 1; index > 0; --index) {
                polynomial = _mm512_fmadd_ps(polynomial, remainder,
                                             _mm512_set1_ps(exponential_coefficients[index - 1]));
            }
            const __m512i scale_bits =
                _mm512_slli_epi32(_mm512_add_epi32(_mm512_cvtps_epi32(powers_of_two),
                                                   _mm512_set1_epi32(float_exponent_bias)),
                                  float_mantissa_bits);
            return _mm512_mul_ps(polynomial, _mm512_castsi512_ps(scale_bits));
        } else {
            static_assert(std::same_as<FloatVector, __m256>);
            const __m256 clamped = _mm256_max_ps(exponents, _mm256_set1_ps(lowest_exponent));
            const __m256 powers_of_two = _mm256_round_ps(
                _mm256_mul_ps(clamped, _mm256_set1_ps(std::numbers::log2e_v<float>)),
                round_to_nearest);
            const __m256 remainder = _mm256_fnmadd_ps(
                powers_of_two, _mm256_set1_ps(std::numbers::ln2_v<float>), clamped);
            __m256 polynomial =
                _mm256_set1_ps(exponential_coefficients[exponential_coefficient_count - 1]);
            for (std::size_t index = exponential_coefficient_count - 1; index > 0; --index) {
                polynomial = _mm256_fmadd_ps(polynomial, remainder,
                                             _mm256_set1_ps(exponential_coefficients[index - 1]));
            }
            const __m256i scale_bits =
                _mm256_slli_epi32(_mm256_add_epi32(_mm256_cvtps_epi32(powers_of_two),
                                                   _mm256_set1_epi32(float_exponent_bias)),
                                  float_mantissa_bits);
            return _mm256_mul_ps(polynomial, _mm256_castsi256_ps(scale_bits));
        }
    }

    template <typename FloatVector>
    [[nodiscard]] static FloatVector gaussian(FloatVector time, GaussianPulse pulse) {
        const auto center = static_cast<float>(pulse.center);
        const auto inverse_width = static_cast<float>(1.0 / pulse.width);
        if constexpr (std::same_as<FloatVector, __m512>) {
            const __m512 distance = _mm512_mul_ps(_mm512_sub_ps(time, _mm512_set1_ps(center)),
                                                  _mm512_set1_ps(inverse_width));
            return exponential(
                _mm512_mul_ps(_mm512_set1_ps(-0.5F), _mm512_mul_ps(distance, distance)));
        } else {
            static_assert(std::same_as<FloatVector, __m256>);
            const __m256 distance = _mm256_mul_ps(_mm256_sub_ps(time, _mm256_set1_ps(center)),
                                                  _mm256_set1_ps(inverse_width));
            return exponential(
                _mm256_mul_ps(_mm256_set1_ps(-0.5F), _mm256_mul_ps(distance, distance)));
        }
    }

    // One spike per period in every lane, which starts where the lane's cycles are whole.
    template <typename FloatVector>
    [[nodiscard]] static FloatVector spike_train_values(FloatVector cycles) {
        constexpr int round_down = _MM_FROUND_TO_NEG_INF | _MM_FROUND_NO_EXC;
        const auto period = static_cast<float>(1.0 / options.frequency);
        const auto amplitude = static_cast<float>(options.amplitude);
        const auto rebound_height = static_cast<float>(spike_rebound_height);
        const auto duration = static_cast<float>(spike_duration);
        if constexpr (std::same_as<FloatVector, __m512>) {
            const __m512 time_since_spike =
                _mm512_mul_ps(_mm512_sub_ps(cycles, _mm512_roundscale_ps(cycles, round_down)),
                              _mm512_set1_ps(period));
            const __m512 spike =
                _mm512_mul_ps(_mm512_set1_ps(amplitude),
                              _mm512_fmsub_ps(_mm512_set1_ps(rebound_height),
                                              gaussian(time_since_spike, spike_rebound),
                                              gaussian(time_since_spike, spike_trough)));
            const __mmask16 is_within_spike =
                _mm512_cmp_ps_mask(time_since_spike, _mm512_set1_ps(duration), _CMP_LT_OQ);
            return _mm512_maskz_mov_ps(is_within_spike, spike);
        } else {
            static_assert(std::same_as<FloatVector, __m256>);
            const __m256 time_since_spike = _mm256_mul_ps(
                _mm256_sub_ps(cycles, _mm256_round_ps(cycles, round_down)), _mm256_set1_ps(period));
            const __m256 spike =
                _mm256_mul_ps(_mm256_set1_ps(amplitude),
                              _mm256_fmsub_ps(_mm256_set1_ps(rebound_height),
                                              gaussian(time_since_spike, spike_rebound),
                                              gaussian(time_since_spike, spike_trough)));
            const __m256 is_within_spike =
                _mm256_cmp_ps(time_since_spike, _mm256_set1_ps(duration), _CMP_LT_OQ);
            return _mm256_and_ps(spike, is_within_spike);
        }
    }

    // The signal on one vector's channels. A ripple burst comes on every channel at once, as a
    // ripple does: the phase shift moves only the oscillation inside it.
    template <typename FloatVector>
    [[nodiscard]] FloatVector channel_values(const SampleShape& shape,
                                             int simd_vector_index) const {
        const std::size_t first_channel = static_cast<std::size_t>(simd_vector_index) *
                                          static_cast<std::size_t>(FLOATS_PER_SIMD_VECTOR);
        const float* const cycle_offsets = &channel_cycle_offsets_[first_channel];
        // Padding channels stay 0.
        const int real_lane_count =
            std::clamp(OutputStreamInfo::channels - static_cast<int>(first_channel), 0,
                       FLOATS_PER_SIMD_VECTOR);
        const float wave_cycle_fraction = shape.wave_cycle_fraction;
        const auto amplitude = static_cast<float>(options.amplitude);
        const auto lfp_amplitude = static_cast<float>(options.lfp_amplitude);
        if constexpr (std::same_as<FloatVector, __m512>) {
            const __m512 offsets = _mm512_load_ps(cycle_offsets);
            __m512 values = _mm512_setzero_ps();
            if constexpr (options.waveform == Waveform::Sine) {
                values = _mm512_mul_ps(
                    _mm512_set1_ps(amplitude),
                    sine_of_cycles(_mm512_add_ps(_mm512_set1_ps(wave_cycle_fraction), offsets)));
            } else if constexpr (options.waveform == Waveform::Square) {
                const __m512 sine =
                    sine_of_cycles(_mm512_add_ps(_mm512_set1_ps(wave_cycle_fraction), offsets));
                const __mmask16 is_negative =
                    _mm512_cmp_ps_mask(sine, _mm512_setzero_ps(), _CMP_LT_OQ);
                values = _mm512_mask_blend_ps(is_negative, _mm512_set1_ps(amplitude),
                                              _mm512_set1_ps(-amplitude));
            } else if constexpr (options.waveform == Waveform::SpikeTrain) {
                values =
                    spike_train_values(_mm512_add_ps(_mm512_set1_ps(wave_cycle_fraction), offsets));
            } else {
                static_assert(options.waveform == Waveform::RippleBursts);
                values = _mm512_mul_ps(_mm512_set1_ps(shape.ripple_amplitude),
                                       sine_of_cycles(_mm512_add_ps(
                                           _mm512_set1_ps(shape.ripple_cycle_fraction), offsets)));
            }
            if constexpr (options.lfp_amplitude > 0) {
                values = _mm512_fmadd_ps(_mm512_set1_ps(lfp_amplitude),
                                         sine_of_cycles(_mm512_add_ps(
                                             _mm512_set1_ps(shape.lfp_cycle_fraction), offsets)),
                                         values);
            }
            const auto real_lanes =
                static_cast<__mmask16>((1U << static_cast<unsigned>(real_lane_count)) - 1U);
            return _mm512_maskz_mov_ps(real_lanes, values);
        } else {
            static_assert(std::same_as<FloatVector, __m256>);
            const __m256 offsets = _mm256_load_ps(cycle_offsets);
            __m256 values = _mm256_setzero_ps();
            if constexpr (options.waveform == Waveform::Sine) {
                values = _mm256_mul_ps(
                    _mm256_set1_ps(amplitude),
                    sine_of_cycles(_mm256_add_ps(_mm256_set1_ps(wave_cycle_fraction), offsets)));
            } else if constexpr (options.waveform == Waveform::Square) {
                const __m256 sine =
                    sine_of_cycles(_mm256_add_ps(_mm256_set1_ps(wave_cycle_fraction), offsets));
                const __m256 is_negative = _mm256_cmp_ps(sine, _mm256_setzero_ps(), _CMP_LT_OQ);
                values = _mm256_blendv_ps(_mm256_set1_ps(amplitude), _mm256_set1_ps(-amplitude),
                                          is_negative);
            } else if constexpr (options.waveform == Waveform::SpikeTrain) {
                values =
                    spike_train_values(_mm256_add_ps(_mm256_set1_ps(wave_cycle_fraction), offsets));
            } else {
                static_assert(options.waveform == Waveform::RippleBursts);
                values = _mm256_mul_ps(_mm256_set1_ps(shape.ripple_amplitude),
                                       sine_of_cycles(_mm256_add_ps(
                                           _mm256_set1_ps(shape.ripple_cycle_fraction), offsets)));
            }
            if constexpr (options.lfp_amplitude > 0) {
                values = _mm256_fmadd_ps(_mm256_set1_ps(lfp_amplitude),
                                         sine_of_cycles(_mm256_add_ps(
                                             _mm256_set1_ps(shape.lfp_cycle_fraction), offsets)),
                                         values);
            }
            const __m256i is_real_lane = _mm256_cmpgt_epi32(
                _mm256_set1_epi32(real_lane_count), _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7));
            return _mm256_and_ps(values, _mm256_castsi256_ps(is_real_lane));
        }
    }
};
