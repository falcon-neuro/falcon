#pragma once
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include "file_kinds.cpp"
#include "ncs_header.cpp"

// What a recording's header says of the options of the processor that plays it, whatever the kind
// of file. Each kind has a reader of its own, which options_from_header_of() picks.

// An option, by its name in the processor's options, and the value that the header gives it.
struct HeaderOption {
    std::string name;
    double value = 0.0;
};

[[nodiscard]] inline std::vector<HeaderOption> options_from_ncs_header(
    const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    std::string header(NCS_HEADER_BYTES, '\0');
    if (!file.read(header.data(), static_cast<std::streamsize>(header.size())) ||
        !is_ncs_header(header)) {
        return {};
    }
    std::vector<HeaderOption> options;
    const double sampling_rate = ncs_header_number(header, "-SamplingFrequency");
    if (std::isfinite(sampling_rate) && sampling_rate > 0.0) {
        options.push_back({.name = "sampling_rate", .value = sampling_rate});
    }
    const double ad_bit_volts = ncs_header_number(header, "-ADBitVolts");
    if (std::isfinite(ad_bit_volts) && ad_bit_volts != 0.0) {
        options.push_back({.name = "ad_bit_volts", .value = ad_bit_volts});
    }
    return options;
}

// The options that a file's header gives a value; none for a file that can't be read, or whose
// kind has no reader.
[[nodiscard]] inline std::vector<HeaderOption> options_from_header_of(
    const std::filesystem::path& path) {
    if (is_of_file_kind(path.string(), ".ncs")) {
        return options_from_ncs_header(path);
    }
    return {};
}
