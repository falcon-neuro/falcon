#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include "glad/gl.h"
#include "gpu_buffer.cpp"
#include "shader_programs.cpp"

// What a history holds where no sample came. The shaders take any value from 3.0e38 on as this
// one.
inline constexpr float NO_SAMPLE = 3.4e38f;

// How a shader reads a history: the value that a channel had so many samples before the latest one
// in view, fewer than the history holds.
inline constexpr const char* HISTORY_SHADER_PART = R"glsl(
layout(std430, binding = 1) readonly buffer History { float history[]; };
uniform int u_history_samples;
uniform int u_last_history_place;
const float no_sample = 3.4e38;
bool is_sample(float value) { return value < 3.0e38; }
float value_before_last(int channel, int age) {
    int place = u_last_history_place - age;
    if (place < 0) place += u_history_samples;
    return history[channel * u_history_samples + place];
}
)glsl";

// The samples of a stream on the GPU, as the shaders that draw and measure them read them.
struct HistoryToRead {
    GLuint buffer = 0;
    std::size_t channels = 0;
    // How many samples of each channel it has the room for. Sample n is at place n modulo these.
    std::size_t history_samples = 0;
    std::uint64_t last_number = 0;  // of the latest sample it holds
    // From the first sample that was ever added to the latest, as far as it reaches.
    std::uint64_t held_samples = 0;
    // Another one once samples that it held already have other values.
    std::uint64_t version = 0;

    // So that value_before_last() of `program` counts from the sample this many before the latest.
    void bind_to(const GpuProgram& program, std::uint64_t samples_back) const {
        program.set_int("u_history_samples", history_samples);
        program.set_int(
            "u_last_history_place",
            ((last_number % history_samples) + history_samples - samples_back) % history_samples);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, buffer);
    }
};

// A record is its sample number, two words, the lower first, then one float per channel. Numbers
// are told apart by their lower word alone, whose differences are right across its overflow. The
// places of samples that were lost before a record are emptied, or they would keep showing what
// the sweep before left there.
inline constexpr const char* SCATTER_RECORDS_SHADER = R"glsl(
layout(local_size_x = 64, local_size_y = 1) in;
layout(std430, binding = 0) readonly buffer Records { uint record_words[]; };
layout(std430, binding = 1) writeonly buffer History { float history[]; };
uniform int u_record_count;
uniform int u_channels;
uniform int u_history_samples;
uniform uint u_number_before;
uniform uint u_last_number;
uniform int u_last_place;
bool is_in_history(uint number) {
    return u_last_number - number < uint(u_history_samples);
}
int place_of(uint number) {
    int place = u_last_place - int(u_last_number - number);
    return place < 0 ? place + u_history_samples : place;
}
void main() {
    int record_index = int(gl_GlobalInvocationID.x);
    int channel = int(gl_GlobalInvocationID.y);
    if (record_index >= u_record_count || channel >= u_channels) return;
    int words_per_record = 2 + u_channels;
    int record_start = record_index * words_per_record;
    uint number = record_words[record_start];
    if (!is_in_history(number)) return;
    int channel_start = channel * u_history_samples;
    history[channel_start + place_of(number)] = uintBitsToFloat(record_words[record_start + 2 + channel]);
    uint number_before = record_index == 0 ? u_number_before : record_words[record_start - words_per_record];
    for (uint lost = number - 1u; lost != number_before && is_in_history(lost); --lost) {
        history[channel_start + place_of(lost)] = 3.4e38;
    }
}
)glsl";

// The latest samples of every channel of a stream, kept on the GPU as they were recorded.
class SignalHistory {
public:
    // Named, so that a caller can't swap the two.
    struct Stream {
        std::size_t channels = 0;
        std::size_t history_samples = 0;
    };

    // Asks has_memory() afterwards: the GPU may lack it.
    explicit SignalHistory(Stream stream)
        : channels_(stream.channels),
          history_samples_(std::max<std::size_t>(stream.history_samples, 1)),
          upload_records_(std::max<std::size_t>(largest_upload_bytes / record_bytes(), 1)),
          scatter_program_({SHADER_VERSION, SCATTER_RECORDS_SHADER}) {
        has_memory_ =
            records_.allocate(upload_records_ * record_bytes()) && history_.allocate(byte_count());
        if (has_memory_) {
            history_.fill_with(NO_SAMPLE);
        }
    }

    [[nodiscard]] bool has_memory() const { return has_memory_; }

    // Whether the shader compiled and the GPU had the memory, without which nothing is kept.
    [[nodiscard]] bool is_usable() const { return has_memory_ && scatter_program_.is_usable(); }

    [[nodiscard]] std::size_t channels() const { return channels_; }
    [[nodiscard]] std::size_t history_samples() const { return history_samples_; }

    // Of the GPU's memory.
    [[nodiscard]] std::size_t byte_count() const {
        return channels_ * history_samples_ * sizeof(float);
    }

    // The number of the latest sample; none before the first.
    [[nodiscard]] std::optional<std::uint64_t> last_sample_number() const {
        return last_sample_number_;
    }

    // From the first sample that was ever added to the latest, as far as the history reaches.
    [[nodiscard]] std::uint64_t held_samples() const {
        return last_sample_number_.has_value()
                   ? std::min<std::uint64_t>(*last_sample_number_ - number_before_first_,
                                             history_samples_)
                   : 0;
    }

    // None before the first sample.
    [[nodiscard]] std::optional<HistoryToRead> to_read() const {
        if (!is_usable() || !last_sample_number_.has_value()) {
            return std::nullopt;
        }
        return HistoryToRead{
            .buffer = history_.name(),
            .channels = channels_,
            .history_samples = history_samples_,
            .last_number = *last_sample_number_,
            .held_samples = held_samples(),
            .version = 0,
        };
    }

    // Records laid out as Capture shares them, one after the other.
    void add_records(std::span<const std::byte> records, std::size_t record_count) {
        if (!is_usable() || record_count == 0) {
            return;
        }
        // Only the latest that the history has room for would remain.
        std::size_t next_record = record_count - std::min(record_count, history_samples_);
        empty_places_before(sample_number_of(records, next_record));
        while (next_record < record_count) {
            const std::size_t upload_count = std::min(record_count - next_record, upload_records_);
            upload(records.subspan(next_record * record_bytes(), upload_count * record_bytes()),
                   upload_count);
            next_record += upload_count;
        }
    }

private:
    // A second of a probe's samples is handed over in a few uploads, not in one of its size.
    static constexpr std::size_t largest_upload_bytes = std::size_t{16} * 1024 * 1024;
    // Longer stretches of lost samples are emptied by the GPU's own clearing: the shader that
    // scatters the records empties a stretch one place after the other.
    static constexpr std::uint64_t longest_gap_for_the_shader = 4096;

    std::size_t channels_;
    std::size_t history_samples_;
    std::size_t upload_records_;
    GpuProgram scatter_program_;
    GpuBuffer records_;
    GpuBuffer history_;
    bool has_memory_ = false;
    std::optional<std::uint64_t> last_sample_number_;
    std::uint64_t number_before_first_ = 0;

    [[nodiscard]] std::size_t record_bytes() const {
        return sizeof(std::uint64_t) + (channels_ * sizeof(float));
    }

    [[nodiscard]] std::uint64_t sample_number_of(std::span<const std::byte> records,
                                                 std::size_t record_index) const {
        std::uint64_t sample_number = 0;
        std::memcpy(&sample_number,
                    records.subspan(record_index * record_bytes(), sizeof(sample_number)).data(),
                    sizeof(sample_number));
        return sample_number;
    }

    // Empties the places between the latest sample and the one that comes next, where those are
    // many, e.g. after the viewer wasn't shown for a while.
    void empty_places_before(std::uint64_t next_number) {
        if (!last_sample_number_.has_value()) {
            number_before_first_ = next_number - 1;
            last_sample_number_ = number_before_first_;
            return;
        }
        const std::uint64_t lost_count = next_number - *last_sample_number_ - 1;
        if (lost_count <= longest_gap_for_the_shader) {
            return;
        }
        if (lost_count >= history_samples_) {
            history_.fill_with(NO_SAMPLE);
        } else {
            const std::size_t first_place = (*last_sample_number_ + 1) % history_samples_;
            const std::size_t count_to_end =
                std::min<std::size_t>(lost_count, history_samples_ - first_place);
            for (std::size_t channel = 0; channel < channels_; ++channel) {
                const std::size_t channel_start = channel * history_samples_;
                history_.fill_with(NO_SAMPLE,
                                   {.first = channel_start + first_place, .count = count_to_end});
                history_.fill_with(NO_SAMPLE,
                                   {.first = channel_start, .count = lost_count - count_to_end});
            }
        }
        last_sample_number_ = next_number - 1;
    }

    // At most upload_records_ records, the first of them after the latest sample.
    void upload(std::span<const std::byte> records, std::size_t record_count) {
        const std::uint64_t number_before =
            last_sample_number_.value_or(sample_number_of(records, 0) - 1);
        const std::uint64_t last_number = sample_number_of(records, record_count - 1);
        records_.write(0, records);
        scatter_program_.set_int("u_record_count", record_count);
        scatter_program_.set_int("u_channels", channels_);
        scatter_program_.set_int("u_history_samples", history_samples_);
        scatter_program_.set_word("u_number_before", number_before);
        scatter_program_.set_word("u_last_number", last_number);
        scatter_program_.set_int("u_last_place", last_number % history_samples_);
        scatter_program_.use();
        records_.bind_to(0);
        history_.bind_to(1);
        glDispatchCompute(groups_of_64(record_count), static_cast<GLuint>(channels_), 1);
        // Read by the next step, and written by the GPU's clearing.
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        last_sample_number_ = last_number;
    }
};
