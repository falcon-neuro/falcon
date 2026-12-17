#!/usr/bin/env python3
"""Stands in for a compiled pipeline, so that a test of the viewer knows every sample it is shown.

Copied into a pipeline's folder as its executable, it shares one Capture's block as
src/processors/capture.cpp does, whose first comment gives the block's layout. It reads two files
beside it: capture.json, the block's connections, and emit_to.txt, the number of samples it is to
have shared so far, which a test raises, and writes into emitted.txt how many it has. It ends at an
interrupt, as a pipeline does.

Every channel is 0 but for a step down to SPIKE_MICROVOLTS, SPIKE_SAMPLES long, once in
SAMPLES_PER_SPIKE samples, each channel CHANNEL_DELAY samples after the one before. With
"is_noise", every sample differs from the next instead, so that no part of a picture looks like
another. "tones" adds sines to every channel, each [hertz, microvolts], with a whole number of
cycles in SAMPLES_PER_SPIKE samples, "gains" has a factor for each channel, and "offset" is added
to every sample. "clock_offset" is added to every sample number. A connection of events has one
event at the start of each of those steps, which names its channel, or with 0
channels one at the start of every SAMPLES_PER_SPIKE samples, which names none.
"""
import json
import math
import mmap
import os
import shutil
import signal
import struct
import sys
import time
from pathlib import Path

SAMPLES_PER_SPIKE = 1000
SPIKE_SAMPLES = 5
SPIKE_MICROVOLTS = -80.0
CHANNEL_DELAY = 100
CHANNELS_PER_MASK_WORD = 64
EVENT_HEADER_BYTES = 32
SECONDS_BETWEEN_LOOKS = 0.002


def noise_microvolts(sample, channel):
    own_phase = (sample - channel * CHANNEL_DELAY) % SAMPLES_PER_SPIKE
    return float(own_phase * own_phase * 31 % 161 - 80)


def signal_microvolts(connection, sample, channel):
    """What a connection of samples shares for a channel."""
    if connection.get("is_noise"):
        value = noise_microvolts(sample, channel)
    elif (sample - channel * CHANNEL_DELAY) % SAMPLES_PER_SPIKE < SPIKE_SAMPLES:
        value = connection.get("microvolts", SPIKE_MICROVOLTS)
    else:
        value = 0.0
    seconds = sample % SAMPLES_PER_SPIKE / connection["rate"]
    for hertz, microvolts in connection.get("tones", []):
        value += microvolts * math.sin(2 * math.pi * hertz * seconds)
    gain = connection["gains"][channel] if "gains" in connection else 1.0
    return value * gain + connection.get("offset", 0.0)


def event_record_bytes(channels):
    mask_words = (channels + CHANNELS_PER_MASK_WORD - 1) // CHANNELS_PER_MASK_WORD
    return EVENT_HEADER_BYTES + mask_words * 8


def described_slots(connections):
    """The block's connections as its first line describes them, with room for that line."""
    offset = 64 * 1024
    slots = []
    for connection in connections:
        channels = connection["channels"]
        slot = {"name": connection["name"], "kind": connection["kind"]}
        if connection["kind"] == "samples":
            slot |= {"channels": channels, "rate": connection["rate"],
                     "record_bytes": 8 + 4 * channels}
        else:
            fields = [{"name": "header.sample_number", "type": "u64", "offset": 0, "bytes": 8,
                       "count": 1}]
            if channels > 0:
                fields.append({"name": "channels", "type": "channel_mask",
                               "offset": EVENT_HEADER_BYTES,
                               "bytes": event_record_bytes(channels) - EVENT_HEADER_BYTES,
                               "count": channels})
            slot |= {"record_bytes": event_record_bytes(channels), "fields": fields}
        slot |= {"count_offset": offset, "records_offset": offset + 64,
                 "ring_records": connection["ring_records"]}
        offset += 64 + slot["record_bytes"] * slot["ring_records"]
        offset += -offset % 64
        slots.append(slot)
    return slots, offset


class SharedConnection:
    def __init__(self, block, connection, slot):
        self._block = block
        self._connection = connection
        self._slot = slot
        self._count = 0
        self._payloads = {}

    def share(self, sample):
        """Shares what this connection has of a sample, if it has anything."""
        if any(first <= sample < end for first, end in self._connection.get("lost", [])):
            return
        number = sample + self._connection.get("clock_offset", 0)
        if self._connection["kind"] == "samples":
            self._write(struct.pack("<Q", number) + self._values_of(sample % SAMPLES_PER_SPIKE))
            return
        channel, rest = divmod(sample % SAMPLES_PER_SPIKE, CHANNEL_DELAY)
        if rest != 0:
            return
        mask = 0
        for spiking in range(channel, self._connection["channels"],
                             SAMPLES_PER_SPIKE // CHANNEL_DELAY):
            mask |= 1 << spiking
        has_event = channel == 0 if self._connection["channels"] == 0 else mask != 0
        if has_event:
            header = struct.pack("<QQQQ", number, 0, 0, 0)
            mask_bytes = self._slot["record_bytes"] - EVENT_HEADER_BYTES
            self._write(header + mask.to_bytes(mask_bytes, "little"))

    def _values_of(self, phase):
        if phase not in self._payloads:
            values = [signal_microvolts(self._connection, phase, channel)
                      for channel in range(self._connection["channels"])]
            self._payloads[phase] = struct.pack(f"<{len(values)}f", *values)
        return self._payloads[phase]

    def _write(self, record):
        place = self._count % self._slot["ring_records"]
        start = self._slot["records_offset"] + place * len(record)
        self._block[start:start + len(record)] = record
        self._count += 1
        # "<Q" would write one byte after the other, and the viewer reads a number in between.
        struct.pack_into("@Q", self._block, self._slot["count_offset"], self._count)


def main():
    folder = Path(sys.argv[0]).resolve().parent
    signal.signal(signal.SIGINT, lambda *_: sys.exit(0))
    connections = json.loads((folder / "capture.json").read_text())
    slots, byte_count = described_slots(connections)
    first_line = json.dumps({"format": "falcon_shared_capture", "version": 1, "slots": slots})

    pipeline_directory = Path("/dev/shm/falcon") / folder.name
    shutil.rmtree(pipeline_directory, ignore_errors=True)
    run_directory = pipeline_directory / f"run_{time.monotonic_ns()}"
    run_directory.parent.parent.mkdir(mode=0o700, exist_ok=True)
    run_directory.mkdir(parents=True)
    try:
        with open(run_directory / "capture", "w+b") as file:
            os.ftruncate(file.fileno(), byte_count)
            with mmap.mmap(file.fileno(), byte_count) as block:
                block[:len(first_line) + 1] = first_line.encode() + b"\n"
                shared = [SharedConnection(block, connection, slot)
                          for connection, slot in zip(connections, slots)]
                print("now log engine: all processors are built, the pipeline is running",
                      flush=True)
                next_sample = 0
                while True:
                    text = (folder / "emit_to.txt").read_text()
                    for sample in range(next_sample, int(text) if text else next_sample):
                        for connection in shared:
                            connection.share(sample)
                        next_sample = sample + 1
                    (folder / "emitted.txt").write_text(str(next_sample))
                    time.sleep(SECONDS_BETWEEN_LOOKS)
    finally:
        shutil.rmtree(pipeline_directory, ignore_errors=True)


if __name__ == "__main__":
    main()
