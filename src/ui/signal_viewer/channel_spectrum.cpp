#pragma once
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>
#include "glad/gl.h"
#include "gpu_buffer.cpp"
#include "shader_programs.cpp"
#include "signal_history.cpp"

// The power of a signal at each of some frequencies, evenly spread over a logarithmic axis. Each
// has segments of its own length: as long as it takes to tell it from its neighbours, so the
// higher the frequency, the shorter and the more they are, and the smoother their mean. The work of
// a frequency is split over chunks of the samples, which run side by side.
//
// A shader run sums one chunk for one frequency, under the Hann window of the segment the chunk is
// in: the signal times the window and the frequency's cosine and sine, the window times these, and
// what the segment's mean and weight take. A lost sample is left out of every sum.
inline constexpr const char* SPECTRUM_CHUNKS_SHADER = R"glsl(
layout(local_size_x = 64, local_size_y = 1) in;
layout(std430, binding = 0) readonly buffer Frequencies { vec2 frequencies[]; };
layout(std430, binding = 2) writeonly buffer Chunks { vec4 chunks[]; };
uniform int u_channel;
uniform int u_frequency_count;
uniform int u_chunk_count;
uniform int u_chunk_samples;
const float two_pi = 6.28318530718;
void main() {
    int frequency_index = int(gl_GlobalInvocationID.x);
    int chunk = int(gl_GlobalInvocationID.y);
    if (frequency_index >= u_frequency_count) return;
    float cycles_per_sample = frequencies[frequency_index].x;
    int chunks_per_segment = int(frequencies[frequency_index].y);
    int first_in_segment = (chunk % chunks_per_segment) * u_chunk_samples;
    float segment_samples = float(chunks_per_segment * u_chunk_samples);
    float phase = two_pi * fract(cycles_per_sample * float(first_in_segment));
    float phase_step = two_pi * cycles_per_sample;
    vec2 turn = vec2(cos(phase), sin(phase));
    vec2 turn_per_sample = vec2(cos(phase_step), sin(phase_step));
    int age = (u_chunk_count - chunk) * u_chunk_samples - 1;
    vec2 signal_sum = vec2(0.0);
    vec2 window_sum = vec2(0.0);
    vec3 weights = vec3(0.0);
    for (int index = 0; index < u_chunk_samples; ++index) {
        float value = value_before_last(u_channel, age - index);
        if (is_sample(value)) {
            float share = (float(first_in_segment + index) + 0.5) / segment_samples;
            float window = 0.5 - 0.5 * cos(two_pi * share);
            signal_sum += window * value * turn;
            window_sum += window * turn;
            weights += vec3(window * value, window, window * window);
        }
        turn = vec2(turn.x * turn_per_sample.x - turn.y * turn_per_sample.y,
                    turn.x * turn_per_sample.y + turn.y * turn_per_sample.x);
    }
    int place = 2 * (frequency_index * u_chunk_count + chunk);
    chunks[place] = vec4(signal_sum, window_sum);
    chunks[place + 1] = vec4(weights, 0.0);
}
)glsl";

// The one-sided power density of each frequency in µV²/Hz, the mean of its segments without their
// means; -1 where most of every segment's samples are missing.
inline constexpr const char* SPECTRUM_POWER_SHADER = R"glsl(
layout(local_size_x = 64, local_size_y = 1) in;
layout(std430, binding = 0) readonly buffer Frequencies { vec2 frequencies[]; };
layout(std430, binding = 1) writeonly buffer Powers { float powers[]; };
layout(std430, binding = 2) readonly buffer Chunks { vec4 chunks[]; };
uniform int u_frequency_count;
uniform int u_chunk_count;
uniform int u_chunk_samples;
uniform float u_rate;
void main() {
    int frequency_index = int(gl_GlobalInvocationID.x);
    if (frequency_index >= u_frequency_count) return;
    int chunks_per_segment = int(frequencies[frequency_index].y);
    float power_sum = 0.0;
    int segment_count = 0;
    for (int first = 0; first < u_chunk_count; first += chunks_per_segment) {
        vec4 sums = vec4(0.0);
        vec3 weights = vec3(0.0);
        for (int chunk = first; chunk < first + chunks_per_segment; ++chunk) {
            int place = 2 * (frequency_index * u_chunk_count + chunk);
            sums += chunks[place];
            weights += chunks[place + 1].xyz;
        }
        float full_weight = 0.5 * float(chunks_per_segment * u_chunk_samples);
        if (weights.y < 0.5 * full_weight) continue;
        vec2 component = sums.xy - (weights.x / weights.y) * sums.zw;
        power_sum += 2.0 * dot(component, component) / (u_rate * weights.z);
        ++segment_count;
    }
    powers[frequency_index] = segment_count > 0 ? power_sum / float(segment_count) : -1.0;
}
)glsl";

// A signal's power at some frequencies.
struct Spectrum {
    std::vector<float> hertz;
    // µV²/Hz, negative where it isn't known.
    std::vector<float> power;
};

// The power spectrum of one channel over the last two seconds or so in view, measured a few times a
// second.
class ChannelSpectrum {
public:
    // Of a stream of this rate, whose history holds this many samples.
    struct Stream {
        double rate = 0.0;
        std::size_t history_samples = 0;
    };

    explicit ChannelSpectrum(const Stream& stream)
        : rate_(stream.rate),
          chunk_samples_(chunk_samples_for(stream)),
          chunks_program_({SHADER_VERSION, HISTORY_SHADER_PART, SPECTRUM_CHUNKS_SHADER}),
          power_program_({SHADER_VERSION, SPECTRUM_POWER_SHADER}),
          answer_(frequency_count) {
        // Half the rate, but for a stream so slow that it lies under every frequency measured.
        const double highest = std::max(0.5 * rate_, 2.0 * lowest_hertz);
        const double step =
            std::pow(highest / lowest_hertz, 1.0 / static_cast<double>(frequency_count));
        std::vector<float> frequencies;
        for (std::size_t index = 0; index < frequency_count; ++index) {
            const double hertz = lowest_hertz * std::pow(step, static_cast<double>(index) + 0.5);
            // Short enough that a pure tone between two of the frequencies still shows half its
            // power in both.
            const double wanted_samples = 0.75 * rate_ / (hertz * (step - 1.0));
            const double wanted_chunks = wanted_samples / static_cast<double>(chunk_samples_);
            const std::size_t segment_chunks = std::bit_ceil(static_cast<std::size_t>(
                std::clamp(wanted_chunks, 1.0, static_cast<double>(chunk_count))));
            spectrum_.hertz.push_back(static_cast<float>(hertz));
            frequencies.push_back(static_cast<float>(hertz / rate_));
            frequencies.push_back(static_cast<float>(segment_chunks));
        }
        static_cast<void>(frequencies_.allocate(std::span(frequencies).size_bytes()));
        frequencies_.write(0, std::as_bytes(std::span(frequencies)));
        constexpr std::size_t floats_per_chunk = 8;
        static_cast<void>(
            chunks_.allocate(frequency_count * chunk_count * floats_per_chunk * sizeof(float)));
    }

    struct View {
        int channel = 0;
        std::uint64_t samples_back = 0;
        double now = 0.0;  // seconds
    };

    void update(const HistoryToRead& history, const View& view) {
        if (std::optional<std::vector<float>> power = answer_.take()) {
            if (awaited_channel_ == view.channel) {
                spectrum_.power = std::move(*power);
            }
        }
        if (shown_channel_ != view.channel) {
            shown_channel_ = view.channel;
            spectrum_.power.clear();
            next_time_ = view.now;
        }
        constexpr double seconds_between_measurements = 0.2;
        const std::uint64_t measured_samples = chunk_samples_ * chunk_count;
        if (answer_.is_awaited() || view.now < next_time_ || chunk_samples_ == 0 || !is_usable()) {
            return;
        }
        next_time_ = view.now + seconds_between_measurements;
        awaited_channel_ = view.channel;
        // Near the history's oldest end, the samples end a little after the view.
        const std::uint64_t samples_back =
            std::min(view.samples_back, history.history_samples - measured_samples);
        history.bind_to(chunks_program_, samples_back);
        chunks_program_.set_int("u_channel", view.channel);
        chunks_program_.set_int("u_frequency_count", frequency_count);
        chunks_program_.set_int("u_chunk_count", chunk_count);
        chunks_program_.set_int("u_chunk_samples", chunk_samples_);
        chunks_program_.use();
        frequencies_.bind_to(0);
        chunks_.bind_to(2);
        glDispatchCompute(groups_of_64(frequency_count), static_cast<GLuint>(chunk_count), 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
        power_program_.set_int("u_frequency_count", frequency_count);
        power_program_.set_int("u_chunk_count", chunk_count);
        power_program_.set_int("u_chunk_samples", chunk_samples_);
        power_program_.set_float("u_rate", static_cast<float>(rate_));
        power_program_.use();
        answer_.buffer().bind_to(1);
        glDispatchCompute(groups_of_64(frequency_count), 1, 1);
        answer_.await();
    }

    // Whether every shader compiled, without which nothing is measured.
    [[nodiscard]] bool is_usable() const {
        return chunks_program_.is_usable() && power_program_.is_usable();
    }

    // Its power is empty until it was measured once.
    [[nodiscard]] const Spectrum& spectrum() const { return spectrum_; }

private:
    static constexpr std::size_t frequency_count = 256;
    static constexpr std::size_t chunk_count = 128;
    static constexpr double lowest_hertz = 1.0;

    double rate_;
    // 0 where the history is too short for any.
    std::size_t chunk_samples_;
    GpuProgram chunks_program_;
    GpuProgram power_program_;
    GpuBuffer frequencies_;
    GpuBuffer chunks_;
    GpuAnswer answer_;
    Spectrum spectrum_;
    int awaited_channel_ = -1;
    int shown_channel_ = -1;
    double next_time_ = 0.0;

    // A power of two, so that a segment is a whole number of chunks, and all of them two seconds or
    // a little more where the history is as long.
    [[nodiscard]] static std::size_t chunk_samples_for(const Stream& stream) {
        constexpr double wanted_seconds = 2.0;
        const std::size_t wanted_samples =
            std::bit_ceil(static_cast<std::size_t>(std::max(wanted_seconds * stream.rate, 1.0)));
        return std::min(wanted_samples, std::bit_floor(stream.history_samples)) / chunk_count;
    }
};
