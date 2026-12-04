// Monotonous event pipeline: EventGenerator emits a ScheduledEvent 4 times a second, EventLogger
// logs each one.
#include "../core/engine.cpp"
#include "../processors/event_generator.cpp"
#include "../processors/event_logger.cpp"

// Connections
EventRing<ScheduledEvent, 1, 64> dummy_generator_output_ring_to_core2{
    "dummy_generator_output_ring_to_core2"};

void core1() {
    EventGenerator<{.rate = 4}> dummy_generator{"dummy_generator"};

    while (next_pass()) {
        dummy_generator.process({.output = dummy_generator_output_ring_to_core2});
    }
}

void core2() {
    EventLogger<Slots<Slot<"dummy_generator_output", EventBuffer<ScheduledEvent, 1>>>>
        example_logger{"example_logger"};

    while (next_pass()) {
        example_logger.process({.inputs = {dummy_generator_output_ring_to_core2}});
    }
}

int main(int argument_count, char** arguments) {
    return run_on_cores(argument_count, arguments,
                        {
                            {.core_number = 1, .entry_point = core1},
                            {.core_number = 2, .entry_point = core2},
                        });
}
