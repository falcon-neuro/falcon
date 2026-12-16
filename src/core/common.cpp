#pragma once
#include <x86intrin.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <mutex>
#include <stdexcept>
#include <thread>

// What both the logger and the engine build on.

using u32 = std::uint32_t;
using u64 = std::uint64_t;

// --- Memory that cores share ---

// The alignment that keeps what one core writes apart from what another core reads or writes. Two
// cache lines, not one: the CPU may fetch the line next to the one it touches along with it.
inline constexpr std::size_t BYTES_BETWEEN_CORES = 128;

// --- Run state ---

// Every variable of the engine's at namespace scope is in this namespace: a processor in
// pipeline.cpp is a local variable of the user's naming, and one named like a global variable
// shadows it, which the pipeline's build refuses (-Wshadow, -Werror).
namespace falcon {

// Every core's loop runs while it is set. Cleared by stop_pipeline() only, which also wakes the
// cores asleep in sleep_until_or_stop().
std::atomic<bool> is_pipeline_running = true;

std::mutex stop_mutex;
std::condition_variable stop_signal;

}  // namespace falcon

// On a stop signal, or from a core whose processor threw.
void stop_pipeline() noexcept {
    try {
        // Cleared under the lock, so that a sleeper can't miss it between its test of the flag
        // and its sleep.
        const std::scoped_lock lock(falcon::stop_mutex);
        falcon::is_pipeline_running = false;
    } catch (...) {
        // A sleeper that misses the wake-up sees the stop at the end of its sleep, a second at
        // most.
        falcon::is_pipeline_running = false;
    }
    falcon::stop_signal.notify_all();
}

// For an input processor that waits for something due at a time of its own, e.g. its next event:
// sleeps until `due`, until the run stops, or for a second at most, whichever comes first, so that
// a stop is seen at once and its core still makes a pass every second. Returns whether `due` has
// come. The sleep holds back every other processor on the core, so a processor that calls this
// derives from NeedsItsOwnCore, or the designer lets it share its core.
[[nodiscard]] bool sleep_until_or_stop(std::chrono::steady_clock::time_point due) {
    constexpr std::chrono::seconds longest_sleep{1};
    const std::chrono::steady_clock::time_point wake_time =
        std::min(due, std::chrono::steady_clock::now() + longest_sleep);
    std::unique_lock lock(falcon::stop_mutex);
    falcon::stop_signal.wait_until(lock, wake_time,
                                   [] { return !falcon::is_pipeline_running.load(); });
    return std::chrono::steady_clock::now() >= due;
}

// --- Processor names ---

[[nodiscard]] constexpr bool is_letter_or_digit(char character) {
    return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
           (character >= '0' && character <= '9');
}

// A processor's name, as the user gave it in the UI: the same as its variable's in pipeline.cpp.
// consteval, so it is a string literal, whose text outlives the processor: the main thread may
// print a line about it after it is gone.
class ProcessorName {
public:
    consteval ProcessorName(const char* text) : text_(text) {
        if (text[0] == '\0') {
            throw std::invalid_argument("a processor's name can't be empty");
        }
        if (text[0] >= '0' && text[0] <= '9') {
            throw std::invalid_argument(
                "a processor's name, like its variable's, can't start with "
                "a digit");
        }
        for (std::size_t index = 0; text[index] != '\0'; ++index) {
            if (!is_letter_or_digit(text[index]) && text[index] != '_') {
                throw std::invalid_argument(
                    "a processor's name holds only letters, digits and _, "
                    "like its variable's");
            }
        }
    }

    [[nodiscard]] constexpr const char* c_str() const { return text_; }

private:
    const char* text_;
};

// --- Clocks ---

// The TSC and CLOCK_MONOTONIC_RAW at the start of the run. The TSC ticks at a constant rate,
// measured against that clock over the run so far.
namespace falcon {
u64 run_start_tsc = 0;
double run_start_seconds = 0;
// Measured before any core's thread starts, so a constructor can turn a duration into TSC ticks
// and its loop then times it without a system call.
double tsc_ticks_per_second = 0;
}  // namespace falcon

[[nodiscard]] timespec read_clock(clockid_t clock) noexcept {
    timespec time{};
    clock_gettime(clock, &time);
    return time;
}

[[nodiscard]] double seconds_of(const timespec& time) noexcept {
    constexpr double seconds_per_nanosecond = 1e-9;
    return static_cast<double>(time.tv_sec) +
           (static_cast<double>(time.tv_nsec) * seconds_per_nanosecond);
}

struct ClockReading {
    u64 tsc = 0;
    double monotonic_seconds = 0;
    timespec wall_clock{};
};

[[nodiscard]] ClockReading read_clocks() noexcept {
    return {
        .tsc = __rdtsc(),
        .monotonic_seconds = seconds_of(read_clock(CLOCK_MONOTONIC_RAW)),
        .wall_clock = read_clock(CLOCK_REALTIME),
    };
}

void start_run_clock() {
    falcon::run_start_tsc = __rdtsc();
    falcon::run_start_seconds = seconds_of(read_clock(CLOCK_MONOTONIC_RAW));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const ClockReading now = read_clocks();
    falcon::tsc_ticks_per_second = static_cast<double>(now.tsc - falcon::run_start_tsc) /
                                   (now.monotonic_seconds - falcon::run_start_seconds);
}

// The wall-clock time of a TSC reading taken shortly before `now`.
[[nodiscard]] timespec wall_clock_of(u64 tsc, const ClockReading& now) noexcept {
    const double elapsed_seconds = now.monotonic_seconds - falcon::run_start_seconds;
    if (tsc > now.tsc || now.tsc == falcon::run_start_tsc || elapsed_seconds <= 0) {
        return now.wall_clock;
    }
    const double seconds_before = static_cast<double>(now.tsc - tsc) * elapsed_seconds /
                                  static_cast<double>(now.tsc - falcon::run_start_tsc);
    constexpr std::int64_t nanoseconds_per_second = 1'000'000'000;
    constexpr double nanoseconds_per_second_as_double = 1e9;
    const std::int64_t nanoseconds =
        (static_cast<std::int64_t>(now.wall_clock.tv_sec) * nanoseconds_per_second) +
        now.wall_clock.tv_nsec -
        static_cast<std::int64_t>(seconds_before * nanoseconds_per_second_as_double);
    return {
        .tv_sec = static_cast<std::time_t>(nanoseconds / nanoseconds_per_second),
        .tv_nsec = static_cast<long>(nanoseconds % nanoseconds_per_second),
    };
}
