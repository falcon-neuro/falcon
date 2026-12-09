#pragma once
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>
#include "../../core/shared_memory_root.cpp"
#include "../common/colours.cpp"
#include "shared_capture.cpp"
#include "trace_renderer.cpp"

// The viewer, which takes the place of the designer: the signals of the run that goes on, as the
// pipeline's Captures share them, each sample stream connected to one.
class LiveViewer {
public:
    // `pipeline_directory` is none for a pipeline that lies in no folder, which can't run.
    void render(ImVec2 size, const std::optional<std::filesystem::path>& pipeline_directory,
                bool is_run_on) {
        // ImGui's flags are signed ints by its API
        // NOLINTNEXTLINE(bugprone-signed-bitwise)
        ImGui::BeginChild("Viewer", size,
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
        if (!is_run_on || !pipeline_directory.has_value()) {
            forget_run();
            render_centred_note("Run the pipeline to see its signals here.");
            ImGui::EndChild();
            return;
        }
        if (!is_every_block_open_ && ImGui::GetTime() >= next_search_time_) {
            next_search_time_ = ImGui::GetTime() + seconds_between_searches;
            search_run(pipeline_directory->filename());
        }
        if (streams_.empty()) {
            render_centred_note(note_.c_str());
            ImGui::EndChild();
            return;
        }
        render_view_settings();
        const float view_width = std::max(ImGui::GetContentRegionAvail().x - label_width, 1.0f);
        for (ShownStream& stream : streams_) {
            take_new_records(stream);
            render_stream(stream, view_width);
        }
        ImGui::EndChild();
    }

private:
    static constexpr double seconds_between_searches = 0.25;
    static constexpr float label_width = 48.0f;
    static constexpr float row_height = 48.0f;
    static constexpr float row_gap = 2.0f;
    static constexpr float shortest_view_seconds = 0.01f;
    static constexpr float longest_view_seconds = 30.0f;

    // One sample stream connected to a Capture, and what of it is drawn.
    struct ShownStream {
        std::size_t capture_index = 0;
        std::size_t slot_index = 0;
        std::uint64_t next_number = 0;
        std::uint64_t lost_count = 0;
        std::unique_ptr<TraceRenderer> renderer;
    };

    // The run's directory in shared memory, whose blocks are open; empty before one is found.
    std::filesystem::path run_directory_;
    std::vector<SharedCapture> captures_;
    std::vector<ShownStream> streams_;
    std::vector<std::byte> new_records_;
    // Why nothing shows yet, while nothing does.
    std::string note_;
    // Set once every block of the run's directory is read; until then it is searched again.
    bool is_every_block_open_ = false;
    double next_search_time_ = 0.0;
    float view_seconds_ = 1.0f;
    float microvolts_per_half_row_ = 100.0f;

    void forget_run() {
        streams_.clear();
        captures_.clear();
        run_directory_.clear();
        is_every_block_open_ = false;
        next_search_time_ = 0.0;
    }

    // Opens the blocks of the run that goes on that aren't open yet: the engine removes what
    // earlier runs left, so the newest directory is the run's.
    void search_run(const std::filesystem::path& pipeline_folder_name) {
        const std::filesystem::path pipeline_directory =
            std::filesystem::path(SHARED_MEMORY_ROOT) / pipeline_folder_name;
        std::error_code error;
        std::optional<std::filesystem::directory_entry> newest_run;
        for (const std::filesystem::directory_entry& entry :
             std::filesystem::directory_iterator(pipeline_directory, error)) {
            if (entry.is_directory(error) &&
                (!newest_run.has_value() ||
                 entry.last_write_time(error) > newest_run->last_write_time(error))) {
                newest_run = entry;
            }
        }
        if (!newest_run.has_value()) {
            forget_run();
            note_ = "Waiting for the run to start.";
            return;
        }
        if (newest_run->path() != run_directory_) {
            forget_run();
            run_directory_ = newest_run->path();
        }
        std::vector<std::string> problems;
        for (const std::filesystem::directory_entry& entry :
             std::filesystem::directory_iterator(run_directory_, error)) {
            const std::string block_name = entry.path().filename().string();
            if (std::ranges::any_of(captures_, [&block_name](const SharedCapture& capture) {
                    return capture.name() == block_name;
                })) {
                continue;
            }
            std::expected<SharedCapture, std::string> capture = SharedCapture::open(entry.path());
            if (capture.has_value()) {
                captures_.push_back(std::move(*capture));
                add_streams_of(captures_.size() - 1);
            } else {
                problems.push_back(std::format("{} {}", block_name, capture.error()));
            }
        }
        is_every_block_open_ = problems.empty() && !captures_.empty();
        if (!streams_.empty()) {
            return;
        }
        if (!captures_.empty()) {
            note_ = "Connect a sample stream to a Capture to see it here.";
        } else if (!problems.empty()) {
            note_ = std::format("Waiting for Capture: {}.", problems.front());
        } else {
            note_ = "Connect outputs to a Capture to see them here.";
        }
    }

    void add_streams_of(std::size_t capture_index) {
        const SharedCapture& capture = captures_[capture_index];
        for (std::size_t slot_index = 0; slot_index < capture.slots().size(); ++slot_index) {
            const SharedSlot& slot = capture.slots()[slot_index];
            if (!slot.is_sample_stream) {
                continue;
            }
            auto renderer = std::make_unique<TraceRenderer>(TraceRenderer::Stream{
                .channels = slot.channels,
                .largest_upload = slot.ring_records,
            });
            renderer->set_history_samples(history_samples_of(slot));
            // The ring's oldest records that are still whole, so the view starts full.
            const std::uint64_t count = capture.count(slot_index);
            streams_.push_back({
                .capture_index = capture_index,
                .slot_index = slot_index,
                .next_number = count >= slot.ring_records ? count - slot.ring_records + 1 : 0,
                .lost_count = 0,
                .renderer = std::move(renderer),
            });
        }
    }

    [[nodiscard]] std::size_t history_samples_of(const SharedSlot& slot) const {
        return static_cast<std::size_t>(
            std::max(1.0, std::round(static_cast<double>(view_seconds_) * slot.rate)));
    }

    [[nodiscard]] const SharedSlot& slot_of(const ShownStream& stream) const {
        return captures_[stream.capture_index].slots()[stream.slot_index];
    }

    void take_new_records(ShownStream& stream) {
        const NewRecords taken = captures_[stream.capture_index].take_new_records(
            stream.slot_index, stream.next_number, new_records_);
        stream.lost_count += taken.lost_count;
        stream.renderer->add_records(new_records_, taken.record_count);
    }

    void render_view_settings() {
        ImGui::SetNextItemWidth(220.0f);
        if (ImGui::SliderFloat("##view_seconds", &view_seconds_, shortest_view_seconds,
                               longest_view_seconds, "%.2f s shown",
                               ImGuiSliderFlags_Logarithmic)) {
            view_seconds_ = std::clamp(view_seconds_, shortest_view_seconds, longest_view_seconds);
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            for (ShownStream& stream : streams_) {
                stream.renderer->set_history_samples(history_samples_of(slot_of(stream)));
            }
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(220.0f);
        ImGui::SliderFloat("##microvolts_per_half_row", &microvolts_per_half_row_, 1.0f, 10000.0f,
                           "±%.0f µV per row", ImGuiSliderFlags_Logarithmic);
        microvolts_per_half_row_ = std::max(microvolts_per_half_row_, 1.0f);
    }

    void render_stream(ShownStream& stream, float view_width) {
        const SharedCapture& capture = captures_[stream.capture_index];
        const SharedSlot& slot = slot_of(stream);
        ImGui::PushStyleColor(ImGuiCol_Text, FAINT_TEXT_COLOUR);
        ImGui::Text("%s · %s · %zu channels at %.0f Hz", capture.name().c_str(), slot.name.c_str(),
                    slot.channels, slot.rate);
        if (stream.lost_count > 0) {
            ImGui::SameLine();
            ImGui::Text("· %llu samples missed by the viewer",
                        static_cast<unsigned long long>(stream.lost_count));
        }
        ImGui::PopStyleColor();
        if (!stream.renderer->is_usable()) {
            ImGui::TextUnformatted("The GPU can't draw this stream.");
            return;
        }
        stream.renderer->reduce({
            .width = static_cast<int>(view_width),
            .row_height = row_height,
            .microvolts_per_half_row = microvolts_per_half_row_,
        });
        const auto channel_count = static_cast<int>(slot.channels);
        const float row_pitch = row_height + row_gap;
        ImDrawList* const draw_list = ImGui::GetWindowDrawList();
        const ImVec2 top_left = ImGui::GetCursorScreenPos();
        // Only the rows inside the window are drawn.
        const float visible_top = draw_list->GetClipRectMin().y - top_left.y;
        const float visible_bottom = draw_list->GetClipRectMax().y - top_left.y;
        const int first_visible =
            std::clamp(static_cast<int>(std::floor(visible_top / row_pitch)), 0, channel_count);
        const int end_visible =
            std::clamp(static_cast<int>(std::ceil(visible_bottom / row_pitch)), 0, channel_count);
        const ImU32 row_colour = ImGui::GetColorU32(CARD_COLOUR);
        const ImU32 label_colour = ImGui::GetColorU32(FAINT_TEXT_COLOUR);
        for (int channel = first_visible; channel < end_visible; ++channel) {
            const float row_top = top_left.y + (static_cast<float>(channel) * row_pitch);
            draw_list->AddRectFilled(
                ImVec2(top_left.x + label_width, row_top),
                ImVec2(top_left.x + label_width + view_width, row_top + row_height), row_colour);
            const std::string label = std::format("{}", channel);
            draw_list->AddText(
                ImVec2(top_left.x, row_top + (0.5f * (row_height - ImGui::GetFontSize()))),
                label_colour, label.c_str());
        }
        if (end_visible > first_visible) {
            stream.renderer->add_draw_callback(
                draw_list, first_visible, end_visible - first_visible,
                ImVec2(top_left.x + label_width,
                       top_left.y + (static_cast<float>(first_visible) * row_pitch)),
                row_pitch, SELECTED_COLOUR);
        }
        ImGui::Dummy(ImVec2(label_width + view_width,
                            (static_cast<float>(channel_count) * row_pitch) - row_gap));
    }

    static void render_centred_note(const char* text) {
        const ImVec2 space = ImGui::GetContentRegionAvail();
        const ImVec2 text_size = ImGui::CalcTextSize(text);
        ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + ((space.x - text_size.x) * 0.5f),
                                   ImGui::GetCursorPosY() + ((space.y - text_size.y) * 0.5f)));
        ImGui::PushStyleColor(ImGuiCol_Text, FAINT_TEXT_COLOUR);
        ImGui::TextUnformatted(text);
        ImGui::PopStyleColor();
    }
};
