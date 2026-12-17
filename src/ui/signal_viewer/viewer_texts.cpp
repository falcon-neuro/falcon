#pragma once
#include <cmath>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

// Numbers as the viewer writes them.

// With three digits, or all of those before the point where they are more.
[[nodiscard]] inline std::string number_text(float number) {
    constexpr float lowest_with_three_whole_digits = 99.95f;
    return std::abs(number) >= lowest_with_three_whole_digits ? std::format("{:.0f}", number)
                                                              : std::format("{:.3g}", number);
}

[[nodiscard]] inline std::string seconds_text(float seconds) {
    constexpr float milliseconds_per_second = 1000.0f;
    return std::abs(seconds) < 1.0f ? number_text(seconds * milliseconds_per_second) + " ms"
                                    : number_text(seconds) + " s";
}

[[nodiscard]] inline std::string counted(std::uint64_t count, std::string_view one,
                                         std::string_view several) {
    return std::format("{} {}", count, count == 1 ? one : several);
}
