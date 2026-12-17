#pragma once
#include <imgui.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>
#include "../../core/shared_memory_root.cpp"
#include "../common/choice_box.cpp"
#include "../common/colours.cpp"
#include "../common/fonts.cpp"
#include "../common/icons.cpp"
#include "../common/instrument.cpp"
#include "../common/text_field.cpp"
#include "../pipeline_designer/tooltip.cpp"
#include "../ui_driver/ui_driver_targets.cpp"
#include "channel_noise.cpp"
#include "channel_plots.cpp"
#include "channel_rows.cpp"
#include "channel_spectrum.cpp"
#include "detection_overlay.cpp"
#include "event_history.cpp"
#include "gpu_memory.cpp"
#include "picture_band.cpp"
#include "picture_filter.cpp"
#include "shared_capture.cpp"
#include "signal_history.cpp"
#include "tick_renderer.cpp"
#include "trace_renderer.cpp"
#include "view_columns.cpp"
#include "viewer_texts.cpp"

// How the user looks at the signals, kept from one run and one session to the next.
struct ViewerSettings {
    // A row as high as lets the most channels be seen at once and still be told apart.
    static constexpr float fitting_row_height = 0.0f;

    float view_seconds = 1.0f;
    float row_height = 48.0f;  // pixels
    // What the distance from a row's middle to its top stands for, of each stream whose scale the
    // user set, by the stream's name after its Capture's, e.g. "capture.filter.output".
    std::map<std::string, float, std::less<>> microvolts_per_half_row;
    // Whether events are drawn on the traces of the signal that the user picked for them too.
    bool is_showing_events_on_traces = true;

    // The rest holds for one pipeline alone, so each name begins with its folder's, e.g.
    // "ripple_23/capture.spikes".
    using Texts = std::map<std::string, std::string, std::less<>>;
    // Of an event connection, the signal its events were detected on, e.g. "capture.filter.output".
    Texts signals_of_events;
    // Of a signal, its channels from the top row down and its hidden ones, as channels_in_text()
    // reads them.
    Texts channel_orders;
    Texts hidden_channels;
    // Of a signal, the frequencies that the filter for its picture lets through, as
    // band_in_kept_text() reads them. Whether the filter is on isn't kept.
    Texts picture_bands;
    // Of an event connection, how long a stretch its detections are shown with.
    std::map<std::string, float, std::less<>> milliseconds_around_events;
};

// How far the pipeline's run is, as far as the viewer minds.
struct RunInView {
    // From the start of the pipeline's program to its end.
    bool is_on = false;
    // Once every processor is built, so that every Capture has made its block.
    bool is_every_capture_built = false;
};

// The viewer, which takes the place of the designer: the signals and the events of the run that
// goes on, as the pipeline's Captures share them, one connection below the other. What a run showed
// last stays until the next one starts.
class LiveViewer {
public:
    [[nodiscard]] const ViewerSettings& settings() const { return settings_; }
    // What lies outside what the sliders offer, or is no number, is brought back: the settings may
    // come from a file that a person changed.
    void set_settings(const ViewerSettings& settings) {
        const ViewerSettings defaults;
        const auto usable = [](float value, float lowest, float highest, float fallback) {
            return std::isfinite(value) ? std::clamp(value, lowest, highest) : fallback;
        };
        settings_.view_seconds = usable(settings.view_seconds, shortest_view_seconds,
                                        longest_view_seconds_wanted, defaults.view_seconds);
        settings_.microvolts_per_half_row.clear();
        for (const auto& [stream_name, microvolts] : settings.microvolts_per_half_row) {
            settings_.microvolts_per_half_row.emplace(
                stream_name,
                usable(microvolts, lowest_microvolts, highest_microvolts, usual_microvolts));
        }
        settings_.row_height =
            settings.row_height == ViewerSettings::fitting_row_height
                ? ViewerSettings::fitting_row_height
                : usable(settings.row_height, lowest_row, highest_row, defaults.row_height);
        settings_.is_showing_events_on_traces = settings.is_showing_events_on_traces;
        settings_.signals_of_events = settings.signals_of_events;
        settings_.channel_orders = settings.channel_orders;
        settings_.hidden_channels = settings.hidden_channels;
        settings_.picture_bands = settings.picture_bands;
        settings_.milliseconds_around_events.clear();
        for (const auto& [events_name, milliseconds] : settings.milliseconds_around_events) {
            settings_.milliseconds_around_events.emplace(
                events_name, usable(milliseconds, shortest_milliseconds_around,
                                    longest_milliseconds_around, milliseconds_around_spikes));
        }
    }

    // Called in every frame, whether the viewer is shown or not: a run that starts while it isn't
    // shown must not be taken for the one before, and what comes meanwhile must not be missing from
    // the picture.
    void follow_run(const RunInView& run) {
        if (run.is_on && !run_.is_on) {
            forget_run();
        }
        run_ = run;
        if (!is_rendered_since_last_frame_ && !is_frozen_) {
            take_all_new_records();
        }
        is_rendered_since_last_frame_ = false;
    }

    // `pipeline_directory` is none for a pipeline that lies in no folder, which can't run.
    void render(ImVec2 size, const std::optional<std::filesystem::path>& pipeline_directory) {
        is_rendered_since_last_frame_ = true;
        reading_.reset();
        // ImGui's flags are signed ints by its API
        // NOLINTNEXTLINE(bugprone-signed-bitwise)
        ImGui::BeginChild("Viewer", size,
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
        if (run_.is_every_capture_built && !is_every_block_open_ &&
            pipeline_directory.has_value() && ImGui::GetTime() >= next_search_time_) {
            next_search_time_ = ImGui::GetTime() + seconds_between_searches;
            search_run(pipeline_directory->filename());
        }
        if (connections_.empty()) {
            render_centred_note(note_without_connections().c_str());
            ImGui::EndChild();
            return;
        }
        if (!is_frozen_) {
            take_all_new_records();
        }
        for (ShownConnection& connection : connections_) {
            if (connection.signal != nullptr) {
                prepare_signal(connection);
            }
        }
        render_settings();
        const std::optional<ChannelOfSignal> channel_in_panel = picked_channel_of_run();
        const ImVec2 room = ImGui::GetContentRegionAvail();
        const float gap = ImGui::GetStyle().ItemSpacing.x;
        render_all_rows(ImVec2(channel_in_panel.has_value()
                                   ? std::max(room.x - channel_panel_width - gap, 1.0f)
                                   : room.x,
                               room.y));
        if (channel_in_panel.has_value()) {
            ImGui::SameLine();
            render_channel_panel(*channel_in_panel, ImVec2(channel_panel_width, room.y));
        }
        if (channel_to_hide_.has_value()) {
            hide_or_show(*channel_to_hide_);
            channel_to_hide_.reset();
        }
        ImGui::EndChild();
    }

    // What a test that drives the UI reads back of the viewer, as JSON.
    [[nodiscard]] std::string state_as_json() const {
        std::string connections = "[";
        for (const ShownConnection& connection : connections_) {
            connections += std::format("{}{}", connections.size() > 1 ? "," : "",
                                       connection_as_json(connection));
        }
        connections += ']';
        std::string reading = "null";
        if (reading_.has_value()) {
            reading = std::format(
                R"({{"name":{},"channel":{},"sample":{},"seconds_before_latest":{},"microvolts":{}}})",
                json_text(reading_->connection_name),
                reading_->channel.has_value() ? std::format("{}", *reading_->channel) : "null",
                reading_->sample, reading_->seconds_before_latest,
                reading_->microvolts.has_value()
                    ? std::format("[{},{}]", reading_->microvolts->lowest,
                                  reading_->microvolts->highest)
                    : "null");
        }
        return std::format(
            R"({{"note":{},"is_frozen":{},"is_run_over":{},"view_seconds":{},)"
            R"("longest_view_seconds":{},"seconds_back":{},"row_height":{},"reading":{},)"
            R"("marked_event":{},"is_showing_events_on_traces":{},"channel_panel":{},)"
            R"("connections":{}}})",
            json_text(connections_.empty() ? note_without_connections() : std::string()),
            is_frozen_, is_run_over(), shown_view_seconds(), longest_view_seconds(),
            seconds_back_.has_value() ? std::format("{}", *seconds_back_) : "null",
            last_row_height_, reading,
            marked_event_.has_value() ? std::format("{}", marked_event_->sample) : "null",
            settings_.is_showing_events_on_traces, channel_panel_as_json(), connections);
    }

private:
    static constexpr double seconds_between_searches = 0.25;
    static constexpr float milliseconds_per_second = 1000.0f;
    static constexpr float label_width = 48.0f;
    static constexpr float channel_panel_width = 400.0f;
    static constexpr float highest_event_row = 24.0f;
    static constexpr float shortest_view_seconds = 0.0001f;
    static constexpr float longest_view_seconds_wanted = 30.0f;
    // Less than that of a view is of no use, so no less is asked of the GPU's memory.
    static constexpr double shortest_history_seconds = 0.1;
    static constexpr std::size_t fewest_view_samples = 2;
    static constexpr float usual_microvolts = 100.0f;
    static constexpr float lowest_microvolts = 1.0f;
    static constexpr float highest_microvolts = 10000.0f;
    static constexpr float lowest_row = 2.0f;
    static constexpr float highest_row = 600.0f;
    static constexpr float lowest_fitting_row = 24.0f;
    static constexpr float highest_fitting_row = 150.0f;
    static constexpr std::size_t bytes_per_megabyte = 1'000'000;
    static constexpr float choice_box_width = 210.0f;
    static constexpr float scale_slider_width = 200.0f;
    static constexpr const char* earlier_label = icon("arrow-left-s-line");
    static constexpr const char* later_label = icon("arrow-right-s-line");
    static constexpr const char* channels_label = "Channels";
    static constexpr const char* fit_label = "Fit";
    static constexpr float milliseconds_around_spikes = 3.0f;
    static constexpr float milliseconds_around_other_events = 200.0f;
    static constexpr float shortest_milliseconds_around = 1.0f;
    static constexpr float longest_milliseconds_around = 1000.0f;
    // Of traces that are filtered for the picture, so that they can't be taken for what was
    // recorded, and of the words that say so.
    static constexpr ImVec4 filtered_colour{0.447f, 0.263f, 0.639f, 1.0f};
    static constexpr TraceColours filtered_trace_colours{
        .in_turn =
            {
                ImVec4{0.227f, 0.078f, 0.471f, 1.0f},
                ImVec4{0.761f, 0.333f, 0.784f, 1.0f},
                ImVec4{0.424f, 0.208f, 0.753f, 1.0f},
                ImVec4{0.369f, 0.063f, 0.376f, 1.0f},
                ImVec4{0.627f, 0.478f, 0.902f, 1.0f},
                ImVec4{0.557f, 0.184f, 0.627f, 1.0f},
            },
    };
    // Ordered so that neighbours differ for the colour-blind too. None is violet.
    static constexpr TraceColours trace_colours{
        .in_turn =
            {
                ImVec4{0.110f, 0.094f, 0.082f, 1.0f},
                ImVec4{0.639f, 0.094f, 0.184f, 1.0f},
                ImVec4{0.000f, 0.522f, 0.561f, 1.0f},
                ImVec4{0.561f, 0.337f, 0.000f, 1.0f},
                ImVec4{0.102f, 0.337f, 0.722f, 1.0f},
                ImVec4{0.243f, 0.478f, 0.102f, 1.0f},
            },
    };
    // Of one event connection after the other.
    static constexpr std::array event_colours{
        ImVec4{0.886f, 0.345f, 0.165f, 1.0f},
        ImVec4{0.302f, 0.604f, 0.231f, 1.0f},
        ImVec4{0.749f, 0.506f, 0.027f, 1.0f},
        ImVec4{0.780f, 0.239f, 0.478f, 1.0f},
    };
    using Clock = std::chrono::steady_clock;

    // How fast a connection's records come, counted anew about every second.
    struct ArrivalRate {
        std::uint64_t counted_from = 0;
        Clock::time_point counted_since;
        std::optional<double> hertz;
    };

    // Of a stream of samples.
    struct ShownSignal {
        explicit ShownSignal(SignalHistory::Stream stream)
            : history(stream), noise(stream.channels) {}

        SignalHistory history;
        TraceRenderer traces;
        ChannelNoise noise;
        std::unique_ptr<PictureFilter> filter;  // null while the picture shows what was recorded
        // What the pictures of this frame show, recorded or filtered; none before its first sample.
        std::optional<HistoryToRead> shown;
        std::size_t hidden_count = 0;
    };

    // Of a connection of events.
    struct ShownEvents {
        explicit ShownEvents(const SharedSlot& slot) : history(slot) {}

        EventHistory history;
        TickRenderer ticks;
        TickRenderer ticks_on_traces;
        DetectionOverlay detections;
        bool is_drawn = false;
        bool is_drawn_on_traces = false;
        // Events left out because their samples lie far ahead of the signal's.
        std::uint64_t ahead_count = 0;
        ImVec4 colour;
    };

    // One connection of a Capture, and what of it is drawn. It has either a signal or events.
    struct ShownConnection {
        std::size_t capture_index = 0;
        std::size_t slot_index = 0;
        std::uint64_t next_number = 0;
        std::uint64_t missed_count = 0;
        // Set while no records were taken for a while on purpose, so that those it can't get any
        // more aren't counted as missed.
        bool has_records_to_skip = true;
        ArrivalRate arrival;
        std::unique_ptr<ShownSignal> signal;
        std::unique_ptr<ShownEvents> events;
        // The channels of its rows, from the top. Events that name no channel have one row.
        std::vector<int> row_channels;
    };

    // Rows of one connection, a row for each channel where it has channels.
    struct Rows {
        ImVec2 top_left;  // of the first row, right of the labels
        float height = 0.0f;
        float pitch = 0.0f;  // from one row's top to the next one's
        // The rows inside the window, which alone are drawn.
        int first_visible = 0;
        int end_visible = 0;
        std::span<const int> channels;  // of every row

        [[nodiscard]] float top_of(int row) const {
            return top_left.y + (static_cast<float>(row) * pitch);
        }
        [[nodiscard]] std::span<const int> visible_channels() const {
            return channels.subspan(static_cast<std::size_t>(first_visible),
                                    static_cast<std::size_t>(end_visible - first_visible));
        }
        [[nodiscard]] RowsOnScreen visible_rows() const {
            return {
                .origin = ImVec2(top_left.x, top_of(first_visible)),
                .row_height = height,
                .row_pitch = pitch,
            };
        }
    };

    // A place in the rows of a connection, for as long as the frame is drawn.
    struct MousePlace {
        const ShownConnection* connection = nullptr;
        const ShownConnection* time_axis = nullptr;
        int row = 0;
        int first_row_drawn = 0;
        int column = 0;
        int view_width = 1;
    };

    // A moment in a picture that stands still, and where across the view it lies.
    struct HeldMoment {
        double seconds_before_latest = 0.0;
        double share_of_view_after_it = 0.0;
    };

    enum class ZoomDirection : std::uint8_t { Undecided, Time, Scale };

    // A zoom by the mouse, from the press of its right button until the button is let go. The
    // length of time and the scale are those at the press.
    struct MouseZoom {
        ZoomDirection direction = ZoomDirection::Undecided;
        float view_seconds = 0.0f;
        // What was under the mouse when the picture stood still; none until it does.
        std::optional<HeldMoment> held_moment;
        // The full name of the signal under the mouse; empty over events, which have no scale.
        std::string signal_name;
        float microvolts_per_half_row = 0.0f;
    };

    // What lies under the mouse while the picture stands still.
    struct Reading {
        std::string connection_name;
        std::optional<int> channel;
        std::uint64_t sample = 0;
        double seconds_before_latest = 0.0;
        std::optional<TraceRenderer::ValueRange> microvolts;
        bool is_filtered = false;
    };

    // An event that the keys beside an event connection's heading moved the view to.
    struct MarkedEvent {
        const ShownConnection* time_axis = nullptr;
        std::uint64_t sample = 0;
    };
    enum class EventStep : std::uint8_t { Earlier, Later };
    // That one of the keys asked for, for as long as the frame is drawn.
    struct AskedStep {
        const ShownConnection* events = nullptr;
        const ShownConnection* time_axis = nullptr;
        EventStep step = EventStep::Earlier;
    };

    struct ChannelOfSignal {
        const ShownConnection* signal = nullptr;
        int channel = 0;
    };

    // The channel whose panel is open, so that it can be found again in the next run.
    struct PickedChannel {
        std::string signal_name;  // as name_in_settings() has it
        int channel = 0;
    };

    // What the user types into the list of a signal's channels, and what is wrong with it.
    struct ChannelsForm {
        std::string order_text;
        std::string order_problem;
        std::string hidden_text;
        std::string hidden_problem;
    };

    // What of the filter for a signal's picture is on.
    struct FilterSwitches {
        bool is_band_on = false;
        bool is_common_average_taken_off = false;
    };

    // What the user types into the filter of a signal, and what is wrong with it.
    struct FilterForm {
        PictureBandTexts band;
        std::string band_problem;
    };

    ViewerSettings settings_;
    RunInView run_;
    bool is_rendered_since_last_frame_ = false;
    bool is_frozen_ = false;
    // How far before the latest sample the view ends, while the picture stands still; none until
    // the user drags it, so that freezing it moves nothing.
    std::optional<double> seconds_back_;
    bool is_being_dragged_ = false;
    std::optional<MouseZoom> mouse_zoom_;
    std::optional<Reading> reading_;
    std::optional<MarkedEvent> marked_event_;
    std::optional<AskedStep> asked_step_;
    // The run's directory in shared memory, whose blocks are open; empty before one is found.
    std::filesystem::path run_directory_;
    std::vector<SharedCapture> captures_;
    std::vector<ShownConnection> connections_;
    std::vector<std::byte> new_records_;
    // Why nothing of the run shows yet, while nothing does.
    std::string note_;
    // Set once every block of the run's directory is read; until then it is searched again.
    bool is_every_block_open_ = false;
    double next_search_time_ = 0.0;
    float last_row_height_ = 0.0f;
    // By their full names, so that they stay folded in the next run.
    std::set<std::string, std::less<>> folded_connections_;
    // By their names in the settings, but not kept with them: a picture that was filtered in an
    // earlier session could be taken for what was recorded.
    std::map<std::string, FilterSwitches, std::less<>> filter_switches_;
    std::optional<PickedChannel> picked_channel_;
    // Asked for while its rows are drawn, so done once they are.
    std::optional<ChannelOfSignal> channel_to_hide_;
    std::unique_ptr<ChannelSpectrum> spectrum_;
    // The signal that the spectrum is made for.
    const ShownConnection* spectrum_signal_ = nullptr;
    ChannelsForm channels_form_;
    FilterForm filter_form_;

    void forget_run() {
        spectrum_.reset();
        spectrum_signal_ = nullptr;
        connections_.clear();
        captures_.clear();
        run_directory_.clear();
        note_.clear();
        is_every_block_open_ = false;
        is_frozen_ = false;
        seconds_back_.reset();
        marked_event_.reset();
        is_being_dragged_ = false;
        mouse_zoom_.reset();
        next_search_time_ = 0.0;
    }

    [[nodiscard]] bool is_run_over() const { return !connections_.empty() && !run_.is_on; }

    // Whether no samples are added to the picture any more, so that it can be dragged.
    [[nodiscard]] bool is_standing_still() const { return is_frozen_ || is_run_over(); }

    [[nodiscard]] std::string note_without_connections() const {
        if (!run_.is_on) {
            return "Run the pipeline to see its signals here.";
        }
        return note_.empty() ? "Waiting for the run to start." : note_;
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
            return;
        }
        if (newest_run->path() != run_directory_) {
            forget_run();
            run_directory_ = newest_run->path();
        }
        const std::size_t first_new_capture = captures_.size();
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
            } else {
                problems.push_back(std::format("{} {}", block_name, capture.error()));
            }
        }
        is_every_block_open_ = problems.empty() && !captures_.empty();
        add_connections_from(first_new_capture);
        if (!problems.empty()) {
            note_ = std::format("Waiting for Capture: {}.", problems.front());
        } else {
            note_ = "Connect outputs to a Capture to see them here.";
        }
    }

    // Adds the connections of every Capture from this one on.
    void add_connections_from(std::size_t first_capture) {
        const double history_seconds = affordable_history_seconds(first_capture);
        auto events_count = static_cast<std::size_t>(std::ranges::count_if(
            connections_,
            [](const ShownConnection& connection) { return connection.events != nullptr; }));
        for (std::size_t capture_index = first_capture; capture_index < captures_.size();
             ++capture_index) {
            const SharedCapture& capture = captures_[capture_index];
            for (std::size_t slot_index = 0; slot_index < capture.slots().size(); ++slot_index) {
                const SharedSlot& slot = capture.slots()[slot_index];
                ShownConnection connection;
                connection.capture_index = capture_index;
                connection.slot_index = slot_index;
                connection.arrival = {
                    .counted_from = capture.count(slot_index),
                    .counted_since = Clock::now(),
                    .hertz = std::nullopt,
                };
                if (slot.is_sample_stream) {
                    connection.signal = signal_of_slot(slot, history_seconds);
                } else {
                    connection.events = std::make_unique<ShownEvents>(slot);
                    connection.events->colour =
                        event_colours[events_count++ % event_colours.size()];
                }
                connections_.push_back(std::move(connection));
            }
        }
        // A pointer to a connection doesn't outlive a change of their list.
        spectrum_.reset();
        spectrum_signal_ = nullptr;
        marked_event_.reset();
        order_all_rows();
    }

    // How long a history the streams of every Capture from this one on can have, the same for all:
    // a quarter of the GPU's free memory, since the desktop and other programs draw with it too.
    [[nodiscard]] double affordable_history_seconds(std::size_t first_capture) const {
        constexpr double share_of_free_memory = 0.25;
        const auto largest_buffer_bytes = static_cast<double>(largest_shader_buffer_bytes());
        auto seconds = static_cast<double>(longest_view_seconds_wanted);
        double bytes_per_second = 0.0;
        for (const SharedCapture& capture : std::span(captures_).subspan(first_capture)) {
            for (const SharedSlot& slot : capture.slots()) {
                if (slot.is_sample_stream) {
                    const double stream_bytes_per_second =
                        static_cast<double>(slot.channels * sizeof(float)) * slot.rate;
                    seconds = std::min(seconds, largest_buffer_bytes / stream_bytes_per_second);
                    bytes_per_second += stream_bytes_per_second;
                }
            }
        }
        if (bytes_per_second > 0.0) {
            const double affordable_bytes =
                static_cast<double>(free_gpu_memory_bytes()) * share_of_free_memory;
            seconds = std::min(seconds, affordable_bytes / bytes_per_second);
        }
        return std::max(seconds, shortest_history_seconds);
    }

    // With a history of this length, or of the longest half of it, half of that and so on that the
    // GPU has the memory for.
    [[nodiscard]] static std::unique_ptr<ShownSignal> signal_of_slot(const SharedSlot& slot,
                                                                     double history_seconds) {
        const auto signal_with = [&slot](double seconds) {
            return std::make_unique<ShownSignal>(SignalHistory::Stream{
                .channels = slot.channels,
                .history_samples =
                    std::max(static_cast<std::size_t>(seconds * slot.rate), fewest_view_samples),
            });
        };
        double seconds = history_seconds;
        std::unique_ptr<ShownSignal> signal = signal_with(seconds);
        while (!signal->history.has_memory() && seconds > shortest_history_seconds) {
            seconds *= 0.5;
            signal.reset();
            signal = signal_with(seconds);
        }
        return signal;
    }

    // Puts the channels of every connection in the order that the settings say.
    void order_all_rows() {
        for (ShownConnection& connection : connections_) {
            if (connection.signal != nullptr) {
                const auto channel_count = static_cast<int>(slot_of(connection).channels);
                const std::vector<int> hidden =
                    channels_from(settings_.hidden_channels, connection);
                const std::vector<int> order = channels_from(settings_.channel_orders, connection);
                connection.row_channels =
                    channels_of_rows({.order = order, .hidden = hidden}, channel_count);
                connection.signal->hidden_count = hidden.size();
            }
        }
        // The rows of events follow those of their signal.
        for (ShownConnection& connection : connections_) {
            if (connection.events == nullptr) {
                continue;
            }
            const ShownConnection* const signal = picked_signal_of(connection);
            const std::size_t channel_count = slot_of(connection).channels;
            connection.row_channels =
                signal != nullptr && channel_count > 0
                    ? signal->row_channels
                    : channels_of_rows({},
                                       static_cast<int>(std::max<std::size_t>(channel_count, 1)));
        }
    }

    // The channels that a text of the settings lists for this signal. One that doesn't fit it, as
    // a stream that had more channels left it, lists none.
    [[nodiscard]] std::vector<int> channels_from(const ViewerSettings::Texts& texts,
                                                 const ShownConnection& signal) const {
        const auto found = texts.find(name_in_settings(signal));
        if (found == texts.end()) {
            return {};
        }
        return channels_in_text(found->second, static_cast<int>(slot_of(signal).channels))
            .value_or(std::vector<int>());
    }

    [[nodiscard]] const SharedSlot& slot_of(const ShownConnection& connection) const {
        return captures_[connection.capture_index].slots()[connection.slot_index];
    }

    // What every stream's history reaches.
    [[nodiscard]] float longest_view_seconds() const {
        float seconds = longest_view_seconds_wanted;
        for (const ShownConnection& connection : connections_) {
            if (connection.signal != nullptr) {
                seconds = std::min(
                    seconds, static_cast<float>(
                                 static_cast<double>(connection.signal->history.history_samples()) /
                                 slot_of(connection).rate));
            }
        }
        return std::max(seconds, shortest_view_seconds);
    }

    [[nodiscard]] float shown_view_seconds() const {
        return std::clamp(settings_.view_seconds, shortest_view_seconds, longest_view_seconds());
    }

    [[nodiscard]] std::size_t view_samples_of(const ShownConnection& stream) const {
        const double samples =
            std::round(static_cast<double>(shown_view_seconds()) * slot_of(stream).rate);
        return std::clamp(static_cast<std::size_t>(samples), fewest_view_samples,
                          stream.signal->history.history_samples());
    }

    [[nodiscard]] std::uint64_t samples_back_of(const ShownConnection& stream) const {
        const double samples = std::round(seconds_back_.value_or(0.0) * slot_of(stream).rate);
        return std::min(static_cast<std::uint64_t>(samples),
                        static_cast<std::uint64_t>(stream.signal->history.history_samples() -
                                                   view_samples_of(stream)));
    }

    // As wide as the renderer draws.
    [[nodiscard]] static int width_in_pixels(float view_width) {
        return std::clamp(static_cast<int>(view_width), 1, TraceRenderer::widest_view);
    }

    // None before the stream's first sample.
    [[nodiscard]] std::optional<SamplesInView> samples_in_view_of(const ShownConnection& stream,
                                                                  int width) const {
        const std::optional<std::uint64_t> latest = stream.signal->history.last_sample_number();
        if (!latest.has_value()) {
            return std::nullopt;
        }
        return SamplesInView{
            .width = width,
            .sample_count = view_samples_of(stream),
            .last_sample = *latest - samples_back_of(stream),
            .is_sweeping = !seconds_back_.has_value(),
        };
    }

    [[nodiscard]] std::optional<ViewColumns> columns_of(const ShownConnection& stream,
                                                        int width) const {
        return samples_in_view_of(stream, width).transform([](const SamplesInView& samples) {
            return ViewColumns(samples);
        });
    }

    // All are taken before any is drawn, since events are placed by a stream's latest sample.
    void take_all_new_records() {
        for (ShownConnection& connection : connections_) {
            take_new_records(connection);
        }
        for (ShownConnection& connection : connections_) {
            if (connection.events != nullptr) {
                drop_events_out_of_reach(connection);
            }
        }
    }

    void take_new_records(ShownConnection& connection) {
        const SharedCapture& capture = captures_[connection.capture_index];
        if (connection.events != nullptr) {
            const ShownConnection* const time_axis = time_axis_of(connection);
            if (time_axis != nullptr &&
                captures_[time_axis->capture_index].count(time_axis->slot_index) == 0) {
                // Nothing tells yet whether the events are of the signal's clock: they wait in
                // their ring.
                return;
            }
        }
        if (connection.has_records_to_skip) {
            // Capture writes on while these are read, over the oldest first.
            const std::uint64_t margin = slot_of(connection).ring_records / 16;
            const std::uint64_t oldest = capture.oldest_intact_number(connection.slot_index);
            if (oldest > connection.next_number) {
                connection.next_number = oldest + margin;
            }
            connection.has_records_to_skip = false;
        }
        const NewRecords taken =
            capture.take_new_records(connection.slot_index, connection.next_number, new_records_);
        connection.missed_count += taken.lost_count;
        if (connection.signal != nullptr) {
            connection.signal->history.add_records(new_records_, taken.record_count);
        } else {
            add_events(connection);
        }
        update_arrival_rate(connection, capture.count(connection.slot_index));
    }

    static void update_arrival_rate(ShownConnection& connection, std::uint64_t count) {
        constexpr double shortest_measurement_seconds = 1.0;
        ArrivalRate& arrival = connection.arrival;
        const Clock::time_point now = Clock::now();
        const double seconds = std::chrono::duration<double>(now - arrival.counted_since).count();
        if (seconds < shortest_measurement_seconds) {
            return;
        }
        arrival = {
            .counted_from = count,
            .counted_since = now,
            .hertz = static_cast<double>(count - arrival.counted_from) / seconds,
        };
    }

    // The signal that the user picked for an event connection; null where none is picked, or where
    // the run has no such signal.
    [[nodiscard]] const ShownConnection* picked_signal_of(const ShownConnection& events) const {
        const auto found = settings_.signals_of_events.find(name_in_settings(events));
        if (found == settings_.signals_of_events.end()) {
            return nullptr;
        }
        for (const ShownConnection& connection : connections_) {
            if (full_name_of(connection) == found->second && can_be_signal_of(connection, events)) {
                return &connection;
            }
        }
        return nullptr;
    }

    // Events name the channels of the stream they were detected on, so another one has to have as
    // many.
    [[nodiscard]] bool can_be_signal_of(const ShownConnection& signal,
                                        const ShownConnection& events) const {
        const std::size_t channels = slot_of(events).channels;
        return signal.signal != nullptr && (channels == 0 || channels == slot_of(signal).channels);
    }

    // The stream whose samples an event connection counts in, on whose time axis its events lie:
    // the one the user picked, or else the first of its Capture. Null where that has none.
    [[nodiscard]] const ShownConnection* time_axis_of(const ShownConnection& events) const {
        if (const ShownConnection* const picked = picked_signal_of(events)) {
            return picked;
        }
        for (const ShownConnection& connection : connections_) {
            if (connection.capture_index == events.capture_index && connection.signal != nullptr) {
                return &connection;
            }
        }
        return nullptr;
    }

    // Whether the two streams can't be told apart by their sample numbers.
    [[nodiscard]] bool are_of_one_clock(const ShownConnection& first,
                                        const ShownConnection& second) const {
        const std::optional<std::uint64_t> first_latest =
            captures_[first.capture_index].last_sample_number(first.slot_index);
        const std::optional<std::uint64_t> second_latest =
            captures_[second.capture_index].last_sample_number(second.slot_index);
        const double rate = slot_of(first).rate;
        return rate == slot_of(second).rate && first_latest.has_value() &&
               second_latest.has_value() &&
               std::max(*first_latest, *second_latest) - std::min(*first_latest, *second_latest) <=
                   static_cast<std::uint64_t>(rate);
    }

    // `signal` is null for none.
    void pick_signal_of(ShownConnection& events, const ShownConnection* signal) {
        const ShownConnection* const axis_before = time_axis_of(events);
        if (signal == nullptr) {
            settings_.signals_of_events.erase(name_in_settings(events));
        } else {
            settings_.signals_of_events.insert_or_assign(name_in_settings(events),
                                                         full_name_of(*signal));
        }
        order_all_rows();
        const ShownConnection* const axis = time_axis_of(events);
        if (axis == axis_before || axis == nullptr ||
            (axis_before != nullptr && are_of_one_clock(*axis_before, *axis))) {
            return;
        }
        // Which events are of the signal's clock is asked anew, of those that Capture still holds.
        events.events->history.clear();
        events.events->ahead_count = 0;
        events.next_number = 0;
        events.missed_count = 0;
        events.has_records_to_skip = true;
        marked_event_.reset();
        take_new_records(events);
    }

    // Adds the events just taken. One whose sample lies more than a second ahead of the latest of
    // the signal it is shown with can't be of that signal's clock: an event may arrive here before
    // its sample does, by no more than the time between two frames.
    void add_events(ShownConnection& connection) {
        const SharedSlot& slot = slot_of(connection);
        const ShownConnection* const time_axis = time_axis_of(connection);
        if (time_axis == nullptr) {
            return;  // nothing tells where they lie
        }
        // The signal may be taken after its events, so its latest sample is read from its ring.
        const std::optional<std::uint64_t> last_sample =
            captures_[time_axis->capture_index].last_sample_number(time_axis->slot_index);
        const auto furthest_ahead = static_cast<std::uint64_t>(slot_of(*time_axis).rate);
        for (std::size_t start = 0; start < new_records_.size(); start += slot.record_bytes) {
            const std::span<const std::byte> record =
                std::span<const std::byte>(new_records_).subspan(start, slot.record_bytes);
            const std::uint64_t sample = connection.events->history.sample_in(record);
            if (!last_sample.has_value() || sample > *last_sample + furthest_ahead) {
                ++connection.events->ahead_count;
                continue;
            }
            connection.events->history.add(record);
        }
    }

    void drop_events_out_of_reach(ShownConnection& connection) const {
        const ShownConnection* const time_axis = time_axis_of(connection);
        if (time_axis == nullptr) {
            return;
        }
        const SignalHistory& history = time_axis->signal->history;
        if (const std::optional<std::uint64_t> last_sample = history.last_sample_number()) {
            connection.events->history.drop_out_of(
                {.last_sample = *last_sample, .history_samples = history.history_samples()});
        }
    }

    // The band that the user wrote for this signal, whether it is on or not.
    [[nodiscard]] PictureBand written_band_of(const ShownConnection& signal) const {
        const auto found = settings_.picture_bands.find(name_in_settings(signal));
        return found == settings_.picture_bands.end()
                   ? PictureBand()
                   : band_in_kept_text(found->second, slot_of(signal).rate);
    }

    [[nodiscard]] FilterSwitches filter_switches_of(const ShownConnection& signal) const {
        const auto found = filter_switches_.find(name_in_settings(signal));
        return found == filter_switches_.end() ? FilterSwitches() : found->second;
    }

    [[nodiscard]] PictureFilterChoice filter_choice_of(const ShownConnection& signal) const {
        const FilterSwitches switches = filter_switches_of(signal);
        return {
            .band = switches.is_band_on ? written_band_of(signal) : PictureBand(),
            .is_common_average_taken_off = switches.is_common_average_taken_off,
        };
    }

    // Brings what the pictures of this signal show up to date.
    void prepare_signal(const ShownConnection& connection) const {
        ShownSignal& signal = *connection.signal;
        const PictureFilterChoice choice = filter_choice_of(connection);
        std::vector<int> averaged_channels;
        if (choice.is_common_average_taken_off) {
            averaged_channels = connection.row_channels;
            std::ranges::sort(averaged_channels);
        }
        if (!choice.is_any()) {
            signal.filter.reset();
        } else if (signal.filter == nullptr || signal.filter->choice() != choice ||
                   signal.filter->averaged_channels() != averaged_channels) {
            signal.filter.reset();
            signal.filter = std::make_unique<PictureFilter>(
                signal.history, PictureFilter::Settings{
                                    .choice = choice,
                                    .rate = slot_of(connection).rate,
                                    .averaged_channels = std::move(averaged_channels),
                                });
        }
        signal.shown = signal.history.to_read();
        if (signal.shown.has_value() && is_filtered(signal)) {
            signal.filter->catch_up_with(*signal.shown);
            signal.shown = signal.filter->to_read(*signal.shown);
        }
    }

    // False too where the GPU lacks the memory for the filtered copy.
    [[nodiscard]] static bool is_filtered(const ShownSignal& signal) {
        return signal.filter != nullptr && signal.filter->is_usable();
    }

    struct SliderRange {
        float lowest = 0.0f;
        float highest = 0.0f;
    };

    // `name` is the slider's for ImGui and, after "viewer/", for the driver of the UI.
    static bool setting_slider(std::string_view name, float& value, SliderRange range,
                               const std::string& shown_text) {
        ImGui::SetNextItemWidth(scale_slider_width);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, INPUT_COLOUR);
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, HOVERED_INPUT_COLOUR);
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ACTIVE_INPUT_COLOUR);
        // The text lies over the grab, so it must stay readable on it.
        constexpr float grab_share = 0.20f;
        const ImVec4 grab_colour = mixed_colour(INPUT_COLOUR, BLACK, grab_share);
        ImGui::PushStyleColor(ImGuiCol_SliderGrab, grab_colour);
        ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, grab_colour);
        const bool is_changed =
            ImGui::SliderFloat(std::format("##{}", name).c_str(), &value, range.lowest,
                               range.highest, shown_text.c_str(),
                               // ImGui's flags are signed ints by its API
                               // NOLINTNEXTLINE(bugprone-signed-bitwise)
                               ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_NoRoundToFormat |
                                   ImGuiSliderFlags_AlwaysClamp);
        draw_last_item_as_sunken();
        ImGui::PopStyleColor(5);
        name_last_item_for_ui_driver({"viewer", name}, shown_text);
        return is_changed;
    }

    void render_settings() {
        const float longest_seconds = longest_view_seconds();
        // In milliseconds, since a logarithmic slider of ImGui's tells no values under 0.001 apart.
        float view_milliseconds = shown_view_seconds() * milliseconds_per_second;
        if (setting_slider("view_seconds", view_milliseconds,
                           {
                               .lowest = shortest_view_seconds * milliseconds_per_second,
                               .highest = longest_seconds * milliseconds_per_second,
                           },
                           seconds_text(shown_view_seconds()) + " shown")) {
            const float seconds_before = shown_view_seconds();
            settings_.view_seconds = view_milliseconds / milliseconds_per_second;
            if (is_standing_still()) {
                // What is in the middle stays there.
                look_back(0.5 * static_cast<double>(seconds_before - shown_view_seconds()));
            }
        }
        std::string explanation =
            "The length of time shown. Over the signals, Ctrl and the mouse wheel change it too, "
            "or "
            "the right button dragged sideways.";
        if (longest_seconds < longest_view_seconds_wanted) {
            explanation += std::format(" The GPU has the memory for {} of this run.",
                                       seconds_text(longest_seconds));
        }
        render_item_tooltip(explanation.c_str());
        ImGui::SameLine();
        float row_height = last_row_height_;
        if (setting_slider("row_height", row_height, {.lowest = lowest_row, .highest = highest_row},
                           std::format("{:.0f} pixels per row", row_height))) {
            settings_.row_height = row_height;
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(settings_.row_height == ViewerSettings::fitting_row_height);
        if (instrument_key("Fit rows")) {
            settings_.row_height = ViewerSettings::fitting_row_height;
        }
        ImGui::EndDisabled();
        name_last_item_for_ui_driver({"viewer", "fit_rows"});
        render_item_tooltip("Show as many channels as fit.");
        ImGui::SameLine();
        render_events_on_traces_key();
        ImGui::SameLine();
        render_freeze_key();
        render_numbers();
    }

    // Moves the view further back by this many seconds, or less far where negative, within what the
    // histories hold.
    void look_back(double further_seconds) {
        double held_seconds = 0.0;
        for (const ShownConnection& connection : connections_) {
            if (connection.signal != nullptr) {
                held_seconds = std::max(
                    held_seconds, static_cast<double>(connection.signal->history.held_samples()) /
                                      slot_of(connection).rate);
            }
        }
        const double furthest = held_seconds - static_cast<double>(shown_view_seconds());
        seconds_back_ =
            std::clamp(seconds_back_.value_or(0.0) + further_seconds, 0.0, std::max(furthest, 0.0));
    }

    // The sample in the middle of the column of pixels; none where the history holds none.
    [[nodiscard]] std::optional<std::uint64_t> sample_at(const MousePlace& place) const {
        const ShownConnection& stream = *place.time_axis;
        const std::optional<ViewColumns> columns = columns_of(stream, place.view_width);
        if (!columns.has_value()) {
            return std::nullopt;
        }
        const std::uint64_t age = columns->age_at(place.column) + samples_back_of(stream);
        const SignalHistory& history = stream.signal->history;
        if (age >= history.held_samples()) {
            return std::nullopt;
        }
        return history.last_sample_number().value_or(0) - age;
    }

    // The place under the mouse if it is over the rows drawn last. `time_axis` is the stream that
    // tells where samples lie: the rows' own, or of events the one they are shown with.
    [[nodiscard]] static std::optional<MousePlace> mouse_place_in(const ShownConnection& connection,
                                                                  const ShownConnection& time_axis,
                                                                  const Rows& rows,
                                                                  float view_width) {
        if (!ImGui::IsItemHovered()) {
            return std::nullopt;
        }
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const int width = width_in_pixels(view_width);
        const int column = static_cast<int>(std::floor(mouse.x - rows.top_left.x));
        const int row = static_cast<int>(std::floor((mouse.y - rows.top_left.y) / rows.pitch));
        if (column < 0 || column >= width || row < rows.first_visible || row >= rows.end_visible) {
            return std::nullopt;
        }
        return MousePlace{
            .connection = &connection,
            .time_axis = &time_axis,
            .row = row,
            .first_row_drawn = rows.first_visible,
            .column = column,
            .view_width = width,
        };
    }

    void read_under_mouse(const MousePlace& place) {
        const std::optional<std::uint64_t> sample = sample_at(place);
        if (!is_standing_still() || !sample.has_value()) {
            return;
        }
        const ShownConnection& connection = *place.connection;
        const SharedSlot& slot = slot_of(connection);
        reading_ = Reading{
            .connection_name = slot.name,
            .channel =
                slot.channels > 0
                    ? std::optional(connection.row_channels[static_cast<std::size_t>(place.row)])
                    : std::nullopt,
            .sample = *sample,
            .seconds_before_latest = seconds_before_latest(*place.time_axis, *sample),
            .microvolts = microvolts_at(place, *sample),
            .is_filtered = connection.signal != nullptr && is_filtered(*connection.signal),
        };
    }

    // Of the trace in the column of pixels. On the line that leads to the view's oldest sample from
    // the one before it, which no column holds, those of the sample that is read there.
    [[nodiscard]] std::optional<TraceRenderer::ValueRange> microvolts_at(
        const MousePlace& place, std::uint64_t sample) const {
        if (place.connection->signal == nullptr) {
            return std::nullopt;
        }
        const TraceRenderer& traces = place.connection->signal->traces;
        const int row = place.row - place.first_row_drawn;
        const std::optional<TraceRenderer::ValueRange> in_column =
            traces.values_in({.row = row, .column = place.column});
        const std::optional<ViewColumns> columns = columns_of(*place.time_axis, place.view_width);
        if (in_column.has_value() || !columns.has_value()) {
            return in_column;
        }
        const std::optional<int> column_of_sample = columns->screen_column_of(sample);
        return column_of_sample.has_value()
                   ? traces.values_in({.row = row, .column = *column_of_sample})
                   : std::nullopt;
    }

    [[nodiscard]] double seconds_before_latest(const ShownConnection& stream,
                                               std::uint64_t sample) const {
        const std::uint64_t latest = stream.signal->history.last_sample_number().value_or(sample);
        return static_cast<double>(latest - sample) / slot_of(stream).rate;
    }

    void freeze() { is_frozen_ = is_frozen_ || !is_run_over(); }

    // The picture follows the mouse sideways while it holds the rows, and the wheel turned sideways
    // or with Shift held. With Ctrl held, the wheel changes the length of time shown, and so does
    // the right button, which changes a signal's scale too. Whatever moves the picture or the time
    // freezes it first.
    void move_by_mouse(const std::optional<MousePlace>& place, float view_width) {
        constexpr float share_of_view_per_notch = 0.1f;
        const ImGuiIO& imgui_io = ImGui::GetIO();
        if (place.has_value() && imgui_io.KeyCtrl && imgui_io.MouseWheel != 0.0f) {
            constexpr float longer_per_notch = 1.25f;
            freeze();
            show_seconds(shown_view_seconds() * std::pow(longer_per_notch, -imgui_io.MouseWheel),
                         moment_at(*place));
        }
        zoom_by_right_button(place);
        if (place.has_value()) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            const float notches = imgui_io.KeyShift ? imgui_io.MouseWheel : imgui_io.MouseWheelH;
            // A touchpad turns the wheel a little sideways as it scrolls the rows, which must not
            // freeze the picture.
            const bool is_meant = imgui_io.KeyShift || is_standing_still();
            if (!imgui_io.KeyCtrl && notches != 0.0f && is_meant) {
                freeze();
                look_back(
                    static_cast<double>(notches * share_of_view_per_notch * shown_view_seconds()));
            }
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                is_being_dragged_ = true;
            }
        }
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            is_being_dragged_ = false;
        }
        if (!is_being_dragged_) {
            return;
        }
        float dragged = imgui_io.MouseDelta.x;
        if (!is_standing_still()) {
            // All of it since the press, since a click alone must not freeze the picture.
            dragged = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.0f).x;
            if (std::abs(dragged) < imgui_io.MouseDragThreshold) {
                return;
            }
            freeze();
        }
        if (dragged != 0.0f) {
            look_back(static_cast<double>(dragged / view_width * shown_view_seconds()));
        }
    }

    // None while the picture moves, or where it holds no sample.
    [[nodiscard]] std::optional<HeldMoment> moment_at(const MousePlace& place) const {
        const std::optional<std::uint64_t> sample =
            is_standing_still() ? sample_at(place) : std::nullopt;
        if (!sample.has_value()) {
            return std::nullopt;
        }
        return HeldMoment{
            .seconds_before_latest = seconds_before_latest(*place.time_axis, *sample),
            .share_of_view_after_it =
                1.0 - ((static_cast<double>(place.column) + 0.5) / place.view_width),
        };
    }

    // The held moment stays where it lies across the view, as far as the history reaches.
    void show_seconds(float seconds, const std::optional<HeldMoment>& held_moment) {
        settings_.view_seconds = std::clamp(seconds, shortest_view_seconds, longest_view_seconds());
        if (held_moment.has_value()) {
            const double wanted_back =
                held_moment->seconds_before_latest -
                (static_cast<double>(shown_view_seconds()) * held_moment->share_of_view_after_it);
            look_back(wanted_back - seconds_back_.value_or(0.0));
        }
    }

    // The right button held over the rows and dragged: sideways it zooms into the time, up and down
    // into the scale of the signal under the mouse, in whichever direction the drag began.
    void zoom_by_right_button(const std::optional<MousePlace>& place) {
        constexpr float pixels_per_doubling = 100.0f;
        if (place.has_value() && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
            const ShownConnection& connection = *place->connection;
            const bool is_signal = connection.signal != nullptr;
            mouse_zoom_ = MouseZoom{
                .view_seconds = shown_view_seconds(),
                .held_moment = moment_at(*place),
                .signal_name = is_signal ? full_name_of(connection) : std::string(),
                .microvolts_per_half_row =
                    is_signal ? microvolts_per_half_row_of(connection) : usual_microvolts,
            };
        }
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
            mouse_zoom_.reset();
        }
        if (!mouse_zoom_.has_value()) {
            return;
        }
        MouseZoom& zoom = *mouse_zoom_;
        const ImVec2 dragged = ImGui::GetMouseDragDelta(ImGuiMouseButton_Right);
        if (zoom.direction == ZoomDirection::Undecided &&
            (dragged.x != 0.0f || dragged.y != 0.0f)) {
            zoom.direction = std::abs(dragged.x) >= std::abs(dragged.y) ? ZoomDirection::Time
                                                                        : ZoomDirection::Scale;
            if (zoom.direction == ZoomDirection::Time && !is_standing_still()) {
                freeze();
                if (place.has_value()) {
                    MousePlace pressed = *place;
                    pressed.column =
                        std::clamp(place->column - static_cast<int>(std::lround(dragged.x)), 0,
                                   place->view_width - 1);
                    zoom.held_moment = moment_at(pressed);
                }
            }
        }
        switch (zoom.direction) {
            case ZoomDirection::Undecided:
                break;
            case ZoomDirection::Time:
                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                show_seconds(zoom.view_seconds * std::exp2(-dragged.x / pixels_per_doubling),
                             zoom.held_moment);
                break;
            case ZoomDirection::Scale:
                if (!zoom.signal_name.empty()) {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
                    settings_.microvolts_per_half_row.insert_or_assign(
                        zoom.signal_name, std::clamp(zoom.microvolts_per_half_row *
                                                         std::exp2(dragged.y / pixels_per_doubling),
                                                     lowest_microvolts, highest_microvolts));
                }
                break;
        }
    }

    // Through all rows, once they are drawn.
    static void draw_line_through_rows(float left, const ImVec4& colour) {
        ImDrawList* const draw_list = ImGui::GetWindowDrawList();
        const float bottom_of_rows =
            ImGui::GetCursorScreenPos().y - ImGui::GetStyle().ItemSpacing.y;
        draw_list->AddRectFilled(
            ImVec2(left, draw_list->GetClipRectMin().y),
            ImVec2(left + 1.0f, std::min(draw_list->GetClipRectMax().y, bottom_of_rows)),
            ImGui::GetColorU32(colour));
    }

    void render_marked_event(float view_width) const {
        if (!marked_event_.has_value()) {
            return;
        }
        const std::optional<ViewColumns> columns =
            columns_of(*marked_event_->time_axis, width_in_pixels(view_width));
        if (!columns.has_value()) {
            return;
        }
        constexpr ImVec4 marked_event_colour{0.788f, 0.451f, 0.043f, 1.0f};
        const std::optional<int> column = columns->screen_column_of(marked_event_->sample);
        if (column.has_value()) {
            draw_line_through_rows(
                ImGui::GetCursorScreenPos().x + label_width + static_cast<float>(*column),
                marked_event_colour);
        }
    }

    // A line at the mouse, and beside it what lies there.
    static void render_reading(const Reading& reading) {
        draw_line_through_rows(std::floor(ImGui::GetIO().MousePos.x), FAINT_TEXT_COLOUR);
        std::string text;
        if (reading.channel.has_value()) {
            text += std::format("Channel {}\n", *reading.channel);
        }
        if (reading.microvolts.has_value()) {
            text += microvolts_text(*reading.microvolts) +
                    (reading.is_filtered ? ", filtered for the picture\n" : "\n");
        }
        text += std::format("Sample {}\n{} before the latest", reading.sample,
                            seconds_text(static_cast<float>(reading.seconds_before_latest)));
        render_mouse_tooltip(text.c_str());
    }

    [[nodiscard]] static std::string microvolts_text(const TraceRenderer::ValueRange& values) {
        const std::string lowest = number_text(values.lowest);
        const std::string highest = number_text(values.highest);
        return lowest == highest ? std::format("{} µV", lowest)
                                 : std::format("{} to {} µV", lowest, highest);
    }

    void render_freeze_key() {
        const std::string freeze_label = std::format("{} Freeze", icon("pause-fill"));
        const std::string go_on_label = std::format("{} Go on", icon("play-fill"));
        // Keeps the width of its longer word, so that it never changes under the mouse.
        const float width = std::max(ImGui::CalcTextSize(freeze_label.c_str()).x,
                                     ImGui::CalcTextSize(go_on_label.c_str()).x) +
                            (2.0f * ImGui::GetStyle().FramePadding.x);
        ImGui::BeginDisabled(is_run_over() && !is_frozen_);
        if (instrument_key(is_frozen_ ? go_on_label.c_str() : freeze_label.c_str(),
                           ImVec2(width, 0.0f))) {
            is_frozen_ = !is_frozen_;
            for (ShownConnection& connection : connections_) {
                connection.has_records_to_skip = true;
            }
            seconds_back_.reset();
            marked_event_.reset();
        }
        ImGui::EndDisabled();
        name_last_item_for_ui_driver({"viewer", "freeze"});
        render_item_tooltip(is_frozen_
                                ? "Show the signals as they come again."
                                : "Hold the picture still, to drag it and look back. The run and "
                                  "its recording go on.");
    }

    void render_events_on_traces_key() {
        const std::string shown_label = std::format("{} Events on traces", icon("eye-line"));
        const std::string hidden_label = std::format("{} Events on traces", icon("eye-off-line"));
        const bool is_any_picked =
            std::ranges::any_of(connections_, [this](const ShownConnection& connection) {
                return connection.events != nullptr && picked_signal_of(connection) != nullptr;
            });
        ImGui::BeginDisabled(!is_any_picked);
        if (instrument_key(settings_.is_showing_events_on_traces ? shown_label.c_str()
                                                                 : hidden_label.c_str())) {
            settings_.is_showing_events_on_traces = !settings_.is_showing_events_on_traces;
        }
        ImGui::EndDisabled();
        name_last_item_for_ui_driver({"viewer", "events_on_traces"},
                                     is_any_picked ? "enabled" : "disabled");
        render_item_tooltip(is_any_picked
                                ? "Show events on the signals that you picked for them, or hide "
                                  "them there."
                                : "First pick a signal in an event connection's \"Show on\".");
    }

    // At the right end of the settings' row, where there is room.
    void render_numbers() const {
        std::size_t history_bytes = 0;
        for (const ShownConnection& connection : connections_) {
            if (connection.signal != nullptr) {
                history_bytes += connection.signal->history.byte_count();
                if (connection.signal->filter != nullptr) {
                    history_bytes += connection.signal->filter->byte_count();
                }
            }
        }
        const auto seconds_back = static_cast<float>(seconds_back_.value_or(0.0));
        const std::string how_far_back = seconds_back > 0.0f
                                             ? std::format("{} back · ", seconds_text(seconds_back))
                                             : std::string();
        const std::string text = std::format(
            "{}{}{:.0f} frames per second · {} MB on the GPU",
            is_run_over() ? "The run has ended · " : "", how_far_back, ImGui::GetIO().Framerate,
            (history_bytes + bytes_per_megabyte - 1) / bytes_per_megabyte);
        ImGui::SameLine();
        const float room = ImGui::GetContentRegionAvail().x;
        const float text_width = ImGui::CalcTextSize(text.c_str()).x;
        if (text_width > room) {
            ImGui::NewLine();
            return;
        }
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + room - text_width);
        ImGui::AlignTextToFramePadding();
        render_faint_text(text);
    }

    static void render_faint_text(const std::string& text) {
        ImGui::PushStyleColor(ImGuiCol_Text, FAINT_TEXT_COLOUR);
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopStyleColor();
    }

    // The connection's name after its Capture's.
    [[nodiscard]] std::string full_name_of(const ShownConnection& connection) const {
        return std::format("{}.{}", captures_[connection.capture_index].name(),
                           slot_of(connection).name);
    }

    // Its name among the settings that hold for one pipeline alone: a run's directory lies in one
    // of the pipeline folder's name.
    [[nodiscard]] std::string name_in_settings(const ShownConnection& connection) const {
        return std::format("{}/{}", run_directory_.parent_path().filename().string(),
                           full_name_of(connection));
    }

    [[nodiscard]] float microvolts_per_half_row_of(const ShownConnection& stream) const {
        const auto found = settings_.microvolts_per_half_row.find(full_name_of(stream));
        return found != settings_.microvolts_per_half_row.end() ? found->second : usual_microvolts;
    }

    // Has the next things, of this width together, end the line that the thing drawn last is on.
    static void go_to_right_end_for(float width) {
        ImGui::SameLine();
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                             std::max(ImGui::GetContentRegionAvail().x - width, 0.0f));
    }

    [[nodiscard]] static float small_key_width(const char* label) {
        return ImGui::CalcTextSize(label).x + (2.0f * ImGui::GetStyle().FramePadding.x);
    }

    // A list to choose from, as low as a heading's text.
    template <std::invocable RenderChoices>
    static void render_small_choice_box(const char* label, const std::string& shown_choice,
                                        RenderChoices&& render_choices) {
        const ImVec2 usual_padding = ImGui::GetStyle().FramePadding;
        ImGui::SetNextItemWidth(choice_box_width);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(usual_padding.x, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, INPUT_COLOUR);
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, HOVERED_INPUT_COLOUR);
        render_choice_box({.label = label, .shown_choice = shown_choice.c_str()},
                          std::forward<RenderChoices>(render_choices));
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar();
    }

    [[nodiscard]] static float event_controls_width() {
        return choice_box_width + small_key_width(earlier_label) + small_key_width(later_label) +
               (2.0f * ImGui::GetStyle().ItemSpacing.x);
    }

    // At the right end of an event connection's heading: which signal its events are shown on, and
    // keys that go from event to event.
    void render_event_controls(ShownConnection& events, const ShownConnection* time_axis) {
        go_to_right_end_for(event_controls_width());
        ImGui::PushID(full_name_of(events).c_str());
        render_signal_choice(events);
        ImGui::SameLine();
        ImGui::BeginDisabled(time_axis == nullptr);
        if (instrument_small_key(earlier_label)) {
            asked_step_ = {
                .events = &events,
                .time_axis = time_axis,
                .step = EventStep::Earlier,
            };
        }
        name_last_item_for_ui_driver({"viewer", "earlier_event", slot_of(events).name});
        render_item_tooltip("Hold the picture still and go to the event before.");
        ImGui::SameLine();
        if (instrument_small_key(later_label)) {
            asked_step_ = {
                .events = &events,
                .time_axis = time_axis,
                .step = EventStep::Later,
            };
        }
        name_last_item_for_ui_driver({"viewer", "later_event", slot_of(events).name});
        render_item_tooltip("Hold the picture still and go to the event after.");
        ImGui::EndDisabled();
        ImGui::PopID();
    }

    // What the user takes a signal for: with its Capture's name only where there are several.
    [[nodiscard]] std::string shown_name_of(const ShownConnection& signal) const {
        return captures_.size() > 1 ? full_name_of(signal) : slot_of(signal).name;
    }

    // Falcon doesn't know which signal a detector read: the user does, and picks it here.
    void render_signal_choice(ShownConnection& events) {
        const ShownConnection* const picked = picked_signal_of(events);
        // A pick changes what the rows of this frame show, so it waits until the list is drawn.
        std::optional<const ShownConnection*> new_pick;
        const std::string& events_name = slot_of(events).name;
        render_small_choice_box(
            "##signal_of_events",
            picked == nullptr ? std::string("Show on ...")
                              : std::format("Shown on {}", shown_name_of(*picked)),
            [&] {
                if (ImGui::Selectable("No signal", picked == nullptr)) {
                    new_pick = nullptr;
                }
                name_last_item_for_ui_driver({"viewer", "signal_of_events", events_name, "none"});
                for (const ShownConnection& signal : connections_) {
                    if (signal.signal == nullptr) {
                        continue;
                    }
                    const bool can_be_picked = can_be_signal_of(signal, events);
                    const std::string name = shown_name_of(signal);
                    const std::string label =
                        can_be_picked
                            ? name
                            : std::format("{}, {} but the events' have {}", name,
                                          counted(slot_of(signal).channels, "channel", "channels"),
                                          slot_of(events).channels);
                    if (ImGui::Selectable(label.c_str(), &signal == picked,
                                          can_be_picked ? ImGuiSelectableFlags_None
                                                        : ImGuiSelectableFlags_Disabled)) {
                        new_pick = &signal;
                    }
                    name_last_item_for_ui_driver({"viewer", "signal_of_events", events_name, name},
                                                 can_be_picked ? "enabled" : "disabled");
                }
            });
        name_last_item_for_ui_driver({"viewer", "signal_of_events", events_name});
        render_item_tooltip(
            "The signal that these events were detected on, to mark them on it too.");
        if (new_pick.has_value()) {
            pick_signal_of(events, *new_pick);
        }
    }

    // Marks the next event in this direction and brings it to the middle of the view, or as near
    // to it as the history lets.
    void go_to_event(const AskedStep& asked) {
        const std::optional<std::uint64_t> sample = next_event(asked);
        if (!sample.has_value()) {
            return;
        }
        freeze();
        marked_event_ = {.time_axis = asked.time_axis, .sample = *sample};
        const double wanted_back = seconds_before_latest(*asked.time_axis, *sample) -
                                   (0.5 * static_cast<double>(shown_view_seconds()));
        look_back(wanted_back - seconds_back_.value_or(0.0));
    }

    // The event next to the marked one in the direction asked for. While none is marked, the latest
    // in view or the earliest in view, whichever the direction comes to first.
    [[nodiscard]] std::optional<std::uint64_t> next_event(const AskedStep& asked) const {
        const ShownConnection& time_axis = *asked.time_axis;
        const SignalHistory& history = time_axis.signal->history;
        const std::uint64_t held_samples = history.held_samples();
        if (held_samples == 0) {
            return std::nullopt;
        }
        const bool is_earlier_asked = asked.step == EventStep::Earlier;
        const std::uint64_t latest = history.last_sample_number().value_or(0);
        const std::uint64_t oldest = latest - (held_samples - 1);
        const std::uint64_t view_end = latest - samples_back_of(time_axis);
        const std::uint64_t view_start =
            view_end - std::min<std::uint64_t>(view_end, view_samples_of(time_axis) - 1);
        // The event that is looked for has one of these samples.
        std::uint64_t first_sample = is_earlier_asked ? oldest : std::max(oldest, view_start);
        std::uint64_t end_sample = is_earlier_asked ? view_end + 1 : latest + 1;
        if (marked_event_.has_value() && marked_event_->time_axis == asked.time_axis) {
            if (is_earlier_asked) {
                end_sample = marked_event_->sample;
            } else {
                first_sample = marked_event_->sample + 1;
            }
        }
        const EventHistory& events = asked.events->events->history;
        std::optional<std::uint64_t> found;
        for (std::uint64_t number = events.first_number(); number < events.end_number(); ++number) {
            const std::uint64_t sample = events.sample_of(number);
            if (sample < first_sample || sample >= end_sample) {
                continue;
            }
            const std::uint64_t found_before = found.value_or(sample);
            found =
                is_earlier_asked ? std::max(found_before, sample) : std::min(found_before, sample);
        }
        return found;
    }

    [[nodiscard]] static float signal_controls_width() {
        return choice_box_width + small_key_width(channels_label) + scale_slider_width +
               small_key_width(fit_label) + (3.0f * ImGui::GetStyle().ItemSpacing.x);
    }

    // At the right end of a signal's heading: what its picture shows, and the scale of its rows.
    void render_signal_controls(const ShownConnection& signal) {
        go_to_right_end_for(signal_controls_width());
        ImGui::PushID(full_name_of(signal).c_str());
        render_filter_choice(signal);
        ImGui::SameLine();
        render_channels_key(signal);
        ImGui::SameLine();
        render_scale(signal);
        ImGui::PopID();
    }

    void render_scale(const ShownConnection& stream) {
        const std::string& slot_name = slot_of(stream).name;
        float microvolts = microvolts_per_half_row_of(stream);
        // As low as the heading's text.
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                            ImVec2(ImGui::GetStyle().FramePadding.x, 0.0f));
        bool is_changed =
            setting_slider(std::format("microvolts/{}", slot_name), microvolts,
                           {.lowest = lowest_microvolts, .highest = highest_microvolts},
                           std::format("±{} µV per row", number_text(microvolts)));
        ImGui::PopStyleVar();
        render_item_tooltip(
            "The scale of this signal. Over its rows, the right button dragged up or down changes "
            "it too.");
        ImGui::SameLine();
        if (instrument_small_key(fit_label)) {
            const float furthest = stream.signal->traces.furthest_from_zero();
            if (furthest > 0.0f) {
                microvolts =
                    std::clamp(round_number_from(furthest), lowest_microvolts, highest_microvolts);
                is_changed = true;
            }
        }
        name_last_item_for_ui_driver({"viewer", "fit_microvolts", slot_name});
        render_item_tooltip("Set the scale so that what is in view fits its rows.");
        if (is_changed) {
            settings_.microvolts_per_half_row.insert_or_assign(full_name_of(stream), microvolts);
        }
    }

    [[nodiscard]] static std::string short_text_of(const PictureFilterChoice& choice) {
        if (!choice.is_any()) {
            return "Not filtered";
        }
        if (!choice.band.has_edge()) {
            return "Average taken off";
        }
        return text_of_band(choice.band) +
               (choice.is_common_average_taken_off ? ", average off" : "");
    }

    void render_filter_choice(const ShownConnection& signal) {
        const PictureFilterChoice choice = filter_choice_of(signal);
        if (choice.is_any()) {
            ImGui::PushStyleColor(ImGuiCol_Text, filtered_colour);
        }
        render_small_choice_box("##filter", short_text_of(choice), [&] {
            constexpr ImVec2 form_padding{8.0f, 3.0f};
            ImGui::PushStyleColor(ImGuiCol_Text, TEXT_COLOUR);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, form_padding);
            render_filter_form(signal);
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
        });
        if (choice.is_any()) {
            ImGui::PopStyleColor();
        }
        name_last_item_for_ui_driver({"viewer", "filter", slot_of(signal).name});
        render_item_tooltip(
            "Filter this signal for the picture alone. What is detected and "
            "recorded stays as it is.");
    }

    void render_filter_form(const ShownConnection& signal) {
        const std::string& slot_name = slot_of(signal).name;
        const PictureBand written_band = written_band_of(signal);
        if (ImGui::IsWindowAppearing()) {
            filter_form_ = {.band = texts_of_band(written_band), .band_problem = {}};
        }
        FilterSwitches switches = filter_switches_of(signal);
        ImGui::BeginDisabled(!written_band.has_edge());
        render_switch("Only these frequencies", switches.is_band_on);
        ImGui::EndDisabled();
        name_last_item_for_ui_driver({"viewer", "filter", slot_name, "band"});
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("From");
        bool is_changed = render_band_field("##lowest", filter_form_.band.lowest);
        name_last_item_for_ui_driver({"viewer", "filter", slot_name, "lowest"},
                                     filter_form_.band_problem);
        ImGui::SameLine();
        ImGui::TextUnformatted("to");
        is_changed = render_band_field("##highest", filter_form_.band.highest) || is_changed;
        name_last_item_for_ui_driver({"viewer", "filter", slot_name, "highest"},
                                     filter_form_.band_problem);
        ImGui::SameLine();
        ImGui::TextUnformatted("Hz");
        render_info_icon(
            "Leave the first empty for all that is lower, the second for all that is "
            "higher.");
        if (is_changed) {
            const std::expected<PictureBand, std::string> band =
                band_in_texts(filter_form_.band, slot_of(signal).rate);
            filter_form_.band_problem = band.has_value() ? std::string() : band.error();
            if (band.has_value()) {
                keep_band(signal, *band);
                switches.is_band_on = band->has_edge();
            }
        }
        render_problem(filter_form_.band_problem);
        ImGui::Separator();
        render_switch("Common average taken off", switches.is_common_average_taken_off);
        name_last_item_for_ui_driver({"viewer", "filter", slot_name, "average"});
        filter_switches_.insert_or_assign(name_in_settings(signal), switches);
    }

    // A line with a tick box, which leaves the list that it is in open.
    static void render_switch(const char* label, bool& is_on) {
        const std::string line = std::format(
            "{} {}", is_on ? icon("checkbox-line") : icon("checkbox-blank-line"), label);
        if (ImGui::Selectable(line.c_str(), false, ImGuiSelectableFlags_NoAutoClosePopups)) {
            is_on = !is_on;
        }
    }

    // Returns whether its text was changed.
    static bool render_band_field(const char* label, std::string& edge_text) {
        constexpr float field_width = 70.0f;
        ImGui::SameLine();
        ImGui::SetNextItemWidth(field_width);
        return render_text_field(label, edge_text);
    }

    void keep_band(const ShownConnection& signal, const PictureBand& band) {
        if (band.has_edge()) {
            settings_.picture_bands.insert_or_assign(name_in_settings(signal),
                                                     kept_text_of_band(band));
        } else {
            settings_.picture_bands.erase(name_in_settings(signal));
        }
    }

    void render_channels_key(const ShownConnection& signal) {
        constexpr const char* popup_name = "##channels";
        const std::string& slot_name = slot_of(signal).name;
        if (instrument_small_key(channels_label)) {
            fill_channels_form(signal);
            ImGui::OpenPopup(popup_name);
        }
        name_last_item_for_ui_driver({"viewer", "channels", slot_name});
        render_item_tooltip("The order of this signal's rows, and which channels are hidden.");
        ImGui::PushStyleColor(ImGuiCol_PopupBg, TOOLTIP_BACKGROUND);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, INPUT_COLOUR);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, TOOLTIP_PADDING);
        if (ImGui::BeginPopup(popup_name)) {
            render_channels_form(signal);
            ImGui::EndPopup();
        }
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(2);
    }

    // Every channel as the rows would have it if none were hidden.
    [[nodiscard]] std::vector<int> full_order_of(const ShownConnection& signal) const {
        const std::vector<int> order = channels_from(settings_.channel_orders, signal);
        return channels_of_rows({.order = order, .hidden = {}},
                                static_cast<int>(slot_of(signal).channels));
    }

    void fill_channels_form(const ShownConnection& signal) {
        channels_form_ = {
            .order_text = text_of_channels(full_order_of(signal)),
            .order_problem = {},
            .hidden_text = text_of_channels(channels_from(settings_.hidden_channels, signal)),
            .hidden_problem = {},
        };
    }

    void render_channels_form(const ShownConnection& signal) {
        const std::string& slot_name = slot_of(signal).name;
        ImGui::TextUnformatted("Order, from the top row down");
        render_info_icon(
            "The rows follow this list, e.g. 383-0 for a probe whose channel 0 is at its tip, or "
            "0-31, 40, 33. Channels that it leaves out come after it.");
        if (render_channels_field("##order", channels_form_.order_text)) {
            channels_form_.order_problem = set_order(signal, channels_form_.order_text);
        }
        name_last_item_for_ui_driver({"viewer", "channel_order", slot_name},
                                     channels_form_.order_problem);
        render_problem(channels_form_.order_problem);
        if (instrument_key("Turn upside down")) {
            std::vector<int> order = full_order_of(signal);
            std::ranges::reverse(order);
            keep_channels(settings_.channel_orders, signal, order);
            fill_channels_form(signal);
        }
        name_last_item_for_ui_driver({"viewer", "turn_order", slot_name});
        ImGui::Spacing();
        ImGui::TextUnformatted("Hidden channels");
        render_info_icon("Hidden here alone: they are still detected on and recorded.");
        if (render_channels_field("##hidden", channels_form_.hidden_text)) {
            channels_form_.hidden_problem = set_hidden(signal, channels_form_.hidden_text);
        }
        name_last_item_for_ui_driver({"viewer", "hidden_channels", slot_name},
                                     channels_form_.hidden_problem);
        render_problem(channels_form_.hidden_problem);
        if (instrument_key("Show all")) {
            keep_channels(settings_.hidden_channels, signal, {});
            fill_channels_form(signal);
        }
        name_last_item_for_ui_driver({"viewer", "show_all_channels", slot_name});
    }

    static bool render_channels_field(const char* label, std::string& channels_text) {
        constexpr float field_width = 320.0f;
        ImGui::SetNextItemWidth(field_width);
        return render_text_field(label, channels_text);
    }

    static void render_problem(const std::string& problem) {
        if (!problem.empty()) {
            render_styled_text(problem.c_str(), PANEL_NOTE_SIZE, FontStyle::Regular,
                               FAILURE_COLOUR);
        }
    }

    // Has the rows follow a list of channels that the user wrote, or says what is wrong with it.
    [[nodiscard]] std::string set_order(const ShownConnection& signal,
                                        const std::string& channels_text) {
        const auto channel_count = static_cast<int>(slot_of(signal).channels);
        const std::expected<std::vector<int>, std::string> order =
            channels_in_text(channels_text, channel_count);
        if (!order.has_value()) {
            return order.error();
        }
        // One that leaves every channel where it is anyway isn't kept.
        const bool is_usual_order = std::ranges::is_sorted(
            channels_of_rows({.order = *order, .hidden = {}}, channel_count));
        keep_channels(settings_.channel_orders, signal,
                      is_usual_order ? std::vector<int>() : *order);
        return {};
    }

    // Hides the channels that the user wrote and no others, or says what is wrong with the list.
    [[nodiscard]] std::string set_hidden(const ShownConnection& signal,
                                         const std::string& channels_text) {
        const std::expected<std::vector<int>, std::string> hidden =
            channels_in_text(channels_text, static_cast<int>(slot_of(signal).channels));
        if (!hidden.has_value()) {
            return hidden.error();
        }
        keep_channels(settings_.hidden_channels, signal, *hidden);
        return {};
    }

    void keep_channels(ViewerSettings::Texts& texts, const ShownConnection& signal,
                       const std::vector<int>& channels) {
        if (channels.empty()) {
            texts.erase(name_in_settings(signal));
        } else {
            texts.insert_or_assign(name_in_settings(signal), text_of_channels(channels));
        }
        order_all_rows();
    }

    [[nodiscard]] bool is_hidden(const ShownConnection& signal, int channel) const {
        return std::ranges::contains(channels_from(settings_.hidden_channels, signal), channel);
    }

    void hide_or_show(const ChannelOfSignal& asked) {
        std::vector<int> hidden = channels_from(settings_.hidden_channels, *asked.signal);
        if (std::erase(hidden, asked.channel) == 0) {
            hidden.push_back(asked.channel);
            std::ranges::sort(hidden);
        }
        keep_channels(settings_.hidden_channels, *asked.signal, hidden);
    }

    // The lowest of 1, 2, 5, 10, 20, 50 and so on, and of 0.5, 0.2 and so on, that isn't below.
    [[nodiscard]] static float round_number_from(float value) {
        const float power_of_ten = std::pow(10.0f, std::floor(std::log10(value)));
        for (const float step : {1.0f, 2.0f, 5.0f}) {
            if (value <= step * power_of_ten) {
                return step * power_of_ten;
            }
        }
        return 10.0f * power_of_ten;
    }

    // What is done to a signal for its picture; empty while it shows what was recorded.
    [[nodiscard]] std::string filter_text_of(const ShownConnection& connection) const {
        const PictureFilterChoice choice = filter_choice_of(connection);
        if (connection.signal == nullptr || !choice.is_any()) {
            return {};
        }
        if (!is_filtered(*connection.signal)) {
            return "not filtered, for lack of memory on the GPU";
        }
        std::string filter_text = "filtered for the picture: ";
        if (choice.band.has_edge()) {
            filter_text += text_of_band(choice.band);
        }
        if (choice.is_common_average_taken_off) {
            filter_text +=
                choice.band.has_edge() ? ", common average taken off" : "common average taken off";
        }
        return filter_text;
    }

    // What a connection is and how it fares, as far as the room beside its controls reaches. A
    // click on it folds the rows away and shows them again. Says whether they show.
    bool render_heading(const ShownConnection& connection, const std::string& description,
                        float controls_width) {
        const bool is_sample_stream = connection.signal != nullptr;
        std::string details = " · " + description;
        if (is_sample_stream && connection.signal->hidden_count > 0) {
            details += std::format(" · {} hidden", connection.signal->hidden_count);
        }
        if (is_sample_stream && connection.arrival.hertz.has_value() && run_.is_on) {
            details += std::format(" · {:.0f} Hz arriving", *connection.arrival.hertz);
        }
        if (connection.missed_count > 0) {
            details +=
                std::format(" · {} missed by the viewer",
                            counted(connection.missed_count, is_sample_stream ? "sample" : "event",
                                    is_sample_stream ? "samples" : "events"));
        }
        if (!is_sample_stream && connection.events->ahead_count > 0) {
            details += std::format(" · {} left out, numbered by another clock than the signal",
                                   counted(connection.events->ahead_count, "event", "events"));
        }
        const std::string full_name = full_name_of(connection);
        const bool is_folded = folded_connections_.contains(full_name);
        const std::string name = std::format(
            "{} {} · {}", is_folded ? icon("arrow-right-s-line") : icon("arrow-down-s-line"),
            captures_[connection.capture_index].name(), slot_of(connection).name);
        std::string filter_text = filter_text_of(connection);
        if (!filter_text.empty()) {
            // Right after the name, so that a narrow window doesn't cut it off.
            filter_text.insert(0, " · ");
        }
        const float name_width = ImGui::CalcTextSize(name.c_str()).x;
        const float filter_width = ImGui::CalcTextSize(filter_text.c_str()).x;
        const float text_width = name_width + filter_width + ImGui::CalcTextSize(details.c_str()).x;
        const float room =
            std::max(ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x -
                         (is_folded ? 0.0f : controls_width),
                     1.0f);
        const ImVec2 top_left = ImGui::GetCursorScreenPos();
        if (ImGui::InvisibleButton(full_name.c_str(),
                                   ImVec2(std::min(text_width, room), ImGui::GetFontSize()))) {
            if (is_folded) {
                folded_connections_.erase(full_name);
            } else {
                folded_connections_.insert(full_name);
            }
        }
        name_last_item_for_ui_driver({"viewer", "heading", slot_of(connection).name},
                                     filter_text + details);
        const ImU32 colour =
            ImGui::GetColorU32(ImGui::IsItemHovered() ? TEXT_COLOUR : FAINT_TEXT_COLOUR);
        ImDrawList* const draw_list = ImGui::GetWindowDrawList();
        draw_list->PushClipRect(top_left,
                                ImVec2(top_left.x + room, top_left.y + ImGui::GetFontSize()), true);
        draw_list->AddText(top_left, colour, name.c_str());
        draw_list->AddText(ImVec2(top_left.x + name_width, top_left.y),
                           ImGui::GetColorU32(filtered_colour), filter_text.c_str());
        draw_list->AddText(ImVec2(top_left.x + name_width + filter_width, top_left.y), colour,
                           details.c_str());
        draw_list->PopClipRect();
        if (text_width > room) {
            render_item_tooltip((name + filter_text + details).c_str());
        }
        return !is_folded;
    }

    // Low rows stand close, so that their signals get the room.
    [[nodiscard]] static float gap_under_row(float row_height) {
        constexpr float lowest_with_full_gap = 16.0f;
        constexpr float lowest_with_gap = 6.0f;
        if (row_height >= lowest_with_full_gap) {
            return 2.0f;
        }
        return row_height >= lowest_with_gap ? 1.0f : 0.0f;
    }

    // A row of ticks needs less room than a trace's.
    [[nodiscard]] static float event_row_height(float row_height) {
        return std::clamp(std::round(0.5f * row_height), lowest_row, highest_event_row);
    }

    [[nodiscard]] float height_of_all_rows(float row_height) const {
        float height = 0.0f;
        for (const ShownConnection& connection : connections_) {
            height += ImGui::GetTextLineHeightWithSpacing();
            if (folded_connections_.contains(full_name_of(connection))) {
                continue;
            }
            if (connection.row_channels.empty()) {
                height += ImGui::GetTextLineHeightWithSpacing();
                continue;
            }
            const float height_here =
                connection.signal != nullptr ? row_height : event_row_height(row_height);
            height += ImGui::GetStyle().ItemSpacing.y +
                      (static_cast<float>(connection.row_channels.size()) *
                       (height_here + gap_under_row(height_here)));
        }
        return height;
    }

    // Whole pixels, so that every row of a connection looks the same.
    [[nodiscard]] float shown_row_height(float room) {
        float row_height = std::round(settings_.row_height);
        if (settings_.row_height == ViewerSettings::fitting_row_height) {
            row_height = highest_fitting_row;
            while (row_height > lowest_fitting_row && height_of_all_rows(row_height) > room) {
                row_height -= 1.0f;
            }
        }
        last_row_height_ = std::clamp(row_height, lowest_row, highest_row);
        return last_row_height_;
    }

    // Draws the empty rows of a connection, with their channels' numbers where it has channels:
    // each, or where rows are lower than a number, as many as there is room for.
    [[nodiscard]] Rows render_rows(const ShownConnection& connection, float view_width,
                                   float row_height) const {
        const auto row_count = static_cast<int>(connection.row_channels.size());
        const float row_gap = gap_under_row(row_height);
        const float row_pitch = row_height + row_gap;
        ImDrawList* const draw_list = ImGui::GetWindowDrawList();
        const ImVec2 top_left = ImGui::GetCursorScreenPos();
        const float visible_top = draw_list->GetClipRectMin().y - top_left.y;
        const float visible_bottom = draw_list->GetClipRectMax().y - top_left.y;
        const int first_visible =
            std::clamp(static_cast<int>(std::floor(visible_top / row_pitch)), 0, row_count);
        const int end_visible = std::clamp(static_cast<int>(std::ceil(visible_bottom / row_pitch)),
                                           first_visible, row_count);
        const Rows rows{
            .top_left = ImVec2(top_left.x + label_width, top_left.y),
            .height = row_height,
            .pitch = row_pitch,
            .first_visible = first_visible,
            .end_visible = end_visible,
            .channels = connection.row_channels,
        };
        const bool has_channels = slot_of(connection).channels > 0;
        const std::optional<int> picked_row = picked_row_of(connection);
        const float font_size = ImGui::GetFontSize();
        const int rows_per_label = static_cast<int>(std::ceil(font_size / row_pitch));
        for (int row = rows.first_visible; row < rows.end_visible; ++row) {
            const float row_top = rows.top_of(row);
            const int channel = rows.channels[static_cast<std::size_t>(row)];
            const bool is_picked = row == picked_row;
            // The picked channel's number takes the place of those it would lie on.
            const bool is_beside_picked =
                picked_row.has_value() && std::abs(row - *picked_row) < rows_per_label;
            draw_list->AddRectFilled(
                ImVec2(rows.top_left.x, row_top),
                ImVec2(rows.top_left.x + view_width, row_top + row_height),
                ImGui::GetColorU32(is_picked ? PRESSED_CARD_COLOUR : CARD_COLOUR));
            if (has_channels && (is_picked || (row % rows_per_label == 0 && !is_beside_picked))) {
                const std::string label = std::format("{}", channel);
                draw_list->AddText(
                    ImVec2(top_left.x, row_top + (0.5f * (row_height - font_size))),
                    ImGui::GetColorU32(is_picked ? SELECTED_COLOUR : FAINT_TEXT_COLOUR),
                    label.c_str());
            }
        }
        ImGui::Dummy(ImVec2(label_width + view_width,
                            (static_cast<float>(row_count) * row_pitch) - row_gap));
        return rows;
    }

    [[nodiscard]] bool is_channel_picked(const ShownConnection& connection, int channel) const {
        return picked_channel_.has_value() && connection.signal != nullptr &&
               picked_channel_->channel == channel &&
               picked_channel_->signal_name == name_in_settings(connection);
    }

    // None where its channel is hidden, or is another signal's.
    [[nodiscard]] std::optional<int> picked_row_of(const ShownConnection& connection) const {
        const std::vector<int>& channels = connection.row_channels;
        const auto found = std::ranges::find_if(channels, [this, &connection](int channel) {
            return is_channel_picked(connection, channel);
        });
        return found == channels.end() ? std::nullopt
                                       : std::optional(static_cast<int>(found - channels.begin()));
    }

    void render_all_rows(ImVec2 size) {
        ImGui::BeginChild("Rows", size);
        const float row_height = shown_row_height(ImGui::GetContentRegionAvail().y);
        const float view_width = std::max(ImGui::GetContentRegionAvail().x - label_width, 1.0f);
        std::optional<MousePlace> mouse_place;
        for (const ShownConnection& connection : connections_) {
            if (connection.events != nullptr) {
                connection.events->is_drawn = false;
                connection.events->is_drawn_on_traces = false;
            }
        }
        for (ShownConnection& connection : connections_) {
            const std::optional<MousePlace> place_here =
                connection.signal != nullptr
                    ? render_stream(connection, view_width, row_height)
                    : render_events(connection, view_width, event_row_height(row_height));
            if (place_here.has_value()) {
                mouse_place = place_here;
            }
        }
        render_marked_event(view_width);
        if (mouse_place.has_value()) {
            read_under_mouse(*mouse_place);
        }
        if (reading_.has_value()) {
            render_reading(*reading_);
        }
        // Only now, so that all the rows of a frame show the same time.
        move_by_mouse(mouse_place, view_width);
        if (asked_step_.has_value()) {
            go_to_event(*asked_step_);
            asked_step_.reset();
        }
        ImGui::EndChild();
    }

    // Says where in its rows the mouse is, if it is.
    std::optional<MousePlace> render_stream(const ShownConnection& stream, float view_width,
                                            float row_height) {
        const SharedSlot& slot = slot_of(stream);
        ShownSignal& signal = *stream.signal;
        const bool is_usable = signal.history.is_usable() && signal.traces.is_usable();
        const bool has_rows =
            render_heading(stream,
                           std::format("{} at {:.0f} Hz",
                                       counted(slot.channels, "channel", "channels"), slot.rate),
                           is_usable ? signal_controls_width() : 0.0f);
        if (!has_rows) {
            return std::nullopt;
        }
        if (!is_usable) {
            ImGui::TextUnformatted("The GPU can't draw this stream.");
            return std::nullopt;
        }
        render_signal_controls(stream);
        if (stream.row_channels.empty()) {
            render_faint_text("Every channel is hidden: show them again under Channels.");
            return std::nullopt;
        }
        const Rows rows = render_rows(stream, view_width, row_height);
        name_last_item_for_ui_driver({"viewer", "rows", slot.name});
        const std::optional<MousePlace> mouse_place =
            mouse_place_in(stream, stream, rows, view_width);
        const std::optional<int> labelled_channel = channel_under_mouse_in(rows);
        if (signal.shown.has_value()) {
            draw_events_on_traces(stream, rows, view_width);
            signal.traces.draw(ImGui::GetWindowDrawList(), *signal.shown,
                               {
                                   .width = width_in_pixels(view_width),
                                   .samples = view_samples_of(stream),
                                   .is_sweeping = !seconds_back_.has_value(),
                                   .samples_back = samples_back_of(stream),
                                   .channels = rows.visible_channels(),
                                   .rows = rows.visible_rows(),
                                   .microvolts_per_half_row = microvolts_per_half_row_of(stream),
                                   .colours = trace_colours_of(signal),
                                   .first_row = rows.first_visible,
                               });
            signal.noise.update(*signal.shown, {
                                                   .samples_back = samples_back_of(stream),
                                                   .rate = slot.rate,
                                                   .now = ImGui::GetTime(),
                                               });
            draw_noise(stream, rows);
        }
        if (labelled_channel.has_value()) {
            render_channel_label_actions(stream, *labelled_channel);
        }
        return mouse_place;
    }

    [[nodiscard]] static TraceColours trace_colours_of(const ShownSignal& signal) {
        return is_filtered(signal) ? filtered_trace_colours : trace_colours;
    }

    // The colour that the trace of the channel whose panel is open has in its row.
    [[nodiscard]] ImVec4 colour_of_picked_trace(const ShownConnection& stream) const {
        return trace_colours_of(*stream.signal).of_row(picked_row_of(stream).value_or(0));
    }

    // Under the traces, so that a spike isn't hidden by its own mark.
    void draw_events_on_traces(const ShownConnection& stream, const Rows& rows, float view_width) {
        constexpr float mark_alpha = 0.45f;
        const std::optional<SamplesInView> samples =
            samples_in_view_of(stream, width_in_pixels(view_width));
        if (!settings_.is_showing_events_on_traces || !samples.has_value()) {
            return;
        }
        for (const ShownConnection& connection : connections_) {
            if (connection.events == nullptr || picked_signal_of(connection) != &stream) {
                continue;
            }
            ShownEvents& events = *connection.events;
            ImVec4 colour = events.colour;
            colour.w = mark_alpha;
            events.ticks_on_traces.draw(ImGui::GetWindowDrawList(), events.history,
                                        {
                                            .samples = *samples,
                                            .channels = rows.visible_channels(),
                                            .rows = rows.visible_rows(),
                                            .colour = colour,
                                        });
            events.is_drawn_on_traces = true;
        }
    }

    // Blue for a channel that is quieter than most of its signal's, red for a noisier one, and
    // nearly the ground's colour for one like the others.
    [[nodiscard]] static ImVec4 noise_colour(float times_the_median) {
        constexpr ImVec4 quiet_colour{0.133f, 0.400f, 0.675f, 1.0f};
        constexpr ImVec4 usual_colour{0.867f, 0.835f, 0.745f, 1.0f};
        constexpr ImVec4 noisy_colour{0.745f, 0.102f, 0.110f, 1.0f};
        // A quarter of the median and four times it have the full colours.
        constexpr float doublings_to_full_colour = 2.0f;
        const float doublings = std::log2(std::max(times_the_median, 1.0e-6f));
        const float share = std::clamp(doublings / doublings_to_full_colour, -1.0f, 1.0f);
        return mixed_colour(usual_colour, share < 0.0f ? quiet_colour : noisy_colour,
                            std::abs(share));
    }

    // A channel's noise over the median of the channels shown. None where it isn't known.
    [[nodiscard]] static std::optional<float> noise_in_medians(const ShownConnection& stream,
                                                               int channel) {
        const ChannelNoise& noise = stream.signal->noise;
        const std::optional<float> microvolts = noise.microvolts_of(channel);
        const std::optional<float> median = noise.median_of(stream.row_channels);
        if (!microvolts.has_value() || !median.has_value() || *median <= 0.0f) {
            return std::nullopt;
        }
        return *microvolts / *median;
    }

    // Beside each row, how noisy its channel is.
    static void draw_noise(const ShownConnection& stream, const Rows& rows) {
        constexpr float strip_width = 5.0f;
        constexpr float gap_to_row = 2.0f;
        const ChannelNoise& noise = stream.signal->noise;
        const std::optional<float> median = noise.median_of(stream.row_channels);
        if (!median.has_value() || *median <= 0.0f) {
            return;
        }
        const float right = rows.top_left.x - gap_to_row;
        for (int row = rows.first_visible; row < rows.end_visible; ++row) {
            const std::optional<float> microvolts =
                noise.microvolts_of(rows.channels[static_cast<std::size_t>(row)]);
            if (microvolts.has_value()) {
                ImGui::GetWindowDrawList()->AddRectFilled(
                    ImVec2(right - strip_width, rows.top_of(row)),
                    ImVec2(right, rows.top_of(row) + rows.height),
                    ImGui::GetColorU32(noise_colour(*microvolts / *median)));
            }
        }
    }

    // E.g. "12.3 µV RMS, 1.1 times the median"; empty where it isn't known yet.
    [[nodiscard]] static std::string noise_text(const ShownConnection& stream, int channel) {
        const std::optional<float> microvolts = stream.signal->noise.microvolts_of(channel);
        if (!microvolts.has_value()) {
            return {};
        }
        std::string text = number_text(*microvolts) + " µV RMS";
        if (const std::optional<float> times = noise_in_medians(stream, channel)) {
            text += std::format(", {} times the median", number_text(*times));
        }
        return text;
    }

    // The channel whose number, left of the rows drawn last, the mouse is over.
    [[nodiscard]] static std::optional<int> channel_under_mouse_in(const Rows& rows) {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const int row = static_cast<int>(std::floor((mouse.y - rows.top_left.y) / rows.pitch));
        if (!ImGui::IsItemHovered() || mouse.x >= rows.top_left.x || row < rows.first_visible ||
            row >= rows.end_visible) {
            return std::nullopt;
        }
        return rows.channels[static_cast<std::size_t>(row)];
    }

    void render_channel_label_actions(const ShownConnection& stream, int channel) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        const std::string noise = noise_text(stream, channel);
        render_mouse_tooltip(std::format("Channel {}\n{}{}Click to look at it closely, right click "
                                         "to hide it.",
                                         channel, noise, noise.empty() ? "" : "\n")
                                 .c_str());
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            if (is_channel_picked(stream, channel)) {
                picked_channel_.reset();
            } else {
                picked_channel_ = {.signal_name = name_in_settings(stream), .channel = channel};
            }
        } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
            channel_to_hide_ = {.signal = &stream, .channel = channel};
        }
    }

    // A tick for each event, at the place its sample has in the traces. Says where in its rows the
    // mouse is, if it is.
    std::optional<MousePlace> render_events(ShownConnection& connection, float view_width,
                                            float row_height) {
        const SharedSlot& slot = slot_of(connection);
        const bool has_rows = render_heading(
            connection,
            slot.channels > 0
                ? std::format("events of {}", counted(slot.channels, "channel", "channels"))
                : std::string("events"),
            event_controls_width());
        if (!has_rows) {
            return std::nullopt;
        }
        render_event_controls(connection, time_axis_of(connection));
        // Asked after the controls, where the user may just have picked another.
        const ShownConnection* const time_axis = time_axis_of(connection);
        if (time_axis == nullptr) {
            ImGui::TextUnformatted(
                "Pick the signal these events were detected on to see them in time.");
            return std::nullopt;
        }
        if (connection.row_channels.empty()) {
            render_faint_text("Every channel of their signal is hidden.");
            return std::nullopt;
        }
        const Rows rows = render_rows(connection, view_width, row_height);
        name_last_item_for_ui_driver({"viewer", "rows", slot.name});
        const std::optional<MousePlace> mouse_place =
            mouse_place_in(connection, *time_axis, rows, view_width);
        const std::optional<SamplesInView> samples =
            samples_in_view_of(*time_axis, width_in_pixels(view_width));
        if (samples.has_value()) {
            ShownEvents& events = *connection.events;
            events.ticks.draw(ImGui::GetWindowDrawList(), events.history,
                              {
                                  .samples = *samples,
                                  .channels = rows.visible_channels(),
                                  .rows = rows.visible_rows(),
                                  .colour = events.colour,
                              });
            events.is_drawn = true;
        }
        return mouse_place;
    }

    // The channel that the user picked, as long as the run has it.
    [[nodiscard]] std::optional<ChannelOfSignal> picked_channel_of_run() const {
        if (!picked_channel_.has_value()) {
            return std::nullopt;
        }
        for (const ShownConnection& connection : connections_) {
            if (connection.signal != nullptr &&
                std::cmp_less(picked_channel_->channel, slot_of(connection).channels) &&
                picked_channel_->signal_name == name_in_settings(connection)) {
                return ChannelOfSignal{.signal = &connection, .channel = picked_channel_->channel};
            }
        }
        return std::nullopt;
    }

    // One channel looked at closely: its noise, the events detected on it one on top of the other,
    // and its spectrum.
    void render_channel_panel(const ChannelOfSignal& picked, ImVec2 size) {
        const ShownConnection& stream = *picked.signal;
        const int channel = picked.channel;
        ImGui::PushStyleColor(ImGuiCol_ChildBg, SIDE_PANEL_COLOUR);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, TOOLTIP_PADDING);
        // ImGui's flags are signed ints by its API
        // NOLINTNEXTLINE(bugprone-signed-bitwise)
        ImGui::BeginChild("ChannelPanel", size,
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(
            std::format("Channel {} of {}", channel, shown_name_of(stream)).c_str());
        constexpr const char* close_label = icon("close-line");
        go_to_right_end_for(small_key_width(close_label));
        const bool is_closed = instrument_key(close_label);
        name_last_item_for_ui_driver({"viewer", "close_channel_panel"});
        render_item_tooltip("Close this panel.");
        const std::string filter_text = filter_text_of(stream);
        if (!filter_text.empty()) {
            render_wrapped_note(filter_text, filtered_colour);
        }
        const std::string noise = noise_text(stream, channel);
        render_wrapped_note(noise.empty() ? "Not enough signal yet to know its noise." : noise,
                            FAINT_TEXT_COLOUR);
        if (instrument_key(is_hidden(stream, channel) ? "Show this channel"
                                                      : "Hide this channel")) {
            channel_to_hide_ = picked;
        }
        name_last_item_for_ui_driver({"viewer", "hide_channel"});
        if (stream.signal->shown.has_value()) {
            const HistoryToRead& shown = *stream.signal->shown;
            render_detections_of(picked, shown);
            render_spectrum_of(picked, shown);
        }
        ImGui::EndChild();
        if (is_closed) {
            picked_channel_.reset();
        }
    }

    static void render_wrapped_note(const std::string& text, const ImVec4& colour) {
        ImGui::PushTextWrapPos(0.0f);
        render_styled_text(text.c_str(), PANEL_NOTE_SIZE, FontStyle::Regular, colour);
        ImGui::PopTextWrapPos();
    }

    static void render_panel_title(const std::string& title) {
        ImGui::Spacing();
        render_styled_text(title.c_str(), PANEL_TEXT_SIZE, FontStyle::Bold, TEXT_COLOUR);
    }

    [[nodiscard]] float milliseconds_around(const ShownConnection& events) const {
        const auto found = settings_.milliseconds_around_events.find(name_in_settings(events));
        if (found != settings_.milliseconds_around_events.end()) {
            return found->second;
        }
        return slot_of(events).channels > 0 ? milliseconds_around_spikes
                                            : milliseconds_around_other_events;
    }

    void render_detections_of(const ChannelOfSignal& picked, const HistoryToRead& shown) {
        bool is_any_shown = false;
        for (const ShownConnection& connection : connections_) {
            if (connection.events != nullptr && picked_signal_of(connection) == picked.signal) {
                render_detections_of_one(picked, shown, connection);
                is_any_shown = true;
            }
        }
        if (!is_any_shown) {
            render_panel_title("Detections");
            render_wrapped_note(
                "Pick this signal in an event connection's \"Show on\" to see its events here, "
                "one on top of the other.",
                FAINT_TEXT_COLOUR);
        }
    }

    // A third of the stretch lies before the event.
    void render_detections_of_one(const ChannelOfSignal& picked, const HistoryToRead& shown,
                                  const ShownConnection& connection) {
        const ShownConnection& stream = *picked.signal;
        const std::string& events_name = slot_of(connection).name;
        DetectionOverlay& detections = connection.events->detections;
        float milliseconds = milliseconds_around(connection);
        const double rate = slot_of(stream).rate;
        const double samples_around =
            static_cast<double>(milliseconds / milliseconds_per_second) * rate;
        const DetectionOverlay::Window window{
            .samples_before = static_cast<std::size_t>(std::lround(samples_around / 3.0)),
            .samples_after = static_cast<std::size_t>(std::lround(samples_around * 2.0 / 3.0)),
        };
        const float width = std::floor(ImGui::GetContentRegionAvail().x);
        detections.update(shown, connection.events->history,
                          {
                              .channel = picked.channel,
                              .samples_back = samples_back_of(stream),
                              .window = window,
                              .width = width_in_pixels(width),
                              .now = ImGui::GetTime(),
                          });
        render_panel_title(detections.event_count() == 0
                               ? events_name
                               : std::format("{}, the last {} and their mean", events_name,
                                             detections.event_count()));
        render_detections(
            detections,
            {
                .width = width,
                .microvolts_per_half_height = microvolts_per_half_row_of(stream),
                .seconds_before =
                    static_cast<float>(static_cast<double>(window.samples_before) / rate),
                .seconds_after =
                    static_cast<float>(static_cast<double>(window.samples_after) / rate),
                .trace_colour = colour_of_picked_trace(stream),
                .event_colour = connection.events->colour,
            });
        name_last_item_for_ui_driver({"viewer", "detections", events_name});
        if (setting_slider(std::format("time_around/{}", events_name), milliseconds,
                           {
                               .lowest = shortest_milliseconds_around,
                               .highest = longest_milliseconds_around,
                           },
                           std::format("{} ms around each", number_text(milliseconds)))) {
            settings_.milliseconds_around_events.insert_or_assign(name_in_settings(connection),
                                                                  milliseconds);
        }
    }

    void render_spectrum_of(const ChannelOfSignal& picked, const HistoryToRead& shown) {
        const ShownConnection& stream = *picked.signal;
        if (spectrum_ == nullptr || spectrum_signal_ != &stream) {
            spectrum_ = std::make_unique<ChannelSpectrum>(ChannelSpectrum::Stream{
                .rate = slot_of(stream).rate,
                .history_samples = stream.signal->history.history_samples(),
            });
            spectrum_signal_ = &stream;
        }
        spectrum_->update(shown, {
                                     .channel = picked.channel,
                                     .samples_back = samples_back_of(stream),
                                     .now = ImGui::GetTime(),
                                 });
        render_panel_title("Power (µV²/Hz) at each frequency (Hz)");
        render_spectrum(*spectrum_, {
                                        .width = std::floor(ImGui::GetContentRegionAvail().x),
                                        .line_colour = colour_of_picked_trace(stream),
                                    });
    }

    [[nodiscard]] static std::string numbers_as_json(std::ranges::input_range auto&& numbers) {
        std::string json = "[";
        for (const auto number : numbers) {
            json += std::format("{}{}", json.size() > 1 ? "," : "", number);
        }
        return json + "]";
    }

    // A connection as a test that drives the UI reads it back.
    [[nodiscard]] std::string connection_as_json(const ShownConnection& connection) const {
        const SharedSlot& slot = slot_of(connection);
        std::string json = std::format(
            R"({{"capture":{},"name":{},"is_sample_stream":{},"channels":{},"missed":{},)"
            R"("microvolts_per_half_row":{},"rows":{})",
            json_text(captures_[connection.capture_index].name()), json_text(slot.name),
            slot.is_sample_stream, slot.channels, connection.missed_count,
            microvolts_per_half_row_of(connection), numbers_as_json(connection.row_channels));
        if (connection.signal != nullptr) {
            const ShownSignal& signal = *connection.signal;
            const std::optional<std::uint64_t> last_sample = signal.history.last_sample_number();
            std::vector<float> noise(slot.channels);
            for (std::size_t channel = 0; channel < slot.channels; ++channel) {
                noise[channel] =
                    signal.noise.microvolts_of(static_cast<int>(channel)).value_or(-1.0f);
            }
            json += std::format(
                R"(,"last_sample":{},"filter":{},"is_filtered":{},"noise":{},"ticks":0,"ahead":0}})",
                last_sample.has_value() ? std::format("{}", *last_sample) : "null",
                json_text(filter_text_of(connection)),
                is_filtered(signal) && !signal.filter->is_catching_up(), numbers_as_json(noise));
            return json;
        }
        const ShownEvents& events = *connection.events;
        const ShownConnection* const picked = picked_signal_of(connection);
        json += std::format(
            R"(,"last_sample":null,"ahead":{},"ticks":{},"shown_on":{},"ticks_on_traces":{}}})",
            events.ahead_count, events.is_drawn ? events.ticks.tick_count() : 0,
            picked == nullptr ? "null" : json_text(full_name_of(*picked)),
            events.is_drawn_on_traces ? events.ticks_on_traces.tick_count() : 0);
        return json;
    }

    [[nodiscard]] std::string channel_panel_as_json() const {
        const std::optional<ChannelOfSignal> picked = picked_channel_of_run();
        if (!picked.has_value()) {
            return "null";
        }
        std::string detections = "{";
        for (const ShownConnection& connection : connections_) {
            if (connection.events != nullptr && picked_signal_of(connection) == picked->signal) {
                detections += std::format(
                    R"({}{}:{{"count":{},"milliseconds":{},"mean":{}}})",
                    detections.size() > 1 ? "," : "", json_text(slot_of(connection).name),
                    connection.events->detections.event_count(), milliseconds_around(connection),
                    numbers_as_json(connection.events->detections.mean()));
            }
        }
        detections += '}';
        const bool has_spectrum = spectrum_ != nullptr && spectrum_signal_ == picked->signal;
        return std::format(R"({{"signal":{},"channel":{},"detections":{},"hertz":{},"power":{}}})",
                           json_text(full_name_of(*picked->signal)), picked->channel, detections,
                           has_spectrum ? numbers_as_json(spectrum_->spectrum().hertz) : "[]",
                           has_spectrum ? numbers_as_json(spectrum_->spectrum().power) : "[]");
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
