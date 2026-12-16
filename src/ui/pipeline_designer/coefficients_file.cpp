#pragma once
#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>
#include "pipeline_reader.cpp"
#include "pipeline_writer.cpp"

// Reads and writes the text of an IIR filter's coefficients file, and moves the coefficients into
// and out of the options of an IirFilter in the graph. What isn't certain is refused with a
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
    double gain = 1;
    std::vector<SectionCoefficients> sections;
};

// The coefficients that a text or a processor holds, or why they can't be read.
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
            "The sampling rate is missing. Add a line at the top with the rate this filter was "
            "designed for, in Hz, e.g. \"# sampling_rate = 30000\"");
    }
    if (!read.stated_section_count.has_value()) {
        return std::unexpected(
            "The number of sections is missing. Add a line at the top with how many this filter "
            "was designed with, e.g. \"# nstages = 2\"");
    }
    if (!read.gain.has_value()) {
        return std::unexpected(
            "The gain is missing: one number alone, on the line above the "
            "sections");
    }
    const auto stated_section_count = static_cast<std::size_t>(*read.stated_section_count);
    if (read.sections.size() != stated_section_count) {
        return std::unexpected(std::format(
            "The header says nstages = {}, but the number of sections below the gain is {}",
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
                return std::unexpected(std::format("Line {}: {}", line_number, *problem));
            }
        }
        line_start = line_end + 1;
        ++line_number;
    }
    return checked_coefficients(read);
}

// A file's text, or why the file can't be used, as the end of a sentence that starts with its name.
using ReadFileText = std::expected<std::string, std::string>;

// The text of a file picked as a coefficients file, with plain line ends. Whether it holds
// coefficients is left to read_coefficients(). It may wait long for the disk.
[[nodiscard]] inline ReadFileText text_of_picked_file(const std::filesystem::path& path) {
    // Room for hundreds of sections. A recording picked by mistake can be larger than the memory.
    constexpr std::size_t most_bytes = 65536;
    constexpr std::string_view utf8_mark = "\xEF\xBB\xBF";
    errno = 0;
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        return std::unexpected(
            std::format("can't be opened: {}", std::system_category().message(errno)));
    }
    std::string text(most_bytes + 1, '\0');
    file.read(text.data(), static_cast<std::streamsize>(text.size()));
    if (file.bad()) {
        return std::unexpected("can't be read");
    }
    text.resize(static_cast<std::size_t>(file.gcount()));
    if (text.size() > most_bytes) {
        return std::unexpected("is too large for a coefficients file");
    }
    if (text.contains('\0')) {
        return std::unexpected("isn't a text file");
    }
    // Some Windows editors start a text file with this mark, which no field shows.
    if (text.starts_with(utf8_mark)) {
        text.erase(0, utf8_mark.size());
    }
    std::erase(text, '\r');
    return text;
}

// The coefficients as the text of a file, from which read_coefficients() reads the same doubles.
// Empty for a filter without sections, which has no coefficients yet.
[[nodiscard]] inline std::string coefficients_text_of(const IirCoefficients& coefficients) {
    if (coefficients.sections.empty()) {
        return "";
    }
    std::string text =
        std::format("##\n# sampling_rate = {}\n# nstages = {}\n##\n{}\n",
                    coefficients.sampling_rate, coefficients.sections.size(), coefficients.gain);
    for (const SectionCoefficients& section : coefficients.sections) {
        text += std::format("{} {} {} 1 {} {}\n", section.b0, section.b1, section.b2, section.a1,
                            section.a2);
    }
    return text;
}

// --- The options of an IirFilter ---

inline constexpr std::string_view DESIGN_RATE_OPTION_NAME = "design_rate";
inline constexpr std::string_view GAIN_OPTION_NAME = "gain";
inline constexpr std::string_view SECTIONS_OPTION_NAME = "sections";

// A coefficient under the name that a section has for it in pipeline.cpp.
struct NamedCoefficient {
    std::string_view name;
    double SectionCoefficients::* member = nullptr;
};

// In the order in which pipeline.cpp has to name them.
inline constexpr std::array<NamedCoefficient, 5> NAMED_COEFFICIENTS{
    NamedCoefficient{.name = ".b0", .member = &SectionCoefficients::b0},
    NamedCoefficient{.name = ".b1", .member = &SectionCoefficients::b1},
    NamedCoefficient{.name = ".b2", .member = &SectionCoefficients::b2},
    NamedCoefficient{.name = ".a1", .member = &SectionCoefficients::a1},
    NamedCoefficient{.name = ".a2", .member = &SectionCoefficients::a2},
};

// Whether a kind of processor has the three options above, as IirFilter does.
[[nodiscard]] inline bool has_iir_coefficients(const ProcessorDescription& type) {
    return std::ranges::any_of(type.options, [](const OptionDescription& option) {
        return option.name == SECTIONS_OPTION_NAME &&
               std::string_view(option.type).starts_with("std::array<BiquadSection,");
    });
}

// Puts the coefficients into the options of an IirFilter.
inline void set_coefficients(GraphProcessor& processor, const IirCoefficients& coefficients) {
    std::vector<std::string> sections;
    for (const SectionCoefficients& section : coefficients.sections) {
        std::vector<std::string> parts;
        parts.reserve(NAMED_COEFFICIENTS.size());
        for (const NamedCoefficient& coefficient : NAMED_COEFFICIENTS) {
            parts.push_back(std::format("{} = {}", coefficient.name,
                                        double_literal_of(section.*coefficient.member)));
        }
        sections.push_back(std::format("{{{}}}", joined_with_commas(parts)));
    }
    std::size_t option_index = 0;
    for (const OptionDescription& option : processor.type->options) {
        std::string& value = processor.option_values.at(option_index);
        if (option.name == DESIGN_RATE_OPTION_NAME) {
            value = double_literal_of(coefficients.sampling_rate);
        } else if (option.name == GAIN_OPTION_NAME) {
            value = double_literal_of(coefficients.gain);
        } else if (option.name == SECTIONS_OPTION_NAME) {
            value = held_list_of(sections);
        }
        ++option_index;
    }
}

// The section that one element of the option's list is, or none for one that doesn't name every
// coefficient with a plain number.
[[nodiscard]] inline std::optional<SectionCoefficients> section_written_as(
    std::string_view element) {
    const std::vector<std::string> parts =
        parts_between_commas(inside_of_braces(element).value_or(std::string_view{}));
    if (parts.size() != NAMED_COEFFICIENTS.size()) {
        return std::nullopt;
    }
    SectionCoefficients section;
    std::size_t part_index = 0;
    for (const NamedCoefficient& coefficient : NAMED_COEFFICIENTS) {
        const std::string_view part = parts.at(part_index);
        const std::size_t equals_position = part.find('=');
        if (equals_position == std::string_view::npos ||
            without_spaces_around(part.substr(0, equals_position)) != coefficient.name) {
            return std::nullopt;
        }
        const std::optional<double> number =
            finite_number_of(without_spaces_around(part.substr(equals_position + 1)));
        if (!number.has_value()) {
            return std::nullopt;
        }
        section.*coefficient.member = *number;
        ++part_index;
    }
    return section;
}

// The coefficients that the options of an IirFilter hold. A person may have written them in a way
// that only a compiler can read, e.g. 1.0 / 3.0, which is refused.
[[nodiscard]] inline ReadCoefficients coefficients_of(const GraphProcessor& processor) {
    IirCoefficients coefficients;
    const std::string_view design_rate =
        option_or_constant_text(processor, DESIGN_RATE_OPTION_NAME).value_or(std::string_view{});
    const std::string_view gain =
        option_or_constant_text(processor, GAIN_OPTION_NAME).value_or(std::string_view{});
    const std::optional<double> design_rate_number = finite_number_of(design_rate);
    const std::optional<double> gain_number = finite_number_of(gain);
    if (!design_rate_number.has_value()) {
        return std::unexpected(
            std::format("design_rate is \"{}\", which isn't a plain number", design_rate));
    }
    if (!gain_number.has_value()) {
        return std::unexpected(std::format("gain is \"{}\", which isn't a plain number", gain));
    }
    coefficients.sampling_rate = *design_rate_number;
    coefficients.gain = *gain_number;
    const std::optional<std::vector<std::string>> elements = list_elements_of(
        option_or_constant_text(processor, SECTIONS_OPTION_NAME).value_or(std::string_view{}),
        true);
    if (!elements.has_value()) {
        return std::unexpected("sections isn't a list in braces");
    }
    for (const std::string& element : *elements) {
        const std::optional<SectionCoefficients> section = section_written_as(element);
        if (!section.has_value()) {
            return std::unexpected(
                std::format("section {} must name b0, b1, b2, a1 and a2 in this order, each with a "
                            "plain number, but it is {}",
                            coefficients.sections.size() + 1, element));
        }
        coefficients.sections.push_back(*section);
    }
    return coefficients;
}
