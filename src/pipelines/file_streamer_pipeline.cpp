// File streamer pipeline: FileStreamer -> Capture. Plays recording.ncs, a Neuralynx .ncs file at
// 32768 Hz in the folder the pipeline runs from, and records what it played, so
// src/tests/plot_recording.py can show it beside the file. The run ends when the file has played.
#include "../core/engine.cpp"
#include "../processors/capture.cpp"
#include "../processors/file_streamer.cpp"

using RecordingStream = StreamInfo<1, 32768.0, float>;

// Half a second of samples, so a write that blocks for a while loses none.
SampleRing<RecordingStream, 16384> file_streamer_output_ring_to_core5{
    "file_streamer_output_ring_to_core5"};

void core4() {
    FileStreamer<RecordingStream, {.file_path = "recording.ncs"}> file_streamer{"file_streamer"};

    while (next_pass()) {
        file_streamer.process({.output = file_streamer_output_ring_to_core5});
    }
}

void core5() {
    Capture<Slots<Slot<"file_streamer_output", SampleBuffer<RecordingStream>>>,
            {.file_name = "file_streamer.bin"}>
        capture{"capture"};

    while (next_pass()) {
        capture.process({.inputs = {file_streamer_output_ring_to_core5}});
    }
}

int main(int argument_count, char** arguments) {
    // Capture writes to a file, so its core isn't a realtime one.
    return run_on_cores(argument_count, arguments,
                        {
                            {.core_number = 4, .entry_point = core4},
                            {.core_number = 5, .entry_point = core5, .is_realtime = false},
                        });
}
