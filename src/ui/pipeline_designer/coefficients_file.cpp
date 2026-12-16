#pragma once
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>
#include "pipeline_reader.cpp"
#include "pipeline_writer.cpp"

// Reads the text of an IIR filter's coefficients file. What isn't certain is refused with a
// sentence for the user: it never reads a guess.

// A second-order section's coefficients, all divided by its a0.
struct SectionCoefficients {
    double b0 = 0;
    double b1 = 0;
    double b2 = 0;
    double a1 = 0;
    double a2 = 0;
};

struct IirCoefficients {
    double sampling_rate = 0;
    double gain = 0;
    std::vector<SectionCoefficients> sections;
};

// The coefficients that a text holds, or why it can't be read.
using ReadCoefficients = std::expected<IirCoefficients, std::string>;

// What the lines read up to now have given.
struct CoefficientsReadSoFar {
    std::optional<double> sampling_rate;
    std::optional<int> stated_section_count;
    std::optional<double> gain;
    std::vector<SectionCoefficients> sections;
};

// The finite number that a text says, rounded to the nearest double, or none for a text that isn't
// such a number alone. The decimal separator is a point in every locale.
[[nodiscard]] inline std::optional<double> finite_number_of(std::string_view text) {
    double number = 0;
    const std::from_chars_result result =
        std::from_chars(text.data(), text.data() + text.size(), number);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size() ||
        !std::isfinite(number)) {
        return std::nullopt;
    }
    return number;
}

// The parts of a line that blanks separate.
[[nodiscard]] inline std::vector<std::string_view> parts_between_blanks(std::string_view line) {
    std::vector<std::string_view> parts;
    std::string_view rest = without_spaces_around(line);
    while (!rest.empty()) {
        const auto part_length =
            static_cast<std::size_t>(std::ranges::find_if(rest, is_blank) - rest.begin());
        parts.push_back(rest.substr(0, part_length));
        rest = without_spaces_around(rest.substr(part_length));
    }
    return parts;
}

// Reads a line that starts with "#", of which only sampling_rate and nstages count. Returns why it
// can't be read, if it can't.
[[nodiscard]] inline std::optional<std::string> read_header_line(CoefficientsReadSoFar& read,
                                                                 std::string_view line) {
    const std::size_t equals_position = line.find('=');
    if (equals_position == std::string_view::npos) {
        return std::nullopt;
    }
    const std::string_view key = without_spaces_around(line.substr(1, equals_position - 1));
    const std::string_view value = without_spaces_around(line.substr(equals_position + 1));
    if (key == "sampling_rate") {
        if (read.sampling_rate.has_value()) {
            return "sampling_rate is given a second time";
        }
        read.sampling_rate = finite_number_of(value);
        if (read.sampling_rate.value_or(0.0) <= 0.0) {
            return std::format(
                "sampling_rate is \"{}\", but it must be a number above 0, in Hz and without a "
                "unit, e.g. 30000",
                value);
        }
    } else if (key == "nstages") {
        if (read.stated_section_count.has_value()) {
            return "nstages is given a second time";
        }
        read.stated_section_count = whole_number_of(value);
        if (read.stated_section_count.value_or(0) == 0) {
            return std::format("nstages is \"{}\", but it must be a whole number above 0, e.g. 2",
                               value);
        }
    }
    return std::nullopt;
}

// Reads a line of numbers: the gain if there is none yet, else a section. Returns why it can't be
// read, if it can't.
[[nodiscard]] inline std::optional<std::string> read_number_line(CoefficientsReadSoFar& read,
                                                                 std::string_view line) {
    std::vector<double> numbers;
    for (const std::string_view part : parts_between_blanks(line)) {
        const std::optional<double> number = finite_number_of(part);
        if (!number.has_value()) {
            return std::format(
                "\"{}\" can't be read as a number. Write numbers like -1.9836 or 3.4e-05, with "
                "only spaces between them",
                part);
        }
        numbers.push_back(*number);
    }
    if (!read.gain.has_value()) {
        if (numbers.size() != 1) {
            return std::format(
                "this first line of numbers must be the gain, one number alone, but it has {} "
                "numbers",
                numbers.size());
        }
        read.gain = numbers.front();
        return std::nullopt;
    }
    constexpr std::size_t row_number_count = 6;
    if (numbers.size() != row_number_count) {
        return std::format("a section must have 6 numbers, b0 b1 b2 a0 a1 a2, but this line has {}",
                           numbers.size());
    }
    const double divisor = numbers.at(3);
    const SectionCoefficients section{
        .b0 = numbers.at(0) / divisor,
        .b1 = numbers.at(1) / divisor,
        .b2 = numbers.at(2) / divisor,
        .a1 = numbers.at(4) / divisor,
        .a2 = numbers.at(5) / divisor,
    };
    const std::array<double, 5> divided{section.b0, section.b1, section.b2, section.a1, section.a2};
    if (!std::ranges::all_of(divided, [](double number) { return std::isfinite(number); })) {
        return "the fourth number, a0, is 0 or too close to it: the other five are divided by it";
    }
    read.sections.push_back(section);
    return std::nullopt;
}

// The coefficients that all the lines gave together, or what they lack.
[[nodiscard]] inline ReadCoefficients checked_coefficients(const CoefficientsReadSoFar& read) {
    if (!read.sampling_rate.has_value()) {
        return std::unexpected(
            "the sampling rate is missing. Add a line at the top with the rate this filter was "
            "designed for, in Hz, e.g. \"# sampling_rate = 30000\"");
    }
    if (!read.stated_section_count.has_value()) {
        return std::unexpected(
            "the number of sections is missing. Add a line at the top with how many this filter "
            "was designed with, e.g. \"# nstages = 2\"");
    }
    if (!read.gain.has_value()) {
        return std::unexpected(
            "the gain is missing: one number alone, on the line above the "
            "sections");
    }
    const auto stated_section_count = static_cast<std::size_t>(*read.stated_section_count);
    if (read.sections.size() != stated_section_count) {
        return std::unexpected(
            std::format("nstages says the filter has {} sections, but there are {} below the gain",
                        stated_section_count, read.sections.size()));
    }
    return IirCoefficients{
        .sampling_rate = *read.sampling_rate,
        .gain = *read.gain,
        .sections = read.sections,
    };
}

[[nodiscard]] inline ReadCoefficients read_coefficients(std::string_view text) {
    CoefficientsReadSoFar read;
    std::size_t line_number = 1;
    std::size_t line_start = 0;
    while (line_start < text.size()) {
        const std::size_t line_end = std::min(text.find('\n', line_start), text.size());
        const std::string_view line =
            without_spaces_around(text.substr(line_start, line_end - line_start));
        if (!line.empty()) {
            const std::optional<std::string> problem =
                line.starts_with('#') ? read_header_line(read, line) : read_number_line(read, line);
            if (problem.has_value()) {
                return std::unexpected(std::format("line {}: {}", line_number, *problem));
            }
        }
        line_start = line_end + 1;
        ++line_number;
    }
    return checked_coefficients(read);
}
