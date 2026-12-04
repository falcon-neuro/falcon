#include <cpuid.h>
#include <fcntl.h>
#include <sched.h>
#include <unistd.h>
#include <x86intrin.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <optional>
#include <print>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

using u64 = std::uint64_t;

constexpr unsigned MWAITX_EXTENSION_TIMER = 2;  // ECX bit 1: EBX holds a timeout
// EAX hints: 0xF0 keeps the core in C0 (as Linux's own delay loop does), 0x00 lets it enter C1.
constexpr unsigned MWAITX_HINT_STAY_IN_C0 = 0xF0;
constexpr unsigned MWAITX_HINT_ALLOW_C1 = 0x00;
constexpr u64 MWAITX_LONGEST_TIMEOUT_TICKS = std::numeric_limits<std::uint32_t>::max();
constexpr unsigned CPUID_MONITORX_BIT = 1U << 29U;  // CPUID 0x80000001, ECX
constexpr u64 STOP_VALUE = std::numeric_limits<u64>::max();
constexpr long NANOSECONDS_PER_SECOND = 1'000'000'000L;
constexpr std::string_view PACKAGE_ZONE = "/sys/class/powercap/intel-rapl:0/";
constexpr int CORE_POWER_HOLD_SECONDS = 5;

enum class ModelSpecificRegister : std::uint32_t {
    AmdRaplPowerUnit = 0xC0010299,
    AmdCoreEnergyStatus = 0xC001029A,
    AmdCppcCapability1 = 0xC00102B0,
    AmdCppcRequest = 0xC00102B3,
};

enum class WaitMode : std::uint8_t { Idle, Spin, SpinPause, MwaitxC0, MwaitxC1, MwaitxEarly };

struct Settings {
    int waiter_core = 2;
    int writer_core = 3;
    int short_wait_count = 20000;
    long short_interval_nanoseconds = 200'000;
    long early_nanoseconds = 1000;
    // Above 0: only the deadline test with the OS cores busy, this long, every wait saved.
    int long_run_seconds = 0;
    std::string save_directory;
    bool is_long_waits_only = false;
    bool is_core_power_only = false;
};

struct Phase {
    WaitMode mode;
    int wait_count;
    // Each wait is drawn from half to one and a half times this, so waits don't fall in step
    // with anything periodic.
    long interval_nanoseconds;
};

struct alignas(128) WatchedLine {
    std::atomic<u64> value{0};
};

WatchedLine watched_line;
WatchedLine never_written_line;
std::atomic<bool> is_waiter_ready{false};
std::atomic<u64> work_sink{0};
// Set once in main(), before any thread that reads them starts.
double tsc_ticks_per_nanosecond = 0.0;
u64 early_margin_ticks = 0;

struct PhaseResult {
    // Wake phase: from the writer's store to the waiter seeing it. Deadline phase: past the
    // deadline.
    std::vector<u64> latency_ticks;
    std::vector<u64> work_ticks;
    u64 mwaitx_return_count = 0;
    std::optional<double> package_watts;
};

bool is_mwaitx(WaitMode mode) {
    return mode == WaitMode::MwaitxC0 || mode == WaitMode::MwaitxC1 ||
           mode == WaitMode::MwaitxEarly;
}

unsigned hint_of(WaitMode mode) {
    if (mode == WaitMode::MwaitxC1) {
        return MWAITX_HINT_ALLOW_C1;
    }
    return MWAITX_HINT_STAY_IN_C0;
}

std::string_view name_of(WaitMode mode) {
    switch (mode) {
        case WaitMode::Idle:
            return "idle";
        case WaitMode::Spin:
            return "spin";
        case WaitMode::SpinPause:
            return "spin+pause";
        case WaitMode::MwaitxC0:
            return "mwaitx C0";
        case WaitMode::MwaitxC1:
            return "mwaitx C1";
        case WaitMode::MwaitxEarly:
            return "mwaitx early";
    }
    return "unknown";
}

u64 read_tsc_ordered() {
    _mm_lfence();
    const u64 tsc = __rdtsc();
    _mm_lfence();
    return tsc;
}

double ticks_to_nanoseconds(u64 ticks) {
    return static_cast<double>(ticks) / tsc_ticks_per_nanosecond;
}

void pin_to_core_or_exit(int core) {
    cpu_set_t cores;
    CPU_ZERO(&cores);
    CPU_SET(static_cast<std::size_t>(core), &cores);
    if (sched_setaffinity(0, sizeof(cores), &cores) != 0) {
        std::println(stderr, "can't pin a thread to core {}", core);
        std::_Exit(1);
    }
}

double measure_tsc_ticks_per_nanosecond() {
    const auto start_time = std::chrono::steady_clock::now();
    const u64 start_tsc = read_tsc_ordered();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const u64 end_tsc = read_tsc_ordered();
    const auto end_time = std::chrono::steady_clock::now();
    const double elapsed_nanoseconds =
        std::chrono::duration<double, std::nano>(end_time - start_time).count();
    return static_cast<double>(end_tsc - start_tsc) / elapsed_nanoseconds;
}

// A fixed chain of dependent multiplications: its duration shows the clock the waiter runs at
// right after it wakes.
[[gnu::noinline]] u64 run_fixed_work(u64 seed) {
    u64 value = seed;
    for (int step = 0; step < 1000; ++step) {
        value = (value * 6364136223846793005ULL) + 1442695040888963407ULL;
        asm volatile("" : "+r"(value));
    }
    return value;
}

void add_nanoseconds(timespec& time, long nanoseconds) {
    time.tv_nsec += nanoseconds;
    while (time.tv_nsec >= NANOSECONDS_PER_SECOND) {
        time.tv_nsec -= NANOSECONDS_PER_SECOND;
        ++time.tv_sec;
    }
}

void sleep_until(const timespec& wake_time) {
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &wake_time, nullptr) == EINTR) {
    }
}

std::mt19937_64 make_random_engine() {
    std::random_device seed_source;
    return std::mt19937_64(seed_source());
}

std::uniform_int_distribution<long> interval_distribution(long interval_nanoseconds) {
    return std::uniform_int_distribution<long>(interval_nanoseconds / 2,
                                               interval_nanoseconds * 3 / 2);
}

std::string read_first_line(const std::string& path) {
    std::ifstream file(path);
    std::string line;
    std::getline(file, line);
    return line;
}

std::optional<u64> read_number(const std::string& path) {
    std::ifstream file(path);
    u64 value = 0;
    if (!(file >> value)) {
        return std::nullopt;
    }
    return value;
}

std::optional<u64> read_package_energy_microjoules() {
    return read_number(std::string(PACKAGE_ZONE) + "energy_uj");
}

// Through the kernel's msr driver, which only root may read.
std::optional<u64> read_msr(int core, ModelSpecificRegister register_address) {
    const std::string path = std::format("/dev/cpu/{}/msr", core);
    const int file = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (file < 0) {
        return std::nullopt;
    }
    u64 value = 0;
    const ssize_t read_byte_count = pread(file, &value, sizeof(value),
                                          static_cast<off_t>(std::to_underlying(register_address)));
    close(file);
    if (std::cmp_not_equal(read_byte_count, sizeof(value))) {
        return std::nullopt;
    }
    return value;
}

std::optional<double> read_joules_per_energy_count(int core) {
    const auto units = read_msr(core, ModelSpecificRegister::AmdRaplPowerUnit);
    if (!units.has_value()) {
        return std::nullopt;
    }
    // Bits 12:8: the energy counters count in steps of 1 / 2^this joules.
    const auto exponent = static_cast<int>((*units >> 8U) & 0x1FU);
    return std::ldexp(1.0, -exponent);
}

std::optional<std::uint32_t> read_core_energy_count(int core) {
    const auto value = read_msr(core, ModelSpecificRegister::AmdCoreEnergyStatus);
    if (!value.has_value()) {
        return std::nullopt;
    }
    // The counter is 32 bits wide and wraps.
    return static_cast<std::uint32_t>(*value);
}

int parse_int_or_exit(std::string_view text) {
    int value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) {
        std::println(stderr, "\"{}\" is not a whole number", text);
        std::exit(2);
    }
    return value;
}

// Parses a kernel CPU list such as "0-7,9".
std::vector<int> parse_cpu_list(std::string_view text) {
    std::vector<int> cores;
    while (!text.empty()) {
        const auto comma = text.find(',');
        const std::string_view range = text.substr(0, comma);
        if (comma == std::string_view::npos) {
            text = {};
        } else {
            text = text.substr(comma + 1);
        }
        const auto dash = range.find('-');
        const int first_core = parse_int_or_exit(range.substr(0, dash));
        int last_core = first_core;
        if (dash != std::string_view::npos) {
            last_core = parse_int_or_exit(range.substr(dash + 1));
        }
        for (int core = first_core; core <= last_core; ++core) {
            cores.push_back(core);
        }
    }
    return cores;
}

std::vector<int> cores_to_keep_busy(const Settings& settings) {
    const auto online_cores = parse_cpu_list(read_first_line("/sys/devices/system/cpu/online"));
    const auto isolated_cores = parse_cpu_list(read_first_line("/sys/devices/system/cpu/isolated"));
    std::vector<int> cores;
    for (const int core : online_cores) {
        const bool is_isolated = std::ranges::find(isolated_cores, core) != isolated_cores.end();
        if (!is_isolated && core != settings.waiter_core && core != settings.writer_core) {
            cores.push_back(core);
        }
    }
    return cores;
}

std::string join_core_list(const std::vector<int>& cores) {
    std::string list;
    for (const int core : cores) {
        if (!list.empty()) {
            list += ',';
        }
        list += std::to_string(core);
    }
    return list;
}

// Keeps cores busy, each sweeping 64 MiB of its own, so they also load the memory and the links
// between the CPU's dies, while it exists.
class BusyCores {
public:
    explicit BusyCores(const std::vector<int>& cores) {
        for (const int core : cores) {
            threads_.emplace_back([this, core] { keep_busy(core); });
        }
    }
    BusyCores(const BusyCores&) = delete;
    BusyCores& operator=(const BusyCores&) = delete;
    BusyCores(BusyCores&&) = delete;
    BusyCores& operator=(BusyCores&&) = delete;
    ~BusyCores() {
        is_running_.store(false, std::memory_order_relaxed);
        for (auto& thread : threads_) {
            thread.join();
        }
    }

private:
    void keep_busy(int core) {
        pin_to_core_or_exit(core);
        constexpr std::size_t value_count = 64UL * 1024UL * 1024UL / sizeof(u64);
        constexpr std::size_t values_per_cache_line = 64 / sizeof(u64);
        std::vector<u64> memory(value_count, 1);
        while (is_running_.load(std::memory_order_relaxed)) {
            for (std::size_t value_index = 0; value_index < memory.size();
                 value_index += values_per_cache_line) {
                memory[value_index] += 1;
            }
            asm volatile("" : : "r"(memory.data()) : "memory");
        }
    }

    std::atomic<bool> is_running_{true};
    std::vector<std::thread> threads_;
};

// Waits until the watched line holds a value other than last_seen; nothing once it holds
// STOP_VALUE.
[[gnu::target("mwaitx")]] std::optional<u64> wait_for_change(u64& mwaitx_return_count,
                                                             WaitMode mode, u64 last_seen) {
    while (true) {
        const u64 current = watched_line.value.load(std::memory_order_acquire);
        if (current == STOP_VALUE) {
            return std::nullopt;
        }
        if (current != last_seen) {
            return current;
        }
        if (mode == WaitMode::Spin) {
            continue;
        }
        if (mode == WaitMode::SpinPause) {
            _mm_pause();
            continue;
        }
        _mm_monitorx(&watched_line.value, 0, 0);
        // A write between the check above and MONITORX would not wake MWAITX.
        if (watched_line.value.load(std::memory_order_acquire) != last_seen) {
            continue;
        }
        _mm_mwaitx(MWAITX_EXTENSION_TIMER, hint_of(mode),
                   static_cast<unsigned>(MWAITX_LONGEST_TIMEOUT_TICKS));
        ++mwaitx_return_count;
    }
}

[[gnu::target("mwaitx")]] void wait_until(u64& mwaitx_return_count, WaitMode mode,
                                          u64 deadline_tsc) {
    while (true) {
        const u64 now_tsc = read_tsc_ordered();
        if (now_tsc >= deadline_tsc) {
            return;
        }
        if (mode == WaitMode::Spin) {
            continue;
        }
        if (mode == WaitMode::SpinPause) {
            _mm_pause();
            continue;
        }
        u64 wake_tsc = deadline_tsc;
        if (mode == WaitMode::MwaitxEarly) {
            if (deadline_tsc - now_tsc <= early_margin_ticks) {
                continue;
            }
            wake_tsc = deadline_tsc - early_margin_ticks;
        }
        const u64 timeout_ticks = std::min(wake_tsc - now_tsc, MWAITX_LONGEST_TIMEOUT_TICKS);
        _mm_monitorx(&never_written_line.value, 0, 0);
        _mm_mwaitx(MWAITX_EXTENSION_TIMER, hint_of(mode), static_cast<unsigned>(timeout_ticks));
        ++mwaitx_return_count;
    }
}

PhaseResult run_wake_phase(const Phase& phase, const Settings& settings) {
    watched_line.value.store(0);
    is_waiter_ready.store(false);
    PhaseResult result;
    result.latency_ticks.reserve(static_cast<std::size_t>(phase.wait_count));
    result.work_ticks.reserve(static_cast<std::size_t>(phase.wait_count));

    std::thread waiter([&] {
        pin_to_core_or_exit(settings.waiter_core);
        is_waiter_ready.store(true, std::memory_order_release);
        if (phase.mode == WaitMode::Idle) {
            while (watched_line.value.load(std::memory_order_acquire) != STOP_VALUE) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            return;
        }
        u64 last_seen = 0;
        while (true) {
            const auto written_tsc =
                wait_for_change(result.mwaitx_return_count, phase.mode, last_seen);
            if (!written_tsc.has_value()) {
                break;
            }
            const u64 wake_tsc = read_tsc_ordered();
            work_sink.store(run_fixed_work(wake_tsc), std::memory_order_relaxed);
            const u64 work_end_tsc = read_tsc_ordered();
            result.latency_ticks.push_back(wake_tsc - *written_tsc);
            result.work_ticks.push_back(work_end_tsc - wake_tsc);
            last_seen = *written_tsc;
        }
    });
    std::thread writer([&] {
        pin_to_core_or_exit(settings.writer_core);
        while (!is_waiter_ready.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        auto random_engine = make_random_engine();
        auto next_interval = interval_distribution(phase.interval_nanoseconds);
        timespec next_write{};
        clock_gettime(CLOCK_MONOTONIC, &next_write);
        for (int write_index = 0; write_index < phase.wait_count; ++write_index) {
            add_nanoseconds(next_write, next_interval(random_engine));
            sleep_until(next_write);
            watched_line.value.store(read_tsc_ordered(), std::memory_order_release);
        }
        // One more interval, so the waiter has seen the last write before the stop replaces it.
        add_nanoseconds(next_write, phase.interval_nanoseconds);
        sleep_until(next_write);
        watched_line.value.store(STOP_VALUE, std::memory_order_release);
    });
    writer.join();
    waiter.join();
    return result;
}

PhaseResult run_deadline_phase(const Phase& phase, const Settings& settings) {
    PhaseResult result;
    result.latency_ticks.reserve(static_cast<std::size_t>(phase.wait_count));
    result.work_ticks.reserve(static_cast<std::size_t>(phase.wait_count));

    std::thread waiter([&] {
        pin_to_core_or_exit(settings.waiter_core);
        auto random_engine = make_random_engine();
        auto next_interval = interval_distribution(phase.interval_nanoseconds);
        for (int deadline_index = 0; deadline_index < phase.wait_count; ++deadline_index) {
            const auto interval_ticks = static_cast<u64>(
                static_cast<double>(next_interval(random_engine)) * tsc_ticks_per_nanosecond);
            const u64 deadline_tsc = read_tsc_ordered() + interval_ticks;
            wait_until(result.mwaitx_return_count, phase.mode, deadline_tsc);
            const u64 wake_tsc = read_tsc_ordered();
            work_sink.store(run_fixed_work(wake_tsc), std::memory_order_relaxed);
            const u64 work_end_tsc = read_tsc_ordered();
            result.latency_ticks.push_back(wake_tsc - deadline_tsc);
            result.work_ticks.push_back(work_end_tsc - wake_tsc);
        }
    });
    waiter.join();
    return result;
}

template <typename RunPhase>
PhaseResult measure_power_around(RunPhase&& run_phase) {
    const auto energy_before = read_package_energy_microjoules();
    const auto start_time = std::chrono::steady_clock::now();
    PhaseResult result = std::forward<RunPhase>(run_phase)();
    const auto end_time = std::chrono::steady_clock::now();
    const auto energy_after = read_package_energy_microjoules();
    if (!energy_before.has_value() || !energy_after.has_value()) {
        return result;
    }
    u64 used_microjoules = *energy_after - *energy_before;
    if (*energy_after < *energy_before) {
        const auto range = read_number(std::string(PACKAGE_ZONE) + "max_energy_range_uj");
        if (!range.has_value()) {
            return result;
        }
        used_microjoules = *range - *energy_before + *energy_after;
    }
    const double seconds = std::chrono::duration<double>(end_time - start_time).count();
    result.package_watts = static_cast<double>(used_microjoules) / 1e6 / seconds;
    return result;
}

constexpr std::array<long, 4> LONG_WAIT_INTERVALS = {
    1'000'000L,
    10'000'000L,
    100'000'000L,
    NANOSECONDS_PER_SECOND,
};

int long_wait_count(long interval_nanoseconds) {
    return static_cast<int>(
        std::clamp(3 * NANOSECONDS_PER_SECOND / interval_nanoseconds, 5L, 3000L));
}

std::string format_interval(long nanoseconds) {
    if (nanoseconds >= NANOSECONDS_PER_SECOND) {
        return std::format("{} s", nanoseconds / NANOSECONDS_PER_SECOND);
    }
    if (nanoseconds >= 1'000'000L) {
        return std::format("{} ms", nanoseconds / 1'000'000L);
    }
    return std::format("{} us", nanoseconds / 1000L);
}

double nanoseconds_at(const std::vector<u64>& sorted_ticks, double fraction) {
    const auto index =
        std::min(sorted_ticks.size() - 1,
                 static_cast<std::size_t>(fraction * static_cast<double>(sorted_ticks.size())));
    return ticks_to_nanoseconds(sorted_ticks[index]);
}

void print_header(std::string_view title) {
    std::println("\n{}", title);
    std::println("{:<14}{:>9}{:>9}{:>9}{:>9}{:>10}{:>9}{:>9}{:>9}", "mode", "min", "median", "p99",
                 "p99.9", "max", "work", "returns", "pkg W");
}

void print_row(std::string_view label, PhaseResult result, WaitMode mode) {
    std::string watts = std::format("{:>9}", "n/a");
    if (result.package_watts.has_value()) {
        watts = std::format("{:>9.1f}", *result.package_watts);
    }
    if (result.latency_ticks.empty()) {
        std::println("{:<14}{:>9}{:>9}{:>9}{:>9}{:>10}{:>9}{:>9}{}", label, "-", "-", "-", "-", "-",
                     "-", "-", watts);
        return;
    }
    std::ranges::sort(result.latency_ticks);
    std::ranges::sort(result.work_ticks);
    const auto& latency = result.latency_ticks;
    std::string returns_per_wait = "-";
    if (is_mwaitx(mode)) {
        returns_per_wait = std::format("{:.2f}", static_cast<double>(result.mwaitx_return_count) /
                                                     static_cast<double>(latency.size()));
    }
    std::println("{:<14}{:>9.0f}{:>9.0f}{:>9.0f}{:>9.0f}{:>10.0f}{:>9.0f}{:>9}{}", label,
                 nanoseconds_at(latency, 0.0), nanoseconds_at(latency, 0.5),
                 nanoseconds_at(latency, 0.99), nanoseconds_at(latency, 0.999),
                 nanoseconds_at(latency, 1.0), nanoseconds_at(result.work_ticks, 0.5),
                 returns_per_wait, watts);
}

void print_long_wake_table(const Settings& settings) {
    print_header("Long waits: wake on another core's write, MWAITX C0 (ns from the write)");
    for (const long interval : LONG_WAIT_INTERVALS) {
        const Phase phase{
            .mode = WaitMode::MwaitxC0,
            .wait_count = long_wait_count(interval),
            .interval_nanoseconds = interval,
        };
        print_row(format_interval(interval),
                  measure_power_around([&] { return run_wake_phase(phase, settings); }),
                  WaitMode::MwaitxC0);
    }
}

// The waiter core's own average power while it waits in one way, from its energy counter.
std::optional<double> measure_core_watts(WaitMode mode, const Settings& settings,
                                         double joules_per_energy_count) {
    std::optional<double> watts;
    std::thread waiter([&] {
        pin_to_core_or_exit(settings.waiter_core);
        const auto energy_before = read_core_energy_count(settings.waiter_core);
        const auto start_time = std::chrono::steady_clock::now();
        if (mode == WaitMode::Idle) {
            std::this_thread::sleep_for(std::chrono::seconds(CORE_POWER_HOLD_SECONDS));
        } else {
            const auto hold_ticks = static_cast<u64>(static_cast<double>(CORE_POWER_HOLD_SECONDS) *
                                                     static_cast<double>(NANOSECONDS_PER_SECOND) *
                                                     tsc_ticks_per_nanosecond);
            u64 mwaitx_return_count = 0;
            wait_until(mwaitx_return_count, mode, read_tsc_ordered() + hold_ticks);
        }
        const auto end_time = std::chrono::steady_clock::now();
        const auto energy_after = read_core_energy_count(settings.waiter_core);
        if (!energy_before.has_value() || !energy_after.has_value()) {
            return;
        }
        const auto used_count = static_cast<std::uint32_t>(*energy_after - *energy_before);
        const double seconds = std::chrono::duration<double>(end_time - start_time).count();
        watts = static_cast<double>(used_count) * joules_per_energy_count / seconds;
    });
    waiter.join();
    return watts;
}

int run_core_power_test(const Settings& settings) {
    const int core = settings.waiter_core;
    const auto joules_per_energy_count = read_joules_per_energy_count(core);
    const auto capability = read_msr(core, ModelSpecificRegister::AmdCppcCapability1);
    const auto request = read_msr(core, ModelSpecificRegister::AmdCppcRequest);
    if (!joules_per_energy_count.has_value() || !capability.has_value() || !request.has_value()) {
        std::println(stderr, "can't read core {}'s registers: run with sudo", core);
        return 1;
    }
    // CPPC capability bits 23:16 and request bits 15:8, on a scale where the nominal level runs
    // the core at its base clock.
    std::println("core {}: lowest performance level allowed {}, nominal {}", core,
                 (*request >> 8U) & 0xFFU, (*capability >> 16U) & 0xFFU);
    std::println("\nCore {} power, {} s in each way of waiting", core, CORE_POWER_HOLD_SECONDS);
    std::println("{:<14}{:>9}", "mode", "core W");
    // Spin last, so the heat it leaves doesn't raise the other rows.
    for (const WaitMode mode : {WaitMode::Idle, WaitMode::MwaitxC0, WaitMode::Spin}) {
        const auto watts = measure_core_watts(mode, settings, *joules_per_energy_count);
        if (watts.has_value()) {
            std::println("{:<14}{:>9.2f}", name_of(mode), *watts);
        } else {
            std::println("{:<14}{:>9}", name_of(mode), "n/a");
        }
    }
    return 0;
}

struct WaitRecord {
    WaitMode mode;
    u64 elapsed_ticks;
    u64 lateness_ticks;
    u64 work_ticks;
};

// Switches mode every second, so slow changes in the machine (heat, other work) reach every mode
// alike. One thread for the whole run, so no wait follows a thread's start.
std::vector<WaitRecord> run_interleaved_deadline_waits(const Settings& settings) {
    constexpr std::array<WaitMode, 3> modes = {
        WaitMode::Spin,
        WaitMode::MwaitxC0,
        WaitMode::MwaitxEarly,
    };
    const auto waits_per_block =
        static_cast<int>(NANOSECONDS_PER_SECOND / settings.short_interval_nanoseconds);
    std::vector<WaitRecord> records;
    records.reserve(static_cast<std::size_t>(settings.long_run_seconds) *
                    static_cast<std::size_t>(waits_per_block));
    std::atomic<int> finished_block_count{0};

    std::thread waiter([&] {
        pin_to_core_or_exit(settings.waiter_core);
        auto random_engine = make_random_engine();
        auto next_interval = interval_distribution(settings.short_interval_nanoseconds);
        u64 mwaitx_return_count = 0;
        const u64 start_tsc = read_tsc_ordered();
        for (int block_index = 0; block_index < settings.long_run_seconds; ++block_index) {
            const WaitMode mode = modes.at(static_cast<std::size_t>(block_index) % modes.size());
            for (int wait_index = 0; wait_index < waits_per_block; ++wait_index) {
                const auto interval_ticks = static_cast<u64>(
                    static_cast<double>(next_interval(random_engine)) * tsc_ticks_per_nanosecond);
                const u64 deadline_tsc = read_tsc_ordered() + interval_ticks;
                wait_until(mwaitx_return_count, mode, deadline_tsc);
                const u64 wake_tsc = read_tsc_ordered();
                work_sink.store(run_fixed_work(wake_tsc), std::memory_order_relaxed);
                const u64 work_end_tsc = read_tsc_ordered();
                records.push_back({
                    .mode = mode,
                    .elapsed_ticks = wake_tsc - start_tsc,
                    .lateness_ticks = wake_tsc - deadline_tsc,
                    .work_ticks = work_end_tsc - wake_tsc,
                });
            }
            finished_block_count.store(block_index + 1, std::memory_order_relaxed);
        }
    });
    int reported_block_count = 0;
    while (reported_block_count < settings.long_run_seconds) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        const int finished = finished_block_count.load(std::memory_order_relaxed);
        if (finished / 30 > reported_block_count / 30 || finished == settings.long_run_seconds) {
            std::println("{} of {} s done", finished, settings.long_run_seconds);
            std::fflush(stdout);
        }
        reported_block_count = finished;
    }
    waiter.join();
    return records;
}

void save_interrupt_counts(const std::filesystem::path& target_path) {
    std::ifstream source("/proc/interrupts");
    std::ofstream target(target_path);
    target << source.rdbuf();
}

int run_long_busy_deadline_test(const Settings& settings) {
    const std::filesystem::path directory = settings.save_directory;
    std::filesystem::create_directories(directory);
    const auto busy_core_numbers = cores_to_keep_busy(settings);
    const std::string busy_core_list = join_core_list(busy_core_numbers);
    {
        std::ofstream info(directory / "run_info.txt");
        info << std::format(
            "TSC {:.3f} GHz\nwaiter core {}\nbusy cores {}\nwaits {} to {} us apart\n"
            "early margin {} ns\nmodes switch every second: spin, mwaitx C0, mwaitx early\n",
            tsc_ticks_per_nanosecond, settings.waiter_core, busy_core_list,
            settings.short_interval_nanoseconds / 2000,
            settings.short_interval_nanoseconds * 3 / 2000, settings.early_nanoseconds);
    }
    std::println("cores {} busy for {} s; results go to {}", busy_core_list,
                 settings.long_run_seconds, std::filesystem::absolute(directory).string());
    std::fflush(stdout);
    save_interrupt_counts(directory / "interrupts_before.txt");
    std::vector<WaitRecord> records;
    {
        const BusyCores busy_cores(busy_core_numbers);
        std::this_thread::sleep_for(std::chrono::seconds(1));
        records = run_interleaved_deadline_waits(settings);
        // Before the busy cores free their memory, which may itself interrupt other cores.
        save_interrupt_counts(directory / "interrupts_after.txt");
    }

    std::ofstream csv(directory / "deadline_waits.csv");
    csv << "mode,elapsed_seconds,lateness_ns,work_ns\n";
    for (const auto& record : records) {
        csv << std::format("{},{:.6f},{:.0f},{:.0f}\n", name_of(record.mode),
                           ticks_to_nanoseconds(record.elapsed_ticks) / 1e9,
                           ticks_to_nanoseconds(record.lateness_ticks),
                           ticks_to_nanoseconds(record.work_ticks));
    }
    csv.close();

    print_header(
        std::format("Cores {} busy: wake at a deadline, {} s, modes switched every second (ns past "
                    "the deadline)",
                    busy_core_list, settings.long_run_seconds));
    for (const WaitMode mode : {WaitMode::Spin, WaitMode::MwaitxC0, WaitMode::MwaitxEarly}) {
        PhaseResult result;
        for (const auto& record : records) {
            if (record.mode == mode) {
                result.latency_ticks.push_back(record.lateness_ticks);
                result.work_ticks.push_back(record.work_ticks);
            }
        }
        // MWAITX returns aren't counted per mode in this run: show none rather than a wrong figure.
        print_row(name_of(mode), result, WaitMode::Spin);
    }
    std::println("{} waits saved to {}", records.size(),
                 (directory / "deadline_waits.csv").string());
    return 0;
}

Settings parse_settings(int argument_count, char** arguments) {
    Settings settings;
    int argument_index = 1;
    while (argument_index < argument_count) {
        const std::string_view name = arguments[argument_index];
        ++argument_index;
        const auto take_value = [&] {
            if (argument_index >= argument_count) {
                std::println(stderr, "{} needs a value after it", name);
                std::exit(2);
            }
            const std::string_view value_text = arguments[argument_index];
            ++argument_index;
            return value_text;
        };
        if (name == "--long-waits-only") {
            settings.is_long_waits_only = true;
        } else if (name == "--core-power") {
            settings.is_core_power_only = true;
        } else if (name == "--save-dir") {
            settings.save_directory = take_value();
        } else if (name == "--long-run-seconds") {
            settings.long_run_seconds = parse_int_or_exit(take_value());
        } else if (name == "--waiter-core") {
            settings.waiter_core = parse_int_or_exit(take_value());
        } else if (name == "--writer-core") {
            settings.writer_core = parse_int_or_exit(take_value());
        } else if (name == "--wakes") {
            settings.short_wait_count = parse_int_or_exit(take_value());
        } else if (name == "--interval-us") {
            settings.short_interval_nanoseconds =
                static_cast<long>(parse_int_or_exit(take_value())) * 1000L;
        } else if (name == "--early-ns") {
            settings.early_nanoseconds = parse_int_or_exit(take_value());
        } else {
            std::println(stderr, "unknown option {}", name);
            std::exit(2);
        }
    }
    if (settings.short_wait_count < 1 || settings.short_interval_nanoseconds < 2000 ||
        settings.early_nanoseconds < 0) {
        std::println(stderr,
                     "--wakes must be at least 1, --interval-us at least 2, --early-ns at least 0");
        std::exit(2);
    }
    if (settings.long_run_seconds > 0 && settings.save_directory.empty()) {
        std::println(stderr, "--long-run-seconds needs --save-dir");
        std::exit(2);
    }
    const int chosen_run_count = (settings.long_run_seconds > 0 ? 1 : 0) +
                                 (settings.is_long_waits_only ? 1 : 0) +
                                 (settings.is_core_power_only ? 1 : 0);
    if (chosen_run_count > 1) {
        std::println(
            stderr, "only one of --long-run-seconds, --long-waits-only and --core-power at a time");
        std::exit(2);
    }
    return settings;
}

int run_benchmark(int argument_count, char** arguments) {
    const Settings settings = parse_settings(argument_count, arguments);
    unsigned eax = 0;
    unsigned ebx = 0;
    unsigned ecx = 0;
    unsigned edx = 0;
    if (__get_cpuid(0x80000001, &eax, &ebx, &ecx, &edx) == 0 || (ecx & CPUID_MONITORX_BIT) == 0) {
        std::println(stderr, "this CPU has no MONITORX/MWAITX");
        return 1;
    }
    tsc_ticks_per_nanosecond = measure_tsc_ticks_per_nanosecond();
    early_margin_ticks = static_cast<u64>(static_cast<double>(settings.early_nanoseconds) *
                                          tsc_ticks_per_nanosecond);
    std::println(
        "TSC {:.3f} GHz; waiter on core {}, writer on core {}; early = {} ns before the deadline",
        tsc_ticks_per_nanosecond, settings.waiter_core, settings.writer_core,
        settings.early_nanoseconds);
    if (!read_package_energy_microjoules().has_value()) {
        std::println("energy counter not readable: run with sudo to get watts");
    }
    std::println(
        "times in ns; work: median time of a fixed piece of work right after waking; "
        "returns: MWAITX returns per wait");
    if (settings.long_run_seconds > 0) {
        return run_long_busy_deadline_test(settings);
    }
    if (settings.is_core_power_only) {
        return run_core_power_test(settings);
    }
    if (settings.is_long_waits_only) {
        print_long_wake_table(settings);
        return 0;
    }

    const auto wake = [&](const Phase& phase) {
        return measure_power_around([&] { return run_wake_phase(phase, settings); });
    };
    const auto deadline = [&](const Phase& phase) {
        return measure_power_around([&] { return run_deadline_phase(phase, settings); });
    };
    const int short_count = settings.short_wait_count;
    const long short_interval = settings.short_interval_nanoseconds;
    const std::string short_label = format_interval(short_interval);

    print_header(std::format(
        "Wake on another core's write, waits of {} on average (ns from the write)", short_label));
    for (const auto& [label, mode] : {
             std::pair{"idle", WaitMode::Idle},
             std::pair{"spin", WaitMode::Spin},
             std::pair{"spin+pause", WaitMode::SpinPause},
             std::pair{"mwaitx C0", WaitMode::MwaitxC0},
             std::pair{"mwaitx C1", WaitMode::MwaitxC1},
         }) {
        print_row(
            label,
            wake({.mode = mode, .wait_count = short_count, .interval_nanoseconds = short_interval}),
            mode);
    }

    print_header(std::format("Wake at a deadline, waits of {} on average (ns past the deadline)",
                             short_label));
    for (const auto& [label, mode] : {
             std::pair{"spin", WaitMode::Spin},
             std::pair{"spin+pause", WaitMode::SpinPause},
             std::pair{"mwaitx C0", WaitMode::MwaitxC0},
             std::pair{"mwaitx early", WaitMode::MwaitxEarly},
         }) {
        print_row(
            label,
            deadline(
                {.mode = mode, .wait_count = short_count, .interval_nanoseconds = short_interval}),
            mode);
    }

    print_long_wake_table(settings);
    print_header("Long waits: wake at a deadline (ns past the deadline)");
    for (const long interval : LONG_WAIT_INTERVALS) {
        for (const WaitMode mode : {WaitMode::MwaitxC0, WaitMode::MwaitxEarly}) {
            const std::string_view prefix = mode == WaitMode::MwaitxC0 ? "C0" : "early";
            print_row(std::format("{} {}", prefix, format_interval(interval)),
                      deadline({
                          .mode = mode,
                          .wait_count = long_wait_count(interval),
                          .interval_nanoseconds = interval,
                      }),
                      mode);
        }
    }

    const auto busy_core_numbers = cores_to_keep_busy(settings);
    if (busy_core_numbers.empty()) {
        std::println("\nno core outside the isolated ones to keep busy: last section skipped");
        return 0;
    }
    const std::string busy_core_list = join_core_list(busy_core_numbers);
    const BusyCores busy_cores(busy_core_numbers);
    std::this_thread::sleep_for(std::chrono::seconds(1));
    print_header(
        std::format("Cores {} busy: wake on another core's write, waits of {} (ns from the write)",
                    busy_core_list, short_label));
    for (const auto& [label, mode] : {
             std::pair{"spin", WaitMode::Spin},
             std::pair{"spin+pause", WaitMode::SpinPause},
             std::pair{"mwaitx C0", WaitMode::MwaitxC0},
         }) {
        print_row(
            label,
            wake({.mode = mode, .wait_count = short_count, .interval_nanoseconds = short_interval}),
            mode);
    }
    print_header(
        std::format("Cores {} busy: wake at a deadline, waits of {} (ns past the deadline)",
                    busy_core_list, short_label));
    for (const auto& [label, mode] : {
             std::pair{"spin", WaitMode::Spin},
             std::pair{"mwaitx C0", WaitMode::MwaitxC0},
             std::pair{"mwaitx early", WaitMode::MwaitxEarly},
         }) {
        print_row(
            label,
            deadline(
                {.mode = mode, .wait_count = short_count, .interval_nanoseconds = short_interval}),
            mode);
    }
    return 0;
}

}  // namespace

int main(int argument_count, char** arguments) {
    try {
        return run_benchmark(argument_count, arguments);
    } catch (const std::exception& exception) {
        std::fputs(exception.what(), stderr);
        std::fputs("\n", stderr);
    } catch (...) {
        std::fputs("an unknown exception ended the benchmark\n", stderr);
    }
    return 1;
}
