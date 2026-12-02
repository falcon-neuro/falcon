#pragma once
#include <format>
#include <string>
#include <string_view>

// A processor that needs a core of its own derives from NeedsItsOwnCore, e.g.
// `struct PCIeParallelOutput : NeedsItsOwnCore`, so that a misspelt name doesn't compile. The
// designer refuses to compile a pipeline that puts another processor on its core, and the engine
// warns of one when a run starts, both in the words below.
struct NeedsItsOwnCore {};

[[nodiscard]] inline std::string own_core_title(std::string_view processor_name) {
    return std::format("{} needs its own core", processor_name);
}

[[nodiscard]] inline std::string own_core_body(std::string_view processor_name, int core_number) {
    return std::format(
        "Move {} to a core of its own, or the other processors of core {} to other cores.",
        processor_name, core_number);
}
