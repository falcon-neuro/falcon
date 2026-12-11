// Monotonous event pipeline: SignalGenerator -> ring -> EventGenerator -> EventLogger.
// EventGenerator emits a ScheduledEvent 4 times a second, timed by SignalGenerator's samples, and
// EventLogger logs each one.
#include "../core/engine.cpp"
#include "../processors/event_generator.cpp"
#include "../processors/event_logger.cpp"
#include "../processors/signal_generator.cpp"

using TestStream = StreamInfo<32, 30000.0, float>;

// Connections between cores
SampleRing<TestStream, 64> signal_generator_output_ring_to_core2{
    "signal_generator_output_ring_to_core2"};

void core1() {
    // Processors
    SignalGenerator<TestStream, {}> signal_generator{"signal_generator"};

    while (next_pass()) {
        signal_generator.process({.output = signal_generator_output_ring_to_core2});
    }
}

void core2() {
    // Processors
    EventGenerator<TestStream, {.rate = 4}> dummy_generator{"dummy_generator"};
    EventLogger<Slots<Slot<"dummy_generator_output", EventBuffer<ScheduledEvent, 1>>>>
        example_logger{"example_logger"};

    // Connections
    EventBuffer<ScheduledEvent, 1> dummy_generator_output_buffer;

    while (next_pass()) {
        dummy_generator.process({
            .input = signal_generator_output_ring_to_core2,
            .output = dummy_generator_output_buffer,
        });
        example_logger.process({.inputs = {dummy_generator_output_buffer}});
    }
}

int main(int argument_count, char** arguments) {
    return run_on_cores(argument_count, arguments,
                        {
                            {.core_number = 1, .entry_point = core1},
                            {.core_number = 2, .entry_point = core2},
                        });
}
