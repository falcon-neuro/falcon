#pragma once
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>
#include "../../core/shared_memory_root.cpp"
#include "../common/colours.cpp"
#include "shared_capture.cpp"
#include "trace_renderer.cpp"

// The viewer, which takes the place of the designer: the signals and the events of the run that
// goes on, as the pipeline's Captures share them, one connection below the other.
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
        if (connections_.empty()) {
            render_centred_note(note_.c_str());
            ImGui::EndChild();
            return;
        }
        render_view_settings();
        const float view_width = std::max(ImGui::GetContentRegionAvail().x - label_width, 1.0f);
        // All are taken before any is drawn, since events are placed by a stream's latest sample.
        for (ShownConnection& connection : connections_) {
            take_new_records(connection);
        }
        for (ShownConnection& connection : connections_) {
            if (connection.renderer != nullptr) {
                render_stream(connection, view_width);
            } else {
                render_events(connection, view_width);
            }
        }
        ImGui::EndChild();
    }

private:
    static constexpr double seconds_between_searches = 0.25;
    static constexpr float label_width = 48.0f;
    static constexpr float signal_row_height = 150.0f;
    static constexpr float event_row_height = 24.0f;
    static constexpr float row_gap = 2.0f;
    static constexpr float tick_width = 2.0f;
    static constexpr float shortest_view_seconds = 0.01f;
    static constexpr float longest_view_seconds = 30.0f;

    // One connection of a Capture, and what of it is drawn.
    struct ShownConnection {
        std::size_t capture_index = 0;
        std::size_t slot_index = 0;
        std::uint64_t next_number = 0;
        std::uint64_t lost_count = 0;
        std::unique_ptr<TraceRenderer> renderer;  // of a sample stream; null for events
        // Of events: the records of those in view, one after the other, the oldest first.
        std::vector<std::byte> event_records;
    };

    // Rows of one connection, a row for each channel where it has channels.
    struct Rows {
        ImVec2 top_left;  // of the first row, right of the labels
        // The rows inside the window, which alone are drawn.
        int first_visible = 0;
        int end_visible = 0;
    };

    // The run's directory in shared memory, whose blocks are open; empty before one is found.
    std::filesystem::path run_directory_;
    std::vector<SharedCapture> captures_;
    std::vector<ShownConnection> connections_;
    std::vector<std::byte> new_records_;
    // Why nothing shows yet, while nothing does.
    std::string note_;
    // Set once every block of the run's directory is read; until then it is searched again.
    bool is_every_block_open_ = false;
    double next_search_time_ = 0.0;
    float view_seconds_ = 1.0f;
    float microvolts_per_half_row_ = 100.0f;

    void forget_run() {
        connections_.clear();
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
                add_connections_of(captures_.size() - 1);
            } else {
                problems.push_back(std::format("{} {}", block_name, capture.error()));
            }
        }
        is_every_block_open_ = problems.empty() && !captures_.empty();
        if (!connections_.empty()) {
            return;
        }
        if (!problems.empty()) {
            note_ = std::format("Waiting for Capture: {}.", problems.front());
        } else {
            note_ = "Connect outputs to a Capture to see them here.";
        }
    }

    void add_connections_of(std::size_t capture_index) {
        const SharedCapture& capture = captures_[capture_index];
        for (std::size_t slot_index = 0; slot_index < capture.slots().size(); ++slot_index) {
            const SharedSlot& slot = capture.slots()[slot_index];
            // The ring's oldest records that are still whole, so the view starts full.
            const std::uint64_t count = capture.count(slot_index);
            ShownConnection connection{
                .capture_index = capture_index,
                .slot_index = slot_index,
                .next_number = count >= slot.ring_records ? count - slot.ring_records + 1 : 0,
                .lost_count = 0,
                .renderer = nullptr,
                .event_records = {},
            };
            if (slot.is_sample_stream) {
                connection.renderer = std::make_unique<TraceRenderer>(TraceRenderer::Stream{
                    .channels = slot.channels,
                    .largest_upload = slot.ring_records,
                });
                connection.renderer->set_history_samples(history_samples_of(slot));
            }
            connections_.push_back(std::move(connection));
        }
    }

    [[nodiscard]] std::size_t history_samples_of(const SharedSlot& slot) const {
        return static_cast<std::size_t>(
            std::max(1.0, std::round(static_cast<double>(view_seconds_) * slot.rate)));
    }

    [[nodiscard]] const SharedSlot& slot_of(const ShownConnection& connection) const {
        return captures_[connection.capture_index].slots()[connection.slot_index];
    }

    void take_new_records(ShownConnection& connection) {
        const NewRecords taken = captures_[connection.capture_index].take_new_records(
            connection.slot_index, connection.next_number, new_records_);
        connection.lost_count += taken.lost_count;
        if (connection.renderer != nullptr) {
            connection.renderer->add_records(new_records_, taken.record_count);
        } else {
            connection.event_records.insert(connection.event_records.end(), new_records_.begin(),
                                            new_records_.end());
        }
    }

    // The stream on whose time axis a Capture's events lie: its first. Null where it has none.
    [[nodiscard]] const TraceRenderer* time_axis_of(std::size_t capture_index) const {
        for (const ShownConnection& connection : connections_) {
            if (connection.capture_index == capture_index && connection.renderer != nullptr) {
                return connection.renderer.get();
            }
        }
        return nullptr;
    }

    [[nodiscard]] static std::uint64_t word_at(std::span<const std::byte> record,
                                               std::size_t offset) {
        std::uint64_t word = 0;
        std::memcpy(&word, record.subspan(offset, sizeof(word)).data(), sizeof(word));
        return word;
    }

    [[nodiscard]] static bool has_channel(const SharedSlot& slot, std::span<const std::byte> record,
                                          std::size_t channel) {
        const std::size_t word_offset =
            slot.channel_mask_offset + (channel / CHANNELS_PER_MASK_WORD * sizeof(std::uint64_t));
        return ((word_at(record, word_offset) >> (channel % CHANNELS_PER_MASK_WORD)) & 1U) != 0;
    }

    void render_view_settings() {
        ImGui::SetNextItemWidth(220.0f);
        if (ImGui::SliderFloat("##view_seconds", &view_seconds_, shortest_view_seconds,
                               longest_view_seconds, "%.2f s shown",
                               ImGuiSliderFlags_Logarithmic)) {
            view_seconds_ = std::clamp(view_seconds_, shortest_view_seconds, longest_view_seconds);
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            for (ShownConnection& connection : connections_) {
                if (connection.renderer != nullptr) {
                    connection.renderer->set_history_samples(
                        history_samples_of(slot_of(connection)));
                }
            }
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(220.0f);
        ImGui::SliderFloat("##microvolts_per_half_row", &microvolts_per_half_row_, 1.0f, 10000.0f,
                           "±%.0f µV per row", ImGuiSliderFlags_Logarithmic);
        microvolts_per_half_row_ = std::max(microvolts_per_half_row_, 1.0f);
    }

    void render_heading(const ShownConnection& connection, const std::string& description) {
        const bool is_sample_stream = connection.renderer != nullptr;
        std::string heading =
            std::format("{} · {} · {}", captures_[connection.capture_index].name(),
                        slot_of(connection).name, description);
        if (connection.lost_count > 0) {
            heading += std::format(" · {} {} missed by the viewer", connection.lost_count,
                                   is_sample_stream ? "samples" : "events");
        }
        ImGui::PushStyleColor(ImGuiCol_Text, FAINT_TEXT_COLOUR);
        ImGui::TextUnformatted(heading.c_str());
        ImGui::PopStyleColor();
    }

    // Draws the empty rows of a connection, each with its channel's number where it has channels.
    static Rows render_rows(const SharedSlot& slot, float view_width) {
        const int row_count = static_cast<int>(std::max<std::size_t>(slot.channels, 1));
        const float row_height = slot.is_sample_stream ? signal_row_height : event_row_height;
        const float row_pitch = row_height + row_gap;
        ImDrawList* const draw_list = ImGui::GetWindowDrawList();
        const ImVec2 top_left = ImGui::GetCursorScreenPos();
        const float visible_top = draw_list->GetClipRectMin().y - top_left.y;
        const float visible_bottom = draw_list->GetClipRectMax().y - top_left.y;
        const Rows rows{
            .top_left = ImVec2(top_left.x + label_width, top_left.y),
            .first_visible =
                std::clamp(static_cast<int>(std::floor(visible_top / row_pitch)), 0, row_count),
            .end_visible =
                std::clamp(static_cast<int>(std::ceil(visible_bottom / row_pitch)), 0, row_count),
        };
        const ImU32 row_colour = ImGui::GetColorU32(CARD_COLOUR);
        const ImU32 label_colour = ImGui::GetColorU32(FAINT_TEXT_COLOUR);
        for (int row = rows.first_visible; row < rows.end_visible; ++row) {
            const float row_top = top_left.y + (static_cast<float>(row) * row_pitch);
            draw_list->AddRectFilled(ImVec2(rows.top_left.x, row_top),
                                     ImVec2(rows.top_left.x + view_width, row_top + row_height),
                                     row_colour);
            if (slot.channels > 0) {
                const std::string label = std::format("{}", row);
                draw_list->AddText(
                    ImVec2(top_left.x, row_top + (0.5f * (row_height - ImGui::GetFontSize()))),
                    label_colour, label.c_str());
            }
        }
        ImGui::Dummy(ImVec2(label_width + view_width,
                            (static_cast<float>(row_count) * row_pitch) - row_gap));
        return rows;
    }

    void render_stream(ShownConnection& stream, float view_width) {
        const SharedSlot& slot = slot_of(stream);
        render_heading(stream, std::format("{} channels at {:.0f} Hz", slot.channels, slot.rate));
        if (!stream.renderer->is_usable()) {
            ImGui::TextUnformatted("The GPU can't draw this stream.");
            return;
        }
        stream.renderer->reduce({
            .width = static_cast<int>(view_width),
            .row_height = signal_row_height,
            .microvolts_per_half_row = microvolts_per_half_row_,
        });
        const Rows rows = render_rows(slot, view_width);
        if (rows.end_visible > rows.first_visible) {
            const float row_pitch = signal_row_height + row_gap;
            stream.renderer->add_draw_callback(
                ImGui::GetWindowDrawList(), rows.first_visible,
                rows.end_visible - rows.first_visible,
                ImVec2(rows.top_left.x,
                       rows.top_left.y + (static_cast<float>(rows.first_visible) * row_pitch)),
                row_pitch, SELECTED_COLOUR);
        }
    }

    // Draws a tick for each event, at the place its sample has in the traces.
    void render_events(ShownConnection& events, float view_width) {
        const SharedSlot& slot = slot_of(events);
        render_heading(events, slot.channels > 0
                                   ? std::format("events of {} channels", slot.channels)
                                   : std::string("events"));
        const TraceRenderer* const time_axis = time_axis_of(events.capture_index);
        if (time_axis == nullptr) {
            ImGui::TextUnformatted(
                "Connect a sample stream to the same Capture to see these events in time.");
            // Without a stream, nothing tells when an event is out of view.
            events.event_records.clear();
            return;
        }
        const Rows rows = render_rows(slot, view_width);
        if (!time_axis->last_sample_number().has_value()) {
            return;
        }
        const std::uint64_t last_sample = *time_axis->last_sample_number();
        const std::uint64_t history_samples = time_axis->history_samples();
        drop_events_out_of_view(events, last_sample, history_samples);
        const float shown_width =
            std::min(view_width, static_cast<float>(TraceRenderer::widest_view));
        const double columns_per_sample =
            std::floor(static_cast<double>(shown_width)) / static_cast<double>(history_samples);
        const ImU32 tick_colour = ImGui::GetColorU32(TEXT_COLOUR);
        ImDrawList* const draw_list = ImGui::GetWindowDrawList();
        for (int row = rows.first_visible; row < rows.end_visible; ++row) {
            const float row_top =
                rows.top_left.y + (static_cast<float>(row) * (event_row_height + row_gap));
            int last_column = -1;
            for (std::size_t start = 0; start < events.event_records.size();
                 start += slot.record_bytes) {
                const std::span<const std::byte> record =
                    std::span(events.event_records).subspan(start, slot.record_bytes);
                const std::uint64_t sample = word_at(record, slot.sample_number_offset);
                // An event may arrive here before its sample does: it waits for it.
                if (sample > last_sample || last_sample - sample >= history_samples ||
                    (slot.channels > 0 &&
                     !has_channel(slot, record, static_cast<std::size_t>(row)))) {
                    continue;
                }
                const auto column = static_cast<int>(
                    std::floor(static_cast<double>(sample % history_samples) * columns_per_sample));
                if (column == last_column) {
                    continue;
                }
                last_column = column;
                const float tick_left = rows.top_left.x + static_cast<float>(column);
                draw_list->AddRectFilled(ImVec2(tick_left, row_top),
                                         ImVec2(tick_left + tick_width, row_top + event_row_height),
                                         tick_colour);
            }
        }
    }

    // Drops the events that lie before the traces' oldest sample, up to the first that doesn't.
    void drop_events_out_of_view(ShownConnection& events, std::uint64_t last_sample,
                                 std::uint64_t history_samples) const {
        const SharedSlot& slot = slot_of(events);
        std::size_t dropped_bytes = 0;
        while (dropped_bytes < events.event_records.size()) {
            const std::uint64_t sample = word_at(std::span<const std::byte>(events.event_records)
                                                     .subspan(dropped_bytes, slot.record_bytes),
                                                 slot.sample_number_offset);
            if (sample > last_sample || last_sample - sample < history_samples) {
                break;
            }
            dropped_bytes += slot.record_bytes;
        }
        events.event_records.erase(
            events.event_records.begin(),
            events.event_records.begin() + static_cast<std::ptrdiff_t>(dropped_bytes));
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
