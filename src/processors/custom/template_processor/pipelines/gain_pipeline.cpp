// Gain pipeline: SignalGenerator -> ring -> Gain -> SpikeDetector -> EventLogger.
// The sine wave goes down to -50 µV. Gain multiplies it by 3.000001, so once per cycle it goes
// just below -150 µV, the spike threshold. With 4 channels at 3 Hz, that is 12 spikes per second.
// With a factor of exactly 3, the wave would reach -150 µV without going below it, and nothing
// would be detected.
#include "../../../../core/engine.cpp"
#include "../../../event_logger.cpp"
#include "../../../signal_generator.cpp"
#include "../../../spike_detector.cpp"
#include "../gain.cpp"

using TemplateStream = StreamInfo<4, 30000.0, float>;

// Connections between cores
SampleRing<TemplateStream, 1024> signal_generator_output_ring_to_core5{
    "signal_generator_output_ring_to_core5"};

void core4() {
    // Processors
    SignalGenerator<
        TemplateStream,
        {.last_channel = 3, .waveform = Waveform::Sine, .frequency = 3, .amplitude = 50}>
        signal_generator{"signal_generator"};

    while (next_pass()) {
        signal_generator.process({.output = signal_generator_output_ring_to_core5});
    }
}

void core5() {
    // Processors
    template_processor::Gain<TemplateStream, {.factor = 3.000001}> gain{"gain"};
    SpikeDetector<TemplateStream, {.threshold = -150}> spike_detector{"spike_detector"};
    EventLogger<Slots<Slot<"spike_detector_output", EventBuffer<Spikes<TemplateStream>, 1>>>,
                {.style = LoggingStyle::CountPerSecond}>
        event_logger{"event_logger"};

    // Connections
    SampleBuffer<TemplateStream> gain_output_buffer;
    EventBuffer<Spikes<TemplateStream>, 1> spike_detector_output_buffer;

    while (next_pass()) {
        gain.process({
            .input = signal_generator_output_ring_to_core5,
            .output = gain_output_buffer,
        });
        spike_detector.process({
            .input = gain_output_buffer,
            .output = spike_detector_output_buffer,
        });
        event_logger.process({.inputs = {spike_detector_output_buffer}});
    }
}

int main(int argument_count, char** arguments) {
    return run_on_cores(argument_count, arguments,
                        {
                            {.core_number = 4, .entry_point = core4},
                            {.core_number = 5, .entry_point = core5},
                        });
}
