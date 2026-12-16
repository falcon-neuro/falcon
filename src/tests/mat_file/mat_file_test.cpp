// Writes the .mat files that run.py, in this folder, checks (see src/core/mat_file.cpp). The
// first argument says which one to write, the second where to.
#include "core/mat_file.cpp"
#include <sys/resource.h>
#include <algorithm>
#include <array>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <iostream>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

inline constexpr std::size_t CHANNELS = 3;
inline constexpr std::size_t ROWS_PER_CHUNK = 1024;
// Not a whole number of chunks, as a run ends anywhere.
inline constexpr std::size_t SIGNAL_ROWS = 2500;
// A double can't hold it, so a sample number that passed through one shows.
inline constexpr std::uint64_t FIRST_SAMPLE_NUMBER = (std::uint64_t{1} << 53U) + 1;

// Rows first_row to first_row + row_count of the signal. run.py computes the same values.
[[nodiscard]] inline std::vector<float> signal_rows(std::size_t first_row, std::size_t row_count) {
    std::vector<float> values;
    values.reserve(row_count * CHANNELS);
    for (std::size_t row = first_row; row < first_row + row_count; ++row) {
        for (std::size_t channel = 0; channel < CHANNELS; ++channel) {
            values.push_back(static_cast<float>((row * CHANNELS) + channel) + 0.5F);
        }
    }
    return values;
}

[[nodiscard]] inline MatMatrix& add_signal(MatFile& file) {
    return file.add_matrix({
        .name = "signal",
        .type = MatType::F32,
        .columns = CHANNELS,
        .rows_per_chunk = ROWS_PER_CHUNK,
    });
}

inline void append_signal(MatMatrix& signal, std::size_t row_count) {
    for (std::size_t first_row = 0; first_row < row_count; first_row += ROWS_PER_CHUNK) {
        const std::vector<float> values =
            signal_rows(first_row, std::min(ROWS_PER_CHUNK, row_count - first_row));
        signal.append_rows(std::as_bytes(std::span(values)));
    }
}

// The smallest and the largest value of a type, one row each.
template <typename Value>
void add_limits(MatFile& file, std::string name, MatType type) {
    const std::array<Value, 2> limits{
        std::numeric_limits<Value>::lowest(),
        std::numeric_limits<Value>::max(),
    };
    file.add_matrix({
                        .name = std::move(name),
                        .type = type,
                        .columns = 1,
                        .rows_per_chunk = 2,
                    })
        .append_rows(std::as_bytes(std::span(limits)));
}

inline void write_finished_file(const std::string& path) {
    MatFile file(path);
    append_signal(add_signal(file), SIGNAL_ROWS);
    file.add_number("signal_rate", 30000.0);

    MatMatrix& sample_numbers = file.add_matrix({
        .name = "signal_sample_numbers",
        .type = MatType::U64,
        .columns = 1,
        .rows_per_chunk = ROWS_PER_CHUNK,
    });
    MatMatrix& spike_channels = file.add_matrix({
        .name = "spikes_channels",
        .type = MatType::Logical,
        .columns = CHANNELS,
        .rows_per_chunk = ROWS_PER_CHUNK,
    });
    for (std::size_t row = 0; row < SIGNAL_ROWS; ++row) {
        const std::uint64_t sample_number = FIRST_SAMPLE_NUMBER + row;
        sample_numbers.append_rows(std::as_bytes(std::span(&sample_number, 1)));
        std::array<std::uint8_t, CHANNELS> is_spiking{};
        is_spiking[row % CHANNELS] = 1;
        spike_channels.append_rows(std::as_bytes(std::span(is_spiking)));
    }

    static_cast<void>(file.add_matrix({
        .name = "no_events",
        .type = MatType::Logical,
        .columns = CHANNELS,
        .rows_per_chunk = ROWS_PER_CHUNK,
    }));

    add_limits<std::uint8_t>(file, "limits_uint8", MatType::U8);
    add_limits<std::uint16_t>(file, "limits_uint16", MatType::U16);
    add_limits<std::uint32_t>(file, "limits_uint32", MatType::U32);
    add_limits<std::uint64_t>(file, "limits_uint64", MatType::U64);
    add_limits<std::int8_t>(file, "limits_int8", MatType::I8);
    add_limits<std::int16_t>(file, "limits_int16", MatType::I16);
    add_limits<std::int32_t>(file, "limits_int32", MatType::I32);
    add_limits<std::int64_t>(file, "limits_int64", MatType::I64);
    add_limits<float>(file, "limits_single", MatType::F32);
    add_limits<double>(file, "limits_double", MatType::F64);
    file.finish();
}

// Flushes once, writes far more, and is killed before another flush.
inline void write_killed_file(const std::string& path) {
    MatFile file(path);
    MatMatrix& signal = add_signal(file);
    append_signal(signal, SIGNAL_ROWS);
    file.flush();
    for (std::size_t chunk_index = 0; chunk_index < 5000; ++chunk_index) {
        const std::vector<float> values =
            signal_rows(SIGNAL_ROWS + (chunk_index * ROWS_PER_CHUNK), ROWS_PER_CHUNK);
        signal.append_rows(std::as_bytes(std::span(values)));
    }
    static_cast<void>(std::raise(SIGKILL));
}

// Writes until the system refuses, as a full disk does.
inline void write_file_past_its_limit(const std::string& path) {
    // Without this, the system ends the program instead of refusing the write.
    static_cast<void>(std::signal(SIGXFSZ, SIG_IGN));
    const rlimit largest_file{.rlim_cur = 1'000'000, .rlim_max = 1'000'000};
    if (setrlimit(RLIMIT_FSIZE, &largest_file) != 0) {
        throw std::runtime_error("can't limit the size of a file");
    }
    MatFile file(path);
    append_signal(add_signal(file), 1'000'000);
    file.finish();
}

int main(int argument_count, char** arguments) {
    try {
        const std::span<char*> all_arguments(arguments, static_cast<std::size_t>(argument_count));
        if (all_arguments.size() != 3) {
            throw std::runtime_error("usage: mat_file_test finished|killed|past_limit <path>");
        }
        const std::string_view which_file = all_arguments[1];
        const std::string path = all_arguments[2];
        if (which_file == "finished") {
            write_finished_file(path);
        } else if (which_file == "killed") {
            write_killed_file(path);
        } else if (which_file == "past_limit") {
            write_file_past_its_limit(path);
        } else {
            throw std::runtime_error("there is no such file to write");
        }
        return 0;
    } catch (const std::exception& error) {
        static_cast<void>(std::fprintf(stderr, "%s\n", error.what()));
        return 1;
    } catch (...) {
        return 2;
    }
}
