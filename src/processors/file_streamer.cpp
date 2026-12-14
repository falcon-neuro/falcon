#pragma once
#include <x86intrin.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>
#include "../core/engine.cpp"
#include "../core/misc.cpp"
#include "../core/sample_pacer.cpp"

// FileStreamer: plays a recording from a file as a stream at the stream's rate, so that a pipeline
// can be tried on real data without the hardware. It reads the whole file into memory when it is
// built, so no pass waits on the disk. Each format is a recording class of its own, which the
// file's extension picks when the pipeline is compiled.

enum class AtFileEnd : std::uint8_t { StopPipeline, Loop, KeepRunningWithoutSamples };

struct FileStreamerOptions {
    // What the UI works the stream's channels out from: a .ncs file holds one.
    static constexpr int first_channel = 0;
    static constexpr int last_channel = 0;

    /// The file to play, e.g. /data/session1/CSC1.ncs: a Neuralynx .ncs file, which holds one
    /// channel. A path that doesn't start with / starts from the pipeline's folder.
    FilePath file_path = "";
    /// The recording's sampling rate, in Hz, as the file's header gives it. It must equal the rate
    /// of the stream.
    double sampling_rate = 32768;
    /// For a .ncs file: Neuralynx's ADBitVolts, what one step of a stored value is worth, in volts,
    /// as the file's header gives it. A negative value turns the signal upside down; it can't be 0.
    double ad_bit_volts = 0.000000097656250000000005;
    /// What happens once the whole file has played: the pipeline stops, the file plays again from
    /// its start, or no more samples come while the pipeline keeps running.
    AtFileEnd at_file_end = AtFileEnd::StopPipeline;
};

// Whether a path ends in this extension, in any case: a file copied from Windows may say .NCS.
[[nodiscard]] constexpr bool has_file_extension(const Str& path, std::string_view extension) {
    const std::string_view text = path.c_str();
    if (text.size() < extension.size()) {
        return false;
    }
    const std::string_view ending = text.substr(text.size() - extension.size());
    for (std::size_t index = 0; index < extension.size(); ++index) {
        const char character = ending[index];
        const char lower_character = character >= 'A' && character <= 'Z'
                                         ? static_cast<char>(character - 'A' + 'a')
                                         : character;
        if (lower_character != extension[index]) {
            return false;
        }
    }
    return true;
}

// A Neuralynx .ncs file as "Neuralynx Data File Formats" describes it (section Continuously
// Sampled Record): a text header of 16 KiB, then packed little-endian records of a u64 timestamp in
// µs of the record's first sample, a u32 channel number, a u32 sampling rate, a u32 count of valid
// samples and 512 i16 samples, of which only the valid ones count.
template <FileStreamerOptions options>
class NcsRecording {
public:
    struct PlayedSample {
        float microvolts = 0;
        u64 device_timestamp = 0;  // µs
    };

    explicit NcsRecording(ProcessorName processor_name) {
        const OpenFile file(std::fopen(options.file_path.c_str(), "rb"));
        if (file == nullptr) {
            fail(processor_name, "can't open {}: {}", options.file_path.c_str(),
                 std::generic_category().message(errno).c_str());
        }
        std::string header(header_bytes, '\0');
        if (std::fread(header.data(), 1, header_bytes, file.get()) != header_bytes) {
            fail(processor_name, "{} is shorter than a .ncs file's header of {} bytes",
                 options.file_path.c_str(), header_bytes);
        }
        header.resize(std::min(header.find('\0'), header.size()));
        check_header(processor_name, header);
        read_records(processor_name, file.get());
    }

    [[nodiscard]] u64 sample_count() const { return samples_.size(); }

    // Counted at the stream's rate from the file's clock, so it is the number a live acquisition
    // would have given the first sample.
    [[nodiscard]] u64 first_sample_number() const {
        if (records_.empty()) {
            return 0;
        }
        constexpr long double microseconds_per_second = 1'000'000.0L;
        const long double sample_number =
            std::round(static_cast<long double>(records_.front().timestamp) *
                       static_cast<long double>(options.sampling_rate) / microseconds_per_second);
        constexpr auto largest = static_cast<long double>(std::numeric_limits<u64>::max());
        return sample_number >= largest ? std::numeric_limits<u64>::max()
                                        : static_cast<u64>(sample_number);
    }

    [[nodiscard]] bool has_ended() const { return record_index_ >= records_.size(); }

    void rewind() {
        record_index_ = 0;
        place_in_record_ = 0;
    }

    // Only while the recording hasn't ended.
    [[nodiscard]] PlayedSample next() {
        const Record& record = records_[record_index_];
        const std::int16_t raw_value = samples_[record.first_sample_index + place_in_record_];
        constexpr double microseconds_per_second = 1'000'000.0;
        // Multiplied before it is divided, so a whole number of µs, e.g. 3 samples at 30 kHz,
        // isn't cut to the one below.
        const auto microseconds_into_record =
            static_cast<u64>(static_cast<double>(place_in_record_) * microseconds_per_second /
                             options.sampling_rate);
        const PlayedSample played{
            .microvolts = static_cast<float>(static_cast<double>(raw_value) * microvolts_per_step),
            .device_timestamp = record.timestamp + microseconds_into_record,
        };
        ++place_in_record_;
        if (place_in_record_ == record.valid_sample_count) {
            ++record_index_;
            place_in_record_ = 0;
        }
        return played;
    }

private:
    static constexpr std::size_t header_bytes = 16384;
    static constexpr std::size_t timestamp_offset = 0;
    static constexpr std::size_t sampling_rate_offset = 12;
    static constexpr std::size_t valid_sample_count_offset = 16;
    static constexpr std::size_t samples_offset = 20;
    static constexpr std::size_t samples_per_record = 512;
    static constexpr std::size_t record_bytes =
        samples_offset + (samples_per_record * sizeof(std::int16_t));
    // About 1 MB, so a stop is seen within a few milliseconds of reading.
    static constexpr std::size_t records_per_chunk = 1024;

    static constexpr double microvolts_per_step = options.ad_bit_volts * 1'000'000.0;

    struct Record {
        u64 timestamp = 0;  // µs, of the record's first sample
        std::size_t first_sample_index = 0;
        std::size_t valid_sample_count = 0;
    };

    // Only the records that hold valid samples, and only their valid samples.
    std::vector<Record> records_;
    std::vector<std::int16_t> samples_;
    std::size_t record_index_ = 0;
    std::size_t place_in_record_ = 0;
    double header_sampling_rate_ = std::numeric_limits<double>::quiet_NaN();
    bool has_warned_about_record_rate_ = false;

    // The value of a header line "-Key value", or an empty view for a key the header doesn't give.
    [[nodiscard]] static std::string_view header_value(std::string_view header,
                                                       std::string_view key) {
        std::size_t line_start = 0;
        while (line_start < header.size()) {
            std::size_t line_end = header.find('\n', line_start);
            if (line_end == std::string_view::npos) {
                line_end = header.size();
            }
            std::string_view line = header.substr(line_start, line_end - line_start);
            line_start = line_end + 1;
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
                line.remove_suffix(1);
            }
            if (!line.starts_with(key) || line.size() == key.size() ||
                (line[key.size()] != ' ' && line[key.size()] != '\t')) {
                continue;
            }
            std::string_view value = line.substr(key.size());
            while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
                value.remove_prefix(1);
            }
            return value;
        }
        return {};
    }

    // A header's number, or NaN for one it doesn't give or that isn't a number.
    [[nodiscard]] static double header_number(std::string_view header, std::string_view key) {
        const std::string_view text = header_value(header, key);
        double value = std::numeric_limits<double>::quiet_NaN();
        const std::from_chars_result result =
            std::from_chars(text.data(), text.data() + text.size(), value);
        if (text.empty() || result.ec != std::errc{} || result.ptr != text.data() + text.size()) {
            return std::numeric_limits<double>::quiet_NaN();
        }
        return value;
    }

    // Whether a header's number and a compiled option are the same value. Relative, so that one
    // written out to fewer digits still matches.
    [[nodiscard]] static bool is_same_value(double file_value, double option_value) {
        constexpr double relative_tolerance = 1e-9;
        return std::abs(file_value - option_value) <=
               relative_tolerance * std::max(std::abs(file_value), std::abs(option_value));
    }

    void check_header(ProcessorName processor_name, std::string_view header) {
        if (!header.starts_with("######## Neuralynx Data File Header")) {
            fail(processor_name, "{} doesn't start with a Neuralynx file's header",
                 options.file_path.c_str());
        }
        header_sampling_rate_ = header_number(header, "-SamplingFrequency");
        if (std::isnan(header_sampling_rate_)) {
            warn(processor_name,
                 "the file's header gives no -SamplingFrequency to compare with the sampling rate "
                 "set, {} Hz",
                 options.sampling_rate);
        } else if (!is_same_value(header_sampling_rate_, options.sampling_rate)) {
            warn(processor_name,
                 "the file's header gives a sampling rate of {} Hz, but {} Hz is set, which the "
                 "file plays at",
                 header_sampling_rate_, options.sampling_rate);
        }
        const double header_ad_bit_volts = header_number(header, "-ADBitVolts");
        if (std::isnan(header_ad_bit_volts)) {
            warn(processor_name,
                 "the file's header gives no -ADBitVolts to compare with the ad_bit_volts set, {}",
                 options.ad_bit_volts);
        } else if (!is_same_value(header_ad_bit_volts, options.ad_bit_volts)) {
            warn(processor_name,
                 "the file's header gives an ADBitVolts of {}, but {} is set, which the file's "
                 "values are scaled by",
                 header_ad_bit_volts, options.ad_bit_volts);
        }
        if (header_value(header, "-InputInverted") == "True") {
            log(processor_name,
                "the file's header says -InputInverted True; its values are played as the file "
                "holds them");
        }
    }

    void read_records(ProcessorName processor_name, std::FILE* file) {
        std::error_code error;
        const std::uintmax_t file_bytes =
            std::filesystem::file_size(options.file_path.c_str(), error);
        if (error) {
            fail(processor_name, "can't find the size of {}: {}", options.file_path.c_str(),
                 error.message().c_str());
        }
        const std::uintmax_t data_bytes = file_bytes - header_bytes;
        const std::size_t record_count = data_bytes / record_bytes;
        if (data_bytes % record_bytes != 0) {
            warn(processor_name, "{} ends in {} bytes that make no whole record, left out",
                 options.file_path.c_str(), data_bytes % record_bytes);
        }
        if (record_count == 0) {
            fail(processor_name, "{} holds no records", options.file_path.c_str());
        }
        records_.reserve(record_count);
        samples_.reserve(record_count * samples_per_record);

        std::vector<std::byte> chunk(records_per_chunk * record_bytes);
        std::size_t read_record_count = 0;
        while (read_record_count < record_count) {
            // A stop while the file is read ends the run before it starts, so what is read so far
            // is never played.
            if (!falcon::is_pipeline_running.load()) {
                return;
            }
            const std::size_t chunk_record_count =
                std::min(records_per_chunk, record_count - read_record_count);
            const std::size_t chunk_read_count =
                std::fread(chunk.data(), record_bytes, chunk_record_count, file);
            if (chunk_read_count != chunk_record_count) {
                fail(processor_name, "can't read record {} of {}",
                     read_record_count + chunk_read_count, options.file_path.c_str());
            }
            for (std::size_t chunk_index = 0; chunk_index < chunk_record_count; ++chunk_index) {
                add_record(processor_name, &chunk[chunk_index * record_bytes],
                           read_record_count + chunk_index);
            }
            read_record_count += chunk_record_count;
        }
        if (samples_.empty()) {
            fail(processor_name, "{} holds no valid samples", options.file_path.c_str());
        }
    }

    void add_record(ProcessorName processor_name, const std::byte* record,
                    std::size_t record_number) {
        u64 timestamp = 0;
        u32 record_sampling_rate = 0;
        u32 valid_sample_count = 0;
        std::memcpy(&timestamp, record + timestamp_offset, sizeof(timestamp));
        std::memcpy(&record_sampling_rate, record + sampling_rate_offset,
                    sizeof(record_sampling_rate));
        std::memcpy(&valid_sample_count, record + valid_sample_count_offset,
                    sizeof(valid_sample_count));
        if (valid_sample_count > samples_per_record) {
            fail(processor_name,
                 "record {} of {} says it holds {} valid samples, more than a record's {}",
                 record_number, options.file_path.c_str(), valid_sample_count, samples_per_record);
        }
        if (!has_warned_about_record_rate_ && !std::isnan(header_sampling_rate_) &&
            static_cast<double>(record_sampling_rate) != header_sampling_rate_) {
            has_warned_about_record_rate_ = true;
            warn(processor_name,
                 "record {} gives a sampling rate of {} Hz, the header {} Hz; only the first such "
                 "record is warned of",
                 record_number, record_sampling_rate, header_sampling_rate_);
        }
        if (valid_sample_count == 0) {
            return;
        }
        records_.push_back({
            .timestamp = timestamp,
            .first_sample_index = samples_.size(),
            .valid_sample_count = valid_sample_count,
        });
        const std::size_t first_new_index = samples_.size();
        samples_.resize(first_new_index + valid_sample_count);
        std::memcpy(&samples_[first_new_index], record + samples_offset,
                    valid_sample_count * sizeof(std::int16_t));
    }
};

/// Plays a recording from a file as a stream at its own rate, so that a pipeline can be tried on
/// real data without the hardware: a Neuralynx .ncs file, one channel, in µV. A pause in the
/// recording isn't seen: the samples after it follow at once. It keeps the samples on time itself,
/// so it needs a core of its own.
template <typename OutputStreamInfo, FileStreamerOptions options>
struct FileStreamer : NeedsItsOwnCore {
    static_assert(options.file_path.c_str()[0] != '\0', "the file to play must be given");
    static_assert(has_file_extension(options.file_path, ".ncs"),
                  "FileStreamer plays .ncs files only so far: the file's name must end in .ncs");
    static_assert(OutputStreamInfo::channels == 1,
                  "a .ncs file holds one channel, so the stream must have one");
    static_assert(options.sampling_rate > 0, "the sampling rate must be above 0");
    static_assert(options.sampling_rate == OutputStreamInfo::rate,
                  "the sampling rate must equal the rate of the stream");
    static_assert(options.sampling_rate <= 1'000'000.0,
                  "a .ncs file's timestamps count whole microseconds, so the sampling rate can't "
                  "be above 1 MHz");
    static_assert(options.ad_bit_volts != 0 &&
                      options.ad_bit_volts >= -std::numeric_limits<double>::max() &&
                      options.ad_bit_volts <= std::numeric_limits<double>::max(),
                  "the ADBitVolts must be a number other than 0");

    struct Connections {
        /// The recording's channel, in µV, one sample at a time at the stream's rate.
        SampleOutputBuffer<OutputStreamInfo> output;
    };

    explicit FileStreamer(ProcessorName processor_name)
        : name(processor_name, this),
          pacer_(processor_name, options.sampling_rate, minimum_busy_spin),
          recording_(processor_name) {
        log(name, "read {} samples from {}, {} s at {} Hz", recording_.sample_count(),
            options.file_path.c_str(),
            static_cast<double>(recording_.sample_count()) / options.sampling_rate,
            options.sampling_rate);
    }

    RegisteredName name;

    void process(Connections connections) {
        if (has_finished_) [[unlikely]] {
            // Nothing more to give, so the pass sleeps a second, or less if the run stops.
            (void)sleep_until_or_stop(std::chrono::steady_clock::time_point::max());
            return;
        }
        if (recording_.has_ended()) [[unlikely]] {
            handle_file_end();
            return;
        }
        if (!pacer_.wait_until_due(played_sample_count_)) {
            return;
        }
        const typename Recording::PlayedSample played = recording_.next();
        values_[0] = played.microvolts;
        for (int simd_vector_index = 0; simd_vector_index < OutputStreamInfo::simd_vectors;
             ++simd_vector_index) {
            connections.output.store(simd_vector_index, vector_at(simd_vector_index));
        }
        connections.output.set_header({
            .sample_number = first_sample_number_ + played_sample_count_,
            .device_timestamp = played.device_timestamp,
            .arrival_tsc = __rdtsc(),
            .lost_sample_count = 0,
        });
        ++played_sample_count_;
    }

private:
    using Recording = NcsRecording<options>;

    static constexpr std::chrono::nanoseconds minimum_busy_spin{10'000};

    SamplePacer pacer_;
    Recording recording_;
    u64 first_sample_number_ = recording_.first_sample_number();
    // Counts on across a loop, so the sample numbers and the schedule never go back.
    u64 played_sample_count_ = 0;
    bool has_finished_ = false;
    // The one channel's value, then padding that stays 0.
    alignas(64) std::array<float, OutputStreamInfo::padded_channels> values_{};

    [[nodiscard]] SimdVector vector_at(int simd_vector_index) const {
        const float* const address = &values_[static_cast<std::size_t>(simd_vector_index) *
                                              static_cast<std::size_t>(FLOATS_PER_SIMD_VECTOR)];
#ifdef __AVX512F__
        return _mm512_load_ps(address);
#else
        return _mm256_load_ps(address);
#endif
    }

    void handle_file_end() {
        if (recording_.sample_count() == 0) {
            // Only when a stop came while the file was read.
            has_finished_ = true;
            return;
        }
        if constexpr (options.at_file_end == AtFileEnd::StopPipeline) {
            log(name, "played all of {}, stopping the pipeline", options.file_path.c_str());
            has_finished_ = true;
            stop_pipeline();
        } else if constexpr (options.at_file_end == AtFileEnd::Loop) {
            log(name, "played all of {}, playing it again from its start",
                options.file_path.c_str());
            recording_.rewind();
        } else {
            static_assert(options.at_file_end == AtFileEnd::KeepRunningWithoutSamples);
            log(name, "played all of {}; no more samples until the pipeline is stopped",
                options.file_path.c_str());
            has_finished_ = true;
        }
    }
};
