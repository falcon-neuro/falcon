#pragma once
#include <imgui.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>
#include "glad/gl.h"
#include "gpu_buffer.cpp"
#include "shader_programs.cpp"
#include "signal_history.cpp"
#include "view_columns.cpp"

// How a shader reads the samples in view: by their places in the sweep, from 0 to the view's end.
// Goes after HISTORY_SHADER_PART.
inline constexpr const char* VIEW_SHADER_PART = R"glsl(
uniform int u_view_samples;
uniform int u_next_place;
float value_at(int channel, int place) {
    int age = u_next_place - 1 - place;
    if (age < 0) age += u_view_samples;
    return value_before_last(channel, age);
}
)glsl";

// The channel that each row shows.
inline constexpr const char* ROWS_SHADER_PART = R"glsl(
layout(std430, binding = 3) readonly buffer RowChannels { int row_channels[]; };
)glsl";

// The trace runs straight from each sample to the next, so a column takes in, besides its own
// samples, the trace's values at its two edges. Two columns that meet share the value at their
// edge, so what they draw touches however steep the trace is. No line leads to or from a lost
// sample, nor from the latest sample to the one at the place after it, which is the oldest. A
// column that has both shows the latest alone.
inline constexpr const char* REDUCE_COLUMNS_SHADER = R"glsl(
layout(local_size_x = 64, local_size_y = 1) in;
layout(std430, binding = 2) writeonly buffer Columns { vec2 columns[]; };
uniform int u_width;
uniform int u_first_column;
uniform int u_column_count;
uniform int u_row_count;
float lowest = 3.4e38;
float highest = -3.4e38;
void take(float value) {
    lowest = min(lowest, value);
    highest = max(highest, value);
}
// A column of a long view has hundreds of samples. Read one by one, each would wait for the one
// before: values that don't depend on one another are fetched together.
vec4 four_values_from(int channel, int place) {
    return vec4(value_at(channel, place), value_at(channel, place + 1),
                value_at(channel, place + 2), value_at(channel, place + 3));
}
void take_four(vec4 values) {
    vec2 lower = min(values.xy, values.zw);
    lowest = min(lowest, min(lower.x, lower.y));
    values = mix(values, vec4(-3.4e38), greaterThanEqual(values, vec4(3.0e38)));
    vec2 higher = max(values.xy, values.zw);
    highest = max(highest, max(higher.x, higher.y));
}
void take_between_samples(int channel, int place, float part_of_the_way) {
    int place_after = place + 1 == u_view_samples ? 0 : place + 1;
    if (place_after == u_next_place) return;
    float value = value_at(channel, place);
    float value_after = value_at(channel, place_after);
    if (!is_sample(value) || !is_sample(value_after)) return;
    take(mix(value, value_after, part_of_the_way));
}
void main() {
    int column = u_first_column + int(gl_GlobalInvocationID.x);
    int row = int(gl_GlobalInvocationID.y);
    if (int(gl_GlobalInvocationID.x) >= u_column_count || row >= u_row_count) return;
    int channel = row_channels[row];
    float samples_per_column = float(u_view_samples) / float(u_width);
    float left_edge = float(column) * samples_per_column;
    float right_edge = float(column + 1) * samples_per_column;
    int first = min(int(ceil(left_edge)), u_view_samples);
    int end = min(int(ceil(right_edge)), u_view_samples);
    if (first < u_next_place && u_next_place < end) end = u_next_place;
    int place = first;
    for (; place + 16 <= end; place += 16) {
        take_four(four_values_from(channel, place));
        take_four(four_values_from(channel, place + 4));
        take_four(four_values_from(channel, place + 8));
        take_four(four_values_from(channel, place + 12));
    }
    for (; place < end; ++place) {
        float value = value_at(channel, place);
        if (is_sample(value)) take(value);
    }
    if (first > 0) take_between_samples(channel, first - 1, left_edge - float(first - 1));
    if (end > 0) take_between_samples(channel, end - 1, right_edge - float(end - 1));
    columns[row * u_width + column] = vec2(lowest, highest);
}
)glsl";

// A rectangle for each row. No vertex buffer: gl_VertexID picks the corner of a row,
// gl_InstanceID the row.
inline constexpr const char* ROW_VERTEX_SHADER = R"glsl(
uniform int u_width;
uniform float u_row_height;
uniform vec2 u_origin;
uniform float u_row_pitch;
out vec2 place_in_row;
flat out int row;
void main() {
    row = gl_InstanceID;
    place_in_row = corners[gl_VertexID] * vec2(float(u_width), u_row_height);
    gl_Position =
        position_of_pixel(u_origin + vec2(0.0, float(row) * u_row_pitch) + place_in_row);
}
)glsl";

// Of each column, the pixels between its highest and its lowest value are the trace's, a higher
// value higher up. A few columns after the latest sample stay empty, where the sweep is. A row is
// drawn whole and its pixels picked here, rather than one bar for each column: the rows of a probe
// have more columns together than the window has pixels.
//
// A view of fewer samples than columns shows the lines between its samples with smooth edges, from
// the samples themselves, and a dot on each sample once there is room between two. There, places
// go on past the view's end where the sweep's columns are turned: place u_view_samples is place 0
// again. A view that doesn't sweep begins with the line from the sample before its oldest one,
// which would else stand alone at the end of an empty stretch.
inline constexpr const char* TRACE_FRAGMENT_SHADER = R"glsl(
layout(std430, binding = 2) readonly buffer Columns { vec2 columns[]; };
uniform int u_width;
uniform int u_first_column;
uniform int u_sweep_column;
uniform int u_is_smooth;
uniform int u_first_place_shown;
uniform int u_last_place_shown;
uniform int u_last_place_with_dot;
uniform float u_microvolts_per_half_row;
uniform float u_row_height;
const int trace_colour_count = 6;
uniform vec4 u_colours[trace_colour_count];
uniform int u_first_row;
in vec2 place_in_row;
flat in int row;
out vec4 fragment_colour;
const int sweep_gap_columns = 4;
const float half_line_width = 0.75;
const float largest_dot_radius = 3.0;
float height_of(float value) {
    float half_row = 0.5 * u_row_height;
    return half_row - (value / u_microvolts_per_half_row * half_row);
}
float pixel_of(float value) {
    return floor(clamp(height_of(value), 0.0, u_row_height - 1.0));
}
float distance_to_line(vec2 point, vec2 start, vec2 end) {
    vec2 along = end - start;
    float share = clamp(dot(point - start, along) / dot(along, along), 0.0, 1.0);
    return distance(point, start + share * along);
}
float smooth_coverage() {
    vec2 point = vec2(place_in_row.x + float(u_first_column), place_in_row.y);
    float pixels_per_sample = float(u_width) / float(u_view_samples);
    float dot_radius = min(min(0.3 * pixels_per_sample, 0.125 * u_row_height), largest_dot_radius);
    float reach = largest_dot_radius + 0.5;
    int first = max(int(floor((point.x - reach) / pixels_per_sample)), u_first_place_shown);
    int last = min(int(ceil((point.x + reach) / pixels_per_sample)), u_last_place_shown);
    bool is_sweeping = u_sweep_column < u_width;
    float to_line = 1.0e9;
    float to_dot = 1.0e9;
    bool has_sample_before = false;
    vec2 sample_before = vec2(0.0);
    for (int shown_place = first; shown_place <= last; ++shown_place) {
        int place = shown_place >= u_view_samples ? shown_place - u_view_samples : shown_place;
        float value = is_sweeping
                          ? value_at(row_channels[row], place)
                          : value_before_last(row_channels[row], u_last_place_shown - shown_place);
        if (!is_sample(value)) {
            has_sample_before = false;
            continue;
        }
        vec2 sample_here = vec2(float(shown_place) * pixels_per_sample, height_of(value));
        // The sweep's gap begins at the oldest sample. Left of it, that sample's dot and the rounded
        // end of its line would stand alone.
        if (is_sweeping && place == u_next_place && point.x < sample_here.x) break;
        if (shown_place <= u_last_place_with_dot) {
            to_dot = min(to_dot, distance(point, sample_here));
        }
        if (has_sample_before && !(is_sweeping && place == u_next_place)) {
            to_line = min(to_line, distance_to_line(point, sample_before, sample_here));
            // A trace that leaves its row runs along the row's edge.
            float share = (point.x - sample_before.x) / (sample_here.x - sample_before.x);
            if (share >= 0.0 && share <= 1.0) {
                float height = mix(sample_before.y, sample_here.y, share);
                float shown_height = clamp(height, half_line_width, u_row_height - half_line_width);
                if (height != shown_height) to_line = min(to_line, abs(point.y - shown_height));
            }
        }
        has_sample_before = true;
        sample_before = sample_here;
    }
    return max(clamp(half_line_width + 0.5 - to_line, 0.0, 1.0),
               dot_radius > half_line_width ? clamp(dot_radius + 0.5 - to_dot, 0.0, 1.0) : 0.0);
}
vec4 colour_of_row() {
    return u_colours[(u_first_row + row) % trace_colour_count];
}
void main() {
    int column = clamp(int(place_in_row.x), 0, u_width - 1);
    if (column >= u_sweep_column && column < u_sweep_column + sweep_gap_columns) discard;
    if (u_is_smooth != 0) {
        float coverage = smooth_coverage();
        if (coverage <= 0.0) discard;
        vec4 colour = colour_of_row();
        fragment_colour = vec4(colour.rgb, colour.a * coverage);
        return;
    }
    vec2 lowest_and_highest = columns[row * u_width + (column + u_first_column) % u_width];
    if (lowest_and_highest.x > lowest_and_highest.y) discard;
    float pixel = floor(place_in_row.y);
    if (pixel < pixel_of(lowest_and_highest.y) || pixel > pixel_of(lowest_and_highest.x)) discard;
    fragment_colour = colour_of_row();
}
)glsl";

// Where the rows of a picture lie, whose channels are drawn one below the other.
struct RowsOnScreen {
    ImVec2 origin;  // the top left of the first row drawn
    float row_height = 0.0f;
    float row_pitch = 0.0f;  // from one row's top to the next one's
};

// The colours of a signal's traces, one for each row and then from the first again, so that a trace
// stands out from its neighbours.
struct TraceColours {
    static constexpr std::size_t trace_colour_count = 6;

    std::array<ImVec4, trace_colour_count> in_turn;

    // `row` is counted from the signal's first one, in view or not.
    [[nodiscard]] const ImVec4& of_row(int row) const {
        return in_turn[static_cast<std::size_t>(row) % trace_colour_count];
    }
};

// Draws a stream's history, a row for each channel asked for.
class TraceRenderer {
public:
    // The widest view, in pixels.
    static constexpr int widest_view = 8192;

    TraceRenderer()
        : reduce_program_({
              SHADER_VERSION,
              HISTORY_SHADER_PART,
              VIEW_SHADER_PART,
              ROWS_SHADER_PART,
              REDUCE_COLUMNS_SHADER,
          }),
          draw_program_(DrawingShaders{
              .vertex = {SHADER_VERSION, WINDOW_SHADER_PART, ROW_VERTEX_SHADER},
              .fragment =
                  {
                      SHADER_VERSION,
                      HISTORY_SHADER_PART,
                      VIEW_SHADER_PART,
                      ROWS_SHADER_PART,
                      TRACE_FRAGMENT_SHADER,
                  },
          }) {
        glGenVertexArrays(1, &empty_vertex_array_);
    }
    ~TraceRenderer() { glDeleteVertexArrays(1, &empty_vertex_array_); }

    TraceRenderer(const TraceRenderer&) = delete;
    TraceRenderer& operator=(const TraceRenderer&) = delete;
    TraceRenderer(TraceRenderer&&) = delete;
    TraceRenderer& operator=(TraceRenderer&&) = delete;

    // Whether every shader compiled, without which nothing is drawn.
    [[nodiscard]] bool is_usable() const {
        return reduce_program_.is_usable() && draw_program_.is_usable();
    }

    // Named, so that a caller can't swap two of them.
    struct View {
        int width = 0;  // pixels
        std::size_t samples = 0;
        bool is_sweeping = true;
        // How many samples the view's latest one lies before the history's, as far as the history
        // reaches. Only for a view that doesn't sweep.
        std::uint64_t samples_back = 0;
        std::span<const int> channels;  // of the rows, from the top
        RowsOnScreen rows;
        // What the distance from a row's middle to its top stands for.
        float microvolts_per_half_row = 0.0f;
        TraceColours colours;
        // Of the first row drawn, counted from the signal's first one.
        int first_row = 0;
    };

    // Brings the columns of the view up to date, and queues the traces into ImGui's drawing, so
    // that they are clipped as the window is.
    void draw(ImDrawList* draw_list, const HistoryToRead& history, const View& view) {
        history_ = history;
        view_ = {
            .width = std::clamp(view.width, 0, widest_view),
            .samples = std::clamp<std::size_t>(view.samples, 1, history.history_samples),
            .channels = {view.channels.begin(), view.channels.end()},
            .buffer = history.buffer,
            .version = history.version,
        };
        rows_ = view.rows;
        is_sweeping_ = view.is_sweeping;
        samples_back_ =
            std::min<std::uint64_t>(view.samples_back, history.history_samples - view_.samples);
        microvolts_per_half_row_ = view.microvolts_per_half_row;
        colours_ = view.colours;
        first_row_ = view.first_row;
        if (!is_usable() || view_.width == 0 || view_.channels.empty()) {
            return;
        }
        view_last_number_ = history.last_number - samples_back_;
        reduce_changed_columns();
        draw_list->AddCallback(&TraceRenderer::draw_callback, this);
        // ImGui defines this sentinel as an int-to-pointer cast
        // NOLINTNEXTLINE(performance-no-int-to-ptr)
        draw_list->AddCallback(ImDrawCallback_ResetRenderState, nullptr);
    }

    struct ColumnOfRow {
        int row = 0;  // from the first one drawn
        int column = 0;
    };
    struct ValueRange {
        float lowest = 0.0f;
        float highest = 0.0f;
    };

    // The trace's lowest and highest value in a column of pixels of the view drawn last; none where
    // no sample came. It waits for the GPU, which a picture that moves can't afford.
    [[nodiscard]] std::optional<ValueRange> values_in(ColumnOfRow place) const {
        if (!reduced_view_.has_value() || place.row < 0 ||
            static_cast<std::size_t>(place.row) >= reduced_view_->channels.size() ||
            place.column < 0 || place.column >= reduced_view_->width) {
            return std::nullopt;
        }
        const std::size_t column_index =
            (static_cast<std::size_t>(place.row) * static_cast<std::size_t>(reduced_view_->width)) +
            static_cast<std::size_t>(columns_in_view().column_at(place.column));
        ValueRange values;
        columns_.read(column_index * sizeof(values), std::span(&values, 1));
        if (values.lowest > values.highest) {
            return std::nullopt;
        }
        return values;
    }

    // The furthest from 0 that the traces reach in the view drawn last, in microvolts; 0 where no
    // sample came. It waits for the GPU too.
    [[nodiscard]] float furthest_from_zero() const {
        if (!reduced_view_.has_value()) {
            return 0.0f;
        }
        std::vector<ValueRange> columns(static_cast<std::size_t>(reduced_view_->width) *
                                        reduced_view_->channels.size());
        columns_.read(0, std::span(columns));
        float furthest = 0.0f;
        for (const ValueRange& values : columns) {
            if (values.lowest <= values.highest) {
                furthest = std::max(furthest, std::abs(values.lowest));
                furthest = std::max(furthest, std::abs(values.highest));
            }
        }
        return furthest;
    }

private:
    // What the columns in the buffer are reduced from. While it stays the same, only the columns
    // that new samples reach change.
    struct ReducedView {
        int width = 0;
        std::size_t samples = 0;
        std::vector<int> channels;
        GLuint buffer = 0;
        std::uint64_t version = 0;
        bool operator==(const ReducedView&) const = default;
    };

    GpuProgram reduce_program_;
    GpuProgram draw_program_;
    GpuBuffer columns_;
    GpuBuffer row_channels_;
    GLuint empty_vertex_array_ = 0;

    HistoryToRead history_;
    ReducedView view_;
    RowsOnScreen rows_;
    bool is_sweeping_ = true;
    std::uint64_t samples_back_ = 0;
    float microvolts_per_half_row_ = 0.0f;
    TraceColours colours_;
    int first_row_ = 0;
    // Of the latest sample in view. It lies before sample 0, far up in the numbers, where the view
    // ends before the run's start.
    std::uint64_t view_last_number_ = 0;
    std::optional<ReducedView> reduced_view_;
    std::uint64_t reduced_last_number_ = 0;

    [[nodiscard]] ViewColumns columns_in_view() const {
        return ViewColumns({
            .width = view_.width,
            .sample_count = view_.samples,
            .last_sample = view_last_number_,
            .is_sweeping = is_sweeping_,
        });
    }

    void reduce_changed_columns() {
        if (columns_.make_room_for(static_cast<std::size_t>(view_.width) * view_.channels.size() *
                                   sizeof(ValueRange))) {
            reduced_view_.reset();
        }
        // The view moves forward as samples come and back as the user looks back. Either way, the
        // samples between its old end and its new one are the only ones that come into it, and the
        // places of those that leave it are the same.
        const std::uint64_t nearer_end = std::min(view_last_number_, reduced_last_number_);
        const std::uint64_t further_end = std::max(view_last_number_, reduced_last_number_);
        const std::uint64_t moved_count = further_end - nearer_end;
        if (reduced_view_ != view_) {
            static_cast<void>(row_channels_.make_room_for(view_.channels.size() * sizeof(int)));
            row_channels_.write(0, std::as_bytes(std::span(view_.channels)));
            reduce_columns({.first = 0, .last = view_.width - 1});
        } else if (moved_count >= view_.samples) {
            reduce_columns({.first = 0, .last = view_.width - 1});
        } else if (moved_count > 0) {
            // From the sample that was at the one end, whose line to the next one comes or goes, to
            // the place after the other.
            const ViewColumns columns = columns_in_view();
            const std::uint64_t first_place = nearer_end % view_.samples;
            const std::uint64_t last_place = further_end % view_.samples;
            // One column more on each side, since the shader's columns are reckoned in floats.
            const int first_column = std::max(columns.column_of_place(first_place) - 1, 0);
            const int last_column =
                std::min(columns.column_of_place(last_place + 1) + 1, view_.width - 1);
            if (last_place > first_place) {
                reduce_columns({.first = first_column, .last = last_column});
            } else {
                reduce_columns({.first = first_column, .last = view_.width - 1});
                reduce_columns({.first = 0, .last = last_column});
            }
        }
        reduced_view_ = view_;
        reduced_last_number_ = view_last_number_;
    }

    struct ColumnRange {
        int first = 0;
        int last = 0;
    };

    void reduce_columns(ColumnRange columns) const {
        const int column_count = columns.last - columns.first + 1;
        bind_view_to(reduce_program_);
        reduce_program_.set_int("u_width", view_.width);
        reduce_program_.set_int("u_first_column", columns.first);
        reduce_program_.set_int("u_column_count", column_count);
        reduce_program_.set_int("u_row_count", view_.channels.size());
        reduce_program_.use();
        glDispatchCompute(groups_of_64(static_cast<std::size_t>(column_count)),
                          static_cast<GLuint>(view_.channels.size()), 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    }

    void bind_view_to(const GpuProgram& program) const {
        history_.bind_to(program, samples_back_);
        program.set_int("u_view_samples", view_.samples);
        program.set_int("u_next_place", columns_in_view().place_after_last());
        columns_.bind_to(2);
        row_channels_.bind_to(3);
    }

    static void draw_callback(const ImDrawList* /*parent_list*/, const ImDrawCmd* command) {
        static_cast<TraceRenderer*>(command->UserCallbackData)->draw_rows(command->ClipRect);
    }

    void draw_rows(const ImVec4& clip) const {
        clip_as_imgui(clip);
        // Past the last column where nothing sweeps, so that no gap shows.
        const ViewColumns columns = columns_in_view();
        const int sweep_column =
            is_sweeping_ ? columns.column_of_place(columns.place_after_last()) : view_.width;
        bind_view_to(draw_program_);
        draw_program_.set_int("u_width", view_.width);
        draw_program_.set_int("u_first_column", columns.first_on_screen());
        draw_program_.set_int("u_sweep_column", sweep_column);
        draw_program_.set_int("u_is_smooth", std::cmp_less(view_.samples, view_.width) ? 1 : 0);
        const PlacesOnScreen places = places_on_screen();
        draw_program_.set_int("u_first_place_shown", places.first);
        draw_program_.set_int("u_last_place_shown", places.last);
        draw_program_.set_int("u_last_place_with_dot", places.last_with_dot);
        draw_program_.set_float("u_microvolts_per_half_row", microvolts_per_half_row_);
        draw_program_.set_float("u_row_height", rows_.row_height);
        draw_program_.set_pair("u_origin", rows_.origin);
        draw_program_.set_float("u_row_pitch", rows_.row_pitch);
        draw_program_.set_fours("u_colours", colours_.in_turn);
        draw_program_.set_int("u_first_row", first_row_);
        set_window_of(draw_program_);
        draw_program_.use();
        glBindVertexArray(empty_vertex_array_);
        constexpr GLsizei corners_per_row = 6;
        glDrawArraysInstanced(GL_TRIANGLES, 0, corners_per_row,
                              static_cast<GLsizei>(view_.channels.size()));
    }

    // The places of the sweep that the screen shows from left to right, counted on past the sweep's
    // end where its columns are turned. The first is -1 for a sample before the sweep's first
    // place.
    struct PlacesOnScreen {
        std::int64_t first = 0;
        std::int64_t last = 0;
        std::int64_t last_with_dot = 0;
    };

    [[nodiscard]] PlacesOnScreen places_on_screen() const {
        const auto view_samples = static_cast<std::int64_t>(view_.samples);
        if (is_sweeping_) {
            // The place after the last is the first again, and the line to it ends at the right.
            return {.first = 0, .last = view_samples, .last_with_dot = view_samples - 1};
        }
        const auto place_of_last = static_cast<std::int64_t>(view_last_number_ % view_.samples);
        const bool is_turned = columns_in_view().first_on_screen() != 0;
        const std::int64_t last = place_of_last + (is_turned ? view_samples : 0);
        // Where the history has no room for a sample before the view, its latest is at that place.
        const bool has_place_before_view = samples_back_ + view_.samples < history_.history_samples;
        const std::int64_t first = last - view_samples + (has_place_before_view ? 0 : 1);
        return {.first = first, .last = last, .last_with_dot = last};
    }
};
