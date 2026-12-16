#pragma once
#include <cmath>
#include "../core/engine.cpp"

/// A tick of EventGenerator, numbered from 1, on the sample it fell on.
struct ScheduledEvent : Event {
    SampleHeader header{};
    u32 count = 0;  // number of this event since the start, from 1
};

struct EventGeneratorOptions {
    /// How many events it emits per second, in Hz, timed by the samples of its input. It must be
    /// above 0 and at most the input's sampling rate.
    double rate = 1;
};

/// Emits an event at a fixed rate, each on a sample of its input, e.g. to try a graph without a
/// detector, or for a sham stimulation at a fixed rate that lies exactly on the recording.
template <typename InputStreamInfo, EventGeneratorOptions options>
struct EventGenerator {
    static_assert(options.rate > 0, "the rate must be above 0");
    static_assert(
        options.rate <= InputStreamInfo::rate,
        "the rate can't be above the input's sampling rate: at most one event per sample");

    struct Connections {
        /// The signal whose samples time the events. Only their sample numbers are read.
        SampleInputBuffer<InputStreamInfo> input;
        /// One event each time the period has passed, on the first sample at or after it,
        /// numbered from 1. If that sample was lost, the event comes on the first sample after the
        /// gap; several due in one gap give one event.
        EventOutputBuffer<ScheduledEvent, 1> output;
    };

    explicit EventGenerator(ProcessorName processor_name) : name(processor_name, this) {}

    RegisteredName name;

    void process(Connections connections) {
        if (connections.input.is_empty()) {
            return;
        }
        const u64 sample_number = connections.input.header.sample_number;
        if (!has_seen_sample_) {
            first_sample_number_ = sample_number;
            has_seen_sample_ = true;
        }
        if (sample_number < due_sample_number()) {
            return;
        }
        ++emitted_count_;
        connections.output.push(connections.input.header,
                                ScheduledEvent{.count = static_cast<u32>(emitted_count_)});
        // After lost samples, the periods they spanned are skipped, so no burst of late events
        // follows a gap.
        while (due_sample_number() <= sample_number) {
            ++period_index_;
        }
    }

private:
    static constexpr double samples_per_period = InputStreamInfo::rate / options.rate;

    bool has_seen_sample_ = false;
    u64 first_sample_number_ = 0;
    u64 period_index_ = 0;
    u64 emitted_count_ = 0;

    // Each due sample is counted from the first, never from the previous event, so a period that
    // isn't a whole number of samples doesn't add up to a drift.
    [[nodiscard]] u64 due_sample_number() const {
        return first_sample_number_ + static_cast<u64>(std::llround(
                                          static_cast<double>(period_index_) * samples_per_period));
    }
};
