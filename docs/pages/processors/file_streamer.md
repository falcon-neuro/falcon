---
description: "Falcon's FileStreamer: a recording played from a file as a stream at its own sampling rate, to try a graph on real data without the hardware. Its output and options, the Neuralynx .ncs format, the end of the file, the sample numbers and its limitations."
---

# FileStreamer

{{ api("FileStreamer") }} plays a recording from a file as a stream, at the rate at which it was recorded. A graph can thus be tried on real data without the acquisition hardware. It currently plays [Neuralynx `.ncs` files](#neuralynx-ncs-files).

The processor keeps the samples on time itself, so it needs a core of its own.

## Output

| Name | Carries |
|------|---------|
| `output` | The recording's samples in µV, at the stream's rate. |

The processor has no input.

## Options

| Option | Meaning | Default |
|--------|---------|---------|
| `file_path` | The file to play. A path that doesn't start with `/` starts from the pipeline's folder. | Required. |
| `sampling_rate` | The recording's sampling rate, in Hz. It must be above 0 and equal the stream's rate. It can't be above 1 MHz. | 32768 |
| `ad_bit_volts` | For a `.ncs` file: Neuralynx's ADBitVolts, the voltage that one step of a stored value stands for, in volts. A negative value inverts the signal. It can't be 0. | 0.00000009765625 |
| `at_file_end` | What happens when the whole file has been played: `StopPipeline`, `Loop` or `KeepRunningWithoutSamples` (see [The end of the file](#the-end-of-the-file)). | `StopPipeline` |

When a file is picked in the pipeline designer, the options that the file's header gives a value for are set from it.

## The file

The file is read into memory at the start of the run, so that playing it doesn't wait for the disk.

Requirements:

- The file exists and can be read.
- It begins with the header of its format.
- It holds at least one valid sample.

If a requirement isn't met, the run fails at its start with an error message.

## Neuralynx .ncs files

A `.ncs` file[^format] holds one channel, so the stream must have one channel. An hour of recording at 32768 Hz takes about 240 MB of memory.

The file's header states the recording's sampling rate and its ADBitVolts. When one of them differs from the option's value, the processor logs a warning and uses the option's value.

With $r$ a value stored in the file, a signed 16-bit integer, and $a$ the value of `ad_bit_volts`, the channel value in µV is

$$
v = 10^6 \, a \, r
$$

Some files state in their header that the input was inverted during the recording (`-InputInverted True`). The processor logs this and plays the values as they are stored.

The samples are stored in records of up to 512 samples, with one timestamp in µs for the first sample of each record. The time of a later sample in the record is that timestamp plus the sample periods since then, cut to whole microseconds.

[^format]: Neuralynx, Inc. *Neuralynx Data File Formats*, revision 1.1, 2013, section "Continuously Sampled Record".

## The end of the file

| `at_file_end` | What happens |
|---------------|--------------|
| `StopPipeline` | The run ends. |
| `Loop` | The file is played again from its start, until the run is stopped. |
| `KeepRunningWithoutSamples` | The run continues and no more samples come. |

## The samples' headers

| Part of the header | Value |
|--------------------|-------|
| The sample's number | Counted up by 1 from the number of the first sample. |
| The time the device took it | The time stored in the file, in µs. |
| The time it reached Falcon | Read when the sample is output. |
| The number of samples lost before it | Always 0. |

The first sample's number is computed from its timestamp $t_0$, in µs, and the sampling rate $f_s$:

$$
n_0 = \operatorname{round}\left(\frac{t_0 \, f_s}{10^6}\right)
$$

With `Loop`, the sample numbers continue to rise when the file starts again, while the device's times go back to those at the start of the file.

## Timing

Sample $k$, counted from 0, is due $k / f_s$ seconds after the first one. Each due time is counted from the first sample, so a late sample doesn't delay the ones after it. When the processor falls behind, it outputs the samples it missed one right after another. It skips none.

## Limitations

- One `FileStreamer` plays one file. Several files need one `FileStreamer` each, on a core of its own, and form separate streams.
- A pause in the recording is not played: the samples after it follow at once. From then on, the sample numbers no longer match the times in the file. The signal can jump at this place, and a filter's response to the jump can look like a spike or a ripple.
- With `Loop`, the signal can jump in the same way where the file starts again.
- The samples are timed with the computer's clock, which differs slightly from the clock of the acquisition system that made the recording.
- The file must fit into the computer's memory.
