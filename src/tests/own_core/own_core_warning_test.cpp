// Own core test: an EventGenerator, which needs a core of its own, shares core 1 with an
// EventLogger, a pipeline the designer refuses but one written by hand can hold. Expected: once
// every core has built its processors, and before the line that the pipeline is running, the
// warning "generator needs its own core. Move generator to a core of its own, or the other
// processors of core 1 to other cores." The run goes on until Ctrl+C.
#include "../../core/engine.cpp"
#include "../../processors/event_generator.cpp"
#include "../../processors/event_logger.cpp"

void core1() {
    // Processors
    EventGenerator<{.rate = 4}> generator{"generator"};
    EventLogger<Slots<Slot<"generator_output", EventBuffer<ScheduledEvent, 1>>>> event_logger{
        "event_logger"};

    // Connections
    EventBuffer<ScheduledEvent, 1> generator_output_buffer;

    while (next_pass()) {
        generator.process({.output = generator_output_buffer});
        event_logger.process({.inputs = {generator_output_buffer}});
    }
}

int main(int argument_count, char** arguments) {
    return run_on_cores(argument_count, arguments, {{.core_number = 1, .entry_point = core1}});
}
