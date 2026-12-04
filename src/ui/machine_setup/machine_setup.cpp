#pragma once
#include <pwd.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <mutex>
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

[[nodiscard]] inline std::optional<std::string> user_name() {
    passwd entry{};
    passwd* found = nullptr;
    constexpr std::size_t buffer_size = 4096;
    std::array<char, buffer_size> buffer{};
    if (getpwuid_r(getuid(), &entry, buffer.data(), buffer.size(), &found) != 0 ||
        found == nullptr || entry.pw_name == nullptr) {
        return std::nullopt;
    }
    return std::string(entry.pw_name);
}

// A `sudo` rule gives a meaning to many characters, so a name or a path it holds may have only
// these.
[[nodiscard]] inline bool is_plain_for_sudo(std::string_view text) {
    constexpr std::string_view plain_marks = "/._-";
    return !text.empty() && std::ranges::all_of(text, [plain_marks](char character) {
        return std::isalnum(static_cast<unsigned char>(character)) != 0 ||
               plain_marks.contains(character);
    });
}

[[nodiscard]] inline std::string last_line_of(std::string_view text) {
    while (text.ends_with('\n')) {
        text.remove_suffix(1);
    }
    const std::size_t line_start = text.rfind('\n');
    return std::string(line_start == std::string_view::npos ? text : text.substr(line_start + 1));
}

// Run as root by pkexec, with the rule's line as $1 and its file as $2. visudo checks the rule
// before it is put in place, since a rule that sudo can't read breaks sudo for everyone.
inline constexpr std::string_view WRITE_SUDO_RULE_SCRIPT = R"(set -e
if ! command -v sudo >/dev/null 2>&1; then apt-get install -y sudo; fi
rule=$(mktemp)
trap 'rm -f "$rule"' EXIT
printf '%s\n' "$1" > "$rule"
visudo -c -q -f "$rule"
install -m 0440 -o root -g root "$rule" "$2"
)";

// pkexec's exit code when the user closed its password window.
inline constexpr int PKEXEC_DISMISSED = 126;

// Asks for an administrator's password with the system's window, and writes the rule that lets
// the user's pipelines run as root without one. Returns why it couldn't, or nothing where it could
// or the user closed the window.
[[nodiscard]] inline std::string write_full_machine_access_rule() {
    const std::optional<std::string> user = user_name();
    const std::optional<std::filesystem::path> directory = pipelines_directory();
    if (!user.has_value() || !directory.has_value()) {
        return "Falcon can't tell who you are or where your home folder is.";
    }
    if (!is_plain_for_sudo(*user) || !is_plain_for_sudo(directory->string())) {
        return std::format("Falcon can't name {} in the rule: it has unusual characters.",
                           directory->string());
    }
    // sudo skips a file in /etc/sudoers.d whose name holds a dot.
    std::string file_name = std::format("falcon_{}", *user);
    std::ranges::replace(file_name, '.', '_');
    const ProgramResult result = run_program({
        "pkexec",
        "/bin/sh",
        "-c",
        std::string(WRITE_SUDO_RULE_SCRIPT),
        "falcon_setup",
        std::format("{} ALL=(root) NOPASSWD: {}", *user, (*directory / "*" / "pipeline").string()),
        std::format("/etc/sudoers.d/{}", file_name),
    });
    if (result.has_succeeded || result.exit_code == PKEXEC_DISMISSED) {
        return {};
    }
    return std::format("It didn't work: {}", last_line_of(result.output));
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

    // Writes the rule of Full machine access, asking for the password first, and then checks
    // again, all beside the UI's thread. Does nothing while it is on already.
    void grant_full_machine_access() {
        if (is_granting_.load()) {
            return;
        }
        if (checker_.joinable()) {
            checker_.join();
        }
        is_granting_.store(true);
        {
            const std::scoped_lock lock(mutex_);
            grant_problem_.clear();
        }
        checker_ = std::jthread([this] {
            std::string problem = write_full_machine_access_rule();
            {
                const std::scoped_lock lock(mutex_);
                grant_problem_ = std::move(problem);
            }
            full_machine_access_.store(check_full_machine_access());
            is_granting_.store(false);
        });
    }

    [[nodiscard]] bool is_granting() const { return is_granting_.load(); }

    // Whether the check found the rule that lets the user's pipelines run as root, so that they
    // are started through sudo. Not where the setup is only taken as done, for a test.
    [[nodiscard]] bool has_sudo_rule() const { return has_sudo_rule_.load(); }

    // Why the last grant failed; empty where it didn't.
    [[nodiscard]] std::string grant_problem() const {
        const std::scoped_lock lock(mutex_);
        return grant_problem_;
    }

private:
    // `sudo -n -l` lists the user's rules without asking for a password only where one of them
    // asks for none, and otherwise fails. FALCON_MACHINE_SET_UP is for the UI's tests, whose home
    // no rule names, and which the open panel would otherwise get in the way of.
    [[nodiscard]] SetupTaskState check_full_machine_access() {
        if (std::getenv("FALCON_MACHINE_SET_UP") != nullptr) {
            has_sudo_rule_.store(false);
            return SetupTaskState::Done;
        }
        const std::optional<std::string> pattern = pipeline_executables_pattern();
        if (!pattern.has_value()) {
            has_sudo_rule_.store(false);
            return SetupTaskState::NotDone;
        }
        const ProgramResult listing = run_program({"sudo", "-n", "-l"});
        const bool has_rule =
            listing.has_succeeded && listing.output.contains(std::format("NOPASSWD: {}", *pattern));
        has_sudo_rule_.store(has_rule);
        return has_rule ? SetupTaskState::Done : SetupTaskState::NotDone;
    }

    std::atomic<SetupTaskState> full_machine_access_ = SetupTaskState::Checking;
    std::atomic<bool> has_sudo_rule_ = false;
    std::atomic<bool> is_granting_ = false;
    mutable std::mutex mutex_;
    std::string grant_problem_;  // guarded by mutex_
    // The last member, so that it ends before what its thread uses is gone. Falcon closed while
    // the password window is up waits for that window to be answered or closed.
    std::jthread checker_;
};
