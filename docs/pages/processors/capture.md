---
description: "Falcon's Capture: writes the samples and events of its connections into one file. Its inputs and options, what is recorded, its two types of file and how to read them with MATLAB and Python."
---

# Capture

{{ api("Capture") }} writes everything its connections bring, samples and events alike, into one file in the run's directory, for analysis after the run.

Writing to a file can stall for a moment. Capture should therefore run on a core that isn't realtime, behind [rings](../data_flow/rings.md), where it can't hold up another core.

## Inputs

| Name | Carries |
|------|---------|
| `inputs` | Any number of connections, at least one. Each brings samples, or events of any kind. |

Each connection has a name, by which the file calls it. A name holds letters, digits and `_` only, and can't be empty. A [`.mat` file](#the-mat-file) sets further limits on it.

Capture has no output.

## Options

| Option | Meaning | Default |
|--------|---------|---------|
| `file_name` | The name of the file, in the run's directory. It is a name only, without a folder and without an ending, which `file_type` adds. | `recording` |
| `file_type` | The type of the file: `Bin` or `Mat`. `Bin` is Falcon's own format, with the ending `.bin`. `Mat` is a file for MATLAB, with the ending `.mat`, which Python can read too. | `Bin` |

The file must not exist yet, so two Captures in one graph that write the same type of file need different file names.

## What is recorded

| | Recorded |
|-|----------|
| A sample | Its number and the value of every channel. The times in its header and its number of lost samples are not recorded. |
| An event | Every value it holds, including the whole header of its sample. |

Both types of file hold the same records. A record is one sample or one event.

When the run ends, Capture writes the records it still holds and then writes to the log how many records each connection gave.

## The .mat file

The file is in version 7.3 of MATLAB's format, which is an HDF5 file. Each connection has variables of its own, whose names start with the connection's name.

The variables of a connection of samples named `signal_generator_output`:

| Variable | Class | Size | Holds |
|----------|-------|------|-------|
| `signal_generator_output` | `single` | samples × channels | The channel values. |
| `signal_generator_output_sample_numbers` | `uint64` | samples × 1 | The number of each sample. |
| `signal_generator_output_rate` | `double` | 1 × 1 | The stream's rate, in Hz. |

A connection of events has one variable for each value of the event. Those of a connection of [`Spikes`](../data_flow/events.md#spikes) events named `spike_detector_output`:

| Variable | Class | Size | Holds |
|----------|-------|------|-------|
| `spike_detector_output_sample_number` | `uint64` | events × 1 | The number of the event's sample. |
| `spike_detector_output_device_timestamp` | `uint64` | events × 1 | The time at which the device took the sample, in the device's own unit. |
| `spike_detector_output_arrival_tsc` | `uint64` | events × 1 | The CPU's timestamp counter when the sample reached Falcon. |
| `spike_detector_output_lost_sample_count` | `uint64` | events × 1 | The number of samples lost before the sample, since the start of the run. |
| `spike_detector_output_channels` | `logical` | events × channels | Whether the event names the channel. |

Every kind of event has the first four. Falcon counts channels from 0 and MATLAB counts columns from 1, so channel 0 is column 1.

The names of the variables must be valid in MATLAB: they start with a letter, have at most 63 characters and aren't words of the language, such as `end`. Two variables can't have the same name. A graph can't record the connections `signal` and `signal_rate`, for example, if the first one brings samples.

### Reading it with MATLAB

`matfile` opens the file without loading it, so a recording can be larger than the computer's memory. This program reads the first second of channel 0 and the times of the spikes, in seconds after the first sample:

```matlab
recording = matfile("recording.mat");

rate = recording.signal_generator_output_rate;
first_second = recording.signal_generator_output(1:rate, 1);

first_sample_number = recording.signal_generator_output_sample_numbers(1, 1);
spike_sample_numbers = recording.spike_detector_output_sample_number;
spike_times = (double(spike_sample_numbers) - double(first_sample_number)) / rate;
```

`load("recording.mat")` loads the whole file.

### Reading it with Python

The package `h5py` reads the file. SciPy's `loadmat` can't read version 7.3. In `h5py` a variable has its dimensions in the opposite order, e.g. channels × samples. This program reads the same values as the one for MATLAB and also the channels of the spikes:

```python
import h5py

with h5py.File("recording.mat", "r") as file:
    rate = file["signal_generator_output_rate"][0, 0]
    first_second = file["signal_generator_output"][0, : int(rate)]

    first_sample_number = file["signal_generator_output_sample_numbers"][0, 0]
    spike_sample_numbers = file["spike_detector_output_sample_number"][0, :]
    spike_channels = file["spike_detector_output_channels"][:].T.astype(bool)

spike_times = (spike_sample_numbers.astype(float) - float(first_sample_number)) / rate
print(first_second.shape)  # (number of samples,)
print(spike_channels.shape)  # (number of events, number of channels)
```

!!! warning
    A connection that brought nothing gives variables without rows. MATLAB shows them as empty. In `h5py` such a variable has the attribute `MATLAB_empty` and holds two numbers, its size in MATLAB, which are not recorded values. A program that reads a recording without spikes must check for this attribute, with `"MATLAB_empty" in variable.attrs`.

## The .bin file

The file's first line is text in JSON. It names the connections and says how the records of each are laid out. The line of a recording with one connection of samples and one of [`Spikes`](../data_flow/events.md#spikes) events, shown here on several lines:

```json
{"format": "falcon_recording", "version": 2, "slots": [
  {"name": "signal_generator_output", "kind": "samples", "channels": 70, "rate": 30000,
   "record_bytes": 288},
  {"name": "spike_detector_output", "kind": "events", "record_bytes": 48, "fields": [
    {"name": "header.sample_number", "type": "u64", "offset": 0, "bytes": 8, "count": 1},
    {"name": "header.device_timestamp", "type": "u64", "offset": 8, "bytes": 8, "count": 1},
    {"name": "header.arrival_tsc", "type": "u64", "offset": 16, "bytes": 8, "count": 1},
    {"name": "header.lost_sample_count", "type": "u64", "offset": 24, "bytes": 8, "count": 1},
    {"name": "channels", "type": "channel_mask", "offset": 32, "bytes": 16, "count": 70}]}]}
```

Chunks follow the line, up to the end of the file. All numbers in them are little-endian.

| Part of a chunk | Size | Holds |
|-----------------|------|-------|
| Connection | 4 bytes | The connection's place in `slots`, counted from 0, as an unsigned integer. |
| Record count | 4 bytes | The number of records in the chunk, as an unsigned integer. |
| Records | Record count × `record_bytes` | The records, one after another. |

A sample's record is the sample's number as an unsigned 64-bit integer, followed by the channel values in the order of the channels, each a float32. Its `record_bytes` is therefore 8 plus 4 for each channel.

An event's record holds the event's values at the places that `fields` lists:

| Entry of a field | Meaning |
|------------------|---------|
| `name` | The value's name. A value of the header has a name that starts with `header.`. |
| `type` | `bool`, an unsigned integer (`u8`, `u16`, `u32`, `u64`), a signed integer (`i8`, `i16`, `i32`, `i64`), a floating-point number (`f32`, `f64`) or `channel_mask`. |
| `offset` | The byte of the record at which the value starts, counted from 0. |
| `bytes` | The size of the whole value. |
| `count` | The number of values of that type. For a channel mask, the number of channels. |

A channel mask holds one bit per channel, in 64-bit words: channel $n$ is bit $n \bmod 64$ of word $\lfloor n / 64 \rfloor$. A bit that is set means that the event names that channel.

### Reading it with Python

This program loads a whole recording with NumPy. It takes the samples of the first connection and the sample numbers of the events of the second:

```python
import json
import struct

import numpy as np

with open("recording.bin", "rb") as file:
    slots = json.loads(file.readline())["slots"]
    chunks = [[] for _ in slots]
    while len(chunk_header := file.read(8)) == 8:
        slot_index, record_count = struct.unpack("<II", chunk_header)
        record_bytes = slots[slot_index]["record_bytes"]
        records = file.read(record_count * record_bytes)
        # After a killed run, the last record can be incomplete.
        chunks[slot_index].append(records[: len(records) // record_bytes * record_bytes])

slot = slots[0]
samples = np.frombuffer(
    b"".join(chunks[0]),
    dtype=[("sample_number", "<u8"), ("values", "<f4", (slot["channels"],))],
)
print(samples["values"].shape)  # (number of samples, number of channels)

slot = slots[1]
field = next(field for field in slot["fields"] if field["name"] == "header.sample_number")
events = np.frombuffer(
    b"".join(chunks[1]),
    dtype=np.dtype(
        {
            "names": ["sample_number"],
            "formats": ["<u8"],
            "offsets": [field["offset"]],
            "itemsize": slot["record_bytes"],
        }
    ),
)
print(events["sample_number"][:5])
```

## Size of a recording

A connection of samples with $C$ channels at the rate $f$ fills

$$
f \cdot (8 + 4 C) \text{ bytes per second}
$$

A stream of 384 channels at 30 kHz, for example, fills 46.3 MB per second, which is 167 GB per hour. A `.mat` file is slightly larger than a `.bin` file of the same recording.

## A run that is killed

Capture gathers 1024 samples of a connection before it writes them, which is 34 ms of samples at 30 kHz. A run that is killed loses the samples that were still gathered, up to 1023 for each connection. It also loses the records that had not reached the file yet:

| Type of file | Also lost |
|--------------|-----------|
| `Bin` | Up to the last 4096 bytes. A recording of a few events only can therefore be empty. |
| `Mat` | What came after the last update of the file. Capture updates it once a second. |

A power failure can lose more, because the operating system writes to the disk later.

## Lost samples

Capture writes the samples it receives and doesn't fill a gap. Lost samples therefore show in a recording as a jump in the sample numbers. An event also holds the number of samples lost before its sample.

## Limitations

- Capture records for the whole run. It can't be started or stopped during a run.
- A `.mat` file keeps the channels of 1024 samples together. Reading one channel therefore reads all the others from the disk too.
- The `.bin` format has a version number, 2 for the format described here. A later version may differ.
