#pragma once
#include <cstddef>
#include <format>
#include <span>
#include <string>

// The words of the problem of a core that holds more than one input processor, the same in the
// designer, which refuses to compile such a pipeline, and in the engine, which warns of it when a
// run starts.

// Names joined as a sentence lists them: "a or b", "a, b or c".
[[nodiscard]] inline std::string listed_with_or(std::span<const std::string> names) {
    std::string listed;
    for (std::size_t name_index = 0; name_index < names.size(); ++name_index) {
        if (name_index > 0) {
            listed += name_index + 1 == names.size() ? " or " : ", ";
        }
        listed += names[name_index];
    }
    return listed;
}

[[nodiscard]] inline std::string multiple_inputs_title(int core_number) {
    return std::format("Multiple inputs on core {}", core_number);
}

// The inputs are named in the core's order.
[[nodiscard]] inline std::string multiple_inputs_body(int core_number,
                                                      std::span<const std::string> input_names) {
    if (input_names.size() == 2) {
        return std::format(
            "An input sets the rate of its core. With two on one core, the slower input sets it "
            "for both, and the faster one loses data. Move {} to another core.",
            listed_with_or(input_names));
    }
    return std::format(
        "An input sets the rate of its core. With several on one core, the slowest input sets it "
        "for all, and the faster ones lose data. Keep one of {} on core {} and move the others to "
        "other cores.",
        listed_with_or(input_names), core_number);
}
