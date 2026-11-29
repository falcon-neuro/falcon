// Multiple inputs test: two EventGenerators on core 1, a pipeline the designer refuses but one
// written by hand can hold. Expected: once every core has built its processors, and before the
// line that the pipeline is running, a warning "Multiple inputs on core 1. An input sets the rate
// of its core. ... Move slow_generator or fast_generator to another core." The run goes on until
// Ctrl+C.
#include "../../core/engine.cpp"
#include "../../processors/event_generator.cpp"
#include "../../processors/event_logger.cpp"

void core1() {
    // Processors
    EventGenerator<{.rate = 4}> slow_generator{"slow_generator"};
    EventGenerator<{.rate = 10}> fast_generator{"fast_generator"};
    EventLogger<Slots<Slot<"slow_generator_output", EventBuffer<ScheduledEvent, 1>>,
                      Slot<"fast_generator_output", EventBuffer<ScheduledEvent, 1>>>>
        event_logger{"event_logger"};

    // Connections
    EventBuffer<ScheduledEvent, 1> slow_generator_output_buffer;
    EventBuffer<ScheduledEvent, 1> fast_generator_output_buffer;

    while (next_pass()) {
        slow_generator.process({.output = slow_generator_output_buffer});
        fast_generator.process({.output = fast_generator_output_buffer});
        event_logger.process(
            {.inputs = {slow_generator_output_buffer, fast_generator_output_buffer}});
    }
}

int main(int argument_count, char** arguments) {
    return run_on_cores(argument_count, arguments, {{.core_number = 1, .entry_point = core1}});
}
