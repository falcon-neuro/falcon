#pragma once
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>
#include "processor_list.cpp"

// A pipeline as the pipeline designer holds it: what the user builds and the generator writes out.
// It holds no positions: where a processor is drawn follows from its core and its connections.

using ProcessorId = std::uint32_t;

// The characters that a name in pipeline.cpp holds: a processor's, an output's, a variable's.
inline constexpr std::string_view IDENTIFIER_CHARACTERS =
    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_";

[[nodiscard]] inline bool is_identifier_character(char character) {
    return IDENTIFIER_CHARACTERS.contains(character);
}

// The words of the language that pipeline.cpp is written in, which can't be a variable's name:
// its keywords, and the words it takes in place of operators, e.g. and for &&.
inline constexpr auto RESERVED_WORDS = std::to_array<std::string_view>({
    "alignas",
    "alignof",
    "and",
    "and_eq",
    "asm",
    "auto",
    "bitand",
    "bitor",
    "bool",
    "break",
    "case",
    "catch",
    "char",
    "char8_t",
    "char16_t",
    "char32_t",
    "class",
    "co_await",
    "co_return",
    "co_yield",
    "compl",
    "concept",
    "const",
    "const_cast",
    "consteval",
    "constexpr",
    "constinit",
    "continue",
    "contract_assert",
    "decltype",
    "default",
    "delete",
    "do",
    "double",
    "dynamic_cast",
    "else",
    "enum",
    "explicit",
    "export",
    "extern",
    "false",
    "float",
    "for",
    "friend",
    "goto",
    "if",
    "inline",
    "int",
    "long",
    "mutable",
    "namespace",
    "new",
    "noexcept",
    "not",
    "not_eq",
    "nullptr",
    "operator",
    "or",
    "or_eq",
    "private",
    "protected",
    "public",
    "register",
    "reinterpret_cast",
    "requires",
    "return",
    "short",
    "signed",
    "sizeof",
    "static",
    "static_assert",
    "static_cast",
    "struct",
    "switch",
    "template",
    "this",
    "thread_local",
    "throw",
    "true",
    "try",
    "typedef",
    "typeid",
    "typename",
    "union",
    "unsigned",
    "using",
    "virtual",
    "void",
    "volatile",
    "wchar_t",
    "while",
    "xor",
    "xor_eq",
});

// Whether a name is one that the language keeps for itself: one of its words, or one that holds
// __ or starts with _ and a capital, which its compilers and libraries may use for their own.
[[nodiscard]] inline bool is_reserved_word(std::string_view text) {
    const bool is_kept_for_compilers =
        text.contains("__") ||
        (text.size() >= 2 && text.front() == '_' && text[1] >= 'A' && text[1] <= 'Z');
    return is_kept_for_compilers || std::ranges::contains(RESERVED_WORDS, text);
}

// Why a text can't be a name in pipeline.cpp: a processor's, an output's.
enum class NameRefusal : std::uint8_t {
    None,
    Empty,
    StartsWithDigit,
    OtherCharacter,  // one that isn't a letter, a digit or _
    ReservedWord,    // see is_reserved_word()
    Taken,           // another processor has it, which only a processor's name is refused for
};

// Why a text can't be a variable's name in pipeline.cpp, or NameRefusal::None if it can.
[[nodiscard]] inline NameRefusal refusal_of_name(std::string_view text) {
    if (text.empty()) {
        return NameRefusal::Empty;
    }
    if (text.front() >= '0' && text.front() <= '9') {
        return NameRefusal::StartsWithDigit;
    }
    if (!std::ranges::all_of(text, is_identifier_character)) {
        return NameRefusal::OtherCharacter;
    }
    if (is_reserved_word(text)) {
        return NameRefusal::ReservedWord;
    }
    return NameRefusal::None;
}

// Whether a text can be a variable's name in pipeline.cpp.
[[nodiscard]] inline bool is_identifier(std::string_view text) {
    return refusal_of_name(text) == NameRefusal::None;
}

// Why a name is refused, for the user, in one sentence. Empty for NameRefusal::None.
[[nodiscard]] inline std::string refusal_text(NameRefusal refusal, std::string_view name) {
    switch (refusal) {
        case NameRefusal::Empty:
            return "A name can't be empty.";
        case NameRefusal::StartsWithDigit:
            return "A name can't start with a digit.";
        case NameRefusal::OtherCharacter:
            return "A name holds letters, digits and _ only.";
        case NameRefusal::ReservedWord:
            return std::format("\"{}\" can't be a name.", name);
        case NameRefusal::Taken:
            return "Another processor has this name.";
        case NameRefusal::None:
            break;
    }
    return {};
}

// The number that a text is, or none when the text is anything but one plain number.
template <typename Number>
[[nodiscard]] std::optional<Number> number_written_as(std::string_view text) {
    Number number{};
    const char* const text_begin = std::to_address(text.begin());
    const char* const text_end = std::to_address(text.end());
    const std::from_chars_result result = std::from_chars(text_begin, text_end, number);
    if (result.ec != std::errc{} || result.ptr != text_end) {
        return std::nullopt;
    }
    return number;
}

// A number in plain digits, never in exponent form such as 5e+05, with the fewest digits that read
// back as the same number.
template <typename Number>
[[nodiscard]] std::string plain_number_text(Number number) {
    static_assert(std::is_same_v<Number, double> || std::is_integral_v<Number>,
                  "a number of the designer is a double or a whole number");
    if constexpr (std::is_same_v<Number, double>) {
        // No double takes more in plain digits: a sign, "0.", at most 323 zeros and at most 17
        // digits.
        constexpr std::size_t longest_plain_double = 343;
        std::array<char, longest_plain_double> digits{};
        const std::to_chars_result result = std::to_chars(
            digits.data(), digits.data() + digits.size(), number, std::chars_format::fixed);
        if (result.ec != std::errc{}) {
            return std::format("{}", number);
        }
        return {digits.data(), result.ptr};
    } else {
        return std::format("{}", number);
    }
}

// What a samples connection carries besides its samples, which are float32: how many channels,
// and how many samples of each a second.
struct GraphStream {
    int channel_count = 0;
    double rate = 0.0;  // in Hz

    [[nodiscard]] bool operator==(const GraphStream&) const = default;
};

struct GraphProcessor {
    ProcessorId id = 0;
    const ProcessorDescription* type = nullptr;
    std::string name;  // its variable's name in pipeline.cpp, unique in the pipeline
    int core_number = 0;
    std::vector<std::string> option_values;  // one per option of its type, as written
};

// The text of the value that a processor's options give this name: the option's value as written,
// or the options' constant of that name. None when they have neither.
[[nodiscard]] inline std::optional<std::string_view> option_or_constant_text(
    const GraphProcessor& processor, std::string_view name) {
    const std::span<const OptionDescription> options = processor.type->options;
    for (std::size_t option_index = 0; option_index < options.size(); ++option_index) {
        if (name == options[option_index].name && option_index < processor.option_values.size()) {
            return processor.option_values[option_index];
        }
    }
    for (const OptionConstant& constant : processor.type->constants) {
        if (name == constant.name) {
            return constant.value;
        }
    }
    return std::nullopt;
}

// The stream a processor starts: every channel from its option first_channel to its option
// last_channel, at its option sampling_rate (see ProcessorDescription::starts_stream). None for a
// processor that starts no stream, and while those values aren't numbers that make a stream.
[[nodiscard]] inline std::optional<GraphStream> stream_started_by(const GraphProcessor& processor) {
    if (!processor.type->starts_stream) {
        return std::nullopt;
    }
    const std::optional<std::string_view> first_text =
        option_or_constant_text(processor, "first_channel");
    const std::optional<std::string_view> last_text =
        option_or_constant_text(processor, "last_channel");
    const std::optional<std::string_view> rate_text =
        option_or_constant_text(processor, "sampling_rate");
    if (!first_text.has_value() || !last_text.has_value() || !rate_text.has_value()) {
        return std::nullopt;
    }
    const std::optional<int> first_channel = number_written_as<int>(*first_text);
    const std::optional<int> last_channel = number_written_as<int>(*last_text);
    const std::optional<double> rate = number_written_as<double>(*rate_text);
    if (!first_channel.has_value() || !last_channel.has_value() || !rate.has_value() ||
        *first_channel < 0 || *last_channel < *first_channel || !std::isfinite(*rate) ||
        *rate <= 0) {
        return std::nullopt;
    }
    return GraphStream{.channel_count = *last_channel - *first_channel + 1, .rate = *rate};
}

// An output or an input of a processor in the graph, named as in its Connections. They are two
// types so that the two ends of a connection can't be given the wrong way round.
struct OutputReference {
    ProcessorId processor = 0;
    std::string port;

    [[nodiscard]] bool operator==(const OutputReference&) const = default;
};

struct InputReference {
    ProcessorId processor = 0;
    std::string port;

    [[nodiscard]] bool operator==(const InputReference&) const = default;
};

struct GraphConnection {
    OutputReference output;
    InputReference input;
    // The number of slots of the ring it goes through, where its two processors lie on different
    // cores and the user has set one. None for the number such a ring has otherwise (see
    // usual_ring_slot_count()), and for a connection on one core, which goes through no ring.
    std::optional<int> ring_slot_count;
};

// What an output gives under a name of the user's own, e.g. filtered_signal, in place of its
// processor's name and its own.
struct RenamedOutput {
    OutputReference output;
    std::string name;
};

// The number of slots a ring has while the user has set none. A reader that isn't realtime may
// be kept from reading for a while, e.g. by a write to a file, and its ring must hold what
// arrives meanwhile.
[[nodiscard]] constexpr int usual_ring_slot_count(bool is_reader_realtime) {
    constexpr int slots_to_realtime_reader = 64;
    constexpr int slots_to_other_reader = 16384;
    return is_reader_realtime ? slots_to_realtime_reader : slots_to_other_reader;
}

// A place in a core's list: in front of next_processor, or at the end of the list when that is
// none.
struct CoreListPlace {
    int core_number = 0;
    std::optional<ProcessorId> next_processor;
};

// Whether an output may be connected to an input, and if not, why.
enum class ConnectionVerdict : std::uint8_t {
    Fits,
    UnknownPort,        // one of the two isn't a port of a processor in the graph
    SameProcessor,      // both are ports of one processor
    DifferentKind,      // they don't carry the same kind
    EventKindNotTaken,  // the input doesn't take the kind of event the output gives
    AlreadyConnected,   // these two are connected already
    InputTaken,         // the input takes one connection and has one
};

// Whether an input takes events of this kind.
[[nodiscard]] inline bool takes_event_kind(const PortDescription& input_port,
                                           std::string_view event_kind) {
    return std::ranges::any_of(input_port.takes_event_kinds,
                               [event_kind](const char* taken) { return event_kind == taken; });
}

struct GraphCore {
    int number = 0;
    bool is_realtime = true;
    // A chain's place from left to right, so its turn in the core's loop, is that of its first
    // processor in this list.
    std::vector<ProcessorId> processors;
};

class PipelineGraph {
public:
    // What people call the pipeline: free text on one line, and not the name of its directory.
    std::string name;
    std::string description;  // one line
    std::vector<GraphCore> cores;
    std::vector<GraphProcessor> processors;
    std::vector<GraphConnection> connections;
    std::vector<RenamedOutput> renamed_outputs;

    // A new processor of this type at this place of a core's list, unconnected, with its type's
    // default options.
    ProcessorId add_processor(const ProcessorDescription& type, const CoreListPlace& place) {
        GraphProcessor processor{
            .id = next_processor_id_++,
            .type = &type,
            .name = unused_name(type),
            .core_number = place.core_number,
            .option_values = {},
        };
        for (const OptionDescription& option : type.options) {
            processor.option_values.emplace_back(option.default_value);
        }
        std::vector<ProcessorId>& core_list = core(place.core_number).processors;
        core_list.insert(position_in_front_of(core_list, place.next_processor), processor.id);
        processors.push_back(std::move(processor));
        return processors.back().id;
    }

    // Puts a processor at this place of a core's list. The core may be its own, which changes
    // only its place in the list. Its connections stay as they are. Returns whether it was placed.
    bool place_processor(ProcessorId processor_id, const CoreListPlace& place) {
        const auto processor = std::ranges::find(processors, processor_id, &GraphProcessor::id);
        if (processor == processors.end() || place.next_processor == processor_id) {
            return false;
        }
        std::erase(core(processor->core_number).processors, processor_id);
        std::vector<ProcessorId>& core_list = core(place.core_number).processors;
        core_list.insert(position_in_front_of(core_list, place.next_processor), processor_id);
        processor->core_number = place.core_number;
        return true;
    }

    // Removes a processor and every connection of its ports. Returns whether there was one.
    bool remove_processor(ProcessorId processor_id) {
        const auto processor = std::ranges::find(processors, processor_id, &GraphProcessor::id);
        if (processor == processors.end()) {
            return false;
        }
        std::erase(core(processor->core_number).processors, processor_id);
        std::erase_if(connections, [processor_id](const GraphConnection& connection) {
            return connection.output.processor == processor_id ||
                   connection.input.processor == processor_id;
        });
        std::erase_if(renamed_outputs, [processor_id](const RenamedOutput& renamed) {
            return renamed.output.processor == processor_id;
        });
        processors.erase(processor);
        return true;
    }

    // Why a text can't be this processor's name, or NameRefusal::None if it can.
    [[nodiscard]] NameRefusal refusal_of_processor_name(ProcessorId processor_id,
                                                        std::string_view candidate) const {
        const NameRefusal refusal = refusal_of_name(candidate);
        if (refusal != NameRefusal::None) {
            return refusal;
        }
        const bool is_name_of_another_processor = std::ranges::any_of(
            processors, [processor_id, candidate](const GraphProcessor& processor) {
                return processor.id != processor_id && processor.name == candidate;
            });
        return is_name_of_another_processor ? NameRefusal::Taken : NameRefusal::None;
    }

    // Gives a processor a new name. A name that refusal_of_processor_name() refuses isn't given:
    // the processor keeps its name. Returns whether the processor has the given name now.
    bool rename_processor(ProcessorId processor_id, std::string_view processor_name) {
        GraphProcessor* processor = find_processor(processor_id);
        if (processor == nullptr ||
            refusal_of_processor_name(processor_id, processor_name) != NameRefusal::None) {
            return false;
        }
        processor->name = processor_name;
        return true;
    }

    [[nodiscard]] GraphProcessor* find_processor(ProcessorId processor_id) {
        const auto found = std::ranges::find(processors, processor_id, &GraphProcessor::id);
        return found == processors.end() ? nullptr : &*found;
    }

    [[nodiscard]] const GraphProcessor* find_processor(ProcessorId processor_id) const {
        const auto found = std::ranges::find(processors, processor_id, &GraphProcessor::id);
        return found == processors.end() ? nullptr : &*found;
    }

    // The port of this name and direction that a processor in the graph has, or nullptr.
    [[nodiscard]] const PortDescription* find_port(ProcessorId processor_id,
                                                   std::string_view port_name,
                                                   PortDirection direction) const {
        const GraphProcessor* processor = find_processor(processor_id);
        if (processor == nullptr) {
            return nullptr;
        }
        const auto found = std::ranges::find_if(
            processor->type->ports, [port_name, direction](const PortDescription& port) {
                return port.direction == direction && port_name == port.name;
            });
        return found == processor->type->ports.end() ? nullptr : &*found;
    }

    // What a port that takes several connections calls the one an output feeds it, e.g. in a
    // Recorder's file: the name the user gave what the output gives, or else its processor's name
    // and its own, e.g. spike_detector_output.
    [[nodiscard]] std::string name_of_output(const OutputReference& output) const {
        const auto renamed = std::ranges::find(renamed_outputs, output, &RenamedOutput::output);
        return renamed == renamed_outputs.end() ? own_name_of_output(output) : renamed->name;
    }

    // What an output is called while the user has given it no name: its processor's name and its
    // own.
    [[nodiscard]] std::string own_name_of_output(const OutputReference& output) const {
        const GraphProcessor* processor = find_processor(output.processor);
        return std::format("{}_{}", processor == nullptr ? std::string() : processor->name,
                           output.port);
    }

    // Gives what an output gives a name of the user's. The output's own name takes the user's
    // away again.
    void rename_output(const OutputReference& output, std::string_view output_name) {
        std::erase_if(renamed_outputs,
                      [&output](const RenamedOutput& renamed) { return renamed.output == output; });
        if (output_name != own_name_of_output(output)) {
            renamed_outputs.push_back({.output = output, .name = std::string(output_name)});
        }
    }

    // Whether another output of the pipeline has the name this one has. Two of one name can't be
    // told apart in what processors make of them, e.g. a Recorder's file.
    [[nodiscard]] bool is_output_name_shared(const OutputReference& output) const {
        const std::string output_name = name_of_output(output);
        return std::ranges::any_of(processors, [&](const GraphProcessor& processor) {
            return std::ranges::any_of(processor.type->ports, [&](const PortDescription& port) {
                const OutputReference other{.processor = processor.id, .port = port.name};
                return port.direction == PortDirection::Output && other != output &&
                       name_of_output(other) == output_name;
            });
        });
    }

    // The connections into an input, in the order they were made. For a port that takes several,
    // a connection's place among them is its slot.
    [[nodiscard]] std::vector<const GraphConnection*> connections_into(
        const InputReference& input) const {
        std::vector<const GraphConnection*> found;
        for (const GraphConnection& connection : connections) {
            if (connection.input == input) {
                found.push_back(&connection);
            }
        }
        return found;
    }

    // The stream an output carries: the one its processor starts, or the one its processor takes
    // at its input, followed back through the processors that pass their input's stream on. None
    // for an output without samples, and while no processor that starts a stream is connected
    // before it, which is also so for processors that feed each other in a circle.
    [[nodiscard]] std::optional<GraphStream> stream_of_output(OutputReference output) const {
        for (std::size_t step = 0; step <= processors.size(); ++step) {
            const GraphProcessor* processor = find_processor(output.processor);
            const PortDescription* port =
                find_port(output.processor, output.port, PortDirection::Output);
            if (processor == nullptr || port == nullptr) {
                return std::nullopt;
            }
            if (port->stream == PortStream::Output) {
                return stream_started_by(*processor);
            }
            const GraphConnection* feeding = samples_connection_into(output.processor);
            if (port->stream != PortStream::Input || feeding == nullptr) {
                return std::nullopt;
            }
            output = feeding->output;
        }
        return std::nullopt;
    }

    // The stream a processor takes at its samples input, or none while it isn't known (see
    // stream_of_output).
    [[nodiscard]] std::optional<GraphStream> stream_taken_by(ProcessorId processor_id) const {
        const GraphConnection* feeding = samples_connection_into(processor_id);
        return feeding == nullptr ? std::nullopt : stream_of_output(feeding->output);
    }

    // Whether this output may be connected to this input, and if not, the first of the reasons in
    // ConnectionVerdict's order that holds. It compares kinds and, for events, the kind of event,
    // not yet a stream's channels and rate.
    [[nodiscard]] ConnectionVerdict connection_verdict(const OutputReference& output,
                                                       const InputReference& input) const {
        const PortDescription* output_port =
            find_port(output.processor, output.port, PortDirection::Output);
        const PortDescription* input_port =
            find_port(input.processor, input.port, PortDirection::Input);
        if (output_port == nullptr || input_port == nullptr) {
            return ConnectionVerdict::UnknownPort;
        }
        if (output.processor == input.processor) {
            return ConnectionVerdict::SameProcessor;
        }
        const bool is_same_kind =
            output_port->kind == input_port->kind ||
            (input_port->kind == PortKind::Any && output_port->kind != PortKind::State);
        if (!is_same_kind) {
            return ConnectionVerdict::DifferentKind;
        }
        // An output whose events are of a kind the list of processors doesn't name is not judged.
        const std::string_view event_kind = output_port->event_kind;
        if (output_port->kind == PortKind::Events && !event_kind.empty() &&
            !takes_event_kind(*input_port, event_kind)) {
            return ConnectionVerdict::EventKindNotTaken;
        }
        const bool is_already_there =
            std::ranges::any_of(connections, [&output, &input](const GraphConnection& connection) {
                return connection.output == output && connection.input == input;
            });
        if (is_already_there) {
            return ConnectionVerdict::AlreadyConnected;
        }
        const bool is_input_taken = std::ranges::any_of(
            connections,
            [&input](const GraphConnection& connection) { return connection.input == input; });
        if (is_input_taken && !input_port->has_slots) {
            return ConnectionVerdict::InputTaken;
        }
        return ConnectionVerdict::Fits;
    }

    [[nodiscard]] bool can_connect(const OutputReference& output,
                                   const InputReference& input) const {
        return connection_verdict(output, input) == ConnectionVerdict::Fits;
    }

    // Returns whether the connection was made.
    bool connect(const OutputReference& output, const InputReference& input) {
        if (!can_connect(output, input)) {
            return false;
        }
        connections.push_back({.output = output, .input = input, .ring_slot_count = std::nullopt});
        return true;
    }

    void disconnect(const InputReference& input) {
        std::erase_if(connections, [&input](const GraphConnection& connection) {
            return connection.input == input;
        });
    }

private:
    ProcessorId next_processor_id_ = 1;

    // The connection into a processor's samples input, by which it takes its stream, or nullptr
    // while none is connected.
    [[nodiscard]] const GraphConnection* samples_connection_into(ProcessorId processor_id) const {
        const auto feeding = std::ranges::find_if(
            connections, [this, processor_id](const GraphConnection& connection) {
                const PortDescription* input_port = find_port(
                    connection.input.processor, connection.input.port, PortDirection::Input);
                return connection.input.processor == processor_id && input_port != nullptr &&
                       input_port->stream == PortStream::Input;
            });
        return feeding == connections.end() ? nullptr : &*feeding;
    }

    // Where in a core's list a processor goes that is to stand in front of next_processor: the
    // end of the list when that is none or isn't in the list.
    [[nodiscard]] static std::vector<ProcessorId>::iterator position_in_front_of(
        std::vector<ProcessorId>& core_list, std::optional<ProcessorId> next_processor) {
        return next_processor.has_value() ? std::ranges::find(core_list, *next_processor)
                                          : core_list.end();
    }

    // The core with this number, added if the pipeline has none yet.
    GraphCore& core(int core_number) {
        const auto found = std::ranges::find(cores, core_number, &GraphCore::number);
        if (found != cores.end()) {
            return *found;
        }
        cores.push_back({.number = core_number, .is_realtime = true, .processors = {}});
        return cores.back();
    }

    [[nodiscard]] bool is_name_used(std::string_view candidate) const {
        return std::ranges::any_of(processors, [candidate](const GraphProcessor& processor) {
            return processor.name == candidate;
        });
    }

    // The type's file name without its folder and ending, e.g. ripple_detector, which is how the
    // hand-written pipelines name a processor; a number is added when that name is taken.
    [[nodiscard]] std::string unused_name(const ProcessorDescription& type) const {
        std::string_view stem = type.file;
        if (const std::size_t slash = stem.rfind('/'); slash != std::string_view::npos) {
            stem.remove_prefix(slash + 1);
        }
        if (const std::size_t dot = stem.rfind('.'); dot != std::string_view::npos) {
            stem.remove_suffix(stem.size() - dot);
        }
        std::string candidate{stem};
        for (int number = 2; is_name_used(candidate); ++number) {
            candidate = std::format("{}_{}", stem, number);
        }
        return candidate;
    }
};

// The first processor of a core, in the core's order, that needs a core of its own but shares this
// one, or none.
[[nodiscard]] inline const GraphProcessor* processor_without_its_own_core(
    const PipelineGraph& graph, const GraphCore& core) {
    std::vector<const GraphProcessor*> processors;
    for (const ProcessorId processor_id : core.processors) {
        if (const GraphProcessor* const processor = graph.find_processor(processor_id)) {
            processors.push_back(processor);
        }
    }
    if (processors.size() < 2) {
        return nullptr;
    }
    const auto needing_its_own_core = std::ranges::find_if(
        processors,
        [](const GraphProcessor* processor) { return processor->type->is_needing_its_own_core; });
    return needing_its_own_core == processors.end() ? nullptr : *needing_its_own_core;
}
