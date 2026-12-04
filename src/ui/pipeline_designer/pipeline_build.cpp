#pragma once
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>
#include "../common/files.cpp"
#include "build_problems.cpp"
#include "pipeline_commands.cpp"

// Compiles a pipeline.cpp into its pipeline's directory beside the UI's thread, so that the window
// stays usable meanwhile. The compiler runs with the build's own command for a pipeline (see
// write_pipeline_commands.py), on a copy of the text in a folder of its own, so that compiles of
// several pipelines, e.g. in two windows, run at once without touching each other's files.

// Where the program compiled last is kept, by whichever pipeline, for the disassembly script
// (scripts/disassemble_last_pipeline.sh).
[[nodiscard]] inline std::filesystem::path last_compiled_program() {
    return std::filesystem::path(FALCON_BUILD_DIRECTORY) / "last_compiled_pipeline";
}

enum class BuildState : std::uint8_t { None, Running, Succeeded, Failed };

// How the last compilation went, with what the compiler wrote. Where nothing was compiled, e.g.
// for a graph that can't be written, `problem` says why and `text` says the same as one text.
struct BuildOutcome {
    BuildState state = BuildState::None;
    std::string text;
    std::optional<BuildProblem> problem;
    // The file the compiler was given, which its errors about the pipeline name; empty where
    // nothing was compiled.
    std::filesystem::path compiled_source;
};

// A program that was started, with all that it writes, its errors too, coming through one pipe.
struct StartedProgram {
    pid_t process_id = 0;
    int output_end = -1;      // the pipe's end to read from, which whoever reads it closes
    std::string start_error;  // why the program couldn't be started; empty for one that was
};

// Starts a program directly, with the arguments as they are and no shell in between. A name
// without a folder is looked for where programs lie (PATH).
[[nodiscard]] inline StartedProgram start_program(std::vector<std::string> arguments) {
    std::array<int, 2> output_pipe{};
    if (pipe(output_pipe.data()) != 0) {
        return {
            .process_id = 0,
            .output_end = -1,
            .start_error = "no pipe could be made for the program's output",
        };
    }
    const int read_end = output_pipe[0];
    const int write_end = output_pipe[1];
    posix_spawn_file_actions_t file_actions;
    posix_spawn_file_actions_init(&file_actions);
    // The program reads nothing: what this process is sent, e.g. by a test's driver, isn't its.
    posix_spawn_file_actions_addopen(&file_actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&file_actions, write_end, STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&file_actions, write_end, STDERR_FILENO);
    posix_spawn_file_actions_addclose(&file_actions, read_end);
    posix_spawn_file_actions_addclose(&file_actions, write_end);
    std::vector<char*> argument_pointers;
    argument_pointers.reserve(arguments.size() + 1);
    for (std::string& argument : arguments) {
        argument_pointers.push_back(argument.data());
    }
    argument_pointers.push_back(nullptr);
    pid_t process_id = 0;
    const int spawn_error = posix_spawnp(&process_id, argument_pointers.front(), &file_actions,
                                         nullptr, argument_pointers.data(), environ);
    posix_spawn_file_actions_destroy(&file_actions);
    close(write_end);
    if (spawn_error != 0) {
        close(read_end);
        return {
            .process_id = 0,
            .output_end = -1,
            .start_error = std::format("{} couldn't be started: {}", arguments.front(),
                                       std::system_category().message(spawn_error)),
        };
    }
    return {.process_id = process_id, .output_end = read_end, .start_error = {}};
}

struct ProgramResult {
    bool has_succeeded = false;
    int exit_code = -1;  // -1 for a program that couldn't be started or didn't exit by itself
    std::string output;  // what the program wrote, its errors too
};

// Runs a program to its end and gathers what it writes.
[[nodiscard]] inline ProgramResult run_program(std::vector<std::string> arguments) {
    const StartedProgram program = start_program(std::move(arguments));
    if (!program.start_error.empty()) {
        return {.has_succeeded = false, .exit_code = -1, .output = program.start_error};
    }
    ProgramResult result;
    constexpr std::size_t chunk_size = 4096;
    std::array<char, chunk_size> chunk{};
    while (true) {
        const ssize_t read_count = read(program.output_end, chunk.data(), chunk.size());
        if (read_count < 0 && errno == EINTR) {
            continue;
        }
        if (read_count <= 0) {
            break;
        }
        result.output.append(chunk.data(), static_cast<std::size_t>(read_count));
    }
    close(program.output_end);
    int status = 0;
    if (waitpid(program.process_id, &status, 0) == program.process_id && WIFEXITED(status)) {
        result.exit_code = WEXITSTATUS(status);
    }
    result.has_succeeded = result.exit_code == 0;
    return result;
}

// A new, empty folder for one compile, under the build's folder, or none if it can't be made.
[[nodiscard]] inline std::optional<std::filesystem::path> new_compile_directory() {
    const std::filesystem::path compiles_directory =
        std::filesystem::path(FALCON_BUILD_DIRECTORY) / "pipeline_compiles";
    std::error_code error;
    std::filesystem::create_directories(compiles_directory, error);
    std::string directory_template = (compiles_directory / "compile.XXXXXX").string();
    if (mkdtemp(directory_template.data()) == nullptr) {
        return std::nullopt;
    }
    return std::filesystem::path(directory_template);
}

// The compiler's arguments for this source and this program.
[[nodiscard]] inline std::vector<std::string> pipeline_compile_arguments(
    const std::filesystem::path& source, const std::filesystem::path& program) {
    std::vector<std::string> arguments{PIPELINE_COMPILER};
    arguments.insert(arguments.end(), PIPELINE_ARGUMENTS_BEFORE_SOURCE.begin(),
                     PIPELINE_ARGUMENTS_BEFORE_SOURCE.end());
    arguments.push_back(source.string());
    arguments.insert(arguments.end(), PIPELINE_ARGUMENTS_AFTER_SOURCE.begin(),
                     PIPELINE_ARGUMENTS_AFTER_SOURCE.end());
    arguments.emplace_back("-o");
    arguments.push_back(program.string());
    return arguments;
}

// Compiles a pipeline.cpp into its pipeline's directory: the text as pipeline.cpp, its executable
// as `pipeline`, and beside them the text that the executable was built from, which tells later
// whether the executable is still the graph's. The compiler works on a copy of the text, since
// the pipeline's own pipeline.cpp is saved again whenever the graph changes meanwhile.
[[nodiscard]] inline BuildOutcome compile_pipeline(
    const std::string& pipeline_text, const std::filesystem::path& pipeline_directory) {
    std::error_code error;
    std::filesystem::create_directories(pipeline_directory, error);
    const std::optional<std::filesystem::path> compile_directory = new_compile_directory();
    if (!compile_directory.has_value()) {
        return {
            .state = BuildState::Failed,
            .text = std::format("No folder for the compile could be made in {}/pipeline_compiles",
                                FALCON_BUILD_DIRECTORY),
            .problem = std::nullopt,
            .compiled_source = {},
        };
    }
    const std::filesystem::path source = *compile_directory / "pipeline.cpp";
    const std::filesystem::path program = *compile_directory / "pipeline";
    // Whatever way this ends, the compile's folder goes with it.
    const auto outcome_after_cleanup = [&compile_directory](BuildOutcome outcome) {
        std::error_code removal_error;
        std::filesystem::remove_all(*compile_directory, removal_error);
        return outcome;
    };
    if (!write_file(pipeline_directory / "pipeline.cpp", pipeline_text) ||
        !write_file(source, pipeline_text)) {
        return outcome_after_cleanup({
            .state = BuildState::Failed,
            .text = std::format("pipeline.cpp couldn't be written into {} and {}",
                                pipeline_directory.string(), compile_directory->string()),
            .problem = std::nullopt,
            .compiled_source = {},
        });
    }
    ProgramResult build = run_program(pipeline_compile_arguments(source, program));
    if (!build.has_succeeded) {
        return outcome_after_cleanup({
            .state = BuildState::Failed,
            .text = std::move(build.output),
            .problem = std::nullopt,
            .compiled_source = source,
        });
    }
    std::filesystem::copy_file(program, pipeline_directory / "pipeline",
                               std::filesystem::copy_options::overwrite_existing, error);
    if (error || !write_file(pipeline_directory / ".last_compiled_pipeline.cpp", pipeline_text)) {
        return outcome_after_cleanup({
            .state = BuildState::Failed,
            .text = std::format("The pipeline was compiled, but its executable couldn't be put "
                                "into {}: {}",
                                pipeline_directory.string(), error.message()),
            .problem = std::nullopt,
            .compiled_source = source,
        });
    }
    // A rename replaces the last one whole, so that two compiles that end together leave one of
    // their programs and never a mix. Nothing but the disassembly script reads it, so a failure
    // to keep it fails no compile.
    std::error_code keeping_error;
    std::filesystem::rename(program, last_compiled_program(), keeping_error);
    return outcome_after_cleanup({
        .state = BuildState::Succeeded,
        .text = std::move(build.output),
        .problem = std::nullopt,
        .compiled_source = source,
    });
}

// One compilation at a time, beside the thread that asks for it.
class PipelineBuild {
public:
    // Starts compiling this pipeline.cpp into this directory. Does nothing while a compilation
    // runs.
    void start(std::string pipeline_text, std::filesystem::path pipeline_directory) {
        {
            const std::scoped_lock lock(mutex_);
            if (outcome_.state == BuildState::Running) {
                return;
            }
            outcome_ = {
                .state = BuildState::Running,
                .text = {},
                .problem = std::nullopt,
                .compiled_source = {},
            };
        }
        thread_ = std::jthread(
            [this, text = std::move(pipeline_text), directory = std::move(pipeline_directory)] {
                BuildOutcome outcome = compile_pipeline(text, directory);
                const std::scoped_lock lock(mutex_);
                outcome_ = std::move(outcome);
            });
    }

    // Notes why nothing was compiled, e.g. for a graph that can't be written. Does nothing while
    // a compilation runs.
    void fail(BuildProblem problem) {
        const std::scoped_lock lock(mutex_);
        if (outcome_.state != BuildState::Running) {
            outcome_ = {
                .state = BuildState::Failed,
                .text = std::format("{}\n{}", problem.title, problem.body),
                .problem = std::move(problem),
                .compiled_source = {},
            };
        }
    }

    [[nodiscard]] BuildOutcome outcome() const {
        const std::scoped_lock lock(mutex_);
        return outcome_;
    }

private:
    mutable std::mutex mutex_;
    BuildOutcome outcome_;
    // The last member, so that it ends before what its thread uses is gone.
    std::jthread thread_;
};
