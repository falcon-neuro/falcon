#pragma once
#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdlib>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

// Lists of a stream's channels as the user writes them, e.g. "383-0" or "0-31, 40, 33", and the
// order in which its rows show them.

// The channels that a text lists, as it lists them, from 0 to channel_count - 1, or what is wrong
// with the text. A channel that is listed twice is an error.
[[nodiscard]] inline std::expected<std::vector<int>, std::string> channels_in_text(
    std::string_view text, int channel_count) {
    constexpr std::string_view separators = ", \t\n;";
    std::vector<int> channels;
    std::vector<bool> is_listed(static_cast<std::size_t>(channel_count), false);
    while (true) {
        const std::size_t start = text.find_first_not_of(separators);
        if (start == std::string_view::npos) {
            return channels;
        }
        text.remove_prefix(start);
        const std::string_view entry = text.substr(0, text.find_first_of(separators));
        text.remove_prefix(entry.size());
        const std::size_t dash = entry.find('-');
        const auto channel_in = [](std::string_view number_text) -> std::optional<int> {
            int channel = 0;
            const char* const text_begin = number_text.data();
            const char* const text_end = text_begin + number_text.size();
            const std::from_chars_result parsed = std::from_chars(text_begin, text_end, channel);
            return parsed.ec == std::errc() && parsed.ptr == text_end ? std::optional(channel)
                                                                      : std::nullopt;
        };
        const std::optional<int> first = channel_in(entry.substr(0, dash));
        const std::optional<int> last =
            dash == std::string_view::npos ? first : channel_in(entry.substr(dash + 1));
        if (!first.has_value() || !last.has_value()) {
            return std::unexpected(
                std::format("\"{}\" is no channel and no range such as 0-31.", entry));
        }
        for (const int channel : {*first, *last}) {
            if (channel < 0 || channel >= channel_count) {
                return std::unexpected(std::format("Channel {} isn't there: the last one is {}.",
                                                   channel, channel_count - 1));
            }
        }
        const int step = *first <= *last ? 1 : -1;
        for (int channel = *first; channel != *last + step; channel += step) {
            if (is_listed[static_cast<std::size_t>(channel)]) {
                return std::unexpected(std::format("Channel {} is listed twice.", channel));
            }
            is_listed[static_cast<std::size_t>(channel)] = true;
            channels.push_back(channel);
        }
    }
}

// The shortest text that lists these channels in this order.
[[nodiscard]] inline std::string text_of_channels(std::span<const int> channels) {
    std::string text;
    std::size_t first = 0;
    while (first < channels.size()) {
        std::size_t last = first;
        if (first + 1 < channels.size()) {
            const int step = channels[first + 1] - channels[first];
            while (std::abs(step) == 1 && last + 1 < channels.size() &&
                   channels[last + 1] - channels[last] == step) {
                ++last;
            }
        }
        text += std::format("{}{}", text.empty() ? "" : ", ", channels[first]);
        if (last > first) {
            text += std::format("-{}", channels[last]);
        }
        first = last + 1;
    }
    return text;
}

// The channels of a stream's rows, from the top: first those that `order` lists, then the others by
// their numbers, without the hidden ones.
struct RowOrder {
    std::span<const int> order;
    std::span<const int> hidden;
};
[[nodiscard]] inline std::vector<int> channels_of_rows(const RowOrder& rows, int channel_count) {
    std::vector<bool> is_taken(static_cast<std::size_t>(channel_count), false);
    for (const int channel : rows.hidden) {
        is_taken[static_cast<std::size_t>(channel)] = true;
    }
    std::vector<int> channels;
    const auto take = [&is_taken, &channels](int channel) {
        if (!is_taken[static_cast<std::size_t>(channel)]) {
            is_taken[static_cast<std::size_t>(channel)] = true;
            channels.push_back(channel);
        }
    };
    std::ranges::for_each(rows.order, take);
    for (int channel = 0; channel < channel_count; ++channel) {
        take(channel);
    }
    return channels;
}
