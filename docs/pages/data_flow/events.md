---
description: "The events that Falcon's built-in processors emit: for each one, the processor that emits it, the sample it belongs to, what it holds and what it leaves out."
---

# Events

A processor emits an event when something happens, for example when a channel crosses a threshold on a sample.

Every event belongs to a sample and holds that sample's header, which is described under [Streams](streams.md). The sample's number in the header places the event in the signal. The time at which the sample reached Falcon is what [`LatencyBenchmark`](../processors/latency_benchmark.md) counts from.

## Spikes

[`SpikeDetector`](../processors/spike_detector.md) emits one {{ api("Spikes") }} event for each sample on which at least one channel crossed its threshold.

The event holds the header of that sample and a mask with one bit per channel, set for every channel that crossed on that sample. Channels that cross on the same sample share one event, so one event can stand for several spikes.

The event marks the crossing of the threshold. The spike's peak comes on that sample or later. The event holds no waveform and no amplitude.

## Ripple

[`RippleDetector`](../processors/ripple_detector.md) emits a {{ api("Ripple") }} event when the power of its input rises above its threshold. One ripple gives one event.

The event belongs to the sample on which the power crossed the threshold. A ripple begins before that sample, because its power has to rise to the threshold first.

The event holds the header of that sample only. The power is one value for the whole stream, so the event names no channel. It says neither how strong the ripple becomes nor how long it lasts.

## LockoutChange

[`RippleDetector`](../processors/ripple_detector.md) emits a {{ api("LockoutChange") }} event each time its lockout begins or ends, so that the lockout can be recorded and shown on its exact samples.

The event holds the header of the sample on which the lockout began or ended, and `is_in_lockout`: on when it began, off when it ended. The lockout begins on the sample that crossed the threshold, the same sample as its `Ripple` event, and ends on the first sample tested after it.

## TriggerEvent

[`Trigger`](../processors/trigger.md) emits a {{ api("TriggerEvent") }} each time it fires. A `TriggerEvent` stands for a decision to act. Connected to [`PCIeParallelOutput`](../processors/pcie_parallel_output.md), for example, each one starts a pulse.

The event holds the header of the sample whose event made the trigger fire. It doesn't say which channels were named before, or on which samples.

## LevelCrossings

[`LevelCrossingDetector`](../processors/level_crossing_detector.md) emits one {{ api("LevelCrossings") }} event for each sample on which at least one channel crossed its level in the chosen direction.

The event holds what a `Spikes` event holds: the header of that sample and a mask of the channels that crossed on it. The direction is an option of the detector, so the event can mark an upward or a downward crossing.

## ScheduledEvent

[`EventGenerator`](../processors/event_generator.md) emits a {{ api("ScheduledEvent") }} at a fixed rate, timed by the samples of its input.

The event holds the header of the sample it falls on and its own number, counted from 1. If a full [ring](rings.md) drops an event, the numbers show the gap. It says nothing about the channel values.
