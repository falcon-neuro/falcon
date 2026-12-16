#pragma once
#include <charconv>
#include <cstddef>
#include <limits>
#include <string_view>
#include <system_error>

// The text header that a Neuralynx .ncs file starts with.

inline constexpr std::size_t NCS_HEADER_BYTES = 16384;

[[nodiscard]] inline bool is_ncs_header(std::string_view header) {
    return header.starts_with("######## Neuralynx Data File Header");
}

// The value of a header line "-Key value", or an empty view for a key the header doesn't give.
[[nodiscard]] inline std::string_view ncs_header_value(std::string_view header,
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
[[nodiscard]] inline double ncs_header_number(std::string_view header, std::string_view key) {
    const std::string_view text = ncs_header_value(header, key);
    double value = std::numeric_limits<double>::quiet_NaN();
    const std::from_chars_result result =
        std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || result.ec != std::errc{} || result.ptr != text.data() + text.size()) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    return value;
}
