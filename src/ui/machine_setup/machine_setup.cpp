#pragma once
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include "../pipeline_designer/pipeline_build.cpp"
#include "../pipeline_explorer/found_pipelines.cpp"

// What Falcon needs changed in Debian, task by task, and whether this machine has it. A task is
// checked beside the UI's thread, since its check runs a program.

enum class SetupTaskState : std::uint8_t {
    Checking,
    Done,
    NotDone,
};

// How a test reads the state.
[[nodiscard]] constexpr std::string_view setup_task_state_name(SetupTaskState state) {
    switch (state) {
        case SetupTaskState::Checking:
            return "checking";
        case SetupTaskState::Done:
            return "done";
        case SetupTaskState::NotDone:
            return "not_done";
    }
    return "checking";
}

// The path that every pipeline's executable has, with a wildcard for its pipeline's folder, as the
// rule that lets pipelines run as root names it. None when the environment names no home directory.
[[nodiscard]] inline std::optional<std::string> pipeline_executables_pattern() {
    const std::optional<std::filesystem::path> directory = pipelines_directory();
    if (!directory.has_value()) {
        return std::nullopt;
    }
    return (*directory / "*" / "pipeline").string();
}

class MachineSetup {
public:
    MachineSetup() { check(); }
    MachineSetup(const MachineSetup&) = delete;
    MachineSetup& operator=(const MachineSetup&) = delete;
    MachineSetup(MachineSetup&&) = delete;
    MachineSetup& operator=(MachineSetup&&) = delete;
    ~MachineSetup() = default;

    // Looks again whether each task is done. Waits first for a check that is still on.
    void check() {
        if (checker_.joinable()) {
            checker_.join();
        }
        full_machine_access_.store(SetupTaskState::Checking);
        checker_ =
            std::jthread([this] { full_machine_access_.store(check_full_machine_access()); });
    }

    [[nodiscard]] SetupTaskState full_machine_access() const { return full_machine_access_.load(); }

    // Whether a task is known not to be done.
    [[nodiscard]] bool has_task_left() const {
        return full_machine_access() == SetupTaskState::NotDone;
    }

private:
    // `sudo -n -l` lists the user's rules without asking for a password only where one of them
    // asks for none, and otherwise fails. FALCON_MACHINE_SET_UP is for the UI's tests, whose home
    // no rule names, and which the open panel would otherwise get in the way of.
    [[nodiscard]] static SetupTaskState check_full_machine_access() {
        if (std::getenv("FALCON_MACHINE_SET_UP") != nullptr) {
            return SetupTaskState::Done;
        }
        const std::optional<std::string> pattern = pipeline_executables_pattern();
        if (!pattern.has_value()) {
            return SetupTaskState::NotDone;
        }
        const ProgramResult listing = run_program({"sudo", "-n", "-l"});
        const bool has_rule =
            listing.has_succeeded && listing.output.contains(std::format("NOPASSWD: {}", *pattern));
        return has_rule ? SetupTaskState::Done : SetupTaskState::NotDone;
    }

    std::atomic<SetupTaskState> full_machine_access_ = SetupTaskState::Checking;
    // The last member, so that it ends before what its thread uses is gone.
    std::jthread checker_;
};
