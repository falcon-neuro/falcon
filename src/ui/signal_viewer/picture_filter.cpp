#pragma once
#include <imgui.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <numbers>
#include <span>
#include <string>
#include <utility>
#include <vector>
#include "glad/gl.h"
#include "gpu_buffer.cpp"
#include "shader_programs.cpp"
#include "signal_history.cpp"

// The part of a signal's frequencies that its picture shows.
enum class PictureBand : std::uint8_t { Everything, Spikes, Ripples, LocalFieldPotential };

inline constexpr std::array PICTURE_BANDS{
    PictureBand::Everything,
    PictureBand::Spikes,
    PictureBand::Ripples,
    PictureBand::LocalFieldPotential,
};

// What is done to a signal before it is drawn. What the pipeline records and detects on stays as
// it is.
struct PictureFilterChoice {
    PictureBand band = PictureBand::Everything;
    // The mean of the channels shown, at each sample.
    bool is_common_average_taken_off = false;

    [[nodiscard]] bool is_any() const {
        return band != PictureBand::Everything || is_common_average_taken_off;
    }
    bool operator==(const PictureFilterChoice&) const = default;
};

// A band's edges in Hz, 0 where it has none.
struct BandEdges {
    double lowest = 0.0;
    double highest = 0.0;
};

// Without an edge that lies so high that a stream of this rate holds nothing above it.
[[nodiscard]] inline BandEdges edges_of(PictureBand band, double rate) {
    constexpr double highest_share_of_rate = 0.45;
    BandEdges edges;
    switch (band) {
        case PictureBand::Everything:
            break;
        case PictureBand::Spikes:
            edges = {.lowest = 300.0, .highest = 6000.0};
            break;
        case PictureBand::Ripples:
            edges = {.lowest = 100.0, .highest = 250.0};
            break;
        case PictureBand::LocalFieldPotential:
            edges = {.lowest = 0.0, .highest = 300.0};
            break;
    }
    if (edges.highest >= highest_share_of_rate * rate) {
        edges.highest = 0.0;
    }
    return edges;
}

// Whether a stream of this rate holds frequencies of the band, and others outside it.
[[nodiscard]] inline bool is_band_in(PictureBand band, double rate) {
    if (band == PictureBand::Everything) {
        return true;
    }
    const BandEdges edges = edges_of(band, rate);
    constexpr double highest_lower_edge_share_of_rate = 0.25;
    return (edges.lowest > 0.0 || edges.highest > 0.0) &&
           edges.lowest < highest_lower_edge_share_of_rate * rate;
}

// E.g. "300 to 6000 Hz".
[[nodiscard]] inline std::string text_of_band(PictureBand band, double rate) {
    const BandEdges edges = edges_of(band, rate);
    if (edges.lowest > 0.0 && edges.highest > 0.0) {
        return std::format("{:.0f} to {:.0f} Hz", edges.lowest, edges.highest);
    }
    if (edges.lowest > 0.0) {
        return std::format("above {:.0f} Hz", edges.lowest);
    }
    if (edges.highest > 0.0) {
        return std::format("below {:.0f} Hz", edges.highest);
    }
    return "every frequency";
}

// The mean of some channels at each sample that came.
inline constexpr const char* COMMON_AVERAGE_SHADER = R"glsl(
layout(local_size_x = 64, local_size_y = 1) in;
layout(std430, binding = 0) readonly buffer Recorded { float recorded[]; };
layout(std430, binding = 2) writeonly buffer Averages { float averages[]; };
layout(std430, binding = 3) readonly buffer AveragedChannels { int averaged_channels[]; };
uniform int u_history_samples;
uniform int u_first_place;
uniform int u_sample_count;
uniform int u_averaged_channel_count;
void main() {
    int sample_index = int(gl_GlobalInvocationID.x);
    if (sample_index >= u_sample_count) return;
    int place = (u_first_place + sample_index) % u_history_samples;
    float sum = 0.0;
    int value_count = 0;
    for (int channel_index = 0; channel_index < u_averaged_channel_count; ++channel_index) {
        float value = recorded[averaged_channels[channel_index] * u_history_samples + place];
        if (value < 3.0e38) {
            sum += value;
            ++value_count;
        }
    }
    averages[place] = value_count > 0 ? sum / float(value_count) : 0.0;
}
)glsl";

// Filters a channel from sample to sample, each shader run a channel of its own. The sections are
// state variable filters, which keep their precision in floats however far their edge lies below
// the stream's rate. Where a signal begins, and after lost samples, every section starts at the
// state that a signal of this value for ever would have left, as Falcon's own filter does.
inline constexpr const char* FILTER_SHADER = R"glsl(
layout(local_size_x = 64, local_size_y = 1) in;
layout(std430, binding = 0) readonly buffer Recorded { float recorded[]; };
layout(std430, binding = 1) writeonly buffer Filtered { float filtered[]; };
layout(std430, binding = 2) readonly buffer Averages { float averages[]; };
layout(std430, binding = 4) buffer States { vec4 states[]; };
const int most_sections = 4;
uniform int u_channels;
uniform int u_history_samples;
uniform int u_first_place;
uniform int u_sample_count;
uniform int u_is_average_taken_off;
uniform int u_high_pass_count;
uniform int u_section_count;
uniform vec4 u_sections[most_sections];
void main() {
    int channel = int(gl_GlobalInvocationID.x);
    if (channel >= u_channels) return;
    int channel_start = channel * u_history_samples;
    vec2 section_states[most_sections];
    bool has_started = false;
    for (int section = 0; section < u_section_count; ++section) {
        vec4 state = states[channel * most_sections + section];
        section_states[section] = state.xy;
        has_started = state.z > 0.0;
    }
    int place = u_first_place;
    for (int sample_index = 0; sample_index < u_sample_count; ++sample_index) {
        float value = recorded[channel_start + place];
        if (value < 3.0e38) {
            if (u_is_average_taken_off != 0) value -= averages[place];
            for (int section = 0; section < u_section_count; ++section) {
                vec4 factors = u_sections[section];
                vec2 state = has_started ? section_states[section] : vec2(0.0, value);
                float difference = value - state.y;
                float band = factors.x * state.x + factors.y * difference;
                float low = state.y + factors.y * state.x + factors.z * difference;
                section_states[section] = 2.0 * vec2(band, low) - state;
                value = section < u_high_pass_count ? value - factors.w * band - low : low;
            }
            has_started = true;
            filtered[channel_start + place] = value;
        } else {
            has_started = false;
            filtered[channel_start + place] = 3.4e38;
        }
        ++place;
        if (place == u_history_samples) place = 0;
    }
    for (int section = 0; section < u_section_count; ++section) {
        states[channel * most_sections + section] =
            vec4(section_states[section], has_started ? 1.0 : 0.0, 0.0);
    }
}
)glsl";

// A copy of a stream's history that is filtered for the picture. A long history is filtered over a
// few frames, the oldest samples first, so that no frame takes long.
class PictureFilter {
public:
    struct Settings {
        PictureFilterChoice choice;
        double rate = 0.0;
        std::vector<int> averaged_channels;
    };

    PictureFilter(const SignalHistory& recorded, Settings settings)
        : settings_(std::move(settings)),
          channels_(recorded.channels()),
          history_samples_(recorded.history_samples()),
          average_program_({SHADER_VERSION, COMMON_AVERAGE_SHADER}),
          filter_program_({SHADER_VERSION, FILTER_SHADER}) {
        const std::size_t state_floats = channels_ * most_sections * 4;
        has_memory_ =
            filtered_.allocate(recorded.byte_count()) &&
            averages_.allocate(history_samples_ * sizeof(float)) &&
            states_.allocate(state_floats * sizeof(float)) &&
            averaged_channels_.allocate(
                std::max<std::size_t>(settings_.averaged_channels.size(), 1) * sizeof(int));
        if (!has_memory_) {
            return;
        }
        filtered_.fill_with(NO_SAMPLE);
        states_.fill_with(0.0f);
        averaged_channels_.write(0, std::as_bytes(std::span(settings_.averaged_channels)));
        add_sections();
    }

    [[nodiscard]] bool is_usable() const {
        return has_memory_ && average_program_.is_usable() && filter_program_.is_usable();
    }

    [[nodiscard]] const PictureFilterChoice& choice() const { return settings_.choice; }
    [[nodiscard]] const std::vector<int>& averaged_channels() const {
        return settings_.averaged_channels;
    }

    // Of the GPU's memory.
    [[nodiscard]] std::size_t byte_count() const { return filtered_.byte_count(); }

    // Filters what the recorded history has got since the last call, as much of it as one frame has
    // the time for.
    void catch_up_with(const HistoryToRead& recorded) {
        if (!is_usable()) {
            return;
        }
        const std::uint64_t oldest_number = recorded.last_number - (recorded.held_samples - 1);
        if (!has_begun_ || next_number_ < oldest_number) {
            // Before its first sample, or too far behind.
            next_number_ = oldest_number;
            has_begun_ = true;
        }
        const std::uint64_t waiting_count = recorded.last_number + 1 - next_number_;
        if (waiting_count == 0) {
            return;
        }
        const std::uint64_t sample_count =
            std::min<std::uint64_t>(waiting_count, most_samples_in_a_frame());
        // The samples of the last frames alone change nothing that is drawn already. A long
        // history's do: its places were empty.
        if (is_catching_up_ || sample_count < waiting_count) {
            version_ = ++last_version;
        }
        is_catching_up_ = sample_count < waiting_count;
        filter(recorded, static_cast<std::size_t>(sample_count));
        next_number_ += sample_count;
    }

    // Whether a part of the history isn't filtered yet, and shows as empty.
    [[nodiscard]] bool is_catching_up() const { return is_catching_up_; }

    // The filtered copy, once it was brought up with the recorded history.
    [[nodiscard]] HistoryToRead to_read(const HistoryToRead& recorded) const {
        HistoryToRead filtered = recorded;
        filtered.buffer = filtered_.name();
        filtered.version = version_;
        return filtered;
    }

private:
    static constexpr std::size_t most_sections = 4;

    Settings settings_;
    std::size_t channels_;
    std::size_t history_samples_;
    GpuProgram average_program_;
    GpuProgram filter_program_;
    GpuBuffer filtered_;
    GpuBuffer averages_;
    GpuBuffer states_;
    GpuBuffer averaged_channels_;
    bool has_memory_ = false;
    // Of each section the factors of its state variable filter, the high-passes first.
    std::vector<ImVec4> sections_;
    std::size_t high_pass_count_ = 0;
    bool has_begun_ = false;
    std::uint64_t next_number_ = 0;
    // Of every copy there ever was: the GPU gives a new buffer the name of a deleted one.
    static inline std::uint64_t last_version = 0;
    std::uint64_t version_ = ++last_version;
    bool is_catching_up_ = false;

    // A Butterworth filter of fourth order at each edge of the band.
    void add_sections() {
        const BandEdges edges = edges_of(settings_.choice.band, settings_.rate);
        if (edges.lowest > 0.0) {
            add_sections_at(edges.lowest);
            high_pass_count_ = sections_.size();
        }
        if (edges.highest > 0.0) {
            add_sections_at(edges.highest);
        }
        if (sections_.empty()) {
            return;
        }
        filter_program_.set_fours("u_sections", sections_);
    }

    void add_sections_at(double edge) {
        constexpr std::array dampings_of_fourth_order{1.847759065, 0.7653668647};
        const double slope = std::tan(std::numbers::pi * edge / settings_.rate);
        for (const double damping : dampings_of_fourth_order) {
            const double first_factor = 1.0 / (1.0 + (slope * (slope + damping)));
            sections_.emplace_back(
                static_cast<float>(first_factor), static_cast<float>(slope * first_factor),
                static_cast<float>(slope * slope * first_factor), static_cast<float>(damping));
        }
    }

    [[nodiscard]] std::uint64_t most_samples_in_a_frame() const {
        constexpr std::size_t most_values = std::size_t{16} * 1024 * 1024;
        // More than arrive during a frame at any rate there is.
        constexpr std::size_t fewest_samples = 8192;
        return std::max(most_values / channels_, fewest_samples);
    }

    void filter(const HistoryToRead& recorded, std::size_t sample_count) {
        const std::size_t first_place = next_number_ % history_samples_;
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, recorded.buffer);
        averages_.bind_to(2);
        if (settings_.choice.is_common_average_taken_off) {
            average_program_.set_int("u_history_samples", history_samples_);
            average_program_.set_int("u_first_place", first_place);
            average_program_.set_int("u_sample_count", sample_count);
            average_program_.set_int("u_averaged_channel_count",
                                     settings_.averaged_channels.size());
            average_program_.use();
            averaged_channels_.bind_to(3);
            glDispatchCompute(groups_of_64(sample_count), 1, 1);
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
        }
        filter_program_.set_int("u_channels", channels_);
        filter_program_.set_int("u_history_samples", history_samples_);
        filter_program_.set_int("u_first_place", first_place);
        filter_program_.set_int("u_sample_count", sample_count);
        filter_program_.set_int("u_is_average_taken_off",
                                settings_.choice.is_common_average_taken_off ? 1 : 0);
        filter_program_.set_int("u_high_pass_count", high_pass_count_);
        filter_program_.set_int("u_section_count", sections_.size());
        filter_program_.use();
        filtered_.bind_to(1);
        states_.bind_to(4);
        glDispatchCompute(groups_of_64(channels_), 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    }
};
