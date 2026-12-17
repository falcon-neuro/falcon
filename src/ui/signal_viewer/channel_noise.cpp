#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>
#include "glad/gl.h"
#include "gpu_buffer.cpp"
#include "shader_programs.cpp"
#include "signal_history.cpp"

// The standard deviation of samples that lie evenly over a stretch, for each channel; -1 where too
// few came. Values are taken from the first one found, or the squares of a signal far from 0 would
// leave no digits for its noise.
inline constexpr const char* NOISE_SHADER = R"glsl(
layout(local_size_x = 64, local_size_y = 1) in;
layout(std430, binding = 0) writeonly buffer Noise { float noise[]; };
uniform int u_channels;
uniform int u_taken_samples;
uniform int u_samples_apart;
void main() {
    int channel = int(gl_GlobalInvocationID.x);
    if (channel >= u_channels) return;
    const int fewest_samples = 16;
    int value_count = 0;
    float first_value = 0.0;
    float sum = 0.0;
    float sum_of_squares = 0.0;
    for (int taken = 0; taken < u_taken_samples; ++taken) {
        float value = value_before_last(channel, taken * u_samples_apart);
        if (!is_sample(value)) continue;
        if (value_count == 0) first_value = value;
        ++value_count;
        value -= first_value;
        sum += value;
        sum_of_squares += value * value;
    }
    float mean = sum / float(max(value_count, 1));
    noise[channel] = value_count < fewest_samples
        ? -1.0
        : sqrt(max(sum_of_squares / float(value_count) - mean * mean, 0.0));
}
)glsl";

// How noisy each channel of a stream is in the last second in view: the RMS in µV of what its
// picture shows, around its mean. Measured a few times a second.
class ChannelNoise {
public:
    explicit ChannelNoise(std::size_t channels)
        : noise_program_({SHADER_VERSION, HISTORY_SHADER_PART, NOISE_SHADER}),
          answer_(channels),
          microvolts_(channels, -1.0f) {}

    struct View {
        std::uint64_t samples_back = 0;
        double rate = 0.0;
        double now = 0.0;  // seconds
    };

    void update(const HistoryToRead& history, const View& view) {
        if (std::optional<std::vector<float>> measured = answer_.take()) {
            microvolts_ = std::move(*measured);
        }
        constexpr double seconds_between_measurements = 0.25;
        if (answer_.is_awaited() || view.now < next_time_ || !noise_program_.is_usable()) {
            return;
        }
        next_time_ = view.now + seconds_between_measurements;
        constexpr std::size_t most_samples = 4096;
        const auto second_samples = static_cast<std::size_t>(
            std::clamp(view.rate, 1.0, static_cast<double>(history.history_samples)));
        const std::size_t reached_samples = std::min<std::size_t>(
            second_samples, history.history_samples - static_cast<std::size_t>(view.samples_back));
        const std::size_t samples_apart = (reached_samples + most_samples - 1) / most_samples;
        history.bind_to(noise_program_, view.samples_back);
        noise_program_.set_int("u_channels", history.channels);
        noise_program_.set_int("u_samples_apart", samples_apart);
        noise_program_.set_int("u_taken_samples", reached_samples / samples_apart);
        noise_program_.use();
        answer_.buffer().bind_to(0);
        glDispatchCompute(groups_of_64(history.channels), 1, 1);
        answer_.await();
    }

    // None where it isn't known yet.
    [[nodiscard]] std::optional<float> microvolts_of(int channel) const {
        const float microvolts = microvolts_[static_cast<std::size_t>(channel)];
        return microvolts < 0.0f ? std::nullopt : std::optional(microvolts);
    }

    // The median of these channels; none where none of them is known.
    [[nodiscard]] std::optional<float> median_of(const std::vector<int>& channels) const {
        std::vector<float> known;
        for (const int channel : channels) {
            if (const std::optional<float> microvolts = microvolts_of(channel)) {
                known.push_back(*microvolts);
            }
        }
        if (known.empty()) {
            return std::nullopt;
        }
        const auto middle = known.begin() + static_cast<std::ptrdiff_t>(known.size() / 2);
        std::ranges::nth_element(known, middle);
        return *middle;
    }

private:
    GpuProgram noise_program_;
    GpuAnswer answer_;
    std::vector<float> microvolts_;
    double next_time_ = 0.0;
};
