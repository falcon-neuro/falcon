// Tests the pipeline's writer and reader (src/ui/pipeline_designer/pipeline_writer.cpp and
// pipeline_reader.cpp) and the same of a filter's coefficients file (coefficients_file.cpp)
// without the UI: it builds graphs, writes them, reads texts, and holds each result against what is
// expected. It prints a line for each test and exits with 1 if one failed. run.py in this folder
// runs it.
#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include "all_processors.cpp"
#include "ui/pipeline_designer/coefficients_file.cpp"
#include "ui/pipeline_designer/pipeline_graph.cpp"
#include "ui/pipeline_designer/pipeline_reader.cpp"
#include "ui/pipeline_designer/pipeline_writer.cpp"
#include "ui/pipeline_designer/processor_list.cpp"

// The repository's folder, which run.py hands the program, for the tests that read the pipelines
// in it. Empty when the program is started without it.
inline std::filesystem::path repository_directory;

// What a file of the repository holds.
[[nodiscard]] inline std::string text_of_repository_file(const std::filesystem::path& path_in_it) {
    if (repository_directory.empty()) {
        throw std::logic_error(
            "the test reads a file of the repository, and the program wasn't "
            "given the repository's folder: run it with run.py");
    }
    std::ifstream file(repository_directory / path_in_it);
    if (!file) {
        throw std::logic_error(std::format("the test can't open {}", path_in_it.string()));
    }
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

// What a test found wrong, one text for each finding. A test that leaves it empty has passed.
using Failures = std::vector<std::string>;

// What the writer wrote, or its problem as one sentence, for a check on either.
[[nodiscard]] inline std::string text_or_problem_of(const WrittenText& written) {
    return written.has_value() ? *written : sentence_of(written.error());
}

inline void expect_equal_texts(Failures& failures, std::string_view what, std::string_view found,
                               std::string_view expected) {
    if (found != expected) {
        failures.push_back(
            std::format("{}:\n--- found ---\n{}\n--- expected ---\n{}", what, found, expected));
    }
}

inline void expect_text_holds(Failures& failures, std::string_view what, std::string_view text,
                              std::string_view part) {
    if (!text.contains(part)) {
        failures.push_back(std::format("{}: `{}` doesn't hold `{}`", what, text, part));
    }
}

[[nodiscard]] inline const ProcessorDescription& type_named(std::string_view type_name) {
    const auto* const type =
        std::ranges::find(ALL_PROCESSORS, type_name, &ProcessorDescription::name);
    if (type == ALL_PROCESSORS.end()) {
        throw std::logic_error(
            std::format("the test names a kind of processor, {}, that Falcon "
                        "doesn't have",
                        type_name));
    }
    return *type;
}

// A processor that a test's graph holds.
[[nodiscard]] inline GraphProcessor& processor_of(PipelineGraph& graph, ProcessorId processor_id) {
    GraphProcessor* processor = graph.find_processor(processor_id);
    if (processor == nullptr) {
        throw std::logic_error("the test names a processor that its graph doesn't hold");
    }
    return *processor;
}

[[nodiscard]] inline const GraphProcessor& processor_of(const PipelineGraph& graph,
                                                        ProcessorId processor_id) {
    const GraphProcessor* processor = graph.find_processor(processor_id);
    if (processor == nullptr) {
        throw std::logic_error("the test names a processor that its graph doesn't hold");
    }
    return *processor;
}

// What a new processor of a test's graph is: its kind, its name and its core.
struct NewProcessor {
    std::string_view type_name;
    std::string_view name;
    int core_number = 1;
};

// Adds a processor at the end of its core's list.
inline ProcessorId add_named(PipelineGraph& graph, const NewProcessor& new_processor) {
    const ProcessorId processor_id =
        graph.add_processor(type_named(new_processor.type_name),
                            {.core_number = new_processor.core_number, .next_processor = {}});
    processor_of(graph, processor_id).name = std::string(new_processor.name);
    return processor_id;
}

// One option of a processor with the value to give it, as written.
struct OptionValue {
    std::string_view option_name;
    std::string_view value;
};

inline void set_option(PipelineGraph& graph, ProcessorId processor_id,
                       const OptionValue& option_value) {
    GraphProcessor& processor = processor_of(graph, processor_id);
    const auto option = std::ranges::find(processor.type->options, option_value.option_name,
                                          &OptionDescription::name);
    if (option == processor.type->options.end()) {
        throw std::logic_error(std::format("the test names an option, {}, that a {} doesn't have",
                                           option_value.option_name, processor.type->name));
    }
    const auto option_index =
        static_cast<std::size_t>(std::ranges::distance(processor.type->options.begin(), option));
    processor.option_values.at(option_index) = std::string(option_value.value);
}

// Connects a processor's port named output to another's port named input.
inline void connect_output_to_input(PipelineGraph& graph, ProcessorId writer, ProcessorId reader) {
    if (!graph.connect({.processor = writer, .port = "output"},
                       {.processor = reader, .port = "input"})) {
        throw std::logic_error("the test makes a connection that the graph doesn't take");
    }
}

// Connects a processor's port named output to a port of another that takes several connections.
inline void connect_output_to_slots(PipelineGraph& graph, ProcessorId writer, ProcessorId reader,
                                    std::string_view port_name) {
    if (!graph.connect({.processor = writer, .port = "output"},
                       {.processor = reader, .port = std::string(port_name)})) {
        throw std::logic_error("the test makes a connection that the graph doesn't take");
    }
}

// Gives what a processor's port named output gives a name of the test's own.
inline void rename_output(PipelineGraph& graph, ProcessorId processor_id, std::string_view name) {
    graph.renamed_outputs.push_back({
        .output = {.processor = processor_id, .port = "output"},
        .name = std::string(name),
    });
}

// Adds an EventLogger on the processor's core that reads the processor's port named output: a
// graph is written only when every output is read.
inline void add_logger_of(PipelineGraph& graph, ProcessorId processor_id) {
    const GraphProcessor& processor = processor_of(graph, processor_id);
    const std::string logger_name = std::format("{}_logger", processor.name);
    const ProcessorId logger = add_named(graph, {
                                                    .type_name = "EventLogger",
                                                    .name = logger_name,
                                                    .core_number = processor.core_number,
                                                });
    connect_output_to_slots(graph, processor_id, logger, "inputs");
}

// Which slot a connection is, as a text, for a connection into a port that takes several; empty
// for any other connection.
[[nodiscard]] inline std::string slot_text_of(const PipelineGraph& graph,
                                              const GraphConnection& connection) {
    const PortDescription* input_port =
        graph.find_port(connection.input.processor, connection.input.port, PortDirection::Input);
    if (input_port == nullptr || !input_port->has_slots) {
        return {};
    }
    const std::vector<const GraphConnection*> connections_of_port =
        graph.connections_into(connection.input);
    return std::format(", slot {}",
                       std::ranges::distance(connections_of_port.begin(),
                                             std::ranges::find(connections_of_port, &connection)));
}

// A graph as a text that names everything it holds, with processors by their names, so that two
// graphs can be held against each other and a difference be read. Its lines are sorted: the order
// in which a graph came to hold its cores, processors and connections says nothing. The order of
// a core's list does, and is kept; so does a connection's place among those of a port that takes
// several, which is its slot and is named.
[[nodiscard]] inline std::string described(const PipelineGraph& graph) {
    std::vector<std::string> lines;
    for (const GraphCore& core : graph.cores) {
        std::string line = std::format("core {} ({}):", core.number,
                                       core.is_realtime ? "realtime" : "not realtime");
        for (const ProcessorId processor_id : core.processors) {
            line += std::format(" {}", processor_of(graph, processor_id).name);
        }
        lines.push_back(line);
    }
    for (const GraphProcessor& processor : graph.processors) {
        std::string line = std::format("processor {}: a {} on core {}, options", processor.name,
                                       processor.type->name, processor.core_number);
        for (const std::string& option_value : processor.option_values) {
            line += std::format(" [{}]", option_value);
        }
        if (const std::optional<GraphStream> stream = stream_started_by(processor)) {
            line += std::format(", stream of {} channels at {} Hz", stream->channel_count,
                                stream->rate);
        }
        lines.push_back(line);
    }
    for (const GraphConnection& connection : graph.connections) {
        lines.push_back(std::format(
            "connection: {}.{} to {}.{}{}{}", processor_of(graph, connection.output.processor).name,
            connection.output.port, processor_of(graph, connection.input.processor).name,
            connection.input.port, slot_text_of(graph, connection),
            connection.ring_slot_count.has_value()
                ? std::format(", ring of {} slots", connection.ring_slot_count.value_or(0))
                : std::string()));
    }
    for (const RenamedOutput& renamed : graph.renamed_outputs) {
        lines.push_back(std::format("output {}.{} is named {}",
                                    processor_of(graph, renamed.output.processor).name,
                                    renamed.output.port, renamed.name));
    }
    std::ranges::sort(lines);
    std::string text = std::format("name: {}\ndescription: {}\n", graph.name, graph.description);
    for (const std::string& line : lines) {
        text += line + "\n";
    }
    return text;
}

// The pipeline of src/pipelines/monotonous_event_pipeline.cpp as a graph: a SignalGenerator on
// core 1, whose stream a ring carries to an EventGenerator on core 2, whose events a ring carries
// to an EventLogger on core 3.
[[nodiscard]] inline PipelineGraph monotonous_event_graph() {
    PipelineGraph graph;
    graph.name = "Monotonous event";
    graph.description = "An EventGenerator's events, logged one by one.";
    const ProcessorId signal_generator = add_named(
        graph, {.type_name = "SignalGenerator", .name = "signal_generator", .core_number = 1});
    const ProcessorId generator = add_named(
        graph, {.type_name = "EventGenerator", .name = "dummy_generator", .core_number = 2});
    const ProcessorId logger =
        add_named(graph, {.type_name = "EventLogger", .name = "example_logger", .core_number = 3});
    set_option(graph, generator, {.option_name = "rate", .value = "4"});
    connect_output_to_input(graph, signal_generator, generator);
    connect_output_to_slots(graph, generator, logger, "inputs");
    return graph;
}

// What the writer writes of monotonous_event_graph(), after its header.
inline constexpr std::string_view MONOTONOUS_EVENT_CODE = R"(#include "core/engine.cpp"
#include "processors/event_generator.cpp"
#include "processors/event_logger.cpp"
#include "processors/signal_generator.cpp"

using SignalGeneratorStream = StreamInfo<32, 30000.0, float>;

SampleRing<SignalGeneratorStream, 64> signal_generator_output_ring_to_core2{"signal_generator_output_ring_to_core2"};
EventRing<ScheduledEvent, 1, 64> dummy_generator_output_ring_to_core3{"dummy_generator_output_ring_to_core3"};

void core1() {
    SignalGenerator<SignalGeneratorStream, {.first_channel = 0, .last_channel = 31, .sampling_rate = 30000, .waveform = Waveform::Sine, .frequency = 10, .amplitude = 100, .phase_step_per_channel = 1, .lfp_frequency = 0, .lfp_amplitude = 0, .ripple_frequency = 180, .ripple_burst_duration_milliseconds = 80, .ripple_background_amplitude = 10, .minimum_busy_spin_microseconds = 10}> signal_generator{"signal_generator"};

    while (next_pass()) {
        signal_generator.process({.output = signal_generator_output_ring_to_core2});
    }
}

void core2() {
    EventGenerator<SignalGeneratorStream, {.rate = 4}> dummy_generator{"dummy_generator"};

    while (next_pass()) {
        dummy_generator.process({.input = signal_generator_output_ring_to_core2, .output = dummy_generator_output_ring_to_core3});
    }
}

void core3() {
    EventLogger<Slots<Slot<"dummy_generator_output", EventBuffer<ScheduledEvent, 1>>>, {.style = LoggingStyle::EveryEvent}> example_logger{"example_logger"};

    while (next_pass()) {
        example_logger.process({.inputs = {dummy_generator_output_ring_to_core3}});
    }
}

int main(int argument_count, char** arguments) {
    return run_on_cores(argument_count, arguments, {
        {.core_number = 1, .entry_point = core1},
        {.core_number = 2, .entry_point = core2},
        {.core_number = 3, .entry_point = core3},
    });
}
)";

// The same pipeline as a person wrote it for an engine that takes a run's name: without a header,
// with comments, a layout and names of its own, and options left out.
inline constexpr std::string_view MONOTONOUS_EVENT_BY_HAND =
    R"(// EventGenerator emits an event 4 times a second, EventLogger logs each one.
#include "../core/engine.cpp"
#include "../processors/event_generator.cpp"
#include "../processors/event_logger.cpp"
#include "../processors/signal_generator.cpp"

using Signal = StreamInfo<32, 30000.0, float>;

// Connections
SampleRing<Signal, 64> signal_to_dummy_generator{"signal_to_dummy_generator"};
EventRing<ScheduledEvent, 1, 64> dummy_generator_to_example_logger_events{
    "dummy_generator_to_example_logger_events"};

void first_core() {
    SignalGenerator<Signal, {}> signal_generator{"signal_generator"};

    while (next_pass()) {
        signal_generator.process({.output = signal_to_dummy_generator});
    }
}

void second_core() {
    EventGenerator<Signal, {.rate = 4}> dummy_generator{"dummy_generator"};

    while (next_pass()) {
        dummy_generator.process({.input = signal_to_dummy_generator,
                                 .output = dummy_generator_to_example_logger_events});
    }
}

void third_core() {
    EventLogger<Slots<Slot<"dummy_generator_output", EventBuffer<ScheduledEvent, 1>>>>
        example_logger{"example_logger"};

    while (next_pass()) {
        example_logger.process({
            .inputs = {dummy_generator_to_example_logger_events},  /* the one event */
        });
    }
}

int main() {
    return run_on_cores("monotonous_event", {{.core_number = 1, .entry_point = first_core},
                                             {.core_number = 2, .entry_point = second_core},
                                             {.core_number = 3, .entry_point = third_core}});
}
)";

[[nodiscard]] inline std::string header_of_monotonous_event() {
    return std::format(
        "// falcon-pipeline-header-start\n"
        "// Name: Monotonous event\n"
        "// Description: An EventGenerator's events, logged one by one.\n"
        "// Generated by Falcon: {}\n"
        "// falcon-pipeline-header-end\n",
        VERSION_OF_THIS_FALCON);
}

// The pipeline of src/pipelines/spike_detector_pipeline.cpp as a graph: a SignalGenerator on core
// 4, whose stream a ring carries to a SpikeDetector on core 5, which an EventLogger reads there.
// It has no name and no description.
[[nodiscard]] inline PipelineGraph spike_detector_graph() {
    PipelineGraph graph;
    const ProcessorId generator = add_named(
        graph, {.type_name = "SignalGenerator", .name = "signal_generator", .core_number = 4});
    const ProcessorId detector = add_named(
        graph, {.type_name = "SpikeDetector", .name = "spike_detector", .core_number = 5});
    const ProcessorId logger =
        add_named(graph, {.type_name = "EventLogger", .name = "example_logger", .core_number = 5});
    set_option(graph, generator, {.option_name = "waveform", .value = "Waveform::Square"});
    set_option(graph, generator, {.option_name = "frequency", .value = "5"});
    set_option(graph, detector, {.option_name = "threshold", .value = "-70"});
    connect_output_to_input(graph, generator, detector);
    connect_output_to_slots(graph, detector, logger, "inputs");
    return graph;
}

// A signal and its spikes, recorded: a SignalGenerator on core 4, a SpikeDetector on core 5, and
// on core 8, which isn't realtime, a Capture that takes the signal as its first connection and
// the spikes as its second.
[[nodiscard]] inline PipelineGraph spike_recording_graph() {
    PipelineGraph graph;
    const ProcessorId generator = add_named(
        graph, {.type_name = "SignalGenerator", .name = "signal_generator", .core_number = 4});
    const ProcessorId detector = add_named(
        graph, {.type_name = "SpikeDetector", .name = "spike_detector", .core_number = 5});
    const ProcessorId capture =
        add_named(graph, {.type_name = "Capture", .name = "capture", .core_number = 8});
    for (GraphCore& core : graph.cores) {
        if (core.number == 8) {
            core.is_realtime = false;
        }
    }
    connect_output_to_input(graph, generator, detector);
    connect_output_to_slots(graph, generator, capture, "inputs");
    connect_output_to_slots(graph, detector, capture, "inputs");
    return graph;
}

// What the writer writes of spike_detector_graph(), after its header. Every option of the
// SignalGenerator is named, so a default that changes in its source changes this text.
inline constexpr std::string_view SPIKE_DETECTOR_CODE = R"(#include "core/engine.cpp"
#include "processors/event_logger.cpp"
#include "processors/signal_generator.cpp"
#include "processors/spike_detector.cpp"

using SignalGeneratorStream = StreamInfo<32, 30000.0, float>;

SampleRing<SignalGeneratorStream, 64> signal_generator_output_ring_to_core5{"signal_generator_output_ring_to_core5"};

void core4() {
    SignalGenerator<SignalGeneratorStream, {.first_channel = 0, .last_channel = 31, .sampling_rate = 30000, .waveform = Waveform::Square, .frequency = 5, .amplitude = 100, .phase_step_per_channel = 1, .lfp_frequency = 0, .lfp_amplitude = 0, .ripple_frequency = 180, .ripple_burst_duration_milliseconds = 80, .ripple_background_amplitude = 10, .minimum_busy_spin_microseconds = 10}> signal_generator{"signal_generator"};

    while (next_pass()) {
        signal_generator.process({.output = signal_generator_output_ring_to_core5});
    }
}

void core5() {
    SpikeDetector<SignalGeneratorStream, {.threshold = -70}> spike_detector{"spike_detector"};
    EventLogger<Slots<Slot<"spike_detector_output", EventBuffer<Spikes<SignalGeneratorStream>, 1>>>, {.style = LoggingStyle::EveryEvent}> example_logger{"example_logger"};

    EventBuffer<Spikes<SignalGeneratorStream>, 1> spike_detector_output_buffer;

    while (next_pass()) {
        spike_detector.process({.input = signal_generator_output_ring_to_core5, .output = spike_detector_output_buffer});
        example_logger.process({.inputs = {spike_detector_output_buffer}});
    }
}

int main(int argument_count, char** arguments) {
    return run_on_cores(argument_count, arguments, {
        {.core_number = 4, .entry_point = core4},
        {.core_number = 5, .entry_point = core5},
    });
}
)";

// The same pipeline as src/pipelines/spike_detector_pipeline.cpp has it, written by hand: a
// stream, a ring and functions with names of their own, comments, and options left out.
inline constexpr std::string_view SPIKE_DETECTOR_BY_HAND =
    R"(// Spike detector pipeline: SignalGenerator -> ring -> SpikeDetector -> EventLogger, with no filter.
#include "../core/engine.cpp"
#include "../processors/event_logger.cpp"
#include "../processors/signal_generator.cpp"
#include "../processors/spike_detector.cpp"

using TestStream = StreamInfo<32, 30000.0, float>;

// Connections between cores
SampleRing<TestStream, 64> signal_generator_to_spike_detector_sample_ring{
    "signal_generator_to_spike_detector_sample_ring"};

void core1() {
    // Processors
    SignalGenerator<TestStream, {.waveform = Waveform::Square, .frequency = 5, .amplitude = 100}>
        signal_generator{"signal_generator"};

    while (next_pass()) {
        signal_generator.process({.output = signal_generator_to_spike_detector_sample_ring});
    }
}

void core2() {
    // Processors
    SpikeDetector<TestStream, {.threshold = -70}> spike_detector{"spike_detector"};
    EventLogger<Slots<Slot<"spike_detector_output", EventBuffer<Spikes<TestStream>, 1>>>>
        example_logger{"example_logger"};

    // Connections
    EventBuffer<Spikes<TestStream>, 1> spike_detector_to_example_logger_event_buffer;

    while (next_pass()) {
        spike_detector.process({
            .input = signal_generator_to_spike_detector_sample_ring,
            .output = spike_detector_to_example_logger_event_buffer,
        });
        example_logger.process({.inputs = {spike_detector_to_example_logger_event_buffer}});
    }
}

int main(int argument_count, char** arguments) {
    return run_on_cores(argument_count, arguments,
                        {
                            {.core_number = 4, .entry_point = core1},
                            {.core_number = 5, .entry_point = core2},
                        });
}
)";

// The header that the writer gives a pipeline without a name and a description.
[[nodiscard]] inline std::string header_without_name() {
    return std::format(
        "// falcon-pipeline-header-start\n"
        "// Name: \n"
        "// Description: \n"
        "// Generated by Falcon: {}\n"
        "// falcon-pipeline-header-end\n",
        VERSION_OF_THIS_FALCON);
}

// A text with every run of line breaks and spaces in its code made one space. The lines that
// start with // or # stay lines of their own, since a comment and an include end with their line.
[[nodiscard]] inline std::string on_one_line(std::string_view text) {
    std::string squeezed;
    std::size_t position = 0;
    while (position < text.size()) {
        const std::size_t line_end = line_end_from(text, position);
        const std::string_view line =
            without_spaces_around(text.substr(position, line_end - position));
        if (line.starts_with("//") || line.starts_with('#')) {
            squeezed += std::format("\n{}\n", line);
        } else if (!line.empty()) {
            squeezed += std::format("{} ", line);
        }
        position = line_end + 1;
    }
    return squeezed;
}

// The reason a text isn't read, or "it was read" for a text that is.
[[nodiscard]] inline std::string refusal_of_text(std::string_view text) {
    const ReadPipeline read = read_pipeline(text, ALL_PROCESSORS);
    return read.has_value() ? std::string("it was read") : read.error();
}

// The reason a graph isn't written, or "it was written" for a graph that is.
[[nodiscard]] inline std::string refusal_of_graph(const PipelineGraph& graph) {
    const WrittenText written = write_pipeline(graph);
    return written.has_value() ? std::string("it was written") : sentence_of(written.error());
}

// A part of a text, and what is to stand in its place.
struct Replacement {
    std::string_view part;
    std::string_view with;
};

// A text with one part of it replaced.
[[nodiscard]] inline std::string replaced_in(std::string_view text,
                                             const Replacement& replacement) {
    std::string result{text};
    const std::size_t part_position = result.find(replacement.part);
    if (part_position == std::string::npos) {
        throw std::logic_error(
            std::format("the test replaces `{}`, which the text doesn't hold", replacement.part));
    }
    result.replace(part_position, replacement.part.size(), replacement.with);
    return result;
}

// What a graph gives when it is written, read back, and described; or why that didn't work.
[[nodiscard]] inline std::string described_after_round_trip(const PipelineGraph& graph) {
    const WrittenText written = write_pipeline(graph);
    if (!written.has_value()) {
        return std::format("the graph wasn't written: {}", sentence_of(written.error()));
    }
    const ReadPipeline read = read_pipeline(*written, ALL_PROCESSORS);
    return read.has_value() ? described(*read)
                            : std::format("what was written wasn't read: {}", read.error());
}

inline void test_writer_writes_the_monotonous_event_pipeline(Failures& failures) {
    const WrittenText written = write_pipeline(monotonous_event_graph());
    if (!written.has_value()) {
        failures.push_back(
            std::format("the graph wasn't written: {}", sentence_of(written.error())));
        return;
    }
    expect_equal_texts(failures, "the text that was written", *written,
                       header_of_monotonous_event() + std::string(MONOTONOUS_EVENT_CODE));
}

inline void test_reader_reads_back_what_the_writer_wrote(Failures& failures) {
    const PipelineGraph graph = monotonous_event_graph();
    const WrittenText written = write_pipeline(graph);
    if (!written.has_value()) {
        failures.push_back(
            std::format("the graph wasn't written: {}", sentence_of(written.error())));
        return;
    }
    const ReadPipeline read = read_pipeline(*written, ALL_PROCESSORS);
    if (!read.has_value()) {
        failures.push_back(std::format("what was written wasn't read: {}", read.error()));
        return;
    }
    expect_equal_texts(failures, "the graph that was read back", described(*read),
                       described(graph));
    const WrittenText written_again = write_pipeline(*read);
    expect_equal_texts(failures, "the text written from the graph that was read back",
                       text_or_problem_of(written_again), *written);
}

inline void test_reader_ignores_the_layout(Failures& failures) {
    const PipelineGraph graph = monotonous_event_graph();
    const std::string text =
        on_one_line(header_of_monotonous_event() + std::string(MONOTONOUS_EVENT_CODE));
    const ReadPipeline read = read_pipeline(text, ALL_PROCESSORS);
    if (!read.has_value()) {
        failures.push_back(std::format("the text on one line wasn't read: {}", read.error()));
        return;
    }
    expect_equal_texts(failures, "the graph read from one line", described(*read),
                       described(graph));
}

inline void test_reader_reads_a_pipeline_written_by_hand(Failures& failures) {
    const ReadPipeline read = read_pipeline(MONOTONOUS_EVENT_BY_HAND, ALL_PROCESSORS);
    if (!read.has_value()) {
        failures.push_back(std::format("the hand-written text wasn't read: {}", read.error()));
        return;
    }
    // No header, so no name and no description; the logger's option has its default.
    PipelineGraph expected = monotonous_event_graph();
    expected.name = "";
    expected.description = "";
    expect_equal_texts(failures, "the graph read from the hand-written text", described(*read),
                       described(expected));
}

inline void test_reader_takes_a_core_that_is_not_realtime(Failures& failures) {
    const std::string text =
        replaced_in(MONOTONOUS_EVENT_CODE,
                    {
                        .part = "{.core_number = 1, .entry_point = core1}",
                        .with = "{.core_number = 8, .entry_point = core1, .is_realtime = false}",
                    });
    const ReadPipeline read = read_pipeline(text, ALL_PROCESSORS);
    if (!read.has_value()) {
        failures.push_back(std::format("the text wasn't read: {}", read.error()));
        return;
    }
    expect_text_holds(failures, "the graph that was read", described(*read),
                      "core 8 (not realtime): signal_generator\n");
    const WrittenText written = write_pipeline(*read);
    expect_text_holds(failures, "the text written from it", text_or_problem_of(written),
                      "{.core_number = 8, .entry_point = core8, .is_realtime = false},");
}

inline void test_writer_writes_a_stream_and_a_ring_between_two_cores(Failures& failures) {
    const WrittenText written = write_pipeline(spike_detector_graph());
    if (!written.has_value()) {
        failures.push_back(
            std::format("the graph wasn't written: {}", sentence_of(written.error())));
        return;
    }
    expect_equal_texts(failures, "the text that was written", *written,
                       header_without_name() + std::string(SPIKE_DETECTOR_CODE));
}

inline void test_reader_reads_back_a_stream_and_a_ring(Failures& failures) {
    const PipelineGraph graph = spike_detector_graph();
    expect_equal_texts(failures, "the graph that was read back", described_after_round_trip(graph),
                       described(graph));
    const ReadPipeline read =
        read_pipeline(header_without_name() + std::string(SPIKE_DETECTOR_CODE), ALL_PROCESSORS);
    if (!read.has_value()) {
        failures.push_back(std::format("the text wasn't read: {}", read.error()));
        return;
    }
    const WrittenText written_again = write_pipeline(*read);
    expect_equal_texts(failures, "the text written from the graph that was read",
                       text_or_problem_of(written_again),
                       header_without_name() + std::string(SPIKE_DETECTOR_CODE));
}

inline void test_reader_reads_a_stream_and_a_ring_written_by_hand(Failures& failures) {
    const ReadPipeline read = read_pipeline(SPIKE_DETECTOR_BY_HAND, ALL_PROCESSORS);
    if (!read.has_value()) {
        failures.push_back(std::format("the hand-written text wasn't read: {}", read.error()));
        return;
    }
    expect_equal_texts(failures, "the graph read from the hand-written text", described(*read),
                       described(spike_detector_graph()));
}

inline void test_ring_keeps_the_slots_that_the_user_set(Failures& failures) {
    PipelineGraph graph = spike_detector_graph();
    graph.connections.front().ring_slot_count = 512;
    const WrittenText written = write_pipeline(graph);
    expect_text_holds(
        failures, "the text that was written", text_or_problem_of(written),
        "SampleRing<SignalGeneratorStream, 512> signal_generator_output_ring_to_core5");
    expect_equal_texts(failures, "the graph that was read back", described_after_round_trip(graph),
                       described(graph));
    expect_text_holds(failures, "the graph's description", described(graph),
                      "signal_generator.output to spike_detector.input, ring of 512 slots");
}

inline void test_ring_to_a_core_that_is_not_realtime_has_more_slots(Failures& failures) {
    PipelineGraph graph = spike_detector_graph();
    for (GraphCore& core : graph.cores) {
        if (core.number == 5) {
            core.is_realtime = false;
        }
    }
    const WrittenText written = write_pipeline(graph);
    expect_text_holds(
        failures, "the text that was written", text_or_problem_of(written),
        "SampleRing<SignalGeneratorStream, 16384> signal_generator_output_ring_to_core5");
    // The connection holds no number of slots of its own, before and after.
    expect_equal_texts(failures, "the graph that was read back", described_after_round_trip(graph),
                       described(graph));
}

inline void test_buffer_that_also_feeds_a_ring(Failures& failures) {
    PipelineGraph graph;
    const ProcessorId generator = add_named(
        graph, {.type_name = "SignalGenerator", .name = "signal_generator", .core_number = 3});
    const ProcessorId filter =
        add_named(graph, {.type_name = "FirFilter", .name = "fir_filter", .core_number = 4});
    const ProcessorId near_detector =
        add_named(graph, {.type_name = "SpikeDetector", .name = "near_detector", .core_number = 4});
    const ProcessorId far_detector =
        add_named(graph, {.type_name = "SpikeDetector", .name = "far_detector", .core_number = 5});
    set_option(graph, filter, {.option_name = "design_rate", .value = "30000.0"});
    set_option(graph, filter, {.option_name = "taps", .value = "{0.5, 0.5}"});
    connect_output_to_input(graph, generator, filter);
    connect_output_to_input(graph, filter, near_detector);
    connect_output_to_input(graph, filter, far_detector);
    add_logger_of(graph, near_detector);
    add_logger_of(graph, far_detector);
    const WrittenText written = write_pipeline(graph);
    const std::string text = text_or_problem_of(written);
    expect_text_holds(failures, "the buffer's declaration", text,
                      "    SampleBuffer<SignalGeneratorStream> fir_filter_output_buffer"
                      "{fir_filter_output_ring_to_core5};\n");
    expect_text_holds(failures, "the writer's call", text,
                      "fir_filter.process({.input = signal_generator_output_ring_to_core4, "
                      ".output = fir_filter_output_buffer});");
    expect_text_holds(failures, "the call of the reader on the same core", text,
                      "near_detector.process({.input = fir_filter_output_buffer, ");
    expect_text_holds(failures, "the call of the reader on the other core", text,
                      "far_detector.process({.input = fir_filter_output_ring_to_core5, ");
    expect_equal_texts(failures, "the graph that was read back", described_after_round_trip(graph),
                       described(graph));
}

inline void test_list_is_split_into_its_elements(Failures& failures) {
    const auto elements_as_text = [](std::string_view value, bool is_element_braced) {
        const std::optional<std::vector<std::string>> elements =
            list_elements_of(value, is_element_braced);
        if (!elements.has_value()) {
            return std::string("no list");
        }
        std::string text = std::format("{}:", elements.value_or(std::vector<std::string>{}).size());
        for (const std::string& element : elements.value_or(std::vector<std::string>{})) {
            text += std::format(" [{}]", element);
        }
        return text;
    };
    expect_equal_texts(failures, "two numbers", elements_as_text("{0.5, 0.5}", false),
                       "2: [0.5] [0.5]");
    expect_equal_texts(failures, "two numbers in doubled braces",
                       elements_as_text("{{0.5, 0.5}}", false), "2: [0.5] [0.5]");
    expect_equal_texts(failures, "one number", elements_as_text("{1.0}", false), "1: [1.0]");
    expect_equal_texts(failures, "no element", elements_as_text("{}", false), "0:");
    expect_equal_texts(failures, "two texts, one with a comma",
                       elements_as_text(R"({"left, right", "middle"})", false),
                       R"(2: ["left, right"] ["middle"])");
    expect_equal_texts(failures, "two structs in doubled braces",
                       elements_as_text("{{{.b0 = 1}, {.b0 = 2}}}", true),
                       "2: [{.b0 = 1}] [{.b0 = 2}]");
    expect_equal_texts(failures, "two structs", elements_as_text("{{.b0 = 1}, {.b0 = 2}}", true),
                       "2: [{.b0 = 1}] [{.b0 = 2}]");
    expect_equal_texts(failures, "one struct", elements_as_text("{{.b0 = 1, .b1 = 2}}", true),
                       "1: [{.b0 = 1, .b1 = 2}]");
    expect_equal_texts(failures, "one struct in doubled braces",
                       elements_as_text("{{{.b0 = 1, .b1 = 2}}}", true), "1: [{.b0 = 1, .b1 = 2}]");
    expect_equal_texts(failures, "a value that is no list", elements_as_text("0.5", false),
                       "no list");
    expect_equal_texts(
        failures, "a list laid out over lines",
        on_one_line_plainly("{\n    {\n        .b0 = 1.0,\n        .b1 = 2.0,\n    },\n}"),
        "{{.b0 = 1.0, .b1 = 2.0}}");
}

inline void test_writer_writes_a_filter_with_its_list(Failures& failures) {
    PipelineGraph graph;
    const ProcessorId generator = add_named(
        graph, {.type_name = "SignalGenerator", .name = "signal_generator", .core_number = 4});
    const ProcessorId filter =
        add_named(graph, {.type_name = "FirFilter", .name = "fir_filter", .core_number = 5});
    const ProcessorId detector = add_named(
        graph, {.type_name = "SpikeDetector", .name = "spike_detector", .core_number = 5});
    set_option(graph, filter, {.option_name = "design_rate", .value = "30000.0"});
    set_option(graph, filter, {.option_name = "taps", .value = "{0.5, 0.5}"});
    connect_output_to_input(graph, generator, filter);
    connect_output_to_input(graph, filter, detector);
    add_logger_of(graph, detector);
    const WrittenText written = write_pipeline(graph);
    expect_text_holds(failures, "the filter's declaration", text_or_problem_of(written),
                      "    FirFilter<SignalGeneratorStream, FirFilterOptions<2>{.design_rate = "
                      "30000.0, .taps = {{0.5, 0.5}}}> fir_filter{\"fir_filter\"};\n");
    expect_equal_texts(failures, "the graph that was read back", described_after_round_trip(graph),
                       described(graph));
}

inline void test_reader_reads_a_filter_written_by_hand(Failures& failures) {
    const ReadPipeline read =
        read_pipeline(text_of_repository_file("src/pipelines/filtered_spike_detector_pipeline.cpp"),
                      ALL_PROCESSORS);
    if (!read.has_value()) {
        failures.push_back(std::format("the pipeline wasn't read: {}", read.error()));
        return;
    }
    constexpr std::string_view sections =
        "{.b0 = 1.0, .b1 = 2.0, .b2 = 1.0, .a1 = -0.4116456379943422, .a2 = 0.1208387236075018}, "
        "{.b0 = 1.0, .b1 = -2.0, .b2 = 1.0, .a1 = -1.888701220483925, .a2 = 0.8929613419279413}";
    expect_text_holds(failures, "the filter as the graph holds it", described(*read),
                      std::format("processor ap_filter: a IirFilter on core 5, options [30000.0] "
                                  "[0.175014382674721] [{{{}}}]",
                                  sections));
    const WrittenText written = write_pipeline(*read);
    expect_text_holds(
        failures, "the filter as it is written again", text_or_problem_of(written),
        std::format("IirFilter<SignalGeneratorStream, IirFilterOptions<2>{{.design_rate = 30000.0, "
                    ".gain = 0.175014382674721, .sections = {{{{{}}}}}}}> ap_filter",
                    sections));
}

// A pipeline of the repository, and why the reader refuses it; an empty reason for one it reads.
inline void test_writer_writes_a_capture_with_its_slots(Failures& failures) {
    const PipelineGraph graph = spike_recording_graph();
    const WrittenText written = write_pipeline(graph);
    const std::string text = text_or_problem_of(written);
    expect_text_holds(
        failures, "the capture's declaration", text,
        "    Capture<Slots<Slot<\"signal_generator_output\", "
        "SampleBuffer<SignalGeneratorStream>>, "
        "Slot<\"spike_detector_output\", EventBuffer<Spikes<SignalGeneratorStream>, 1>>>, "
        "{.file_name = \"recording\", .file_type = FileType::Bin}> capture{\"capture\"};\n");
    expect_text_holds(failures, "the capture's call", text,
                      "        capture.process({.inputs = {signal_generator_output_ring_to_core8, "
                      "spike_detector_output_ring_to_core8}});\n");
    expect_equal_texts(failures, "the graph that was read back", described_after_round_trip(graph),
                       described(graph));
    expect_text_holds(failures, "the graph's description", described(graph),
                      "connection: spike_detector.output to capture.inputs, slot 1\n");

    PipelineGraph with_nothing_connected;
    add_named(with_nothing_connected, {.type_name = "Capture", .name = "capture"});
    const WrittenText written_unconnected = write_pipeline(with_nothing_connected);
    const std::string unconnected_text = text_or_problem_of(written_unconnected);
    expect_text_holds(failures, "a capture with nothing connected", unconnected_text,
                      "    Capture<Slots<>, {.file_name = \"recording\", .file_type = "
                      "FileType::Bin}> capture{\"capture\"};\n");
    expect_text_holds(failures, "its call", unconnected_text, "        capture.process({});\n");
    expect_equal_texts(failures, "the unconnected graph that was read back",
                       described_after_round_trip(with_nothing_connected),
                       described(with_nothing_connected));
}

inline void test_slots_keep_their_order(Failures& failures) {
    // The capture's first connection comes through a ring and its second from a buffer of its
    // own core, which the reader connects in the other order.
    PipelineGraph graph;
    const ProcessorId generator = add_named(
        graph, {.type_name = "SignalGenerator", .name = "signal_generator", .core_number = 4});
    const ProcessorId detector = add_named(
        graph, {.type_name = "SpikeDetector", .name = "spike_detector", .core_number = 8});
    const ProcessorId capture =
        add_named(graph, {.type_name = "Capture", .name = "capture", .core_number = 8});
    connect_output_to_input(graph, generator, detector);
    connect_output_to_slots(graph, generator, capture, "inputs");
    connect_output_to_slots(graph, detector, capture, "inputs");
    const WrittenText written = write_pipeline(graph);
    expect_text_holds(failures, "the capture's call", text_or_problem_of(written),
                      "capture.process({.inputs = {signal_generator_output_ring_to_core8, "
                      "spike_detector_output_buffer}});");
    expect_equal_texts(failures, "the graph that was read back", described_after_round_trip(graph),
                       described(graph));
    expect_text_holds(failures, "the graph's description", described(graph),
                      "connection: signal_generator.output to capture.inputs, slot 0\n");
}

inline void test_reader_keeps_a_slot_name_of_its_own(Failures& failures) {
    const WrittenText written = write_pipeline(spike_recording_graph());
    const ReadPipeline read = read_pipeline(
        replaced_in(text_or_problem_of(written),
                    {.part = "Slot<\"spike_detector_output\", ", .with = "Slot<\"spikes\", "}),
        ALL_PROCESSORS);
    if (!read.has_value()) {
        failures.push_back(std::format("the text wasn't read: {}", read.error()));
        return;
    }
    expect_text_holds(failures, "the graph that was read", described(*read),
                      "output spike_detector.output is named spikes\n");
    const WrittenText written_again = write_pipeline(*read);
    expect_text_holds(failures, "the text that was written again",
                      text_or_problem_of(written_again),
                      "Slot<\"spikes\", EventBuffer<Spikes<SignalGeneratorStream>, 1>>");
    expect_equal_texts(failures, "the graph that was read back", described_after_round_trip(*read),
                       described(*read));
}

inline void test_renamed_output_names_its_buffer_and_its_rings(Failures& failures) {
    // The first two processors of spike_detector_graph() are its signal generator, whose output
    // goes through a ring into no slot, and its spike detector, whose output a logger's slot
    // reads from a buffer.
    PipelineGraph graph = spike_detector_graph();
    rename_output(graph, graph.processors.at(0).id, "raw_signal");
    rename_output(graph, graph.processors.at(1).id, "spikes");
    const WrittenText written = write_pipeline(graph);
    const std::string text = text_or_problem_of(written);
    expect_text_holds(failures, "the ring's declaration", text,
                      "SampleRing<SignalGeneratorStream, 64> raw_signal_ring_to_core5"
                      "{\"raw_signal_ring_to_core5\"};\n");
    expect_text_holds(failures, "the generator's call", text,
                      "signal_generator.process({.output = raw_signal_ring_to_core5});");
    expect_text_holds(failures, "the buffer's declaration", text,
                      "    EventBuffer<Spikes<SignalGeneratorStream>, 1> spikes_buffer;\n");
    expect_text_holds(failures, "the logger's slot", text,
                      "Slot<\"spikes\", EventBuffer<Spikes<SignalGeneratorStream>, 1>>");
    expect_equal_texts(failures, "the graph that was read back", described_after_round_trip(graph),
                       described(graph));
    expect_text_holds(failures, "the graph's description", described(graph),
                      "output signal_generator.output is named raw_signal\n");

    // An output that only an input of its own core reads has its name in its buffer's alone.
    PipelineGraph read_on_its_core;
    const ProcessorId generator =
        add_named(read_on_its_core,
                  {.type_name = "SignalGenerator", .name = "signal_generator", .core_number = 3});
    const ProcessorId filter = add_named(
        read_on_its_core, {.type_name = "FirFilter", .name = "fir_filter", .core_number = 4});
    const ProcessorId detector =
        add_named(read_on_its_core,
                  {.type_name = "SpikeDetector", .name = "spike_detector", .core_number = 4});
    set_option(read_on_its_core, filter, {.option_name = "design_rate", .value = "30000.0"});
    set_option(read_on_its_core, filter, {.option_name = "taps", .value = "{0.5, 0.5}"});
    connect_output_to_input(read_on_its_core, generator, filter);
    connect_output_to_input(read_on_its_core, filter, detector);
    add_logger_of(read_on_its_core, detector);
    rename_output(read_on_its_core, filter, "filtered_signal");
    const WrittenText written_read_on_its_core = write_pipeline(read_on_its_core);
    expect_text_holds(failures, "the buffer of an output without a slot",
                      text_or_problem_of(written_read_on_its_core),
                      "    SampleBuffer<SignalGeneratorStream> filtered_signal_buffer;\n");
    expect_equal_texts(failures, "the graph with an output read on its own core, read back",
                       described_after_round_trip(read_on_its_core), described(read_on_its_core));
}

// What a graph gives when it is written to keep, read back, and described; or why that didn't
// work.
[[nodiscard]] inline std::string described_after_keeping(const PipelineGraph& graph) {
    const WrittenText written = write_pipeline_to_keep(graph);
    if (!written.has_value()) {
        return std::format("the graph wasn't written: {}", sentence_of(written.error()));
    }
    const ReadPipeline read = read_pipeline(*written, ALL_PROCESSORS);
    return read.has_value() ? described(*read)
                            : std::format("what was written wasn't read: {}", read.error());
}

inline void test_unfinished_graph_is_kept(Failures& failures) {
    // A generator that nothing reads, and a detector that nothing feeds, with a logger on it.
    PipelineGraph graph;
    add_named(graph,
              {.type_name = "SignalGenerator", .name = "signal_generator", .core_number = 4});
    const ProcessorId detector = add_named(
        graph, {.type_name = "SpikeDetector", .name = "spike_detector", .core_number = 5});
    add_logger_of(graph, detector);
    expect_text_holds(failures, "the text to compile", refusal_of_graph(graph),
                      "isn't connected to anything");
    const WrittenText kept = write_pipeline_to_keep(graph);
    const std::string kept_text = text_or_problem_of(kept);
    expect_text_holds(failures, "a type that nothing gives yet", kept_text,
                      "    SpikeDetector<InputStreamInfo, {.threshold = -50}> "
                      "spike_detector{\"spike_detector\"};\n");
    expect_text_holds(failures, "a call without its output", kept_text,
                      "        signal_generator.process({});\n");
    expect_equal_texts(failures, "the graph that was read back", described_after_keeping(graph),
                       described(graph));

    const PipelineGraph without_processors;
    expect_equal_texts(failures, "a graph without a processor",
                       described_after_keeping(without_processors), described(without_processors));

    // A connection of a state value has no text yet: the graph is kept without it.
    PipelineGraph with_state_value;
    const ProcessorId first_detector =
        add_named(with_state_value, {.type_name = "RippleDetector", .name = "first_detector"});
    const ProcessorId second_detector =
        add_named(with_state_value, {.type_name = "RippleDetector", .name = "second_detector"});
    PipelineGraph without_the_connection = with_state_value;
    if (!with_state_value.connect({.processor = first_detector, .port = "is_in_lockout"},
                                  {.processor = second_detector, .port = "is_detection_enabled"})) {
        throw std::logic_error("the test makes a connection that the graph doesn't take");
    }
    expect_equal_texts(failures, "a graph with a connection of a state value",
                       described_after_keeping(with_state_value),
                       described(without_the_connection));
}

struct RepositoryPipeline {
    std::string_view file_name;
    std::string_view refusal;
};

inline void test_repository_pipelines_are_read_or_refused(Failures& failures) {
    const std::vector<RepositoryPipeline> pipelines{
        {.file_name = "monotonous_event_pipeline.cpp", .refusal = ""},
        {.file_name = "spike_detector_pipeline.cpp", .refusal = ""},
        {.file_name = "sparse_spike_detector_pipeline.cpp", .refusal = ""},
        {.file_name = "filtered_spike_detector_pipeline.cpp", .refusal = ""},
        {.file_name = "filter_comparison_pipeline.cpp", .refusal = ""},
        {
            .file_name = "fir_chain_latency_pipeline.cpp",
            .refusal = "the reader reads `using` for a stream alone",
        },
        {.file_name = "ripple_bursts_recording_pipeline.cpp", .refusal = ""},
        {.file_name = "ripple_detector_pipeline.cpp", .refusal = ""},
        {.file_name = "spike_recording_pipeline.cpp", .refusal = ""},
    };
    for (const RepositoryPipeline& pipeline : pipelines) {
        const ReadPipeline read = read_pipeline(
            text_of_repository_file(std::filesystem::path("src/pipelines") / pipeline.file_name),
            ALL_PROCESSORS);
        if (!pipeline.refusal.empty()) {
            expect_text_holds(failures, pipeline.file_name,
                              read.has_value() ? std::string("it was read") : read.error(),
                              pipeline.refusal);
        } else if (!read.has_value()) {
            failures.push_back(std::format("{} wasn't read: {}", pipeline.file_name, read.error()));
        } else {
            expect_equal_texts(failures, pipeline.file_name, described_after_round_trip(*read),
                               described(*read));
        }
    }
}

inline void test_reader_refuses_what_it_can_not_read(Failures& failures) {
    expect_text_holds(failures, "an unknown kind of processor",
                      refusal_of_text(replaced_in(MONOTONOUS_EVENT_CODE,
                                                  {
                                                      .part = "EventGenerator<",
                                                      .with = "Oscillator<",
                                                  })),
                      "line 20: `Oscillator` is no kind of processor");
    expect_text_holds(failures, "an option the kind doesn't have",
                      refusal_of_text(replaced_in(MONOTONOUS_EVENT_CODE,
                                                  {
                                                      .part = ".rate = 4",
                                                      .with = ".speed = 4",
                                                  })),
                      "line 20: a EventGenerator has no option speed");
    expect_text_holds(failures, "a variable outside the cores' functions",
                      refusal_of_text(replaced_in(MONOTONOUS_EVENT_CODE,
                                                  {
                                                      .part = "void core1",
                                                      .with = "static int count = 0;\nvoid core1",
                                                  })),
                      "line 11: the reader doesn't read what starts with `static`");
    expect_text_holds(
        failures, "a type that is named once and used for several",
        refusal_of_text(replaced_in(
            MONOTONOUS_EVENT_CODE,
            {
                .part = "void core1",
                .with = "using QuickGenerator = EventGenerator<SignalGeneratorStream, {.rate = "
                        "4}>;\nvoid core1",
            })),
        "line 11: the reader reads `using` for a stream alone");
    expect_text_holds(
        failures, "a buffer that no output writes",
        refusal_of_text(replaced_in(SPIKE_DETECTOR_CODE,
                                    {
                                        .part = ", .output = spike_detector_output_buffer",
                                        .with = "",
                                    })),
        "line 26: no output writes the buffer spike_detector_output_buffer");
    expect_text_holds(
        failures, "a processor that the loop doesn't call",
        refusal_of_text(replaced_in(MONOTONOUS_EVENT_CODE,
                                    {
                                        .part = "        example_logger.process({.inputs = "
                                                "{dummy_generator_output_ring_to_core3}});\n",
                                        .with = "",
                                    })),
        "example_logger is declared, and the loop never calls it");
    expect_text_holds(
        failures, "a stream that the file doesn't name",
        refusal_of_text(replaced_in(MONOTONOUS_EVENT_CODE,
                                    {
                                        .part = "SignalGenerator<SignalGeneratorStream, {",
                                        .with = "SignalGenerator<Stream, {",
                                    })),
        "line 12: `Stream` names no stream of this file");
    expect_text_holds(
        failures, "an option whose value names a stream",
        refusal_of_text(replaced_in(SPIKE_DETECTOR_CODE,
                                    {
                                        .part = "{.threshold = -70}",
                                        .with = "{.threshold = SignalGeneratorStream::rate}",
                                    })),
        "which names the stream SignalGeneratorStream: its value must be written out");
    expect_text_holds(
        failures, "a ring that no output writes",
        refusal_of_text(replaced_in(
            SPIKE_DETECTOR_CODE,
            {
                .part =
                    "signal_generator.process({.output = signal_generator_output_ring_to_core5});",
                .with = "signal_generator.process({});",
            })),
        "no output writes the ring signal_generator_output_ring_to_core5");
    expect_text_holds(failures, "a function that main() doesn't name",
                      refusal_of_text(replaced_in(MONOTONOUS_EVENT_CODE,
                                                  {
                                                      .part = ".entry_point = core1",
                                                      .with = ".entry_point = core4",
                                                  })),
                      "main() names core4, which the file doesn't define");
    expect_text_holds(
        failures, "a list in braces for a port that takes one connection",
        refusal_of_text(replaced_in(SPIKE_DETECTOR_CODE,
                                    {
                                        .part = ".input = signal_generator_output_ring_to_core5",
                                        .with = ".input = {signal_generator_output_ring_to_core5}",
                                    })),
        "the port input of a SpikeDetector takes one connection, and its call gives it a list in "
        "braces");

    const WrittenText written_recording = write_pipeline(spike_recording_graph());
    const std::string recording_code = text_or_problem_of(written_recording);
    expect_text_holds(
        failures, "fewer connections than the type lists slots",
        refusal_of_text(
            replaced_in(recording_code,
                        {
                            .part = ".inputs = {signal_generator_output_ring_to_core8, ",
                            .with = ".inputs = {",
                        })),
        "the type of capture lists 2 slots for its port inputs, and its call gives that port 1 "
        "connections");
    PipelineGraph with_one_slot;
    const ProcessorId lone_generator =
        add_named(with_one_slot,
                  {.type_name = "SignalGenerator", .name = "signal_generator", .core_number = 4});
    const ProcessorId lone_capture =
        add_named(with_one_slot, {.type_name = "Capture", .name = "capture", .core_number = 8});
    connect_output_to_slots(with_one_slot, lone_generator, lone_capture, "inputs");
    const WrittenText written_one_slot = write_pipeline(with_one_slot);
    expect_text_holds(
        failures, "one connection without braces for a port that takes several",
        refusal_of_text(replaced_in(text_or_problem_of(written_one_slot),
                                    {
                                        .part = ".inputs = {signal_generator_output_ring_to_core8}",
                                        .with = ".inputs = signal_generator_output_ring_to_core8",
                                    })),
        "the port inputs of a Capture takes several connections, which its call gives it in "
        "braces");
    expect_text_holds(failures, "a list of slots that isn't written as one",
                      refusal_of_text(replaced_in(recording_code,
                                                  {
                                                      .part = "Slot<\"spike_detector_output\", ",
                                                      .with = "Named<\"spike_detector_output\", ",
                                                  })),
                      "the slots of capture's port inputs must be written as "
                      "Slots<Slot<\"name\", Kind>, ...>");
    expect_text_holds(failures, "a slot's name with a space",
                      refusal_of_text(replaced_in(recording_code,
                                                  {
                                                      .part = "Slot<\"spike_detector_output\", ",
                                                      .with = "Slot<\"the spikes\", ",
                                                  })),
                      "\"the spikes\" can't be a slot's name");

    PipelineGraph with_two_captures = spike_recording_graph();
    const ProcessorId second_capture = add_named(
        with_two_captures, {.type_name = "Capture", .name = "second_capture", .core_number = 8});
    connect_output_to_slots(with_two_captures, with_two_captures.processors.front().id,
                            second_capture, "inputs");
    const WrittenText written_two_captures = write_pipeline(with_two_captures);
    expect_text_holds(
        failures, "one output that two slots call differently",
        refusal_of_text(replaced_in(text_or_problem_of(written_two_captures),
                                    {
                                        .part = "Slot<\"signal_generator_output\", ",
                                        .with = "Slot<\"raw_signal\", ",
                                    })),
        "signal_generator.output is called raw_signal by one slot and signal_generator_output by "
        "another, and what an output gives has one name");
    expect_text_holds(failures, "a header block without its end",
                      refusal_of_text(std::format("{}\n// Name: Unfinished\n{}",
                                                  PIPELINE_HEADER_START, MONOTONOUS_EVENT_CODE)),
                      "line 1: the header block has no line");
}

inline void test_writer_calls_a_processor_after_those_it_reads_from(Failures& failures) {
    // Two chains on core 3, each fed by a generator on a core of its own, with the readers in
    // front of their writers in core 3's list.
    PipelineGraph graph;
    const ProcessorId second_logger =
        add_named(graph, {.type_name = "EventLogger", .name = "second_logger", .core_number = 3});
    const ProcessorId first_logger =
        add_named(graph, {.type_name = "EventLogger", .name = "first_logger", .core_number = 3});
    const ProcessorId first_detector = add_named(
        graph, {.type_name = "SpikeDetector", .name = "first_detector", .core_number = 3});
    const ProcessorId second_detector = add_named(
        graph, {.type_name = "SpikeDetector", .name = "second_detector", .core_number = 3});
    const ProcessorId first_generator = add_named(
        graph, {.type_name = "SignalGenerator", .name = "first_generator", .core_number = 1});
    const ProcessorId second_generator = add_named(
        graph, {.type_name = "SignalGenerator", .name = "second_generator", .core_number = 2});
    connect_output_to_input(graph, first_generator, first_detector);
    connect_output_to_input(graph, second_generator, second_detector);
    connect_output_to_slots(graph, first_detector, first_logger, "inputs");
    connect_output_to_slots(graph, second_detector, second_logger, "inputs");
    const WrittenText written = write_pipeline(graph);
    if (!written.has_value()) {
        failures.push_back(
            std::format("the graph wasn't written: {}", sentence_of(written.error())));
        return;
    }
    expect_text_holds(
        failures, "the loop that was written", *written,
        "    while (next_pass()) {\n"
        "        first_detector.process({.input = first_generator_output_ring_to_core3, "
        ".output = first_detector_output_buffer});\n"
        "        first_logger.process({.inputs = {first_detector_output_buffer}});\n"
        "        second_detector.process({.input = "
        "second_generator_output_ring_to_core3, "
        ".output = second_detector_output_buffer});\n"
        "        second_logger.process({.inputs = {second_detector_output_buffer}});\n"
        "    }\n");
}

inline void test_writer_refuses_what_it_can_not_write(Failures& failures) {
    // The first processor of spike_recording_graph() is its signal generator.
    PipelineGraph with_one_name_for_two_outputs = spike_recording_graph();
    rename_output(with_one_name_for_two_outputs,
                  with_one_name_for_two_outputs.processors.front().id, "spike_detector_output");
    expect_text_holds(failures, "two outputs with one name",
                      refusal_of_graph(with_one_name_for_two_outputs),
                      "signal_generator.output and spike_detector.output are both named "
                      "spike_detector_output");

    PipelineGraph with_a_name_that_is_none = spike_recording_graph();
    rename_output(with_a_name_that_is_none, with_a_name_that_is_none.processors.front().id,
                  "raw signal");
    expect_text_holds(failures, "an output's name with a space",
                      refusal_of_graph(with_a_name_that_is_none),
                      "signal_generator.output is named \"raw signal\", which can't be an output's "
                      "name");

    PipelineGraph with_list_without_braces = monotonous_event_graph();
    const ProcessorId filter =
        add_named(with_list_without_braces, {.type_name = "FirFilter", .name = "fir_filter"});
    set_option(with_list_without_braces, filter, {.option_name = "taps", .value = "0.5"});
    expect_text_holds(failures, "a list that isn't in braces",
                      refusal_of_graph(with_list_without_braces),
                      "fir_filter: its option taps must be a list in braces, and is `0.5`");

    PipelineGraph with_stream_without_rate = spike_detector_graph();
    for (const GraphProcessor& processor : with_stream_without_rate.processors) {
        if (processor.type->starts_stream) {
            set_option(with_stream_without_rate, processor.id,
                       {.option_name = "sampling_rate", .value = "0"});
            break;
        }
    }
    expect_text_holds(failures, "a stream at 0 Hz", refusal_of_graph(with_stream_without_rate),
                      "signal_generator: its first and last channel must be whole numbers, the "
                      "first 0 or more and the last not before the first, and its sampling rate a "
                      "number above 0");

    PipelineGraph with_two_streams_of_one_name;
    add_named(with_two_streams_of_one_name, {.type_name = "SignalGenerator", .name = "left_probe"});
    add_named(with_two_streams_of_one_name,
              {.type_name = "SignalGenerator", .name = "left__probe"});
    expect_text_holds(failures, "two streams that would get one name",
                      refusal_of_graph(with_two_streams_of_one_name),
                      "the streams they start would both be named LeftProbeStream");

    PipelineGraph with_state_value;
    const ProcessorId first_detector =
        add_named(with_state_value, {.type_name = "RippleDetector", .name = "first_detector"});
    const ProcessorId second_detector =
        add_named(with_state_value, {.type_name = "RippleDetector", .name = "second_detector"});
    if (!with_state_value.connect({.processor = first_detector, .port = "is_in_lockout"},
                                  {.processor = second_detector, .port = "is_detection_enabled"})) {
        throw std::logic_error("the test makes a connection that the graph doesn't take");
    }
    expect_text_holds(failures, "a connection of a state value", refusal_of_graph(with_state_value),
                      "first_detector.is_in_lockout to second_detector.is_detection_enabled: the "
                      "writer doesn't write a connection of a state value");

    PipelineGraph with_one_name_twice = monotonous_event_graph();
    add_named(with_one_name_twice, {.type_name = "EventGenerator", .name = "example_logger"});
    expect_text_holds(failures, "two processors of one name", refusal_of_graph(with_one_name_twice),
                      "example_logger: 2 processors have this name");

    PipelineGraph with_a_name_of_two_lines = monotonous_event_graph();
    with_a_name_of_two_lines.name = "Monotonous\nint main() {}";
    expect_text_holds(failures, "a name of two lines", refusal_of_graph(with_a_name_of_two_lines),
                      "must each fit on one line");

    PipelineGraph with_an_output_that_nothing_reads;
    add_named(with_an_output_that_nothing_reads,
              {.type_name = "SignalGenerator", .name = "signal_generator"});
    expect_text_holds(failures, "an output that nothing reads",
                      refusal_of_graph(with_an_output_that_nothing_reads),
                      "signal_generator: its output output isn't connected to anything, and a "
                      "SignalGenerator needs it connected");

    expect_text_holds(failures, "a pipeline without a processor", refusal_of_graph({}),
                      "the pipeline holds no processor");
}

// Coefficients as a text in which two that differ in any bit differ, or why they weren't read.
[[nodiscard]] inline std::string described(const ReadCoefficients& read) {
    if (!read.has_value()) {
        return read.error();
    }
    std::string text = std::format("sampling rate {}, gain {}\n", read->sampling_rate, read->gain);
    for (const SectionCoefficients& section : read->sections) {
        text += std::format("{} {} {} / {} {}\n", section.b0, section.b1, section.b2, section.a1,
                            section.a2);
    }
    return text;
}

inline void test_coefficients_file_is_read(Failures& failures) {
    constexpr std::string_view expected =
        "sampling rate 30000, gain 0.175014382674721\n"
        "1 2 1 / -0.4116456379943422 0.1208387236075018\n"
        "1 -2 1 / -1.888701220483925 0.8929613419279413\n";
    constexpr std::string_view file =
        "##\n"
        "# format = text\n"
        "# type = biquad\n"
        "# description = bessel bandpass filter (of signal with sampling frequency = 32000 Hz)\n"
        "#\n"
        "# sampling_rate = 30000\n"
        "# nstages = 2\n"
        "##\n"
        "0.175014382674721\n"
        "1.0 2.0 1.0 1.0 -0.4116456379943422 0.1208387236075018\n"
        "1.0 -2.0 1.0 1.0 -1.888701220483925 0.8929613419279413\n";
    expect_equal_texts(failures, "the file", described(read_coefficients(file)), expected);

    std::string with_windows_line_ends;
    for (const char character : file) {
        with_windows_line_ends += character == '\n' ? "\r\n" : std::string(1, character);
    }
    expect_equal_texts(failures, "the file with Windows' line ends",
                       described(read_coefficients(with_windows_line_ends)), expected);

    expect_equal_texts(failures, "the same values laid out by hand",
                       described(read_coefficients(
                           "\n#sampling_rate=3e4\n\n  0.175014382674721  \n"
                           "1\t2   1 1 -0.4116456379943422 0.1208387236075018\n"
                           "# the high-pass half\n"
                           "1 -2 1 1 -1.888701220483925 0.8929613419279413\n# nstages = 2")),
                       expected);

    expect_equal_texts(failures, "a section whose a0 isn't 1",
                       described(read_coefficients("# sampling_rate = 24414.0625\n# nstages = 1\n"
                                                   "3.405376527201278e-04\n2 4 -2 2 -1 0.5\n")),
                       "sampling rate 24414.0625, gain 0.0003405376527201278\n"
                       "1 2 -1 / -0.5 0.25\n");
}

// A text of a coefficients file, and a part of what its refusal says.
struct RefusedCoefficients {
    std::string_view what;
    std::string_view text;
    std::string_view reason;
};

inline void test_coefficients_file_is_refused(Failures& failures) {
    const std::vector<RefusedCoefficients> refused_texts{
        {.what = "an empty text", .text = "", .reason = "The sampling rate is missing"},
        {
            .what = "no sampling rate",
            .text = "# nstages = 1\n1\n1 2 1 1 0 0\n",
            .reason = "The sampling rate is missing",
        },
        {
            .what = "no number of sections",
            .text = "# sampling_rate = 30000\n1\n1 2 1 1 0 0\n",
            .reason = "The number of sections is missing",
        },
        {
            .what = "no gain",
            .text = "# sampling_rate = 30000\n# nstages = 1\n1 2 1 1 0 0\n",
            .reason = "Line 3: this first line of numbers must be the gain",
        },
        {
            .what = "no numbers",
            .text = "# sampling_rate = 30000\n# nstages = 1\n",
            .reason = "The gain is missing",
        },
        {
            .what = "a lost last section",
            .text = "# sampling_rate = 30000\n# nstages = 2\n1\n1 2 1 1 0 0\n",
            .reason = "The header says nstages = 2, but the number of sections below the gain is 1",
        },
        {
            .what = "a section too many",
            .text = "# sampling_rate = 30000\n# nstages = 1\n1\n1 2 1 1 0 0\n1 2 1 1 0 0\n",
            .reason = "The header says nstages = 1, but the number of sections below the gain is 2",
        },
        {
            .what = "a section of 5 numbers",
            .text = "# sampling_rate = 30000\n# nstages = 1\n1\n1 2 1 0 0\n",
            .reason =
                "Line 4: a section must have 6 numbers, b0 b1 b2 a0 a1 a2, but this line has 5",
        },
        {
            .what = "a FIR filter's file",
            .text = "# type = fir\n0\n-0.000283064\n-0.00305694\n",
            .reason =
                "Line 3: a section must have 6 numbers, b0 b1 b2 a0 a1 a2, but this line has 1",
        },
        {
            .what = "commas between the numbers",
            .text = "# sampling_rate = 30000\n# nstages = 1\n1\n1, 2, 1, 1, 0, 0\n",
            .reason = "Line 4: \"1,\" can't be read as a number",
        },
        {
            .what = "a decimal comma",
            .text = "# sampling_rate = 30000\n# nstages = 1\n0,175\n1 2 1 1 0 0\n",
            .reason = "Line 3: \"0,175\" can't be read as a number",
        },
        {
            .what = "a number that isn't one",
            .text = "# sampling_rate = 30000\n# nstages = 1\n1\n1 2 1 1 nan 0\n",
            .reason = "Line 4: \"nan\" can't be read as a number",
        },
        {
            .what = "an infinite number",
            .text = "# sampling_rate = 30000\n# nstages = 1\ninf\n1 2 1 1 0 0\n",
            .reason = "Line 3: \"inf\" can't be read as a number",
        },
        {
            .what = "a number too large for a double",
            .text = "# sampling_rate = 30000\n# nstages = 1\n1e999\n1 2 1 1 0 0\n",
            .reason = "Line 3: \"1e999\" can't be read as a number",
        },
        {
            .what = "an a0 of 0",
            .text = "# sampling_rate = 30000\n# nstages = 1\n1\n1 2 1 0 0 0\n",
            .reason = "Line 4: the fourth number, a0, is 0",
        },
        {
            .what = "a sampling rate with its unit",
            .text = "# sampling_rate = 30000 Hz\n# nstages = 1\n1\n1 2 1 1 0 0\n",
            .reason = "Line 1: sampling_rate is \"30000 Hz\"",
        },
        {
            .what = "a sampling rate of 0",
            .text = "# sampling_rate = 0\n# nstages = 1\n1\n1 2 1 1 0 0\n",
            .reason = "Line 1: sampling_rate is \"0\"",
        },
        {
            .what = "two sampling rates",
            .text = "# sampling_rate = 30000\n# sampling_rate = 32000\n# nstages = 1\n1\n",
            .reason = "Line 2: sampling_rate is given a second time",
        },
        {
            .what = "a broken number of sections",
            .text = "# sampling_rate = 30000\n# nstages = 1.5\n1\n1 2 1 1 0 0\n",
            .reason = "Line 2: nstages is \"1.5\"",
        },
        {
            .what = "two numbers of sections",
            .text = "# sampling_rate = 30000\n# nstages = 1\n# nstages = 2\n1\n",
            .reason = "Line 3: nstages is given a second time",
        },
    };
    for (const RefusedCoefficients& refused : refused_texts) {
        const ReadCoefficients read = read_coefficients(refused.text);
        if (read.has_value()) {
            failures.push_back(std::format("{} was read as:\n{}", refused.what, described(read)));
            continue;
        }
        expect_text_holds(failures, refused.what, read.error(), refused.reason);
    }
}

// Coefficients whose numbers are hard to write: digits to the last one, both exponents, a whole
// number beyond an int, and a zero with a sign.
[[nodiscard]] inline IirCoefficients coefficients_hard_to_write() {
    return {
        .sampling_rate = 24414.0625,
        .gain = 3.405376527201278e-05,
        .sections =
            {
                {
                    .b0 = 1.0,
                    .b1 = -1.9969646746572696,
                    .b2 = 1.0000000000000007,
                    .a1 = -1.9836738821022504,
                    .a2 = 0.9841039031665898,
                },
                {
                    .b0 = 5000000000.0,
                    .b1 = -0.0,
                    .b2 = 2.5e+22,
                    .a1 = 0.1 + 0.2,
                    .a2 = 5e-324,
                },
            },
    };
}

inline void test_coefficients_are_written_as_a_file(Failures& failures) {
    const IirCoefficients coefficients = coefficients_hard_to_write();
    const std::string text = coefficients_text_of(coefficients);
    expect_equal_texts(failures, "the text", text,
                       "##\n# sampling_rate = 24414.0625\n# nstages = 2\n##\n"
                       "3.405376527201278e-05\n"
                       "1 -1.9969646746572696 1.0000000000000007 1 -1.9836738821022504 "
                       "0.9841039031665898\n"
                       "5e+09 -0 2.5e+22 1 0.30000000000000004 5e-324\n");
    expect_equal_texts(failures, "the text that was read back", described(read_coefficients(text)),
                       described(ReadCoefficients(coefficients)));
    expect_equal_texts(failures, "a filter without sections",
                       coefficients_text_of({.sampling_rate = 0, .gain = 1, .sections = {}}), "");
}

inline void test_coefficients_go_through_a_pipeline_file(Failures& failures) {
    PipelineGraph graph;
    const ProcessorId generator =
        add_named(graph, {.type_name = "SignalGenerator", .name = "signal_generator"});
    const ProcessorId filter =
        add_named(graph, {.type_name = "IirFilter", .name = "iir_filter", .core_number = 2});
    const ProcessorId detector = add_named(
        graph, {.type_name = "SpikeDetector", .name = "spike_detector", .core_number = 2});
    connect_output_to_input(graph, generator, filter);
    connect_output_to_input(graph, filter, detector);
    add_logger_of(graph, detector);
    expect_equal_texts(failures, "a new filter",
                       described(coefficients_of(processor_of(graph, filter))),
                       "sampling rate 0, gain 1\n");

    const IirCoefficients coefficients = coefficients_hard_to_write();
    set_coefficients(processor_of(graph, filter), coefficients);
    const std::string written = text_or_problem_of(write_pipeline(graph));
    expect_text_holds(
        failures, "the filter's declaration", written,
        "IirFilter<SignalGeneratorStream, IirFilterOptions<2>{.design_rate = 24414.0625, "
        ".gain = 3.405376527201278e-05, .sections = {{"
        "{.b0 = 1.0, .b1 = -1.9969646746572696, .b2 = 1.0000000000000007, "
        ".a1 = -1.9836738821022504, .a2 = 0.9841039031665898}, "
        "{.b0 = 5e+09, .b1 = -0.0, .b2 = 2.5e+22, .a1 = 0.30000000000000004, .a2 = 5e-324}}}}>");
    const ReadPipeline read = read_pipeline(written, ALL_PROCESSORS);
    if (!read.has_value()) {
        failures.push_back(std::format("what was written wasn't read: {}", read.error()));
        return;
    }
    const auto filter_read =
        std::ranges::find(read->processors, std::string_view("iir_filter"), &GraphProcessor::name);
    if (filter_read == read->processors.end()) {
        failures.emplace_back("the graph that was read back has no iir_filter");
        return;
    }
    expect_equal_texts(failures, "the coefficients read back from the pipeline",
                       described(coefficients_of(*filter_read)),
                       described(ReadCoefficients(coefficients)));
}

// An option of an IirFilter as a person may have written it, and a part of what its refusal says.
struct RefusedCoefficientOption {
    std::string_view what;
    OptionValue option_value;
    std::string_view reason;
};

inline void test_coefficients_only_a_compiler_reads_are_refused(Failures& failures) {
    const std::vector<RefusedCoefficientOption> refused_options{
        {
            .what = "a rate that is computed",
            .option_value = {.option_name = "design_rate", .value = "30.0 * 1000.0"},
            .reason = "design_rate is \"30.0 * 1000.0\"",
        },
        {
            .what = "a gain with a digit separator",
            .option_value = {.option_name = "gain", .value = "1'000.0"},
            .reason = "gain is \"1'000.0\"",
        },
        {
            .what = "sections that are no list",
            .option_value = {.option_name = "sections", .value = "spike_sections"},
            .reason = "sections isn't a list in braces",
        },
        {
            .what = "a section without names",
            .option_value = {.option_name = "sections", .value = "{{1.0, 2.0, 1.0, 0.0, 0.0}}"},
            .reason = "section 1 must name b0, b1, b2, a1 and a2",
        },
        {
            .what = "a second section that lacks a coefficient",
            .option_value =
                {
                    .option_name = "sections",
                    .value = "{{.b0 = 1.0, .b1 = 2.0, .b2 = 1.0, .a1 = 0.0, .a2 = 0.0}, "
                             "{.b0 = 1.0, .b1 = 2.0, .b2 = 1.0, .a1 = 0.0}}",
                },
            .reason = "section 2 must name b0, b1, b2, a1 and a2",
        },
        {
            .what = "a coefficient that is computed",
            .option_value =
                {
                    .option_name = "sections",
                    .value = "{{.b0 = 1.0 / 3.0, .b1 = 2.0, .b2 = 1.0, .a1 = 0.0, "
                             ".a2 = 0.0}}",
                },
            .reason = "section 1 must name b0, b1, b2, a1 and a2",
        },
    };
    for (const RefusedCoefficientOption& refused : refused_options) {
        PipelineGraph graph;
        const ProcessorId filter =
            add_named(graph, {.type_name = "IirFilter", .name = "iir_filter"});
        set_option(graph, filter, refused.option_value);
        const ReadCoefficients read = coefficients_of(processor_of(graph, filter));
        if (read.has_value()) {
            failures.push_back(std::format("{} was read as:\n{}", refused.what, described(read)));
            continue;
        }
        expect_text_holds(failures, refused.what, read.error(), refused.reason);
    }
}

struct NamedTest {
    std::string_view name;
    void (*run)(Failures&);
};

// Runs every test and prints its outcome. Returns how many failed.
// The lines of a written pipeline.cpp that are a processor's: the one that declares it and the
// one that calls it, and no other.
inline void test_writer_s_lines_of_each_processor_are_its_declaration_and_its_call(
    Failures& failures) {
    const PipelineGraph graph = spike_recording_graph();
    const std::string text = text_or_problem_of(write_pipeline(graph));
    const std::vector<std::string> processor_names = processors_of_lines(text, graph);
    std::string found;
    std::size_t line_start = 0;
    for (const std::string& processor_name : processor_names) {
        const std::size_t line_end = std::min(text.find('\n', line_start), text.size());
        if (!processor_name.empty()) {
            std::string_view line =
                std::string_view(text).substr(line_start, line_end - line_start);
            line.remove_prefix(std::min(line.find_first_not_of(' '), line.size()));
            // How the line begins says which of the two it is: a type's name or a call.
            found +=
                std::format("{}: {}\n", processor_name, line.substr(0, line.find_first_of("<(")));
        }
        line_start = line_end + 1;
    }
    expect_equal_texts(failures, "the lines that are a processor's", found,
                       "signal_generator: SignalGenerator\n"
                       "signal_generator: signal_generator.process\n"
                       "spike_detector: SpikeDetector\n"
                       "spike_detector: spike_detector.process\n"
                       "capture: Capture\n"
                       "capture: capture.process\n");
    if (std::ranges::count(text, '\n') != static_cast<std::ptrdiff_t>(processor_names.size())) {
        failures.push_back(std::format("the text has {} lines, and {} were told of",
                                       std::ranges::count(text, '\n'), processor_names.size()));
    }
}

[[nodiscard]] inline std::size_t run_tests() {
    const std::vector<NamedTest> tests{
        {
            .name = "writer_writes_the_monotonous_event_pipeline",
            .run = test_writer_writes_the_monotonous_event_pipeline,
        },
        {
            .name = "reader_reads_back_what_the_writer_wrote",
            .run = test_reader_reads_back_what_the_writer_wrote,
        },
        {
            .name = "reader_ignores_the_layout",
            .run = test_reader_ignores_the_layout,
        },
        {
            .name = "reader_reads_a_pipeline_written_by_hand",
            .run = test_reader_reads_a_pipeline_written_by_hand,
        },
        {
            .name = "reader_takes_a_core_that_is_not_realtime",
            .run = test_reader_takes_a_core_that_is_not_realtime,
        },
        {
            .name = "writer_writes_a_stream_and_a_ring_between_two_cores",
            .run = test_writer_writes_a_stream_and_a_ring_between_two_cores,
        },
        {
            .name = "reader_reads_back_a_stream_and_a_ring",
            .run = test_reader_reads_back_a_stream_and_a_ring,
        },
        {
            .name = "reader_reads_a_stream_and_a_ring_written_by_hand",
            .run = test_reader_reads_a_stream_and_a_ring_written_by_hand,
        },
        {
            .name = "ring_keeps_the_slots_that_the_user_set",
            .run = test_ring_keeps_the_slots_that_the_user_set,
        },
        {
            .name = "ring_to_a_core_that_is_not_realtime_has_more_slots",
            .run = test_ring_to_a_core_that_is_not_realtime_has_more_slots,
        },
        {
            .name = "buffer_that_also_feeds_a_ring",
            .run = test_buffer_that_also_feeds_a_ring,
        },
        {
            .name = "list_is_split_into_its_elements",
            .run = test_list_is_split_into_its_elements,
        },
        {
            .name = "writer_writes_a_filter_with_its_list",
            .run = test_writer_writes_a_filter_with_its_list,
        },
        {
            .name = "reader_reads_a_filter_written_by_hand",
            .run = test_reader_reads_a_filter_written_by_hand,
        },
        {
            .name = "writer_writes_a_capture_with_its_slots",
            .run = test_writer_writes_a_capture_with_its_slots,
        },
        {
            .name = "slots_keep_their_order",
            .run = test_slots_keep_their_order,
        },
        {
            .name = "reader_keeps_a_slot_name_of_its_own",
            .run = test_reader_keeps_a_slot_name_of_its_own,
        },
        {
            .name = "renamed_output_names_its_buffer_and_its_rings",
            .run = test_renamed_output_names_its_buffer_and_its_rings,
        },
        {
            .name = "unfinished_graph_is_kept",
            .run = test_unfinished_graph_is_kept,
        },
        {
            .name = "repository_pipelines_are_read_or_refused",
            .run = test_repository_pipelines_are_read_or_refused,
        },
        {
            .name = "reader_refuses_what_it_can_not_read",
            .run = test_reader_refuses_what_it_can_not_read,
        },
        {
            .name = "writer_calls_a_processor_after_those_it_reads_from",
            .run = test_writer_calls_a_processor_after_those_it_reads_from,
        },
        {
            .name = "writer_refuses_what_it_can_not_write",
            .run = test_writer_refuses_what_it_can_not_write,
        },
        {
            .name = "writer_s_lines_of_each_processor_are_its_declaration_and_its_call",
            .run = test_writer_s_lines_of_each_processor_are_its_declaration_and_its_call,
        },
        {
            .name = "coefficients_file_is_read",
            .run = test_coefficients_file_is_read,
        },
        {
            .name = "coefficients_file_is_refused",
            .run = test_coefficients_file_is_refused,
        },
        {
            .name = "coefficients_are_written_as_a_file",
            .run = test_coefficients_are_written_as_a_file,
        },
        {
            .name = "coefficients_go_through_a_pipeline_file",
            .run = test_coefficients_go_through_a_pipeline_file,
        },
        {
            .name = "coefficients_only_a_compiler_reads_are_refused",
            .run = test_coefficients_only_a_compiler_reads_are_refused,
        },
    };
    std::size_t failed_count = 0;
    for (const NamedTest& test : tests) {
        Failures failures;
        try {
            test.run(failures);
        } catch (const std::exception& error) {
            failures.push_back(std::format("the test stopped: {}", error.what()));
        }
        std::cout << (failures.empty() ? "PASS  " : "FAIL  ") << test.name << '\n';
        for (const std::string& failure : failures) {
            std::cout << "    " << failure << '\n';
        }
        if (!failures.empty()) {
            ++failed_count;
        }
    }
    std::cout << std::format("{} passed, {} failed\n", tests.size() - failed_count, failed_count);
    return failed_count;
}

int main(int argument_count, char** arguments) {
    try {
        const std::span<char*> all_arguments(arguments, static_cast<std::size_t>(argument_count));
        if (all_arguments.size() > 1) {
            repository_directory = all_arguments[1];
        }
        return run_tests() == 0 ? 0 : 1;
    } catch (...) {
        std::fputs("the tests stopped: something was thrown outside a test\n", stderr);
        return 2;
    }
}
