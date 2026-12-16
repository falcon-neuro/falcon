#pragma once
#include <sys/prctl.h>
#include <x86intrin.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include "engine.cpp"

// Keeps the samples of an input that makes them itself on a fixed schedule at its stream's rate:
// it sleeps until shortly before each sample is due, then busy-spins to the exact time. Sleeping
// alone wakes too late for a 33 µs period, and spinning alone keeps the core at 100%. The spin
// adapts: it lasts the minimum plus the worst recent wake-up delay, so after a late wake-up the
// input sleeps less for a while, and stops sleeping if wake-ups take a whole period. Its sleep
// holds back every other processor on the core, so its processor derives from NeedsItsOwnCore.
//
// Not for an input that reads a real acquisition system: that system's own clock sets when each
// sample arrives, and pacing by this computer's clock would drift away from it.
class SamplePacer {
public:
    // Built on the core's own thread, as its processor is, so it sets that thread's timer slack:
    // Linux lets a normal thread's sleep end up to 50 µs late, longer than a whole period at 30
    // kHz.
    SamplePacer(ProcessorName processor_name, double sampling_rate,
                std::chrono::nanoseconds minimum_busy_spin)
        : sampling_rate_(sampling_rate),
          minimum_busy_spin_(minimum_busy_spin),
          wake_up_delay_decay_per_sample_(std::exp2(-1.0 / sampling_rate)) {
        if (prctl(PR_SET_TIMERSLACK, 1UL) != 0) {
            fail(processor_name, "can't set the thread's timer slack");
        }
    }

    // Waits until the sample with this index, counted from 0 at the first call, is due. Returns
    // false when the pass must end without a sample: the run is stopping, or a second of sleep
    // passed first (see sleep_until_or_stop). A late call waits not at all, so the samples it
    // missed follow one per pass, like a burst from hardware.
    [[nodiscard]] bool wait_until_due(u64 sample_index) {
        using std::chrono::steady_clock;
        if (!has_started_) {
            start_time_ = steady_clock::now();
            has_started_ = true;
        }
        const steady_clock::time_point due = due_time(sample_index);
        const steady_clock::time_point busy_spin_start = due - busy_spin_duration();
        if (steady_clock::now() < busy_spin_start) {
            if (!sleep_until_or_stop(busy_spin_start)) {
                return false;
            }
            record_wake_up_delay(steady_clock::now() - busy_spin_start);
        }
        while (steady_clock::now() < due) {
            _mm_pause();
        }
        worst_wake_up_delay_nanoseconds_ *= wake_up_delay_decay_per_sample_;
        return true;
    }

private:
    double sampling_rate_;
    std::chrono::nanoseconds minimum_busy_spin_;
    bool has_started_ = false;
    std::chrono::steady_clock::time_point start_time_;
    // Jumps up at once with a late wake-up and halves every second, so one slow wake-up makes the
    // input sleep less for a while instead of being late again on the next sample.
    double worst_wake_up_delay_nanoseconds_ = 0;
    double wake_up_delay_decay_per_sample_;

    [[nodiscard]] std::chrono::nanoseconds busy_spin_duration() const {
        return minimum_busy_spin_ +
               std::chrono::nanoseconds(static_cast<std::chrono::nanoseconds::rep>(
                   std::llround(worst_wake_up_delay_nanoseconds_)));
    }

    void record_wake_up_delay(std::chrono::steady_clock::duration wake_up_delay) {
        const auto wake_up_delay_nanoseconds = static_cast<double>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(wake_up_delay).count());
        worst_wake_up_delay_nanoseconds_ =
            std::max(worst_wake_up_delay_nanoseconds_, wake_up_delay_nanoseconds);
    }

    // On a fixed schedule from the first call, so the samples don't drift.
    [[nodiscard]] std::chrono::steady_clock::time_point due_time(u64 sample_index) const {
        return start_time_ + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                 std::chrono::duration<double>(static_cast<double>(sample_index) /
                                                               sampling_rate_));
    }
};
