---
description: "Falcon's EventGenerator: an event at a fixed rate, timed by the samples of a stream. Its input and output, its option, the samples on which its events fall and its limitations."
---

# EventGenerator

{{ api("EventGenerator") }} emits an event at a fixed rate. It times the events by the samples of its input, so every event falls on a sample of that stream.

It can be used to test a graph without a detector or for sham stimulation at a fixed rate. In a graph without acquisition hardware, [`SignalGenerator`](signal_generator.md) can provide the samples.

## Input and output

| | Name | Carries |
|-|------|---------|
| Input | `input` | Samples. The generator uses their numbers and ignores the channel values. |
| Output | `output` | [`ScheduledEvent`](../data_flow/events.md#scheduledevent) events: one each time the period has passed. |

## Option

| Option | Meaning | Default |
|--------|---------|---------|
| `rate` | The number of events per second, in Hz. It may be a fraction: a rate of 0.1 gives one event every 10 s. It must be above 0 and can't be above the input's rate. | 1 |

## Schedule

The first event falls on the first sample that the generator receives. Let $n_1$ be the number of that sample, $f_s$ the input's rate and $r$ the rate of the events. Event $k$ is due on sample

$$
n_k = n_1 + \text{round}\left( (k - 1) \, \frac{f_s}{r} \right)
$$

With an input at 30 kHz and a rate of 7 Hz, the period is 4285.71 samples:

| Event | 1 | 2 | 3 | 4 | 5 |
|-------|---|---|---|---|---|
| Due after the first event (samples) | 0 | 4286 | 8571 | 12857 | 17143 |
| Since the event before (samples) | | 4286 | 4285 | 4286 | 4286 |

When the period isn't a whole number of samples, the time between two events varies by one sample. Each due sample is counted from the first event, so the rounding doesn't add up over a run.

The events follow the clock of the device that takes the samples, not the computer's clock.

## Lost samples

If the sample on which an event is due was lost, the event falls on the first sample after the gap. If several events were due in the gap, only one is emitted. The events after it keep to the schedule.

## Delay

The generator adds no delay: an event that falls on sample $n$ is made from sample $n$.

## Limitations

- The generator can't emit events at random times.
- The number that an event holds is a 32-bit value. After event 4,294,967,295 the numbers start again from 0, which takes 49.7 days at a rate of 1 kHz.
