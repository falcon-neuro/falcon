#pragma once
#include <algorithm>
#include <cstdint>
#include <span>

// What the UI and the generator know of each kind of processor. list_processors.py reads it from
// the processors' source when Falcon is built and writes it into all_processors.cpp.

enum class PortDirection : std::uint8_t { Input, Output };

// Any: a port with slots, whose connections each have a kind of their own.
enum class PortKind : std::uint8_t { Samples, Events, State, Any };

struct OptionDescription {
    const char* name = "";
    const char* type = "";           // as written in the options struct
    const char* default_value = "";  // its initializer, as written
    const char* description = "";
    // Every value the option can have, each as written in pipeline.cpp, when its type is a fixed
    // list of values (an enum); empty for any other type.
    std::span<const char* const> choices;
    // The ends of a file's name that a FilePath option takes, e.g. ".ncs", in small letters, or
    // "*" for any file; empty for any other type.
    std::span<const char* const> file_kinds;
};

// A value that a processor's options fix rather than let the user set: a static constexpr member
// of its options, e.g. the rate of a device that always runs at one rate.
struct OptionConstant {
    const char* name = "";
    const char* value = "";  // its initializer, as written
};

// A kind of event: a struct derived from Event in a processor's source.
struct EventKindDescription {
    const char* name = "";  // its type's name, without the stream of a kind that belongs to one
    const char* description = "";
};

// Which stream a samples port carries: the one its processor takes at its input, or the one its
// processor starts. None for a port that carries no samples.
enum class PortStream : std::uint8_t { None, Input, Output };

// One member of a processor's Connections.
struct PortDescription {
    const char* name = "";
    PortDirection direction = PortDirection::Input;
    PortKind kind = PortKind::Samples;
    bool is_optional = false;  // a graph may leave it unconnected
    bool has_slots = false;    // it takes several connections
    const char* type = "";     // as written in Connections
    const char* description = "";
    PortStream stream = PortStream::None;
    // The kind of event an event output gives, by its EventKindDescription's name; empty for any
    // other port.
    const char* event_kind = "";
    // The kinds of event an input takes, each by that name; empty for a port that takes no events.
    // Asked with one made-up stream on both sides, so it doesn't say whether an event of another
    // stream than the input's is taken.
    std::span<const char* const> takes_event_kinds;
};

struct ProcessorDescription {
    const char* name = "";
    // With its namespace, as pipeline.cpp writes it: an extension's processors are in the
    // extension's namespace, e.g. template_processor::Gain.
    const char* qualified_name = "";
    const char* file = "";  // from src/
    const char* description = "";
    std::span<const char* const> template_parameters;  // each as written
    std::span<const OptionDescription> options;
    std::span<const OptionConstant> constants;
    std::span<const PortDescription> ports;
    // It starts a stream of its own: it has a template parameter OutputStreamInfo. The stream has
    // every channel from first_channel to last_channel at sampling_rate, each of them an option or
    // a constant (see stream_started_by).
    bool starts_stream = false;
    // It derives from NeedsItsOwnCore: no other processor may share its core.
    bool is_needing_its_own_core = false;
};

// The three kinds of processor, by their connections, in the order the processors panel lists them.
enum class ProcessorKind : std::uint8_t { Input, Operator, Output };

// An input processor has only outputs, an output processor only inputs, and an operator both. A
// processor without connections counts as an operator, so that the panel lists it all the same.
[[nodiscard]] inline ProcessorKind processor_kind(const ProcessorDescription& processor) {
    const bool has_input = std::ranges::any_of(processor.ports, [](const PortDescription& port) {
        return port.direction == PortDirection::Input;
    });
    const bool has_output = std::ranges::any_of(processor.ports, [](const PortDescription& port) {
        return port.direction == PortDirection::Output;
    });
    if (has_output && !has_input) {
        return ProcessorKind::Input;
    }
    if (has_input && !has_output) {
        return ProcessorKind::Output;
    }
    return ProcessorKind::Operator;
}
