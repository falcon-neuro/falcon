#pragma once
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

// The part of a signal's frequencies that its picture shows, in Hz. Without an edge, that side is
// open.
struct PictureBand {
    std::optional<double> lowest;
    std::optional<double> highest;

    [[nodiscard]] bool has_edge() const { return lowest.has_value() || highest.has_value(); }
    bool operator==(const PictureBand&) const = default;
};

// The edges as the user writes them, empty where there is none.
struct PictureBandTexts {
    std::string lowest;
    std::string highest;
};

// In digits alone, e.g. "0.5" or "100000", so that it can be read again by band_edge_in().
[[nodiscard]] inline std::string text_of_band_edge(const std::optional<double>& hertz) {
    if (!hertz.has_value()) {
        return {};
    }
    constexpr std::size_t most_characters = 400;  // of any double there is
    std::array<char, most_characters> characters{};
    char* const text_end = characters.data() + characters.size();
    const std::to_chars_result written =
        std::to_chars(characters.data(), text_end, *hertz, std::chars_format::fixed);
    return {characters.data(), written.ptr};
}

[[nodiscard]] inline PictureBandTexts texts_of_band(const PictureBand& band) {
    return {.lowest = text_of_band_edge(band.lowest), .highest = text_of_band_edge(band.highest)};
}

// None for an empty text. Otherwise the frequency, or what is wrong with it for a signal of this
// rate.
[[nodiscard]] inline std::expected<std::optional<double>, std::string> band_edge_in(
    std::string_view text, double rate) {
    constexpr std::string_view blanks = " \t";
    const std::size_t start = text.find_first_not_of(blanks);
    if (start == std::string_view::npos) {
        return std::nullopt;
    }
    text = text.substr(start, text.find_last_not_of(blanks) + 1 - start);
    double hertz = 0.0;
    const char* const text_begin = text.data();
    const char* const text_end = text_begin + text.size();
    const std::from_chars_result parsed =
        std::from_chars(text_begin, text_end, hertz, std::chars_format::fixed);
    if (parsed.ec != std::errc() || parsed.ptr != text_end || !std::isfinite(hertz) ||
        hertz <= 0.0) {
        return std::unexpected(std::format("\"{}\" is no frequency, such as 60 or 0.5.", text));
    }
    // The signal holds nothing above half its rate, and the filter's slope needs some room below.
    constexpr double highest_share_of_rate = 0.45;
    const double end = std::floor(highest_share_of_rate * rate);
    if (hertz >= end) {
        return std::unexpected(
            std::format("At this signal's rate it must be below {:.0f} Hz.", end));
    }
    return hertz;
}

[[nodiscard]] inline std::expected<PictureBand, std::string> band_in_texts(
    const PictureBandTexts& texts, double rate) {
    const std::expected<std::optional<double>, std::string> lowest =
        band_edge_in(texts.lowest, rate);
    if (!lowest.has_value()) {
        return std::unexpected(lowest.error());
    }
    const std::expected<std::optional<double>, std::string> highest =
        band_edge_in(texts.highest, rate);
    if (!highest.has_value()) {
        return std::unexpected(highest.error());
    }
    const PictureBand band{.lowest = *lowest, .highest = *highest};
    if (band.lowest.has_value() && band.highest.has_value() && *band.lowest >= *band.highest) {
        return std::unexpected("The first must be below the second.");
    }
    return band;
}

// As the settings keep it: "60-125", "60-" or "-125".
[[nodiscard]] inline std::string kept_text_of_band(const PictureBand& band) {
    const PictureBandTexts texts = texts_of_band(band);
    return texts.lowest + "-" + texts.highest;
}

// Without an edge where the text is no band for a signal of this rate: a person may have changed
// the file, or the signal has another rate by now.
[[nodiscard]] inline PictureBand band_in_kept_text(const std::string& kept_text, double rate) {
    const std::size_t dash = kept_text.find('-');
    if (dash == std::string::npos) {
        return {};
    }
    return band_in_texts(
               {.lowest = kept_text.substr(0, dash), .highest = kept_text.substr(dash + 1)}, rate)
        .value_or(PictureBand());
}

// E.g. "60 to 125 Hz".
[[nodiscard]] inline std::string text_of_band(const PictureBand& band) {
    const PictureBandTexts texts = texts_of_band(band);
    if (band.lowest.has_value() && band.highest.has_value()) {
        return std::format("{} to {} Hz", texts.lowest, texts.highest);
    }
    if (band.lowest.has_value()) {
        return std::format("above {} Hz", texts.lowest);
    }
    return band.highest.has_value() ? std::format("below {} Hz", texts.highest) : "every frequency";
}
