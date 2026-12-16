# /// script
# requires-python = ">=3.12"
# dependencies = ["h5py", "numpy", "pyqt6", "pyqtgraph"]
# ///
"""Plots a file that Capture wrote, a .bin or a .mat.

    uv run src/tests/plot_recording.py <the program's folder>/runs/<run>/recording.mat

Every signal is plotted over the whole recording, a panel per channel: the wheel zooms into time and
dragging moves through it. Events are drawn as vertical lines, a colour per slot. An event with a
mask of a signal's channels, such as a spike, is drawn on those channels only. The time axis is the
first signal's: an event doesn't say which signal numbered it.

A .bin file describes itself: its first line is JSON that names each connection (a slot) and says how
its records are laid out. Chunks follow, each a u32 for the slot, a u32 for the number of records,
then that many records of that slot. A sample's record is its number as a u64 and its channels'
values in order as float32. An event's record is the event as it was in memory, and the first line
lists its fields, each with its name, type, place, size and count: a field of the event's header is
named header.sample_number and so on. All little-endian. A file of version 1, where an event's
record is its header alone, is read too. A .bin file is read into memory whole.

A .mat file is an HDF5 file, in which a slot of samples called signal is the variables signal,
signal_sample_numbers and signal_rate, and a slot of events called spikes is one variable per field,
e.g. spikes_sample_number. Its samples are read as they are drawn, never all at once.
"""

import argparse
import bisect
import dataclasses
import itertools
import json
import math
import os
import pathlib
import struct

import h5py
import numpy as np
import pyqtgraph as pg
from PyQt6.QtWidgets import QScrollArea

# An event of a version 1 file, under the names a version 2 file gives the same fields.
HEADER_ONLY_EVENT_TYPE = np.dtype(
    [
        ("header.sample_number", "<u8"),
        ("header.device_timestamp", "<u8"),
        ("header.arrival_tsc", "<u8"),
        ("header.lost_sample_count", "<u8"),
    ]
)
NUMBER_TYPES = {
    "bool": "?",
    "u8": "<u1",
    "u16": "<u2",
    "u32": "<u4",
    "u64": "<u8",
    "i8": "<i1",
    "i16": "<i2",
    "i32": "<i4",
    "i64": "<i8",
    "f32": "<f4",
    "f64": "<f8",
}
SAMPLE_NUMBER = "header.sample_number"
CHUNK_HEADER = struct.Struct("<II")
# In this order, neighbours can be told apart with any colour vision.
EVENT_COLOURS = [
    "#257de0",
    "#f47230",
    "#00b894",
    "#f2a600",
    "#ee7fac",
    "#008a17",
    "#6a4ce2",
    "#ec4647",
]
SIGNAL_COLOUR = "#212121"
STRETCHES_DRAWN = 4000  # about a wide screen's pixels
VALUES_READ_AT_ONCE = 8_000_000
VALUES_IN_VIEW = 1_000_000_000  # more would take many seconds to read at each zoom


def event_type_of(slot: dict) -> np.dtype:
    """An event's record, from the fields its slot lists. The bytes between fields are skipped."""
    names, formats, offsets = [], [], []
    for field in slot["fields"]:
        if field["type"] == "channel_mask":
            # Kept as its 64-bit words; channels_of_mask() turns them into one bool per channel.
            field_format = ("<u8", (field["bytes"] // 8,))
        elif field["type"] not in NUMBER_TYPES:
            raise SystemExit(f"slot {slot['name']} has a field of an unknown type, {field['type']}")
        elif field["count"] == 1:
            field_format = NUMBER_TYPES[field["type"]]
        else:
            field_format = (NUMBER_TYPES[field["type"]], (field["count"],))
        names.append(field["name"])
        formats.append(field_format)
        offsets.append(field["offset"])
    return np.dtype(
        {"names": names, "formats": formats, "offsets": offsets, "itemsize": slot["record_bytes"]}
    )


def channels_of_mask(words: np.ndarray, channel_count: int) -> np.ndarray:
    """One row per event, one bool per channel: bit n of word n // 64 is channel n."""
    bits = np.unpackbits(np.ascontiguousarray(words).view(np.uint8), axis=1, bitorder="little")
    return bits[:, :channel_count].astype(bool)


def record_type_of(slot: dict) -> np.dtype:
    if slot["kind"] == "samples":
        record_type = np.dtype([("sample_number", "<u8"), ("values", "<f4", (slot["channels"],))])
    elif slot["kind"] == "events":
        record_type = event_type_of(slot) if "fields" in slot else HEADER_ONLY_EVENT_TYPE
    else:
        raise SystemExit(f"slot {slot['name']} is of an unknown kind, {slot['kind']}")
    if record_type.itemsize != slot["record_bytes"]:
        raise SystemExit(
            f"slot {slot['name']} says its records take {slot['record_bytes']} bytes, "
            f"not the {record_type.itemsize} of its kind"
        )
    return record_type


def read_bin_recording(path: pathlib.Path) -> tuple[dict, dict[str, np.ndarray]]:
    with open(path, "rb") as file:
        description = json.loads(file.readline())
        data = file.read()
    if description.get("format") != "falcon_recording" or description.get("version") not in (1, 2):
        raise SystemExit(f"{path} is not a falcon_recording file of version 1 or 2")

    slots = description["slots"]
    record_types = [record_type_of(slot) for slot in slots]
    chunks: list[list[memoryview]] = [[] for _ in slots]
    view = memoryview(data)
    offset = 0
    while offset + CHUNK_HEADER.size <= len(data):
        slot_index, record_count = CHUNK_HEADER.unpack_from(data, offset)
        offset += CHUNK_HEADER.size
        if slot_index >= len(slots):
            raise SystemExit(
                f"{path} holds a chunk of slot {slot_index}, which it doesn't describe"
            )
        byte_count = record_count * record_types[slot_index].itemsize
        if offset + byte_count > len(data):
            # The last chunk is cut short, e.g. because the run was killed.
            break
        chunks[slot_index].append(view[offset : offset + byte_count])
        offset += byte_count

    records = {
        slot["name"]: np.frombuffer(b"".join(chunks[slot_index]), dtype=record_types[slot_index])
        for slot_index, slot in enumerate(slots)
    }
    return description, records


class MatRows:
    """Rows of a .mat file's variable, read from the disk only as they are asked for, by a place or
    by places such as [first:last]. HDF5 holds a row as MATLAB shows it as a column."""

    def __init__(self, variable: h5py.Dataset, columns: int | slice) -> None:
        self.variable = variable
        self.columns = columns

    def __len__(self) -> int:
        # What stands in a variable without rows isn't its values (see rows_of_mat_variable()).
        return 0 if "MATLAB_empty" in self.variable.attrs else self.variable.shape[1]

    def __getitem__(self, places: int | slice) -> np.ndarray:
        return self.variable[self.columns, places].T


class MatSamples:
    """A .mat file's slot of samples, under the names that a .bin file's records give its parts."""

    def __init__(self, numbers: h5py.Dataset, values: h5py.Dataset) -> None:
        self.parts = {"sample_number": MatRows(numbers, 0), "values": MatRows(values, slice(None))}

    def __len__(self) -> int:
        return len(self.parts["sample_number"])

    def __getitem__(self, part: str) -> MatRows:
        return self.parts[part]


def rows_of_mat_variable(variable: h5py.Dataset) -> np.ndarray:
    """All of a variable, as MATLAB shows it. One without rows holds its dimensions instead."""
    if "MATLAB_empty" in variable.attrs:
        return np.empty(tuple(int(count) for count in variable[()]), dtype=np.uint8)
    return variable[()].T


def events_of_mat_slot(
    slot_name: str, variables: dict[str, h5py.Dataset]
) -> tuple[dict, np.ndarray]:
    """The description and the records that a .bin file gives the same events. A mask's channels
    are put back into 64-bit words."""
    fields, columns = [], {}
    for variable_name, variable in variables.items():
        field_name = variable_name.removeprefix(f"{slot_name}_")
        rows = rows_of_mat_variable(variable)
        field = {"name": field_name, "count": rows.shape[1]}
        if f"header.{field_name}" in HEADER_ONLY_EVENT_TYPE.names:
            field["name"] = f"header.{field_name}"
        if field_name == "channels" and variable.attrs["MATLAB_class"] == b"logical":
            field["type"] = "channel_mask"
            padded = np.zeros((rows.shape[0], math.ceil(rows.shape[1] / 64) * 64), dtype=np.uint8)
            padded[:, : rows.shape[1]] = rows
            rows = np.packbits(padded, axis=1, bitorder="little").view("<u8")
        else:
            field["type"] = variable.attrs["MATLAB_class"].decode()
            if rows.shape[1] == 1:
                rows = rows[:, 0]
        fields.append(field)
        columns[field["name"]] = rows
    records = np.empty(
        min(len(rows) for rows in columns.values()),
        dtype=[(name, rows.dtype, rows.shape[1:]) for name, rows in columns.items()],
    )
    for name, rows in columns.items():
        records[name] = rows[: len(records)]
    return {"name": slot_name, "kind": "events", "fields": fields}, records


def read_mat_recording(path: pathlib.Path) -> tuple[dict, dict[str, np.ndarray | MatSamples]]:
    # Left open, since the samples are read from it later.
    file = h5py.File(path)
    # By their place in the file, which is the order of Capture's connections.
    names = sorted(file, key=lambda name: h5py.h5o.get_info(file[name].id).addr)

    slots, records, names_in_slots = [], {}, set()
    for name in names:
        parts = [name, f"{name}_sample_numbers", f"{name}_rate"]
        if not all(part in file for part in parts):
            continue
        values, numbers, rate = (file[part] for part in parts)
        channel_count = int(values[1]) if "MATLAB_empty" in values.attrs else values.shape[0]
        slots.append(
            {"name": name, "kind": "samples", "channels": channel_count, "rate": rate[0, 0]}
        )
        records[name] = MatSamples(numbers, values)
        names_in_slots.update(parts)

    event_variables: dict[str, dict[str, h5py.Dataset]] = {
        name.removesuffix("_sample_number"): {}
        for name in names
        if name.endswith("_sample_number") and name not in names_in_slots
    }
    for name in names:
        if name in names_in_slots:
            continue
        slot_names = [
            slot_name for slot_name in event_variables if name.startswith(f"{slot_name}_")
        ]
        if slot_names:
            # The longest, for a slot whose name starts with another's.
            event_variables[max(slot_names, key=len)][name] = file[name]
        else:
            print(f"{name}: not drawn, since the file gives it no sample number")
    for slot_name, variables in event_variables.items():
        slot, records[slot_name] = events_of_mat_slot(slot_name, variables)
        slots.append(slot)
    return {"slots": slots}, records


def read_recording(
    path: pathlib.Path,
) -> tuple[dict, dict[str, np.ndarray | MatSamples]]:
    """Returns the file's description and each slot's records, by the slot's name."""
    if path.suffix.lower() == ".mat":
        return read_mat_recording(path)
    return read_bin_recording(path)


def points_to_draw(
    samples: np.ndarray | MatSamples, first_row: int, end_row: int
) -> tuple[np.ndarray, np.ndarray]:
    """Sample numbers, and a row of the channels' values for each. Of more rows than a screen can
    show, only the smallest and the largest value of each stretch, so no spike is missed."""
    numbers, values = samples["sample_number"], samples["values"]
    if end_row - first_row <= 2 * STRETCHES_DRAWN:
        return numbers[first_row:end_row], values[first_row:end_row]
    edges = np.linspace(first_row, end_row, STRETCHES_DRAWN + 1).astype(np.int64)
    values_in_stretch = (
        (end_row - first_row) // STRETCHES_DRAWN * values[first_row : first_row + 1].size
    )
    stretches_at_once = max(1, VALUES_READ_AT_ONCE // values_in_stretch)
    drawn_numbers, drawn_values = [], []
    for first_stretch in range(0, STRETCHES_DRAWN, stretches_at_once):
        part_edges = edges[first_stretch : first_stretch + stretches_at_once + 1]
        part = values[part_edges[0] : part_edges[-1]]
        starts = part_edges[:-1] - part_edges[0]
        extremes = [np.minimum.reduceat(part, starts), np.maximum.reduceat(part, starts)]
        drawn_values.append(np.stack(extremes, axis=1).reshape(-1, part.shape[1]))
        drawn_numbers.append(np.repeat(numbers[part_edges[0] : part_edges[-1]][starts], 2))
    return np.concatenate(drawn_numbers), np.concatenate(drawn_values)


@dataclasses.dataclass
class Signal:
    samples: np.ndarray | MatSamples
    panels: list[pg.PlotItem]
    curves: list[pg.PlotDataItem]


def draw_signals(signals: list[Signal], first_sample_number: int, rate: float) -> None:
    """Draws the part of each signal that is in view."""
    view_start, view_end = signals[0].panels[0].getViewBox().viewRange()[0]
    for signal in signals:
        numbers = signal.samples["sample_number"]
        # One sample more on each side, so the line reaches the view's edges.
        first_row = bisect.bisect_left(numbers, first_sample_number + math.floor(view_start * rate))
        end_row = bisect.bisect_left(numbers, first_sample_number + math.ceil(view_end * rate))
        drawn_numbers, drawn_values = points_to_draw(
            signal.samples, max(first_row - 1, 0), min(end_row + 1, len(signal.samples))
        )
        # By the sample numbers, so lost samples don't shift everything after them.
        seconds = (drawn_numbers.astype(np.int64) - first_sample_number) / rate
        for channel, curve in enumerate(signal.curves):
            curve.setData(seconds, drawn_values[:, channel])


def add_signal(
    plots: pg.GraphicsLayoutWidget, slot: dict, samples: np.ndarray | MatSamples
) -> Signal:
    numbers = samples["sample_number"]
    lost_sample_count = int(numbers[-1]) - int(numbers[0]) + 1 - len(samples)
    plots.nextRow()
    plots.addLabel(
        f"{slot['name']}: {slot['channels']} channel{'' if slot['channels'] == 1 else 's'} at "
        f"{slot['rate']:g} Hz, {len(samples)} samples, {lost_sample_count} lost"
    )
    signal = Signal(samples, [], [])
    for channel in range(slot["channels"]):
        plots.nextRow()
        panel = plots.addPlot()
        plots.ci.layout.setRowPreferredHeight(plots.ci.currentRow, 100)
        plots.ci.layout.setRowStretchFactor(plots.ci.currentRow, 1)
        panel.showGrid(x=True, y=True, alpha=0.15)
        panel.setMouseEnabled(y=False)
        panel.setLabel("left", f"channel {channel}<br>(µV)")
        panel.getAxis("left").setWidth(100)
        panel.getAxis("left").enableAutoSIPrefix(False)
        panel.getAxis("bottom").enableAutoSIPrefix(False)
        panel.getAxis("bottom").setStyle(showValues=False)
        signal.panels.append(panel)
        signal.curves.append(panel.plot(pen=SIGNAL_COLOUR))
    return signal


def add_events(
    signals: list[Signal], slot: dict, events: np.ndarray, seconds: np.ndarray, colour: str
) -> None:
    pen = pg.mkPen(colour, width=2)
    for signal in signals:
        channel_count = len(signal.panels)
        is_on_channel = np.ones((len(events), channel_count), dtype=bool)
        for field in slot.get("fields", []):
            if field["type"] == "channel_mask" and field["count"] == channel_count:
                is_on_channel = channels_of_mask(events[field["name"]], channel_count)
                break
        for channel, panel in enumerate(signal.panels):
            panel.addItem(pg.VTickGroup(seconds[is_on_channel[:, channel]], yrange=[0, 1], pen=pen))
    # An empty line, since the legend can't show a VTickGroup.
    signals[0].panels[0].plot(pen=pen, name=slot["name"])


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("recording", type=pathlib.Path)
    parser.add_argument(
        "--output", type=pathlib.Path, help="save a PNG instead of opening a window"
    )
    arguments = parser.parse_args()

    description, records = read_recording(arguments.recording)
    for slot in description["slots"]:
        print(f"{slot['name']}: {len(records[slot['name']])} {slot['kind']}")
    slots = [slot for slot in description["slots"] if len(records[slot["name"]]) > 0]
    sample_slots = [slot for slot in slots if slot["kind"] == "samples"]
    event_slots = [slot for slot in slots if slot["kind"] == "events"]
    if not sample_slots:
        raise SystemExit("nothing to plot: the recording holds no samples")

    if arguments.output is not None:
        os.environ["QT_QPA_PLATFORM"] = "offscreen"
    application = pg.mkQApp("plot_recording")
    pg.setConfigOptions(background="w", foreground="k")
    plots = pg.GraphicsLayoutWidget()
    signals = [add_signal(plots, slot, records[slot["name"]]) for slot in sample_slots]
    panels = [panel for signal in signals for panel in signal.panels]

    rate = sample_slots[0]["rate"]
    first_sample_number = int(signals[0].samples["sample_number"][0])
    panels[-1].getAxis("bottom").setStyle(showValues=True)
    panels[-1].setLabel("bottom", f"time since sample {first_sample_number} (s)")
    panels[0].addLegend(offset=(-10, 5), brush="#ffffffd0")
    for event_slot, colour in zip(event_slots, itertools.cycle(EVENT_COLOURS)):
        events = records[event_slot["name"]]
        if SAMPLE_NUMBER not in events.dtype.names:
            print(f"{event_slot['name']}: not drawn, since its events have no sample number")
            continue
        seconds = (events[SAMPLE_NUMBER].astype(np.int64) - first_sample_number) / rate
        add_events(signals, event_slot, events, seconds, colour)

    start = min(int(signal.samples["sample_number"][0]) for signal in signals)
    end = max(int(signal.samples["sample_number"][-1]) for signal in signals)
    # A little wider than the samples, so an event on the first or last one isn't on the edge.
    margin = max(end - start, 1) * 0.01
    start_second = (start - margin - first_sample_number) / rate
    end_second = (end + margin - first_sample_number) / rate
    values_per_second = sum(slot["channels"] * slot["rate"] for slot in sample_slots)
    seconds_in_view = min(end_second - start_second, VALUES_IN_VIEW / values_per_second)
    if seconds_in_view < end_second - start_second:
        print(
            f"{seconds_in_view:.0f} s of {(end - start) / rate:.0f} s are in view: drag to move on"
        )
    for panel in panels:
        panel.setLimits(xMin=start_second, xMax=end_second, maxXRange=seconds_in_view)
        if panel is not panels[0]:
            panel.setXLink(panels[0])
    panels[0].setXRange(start_second, start_second + seconds_in_view, padding=0)
    draw_signals(signals, first_sample_number, rate)

    if arguments.output is not None:
        plots.resize(1800, 300 * len(panels) + 100)
        if not plots.grab().save(str(arguments.output), "PNG"):
            raise SystemExit(f"could not save {arguments.output}")
        print(f"saved {arguments.output}")
    else:
        # It redraws only for as long as this variable holds it.
        redraw = pg.SignalProxy(  # noqa: F841
            panels[0].getViewBox().sigXRangeChanged,
            rateLimit=20,
            slot=lambda _: draw_signals(signals, first_sample_number, rate),
        )
        plots.setMinimumHeight(100 * len(panels))
        window = QScrollArea()
        window.setWindowTitle(str(arguments.recording))
        window.setWidgetResizable(True)
        window.setWidget(plots)
        window.resize(1200, 800)
        window.show()
        application.exec()


if __name__ == "__main__":
    main()
