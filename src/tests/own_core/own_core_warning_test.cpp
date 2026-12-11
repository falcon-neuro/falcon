// Own core test: a SignalGenerator, which needs a core of its own, shares core 1 with the
// EventGenerator it drives and an EventLogger, a pipeline the designer refuses but one written by
// hand can hold. Expected: once every core has built its processors, and before the line that the
// pipeline is running, the warning "signal_generator needs its own core. Move signal_generator to a
// core of its own, or the other processors of core 1 to other cores." The run goes on until Ctrl+C.
#include "../../core/engine.cpp"
#include "../../processors/event_generator.cpp"
#include "../../processors/event_logger.cpp"
#include "../../processors/signal_generator.cpp"

using TestStream = StreamInfo<32, 30000.0, float>;

void core1() {
    // Processors
    SignalGenerator<TestStream, {}> signal_generator{"signal_generator"};
    EventGenerator<TestStream, {.rate = 4}> generator{"generator"};
    EventLogger<Slots<Slot<"generator_output", EventBuffer<ScheduledEvent, 1>>>> event_logger{
        "event_logger"};

    // Connections
    SampleBuffer<TestStream> signal_generator_output_buffer;
    EventBuffer<ScheduledEvent, 1> generator_output_buffer;

    while (next_pass()) {
        signal_generator.process({.output = signal_generator_output_buffer});
        generator.process({
            .input = signal_generator_output_buffer,
            .output = generator_output_buffer,
        });
        event_logger.process({.inputs = {generator_output_buffer}});
    }
}

int main(int argument_count, char** arguments) {
    return run_on_cores(argument_count, arguments, {{.core_number = 1, .entry_point = core1}});
}
