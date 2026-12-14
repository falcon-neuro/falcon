# FileStreamer
An input processor that plays a recording from a file as a stream, at the recording's own pace, so that a pipeline can be tried on real data without the hardware. Asked for by the user on 11 December 2026.

## Every format
More formats are to come, likely `.npy` and `.mat` next, which Falcon may advise users to convert to as more universal than a vendor's (the user, 14 December 2026). Decided by the user on 14 December 2026 unless marked otherwise:
- **`.ncs` only so far**, chosen over `.nrd` since no `.nrd` file was at hand.
- **It sleeps until its next sample is due**, as SignalGenerator does, so it needs a core of its own (see **Core sharing policy** in [engine.md](../engine.md)).
- **The designer prefills its options from the file's header** when the user picks the file, and the user may change them: a stream's rate is fixed at compilation, before the file is opened. When the run starts, FileStreamer warns of each header value that differs from its compiled one, and runs with the compiled one. See **FileStreamer's values from its file's header** in [pipeline_designer.md](../pipeline_designer.md).
- **`at_file_end`**: `AtFileEnd::StopPipeline` (default) ends the run as a stop does; `AtFileEnd::Loop` plays the file again from its start; `AtFileEnd::KeepRunningWithoutSamples` gives no more samples until the run is stopped.
- **Sample numbers**: the first is the first timestamp times the rate, rounded, as an input's sample numbers come from the device's clock (see **Each sample has a header** in engine.md); each later one is one more.
- **Jumps in the file's timestamps are ignored** (the user: "we do not wanna optimize for it"), e.g. a pause in Cheetah: not counted as lost samples, not warned of, not waited out. After one, sample numbers no longer match the file's timestamps, and IirFilter runs across the step, whose transient can look like spikes or a ripple.
- **Chosen by the agent, to change if wrong:** one processor for every format, told by the file's extension at compilation; options `file_path`, `sampling_rate` and `at_file_end`, plus a format's own; the whole file read into memory when built, in chunks with a stop check between them (see **A stop takes effect within a second** in engine.md); after a loop, sample numbers count on by one, no loss marked.

## `.ncs`
- **What it holds** ("Neuralynx Data File Formats", **Continuously Sampled Record**): one channel; a 16 KiB header, then records of a `u64` timestamp in µs of the first sample, a `u32` channel number, a `u32` rate, a `u32` count of valid samples and 512 `i16` samples. The Bonn recordings hold 32768 Hz, 512 valid samples per record, records 15625 µs apart, and `-InputInverted True`.
- **A sample's device timestamp** is its record's plus its place in the record times the sample period, cut to whole µs, as in NeuralynxStreamer.
- **Chosen by the agent, to change if wrong:** an option `ad_bit_volts`, as NeuralynxInput's, prefilled from `-ADBitVolts`; a record gives only its valid samples; a record whose rate differs from the header's is warned of once; `-InputInverted` changes nothing, and a negative `ad_bit_volts` flips the signal. About 240 MB in memory per hour at 32768 Hz.

## Where it stands
Written on 14 December 2026, linted, built, and run once that day for 25 s on the Bonn file `RAH1.ncs` (82 min, read in 0.13 s from the page cache): the 814,331 samples Capture recorded equal the file's values times `ad_bit_volts`, bit for bit; the first sample number is the first timestamp times the rate; the numbers step by one; no header warning. Its files: `src/processors/file_streamer.cpp`, with `.ncs` as its class `NcsRecording`, and `src/pipelines/file_streamer_pipeline.cpp`, which plays `recording.ncs` from the folder it runs in into a Capture. Its pacing is `SamplePacer` (`src/core/sample_pacer.cpp`), taken from SignalGenerator, which still keeps its own copy (see **SignalGenerator onto SamplePacer** in the open questions of engine.md). Not built: the designer's prefill.

## Open questions
None.
