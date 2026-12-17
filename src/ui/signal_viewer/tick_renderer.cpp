#pragma once
#include <imgui.h>
#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>
#include "event_history.cpp"
#include "glad/gl.h"
#include "gpu_buffer.cpp"
#include "shader_programs.cpp"
#include "trace_renderer.cpp"
#include "view_columns.cpp"

// Marks in which columns of which rows an event lies, a bit for each. A shader run takes one event
// and one word of its channel mask, or of events that name no channel one row. Columns are those of
// ViewColumns, which says why the last one leaves the oldest samples out.
inline constexpr const char* MARK_TICKS_SHADER = R"glsl(
layout(local_size_x = 64, local_size_y = 1) in;
layout(std430, binding = 0) readonly buffer Events { uint event_words[]; };
layout(std430, binding = 1) buffer Ticks { uint tick_bits[]; };
layout(std430, binding = 2) readonly buffer RowsOfChannels { int rows_of_channels[]; };
uniform int u_event_count;
uniform int u_event_places;
uniform int u_first_event_place;
uniform int u_words_per_event;
uniform int u_mask_words;
uniform int u_channels;
uniform int u_row_count;
uniform uint u_last_sample;
uniform int u_last_place;
uniform int u_view_samples;
uniform int u_width;
uniform int u_first_column;
uniform int u_is_sweeping;
uniform int u_words_per_row;
// place * width / samples, rounded down. The product overflows, but what the estimate is wrong by
// doesn't.
int column_of_place(int place) {
    int column = int(float(place) * float(u_width) / float(u_view_samples));
    int rest = place * u_width - column * u_view_samples;
    if (rest < 0) --column;
    if (rest >= u_view_samples) ++column;
    return min(column, u_width - 1);
}
void mark(int row, int column) {
    atomicOr(tick_bits[row * u_words_per_row + column / 32], 1u << (column % 32));
}
void main() {
    int event_index = int(gl_GlobalInvocationID.x);
    if (event_index >= u_event_count) return;
    int event_start = ((u_first_event_place + event_index) % u_event_places) * u_words_per_event;
    uint age = u_last_sample - event_words[event_start];
    if (age >= uint(u_view_samples)) return;
    int place = u_last_place - int(age);
    if (place < 0) place += u_view_samples;
    int column = column_of_place(place) - u_first_column;
    if (column < 0) column += u_width;
    if (u_is_sweeping == 0 && column == u_width - 1 && int(age) >= u_view_samples / 2) return;
    if (u_mask_words == 0) {
        if (int(gl_GlobalInvocationID.y) < u_row_count) mark(int(gl_GlobalInvocationID.y), column);
        return;
    }
    int word_index = int(gl_GlobalInvocationID.y);
    uint word = event_words[event_start + 2 + word_index];
    while (word != 0u) {
        int bit = findLSB(word);
        word &= word - 1u;
        int channel = word_index * 32 + bit;
        if (channel < u_channels && rows_of_channels[channel] >= 0) {
            mark(rows_of_channels[channel], column);
        }
    }
}
)glsl";

inline constexpr const char* TICK_FRAGMENT_SHADER = R"glsl(
layout(std430, binding = 1) readonly buffer Ticks { uint tick_bits[]; };
uniform int u_width;
uniform int u_words_per_row;
uniform vec4 u_colour;
in vec2 place_in_row;
flat in int row;
out vec4 fragment_colour;
bool has_tick(int column) {
    return column >= 0 && (tick_bits[row * u_words_per_row + column / 32] >> (column % 32) & 1u) != 0u;
}
void main() {
    int column = clamp(int(place_in_row.x), 0, u_width - 1);
    // Two pixels wide.
    if (!has_tick(column) && !has_tick(column - 1)) discard;
    fragment_colour = u_colour;
}
)glsl";

// Draws a tick for each event that is in view, as high as the row it is in. The GPU finds the
// places, so many events cost the CPU no more than a few.
class TickRenderer {
public:
    TickRenderer()
        : mark_program_({SHADER_VERSION, MARK_TICKS_SHADER}),
          draw_program_(DrawingShaders{
              .vertex = {SHADER_VERSION, WINDOW_SHADER_PART, ROW_VERTEX_SHADER},
              .fragment = {SHADER_VERSION, TICK_FRAGMENT_SHADER},
          }) {
        glGenVertexArrays(1, &empty_vertex_array_);
    }
    ~TickRenderer() { glDeleteVertexArrays(1, &empty_vertex_array_); }

    TickRenderer(const TickRenderer&) = delete;
    TickRenderer& operator=(const TickRenderer&) = delete;
    TickRenderer(TickRenderer&&) = delete;
    TickRenderer& operator=(TickRenderer&&) = delete;

    struct View {
        SamplesInView samples;
        // Of the rows, from the top. Of events that name no channel every row gets every tick.
        std::span<const int> channels;
        RowsOnScreen rows;
        ImVec4 colour;
    };

    void draw(ImDrawList* draw_list, EventHistory& events, const View& view) {
        rows_ = view.rows;
        colour_ = view.colour;
        MarkedView wanted{
            .samples = view.samples,
            .channels = {view.channels.begin(), view.channels.end()},
            .first_event = events.first_number(),
            .end_event = events.end_number(),
        };
        if (!mark_program_.is_usable() || !draw_program_.is_usable() || wanted.channels.empty()) {
            marked_view_.reset();
            return;
        }
        if (marked_view_ != wanted) {
            mark_ticks(events, wanted);
            marked_view_ = std::move(wanted);
        }
        draw_list->AddCallback(&TickRenderer::draw_callback, this);
        // ImGui defines this sentinel as an int-to-pointer cast
        // NOLINTNEXTLINE(performance-no-int-to-ptr)
        draw_list->AddCallback(ImDrawCallback_ResetRenderState, nullptr);
    }

    // How many ticks were drawn last, one for all events of a row that lie in one column. It waits
    // for the GPU: only for tests.
    [[nodiscard]] std::size_t tick_count() const {
        if (!marked_view_.has_value()) {
            return 0;
        }
        std::vector<std::uint32_t> words(marked_view_->channels.size() *
                                         words_per_row(*marked_view_));
        ticks_.read(0, std::span(words));
        std::size_t count = 0;
        for (const std::uint32_t word : words) {
            count += static_cast<std::size_t>(std::popcount(word));
        }
        return count;
    }

private:
    // What the ticks on the GPU were marked from. While it stays the same, nothing is marked again.
    struct MarkedView {
        SamplesInView samples;
        std::vector<int> channels;
        std::uint64_t first_event = 0;
        std::uint64_t end_event = 0;
        bool operator==(const MarkedView&) const = default;
    };

    GpuProgram mark_program_;
    GpuProgram draw_program_;
    GpuBuffer ticks_;
    GpuBuffer rows_of_channels_;
    GLuint empty_vertex_array_ = 0;
    std::optional<MarkedView> marked_view_;
    RowsOnScreen rows_;
    ImVec4 colour_;

    [[nodiscard]] static std::size_t words_per_row(const MarkedView& view) {
        constexpr std::size_t columns_per_word = 32;
        return (static_cast<std::size_t>(view.samples.width) + columns_per_word - 1) /
               columns_per_word;
    }

    void mark_ticks(EventHistory& events, const MarkedView& view) {
        const SamplesInView& samples = view.samples;
        const std::size_t row_count = view.channels.size();
        static_cast<void>(
            ticks_.make_room_for(row_count * words_per_row(view) * sizeof(std::uint32_t)));
        ticks_.fill_with_zero_words();
        const EventHistory::OnGpu on_gpu = events.bring_to_gpu(0);
        if (events.count() == 0) {
            return;
        }
        std::vector<int> rows_of_channels(std::max<std::size_t>(events.channels(), 1), -1);
        if (events.channels() > 0) {
            for (std::size_t row = 0; row < row_count; ++row) {
                const auto channel = static_cast<std::size_t>(view.channels[row]);
                if (channel < rows_of_channels.size()) {
                    rows_of_channels[channel] = static_cast<int>(row);
                }
            }
        }
        static_cast<void>(
            rows_of_channels_.make_room_for(std::span(rows_of_channels).size_bytes()));
        rows_of_channels_.write(0, std::as_bytes(std::span(rows_of_channels)));
        mark_program_.set_int("u_event_count", events.count());
        mark_program_.set_int("u_event_places", on_gpu.place_count);
        mark_program_.set_int("u_first_event_place", on_gpu.first_place);
        mark_program_.set_int("u_words_per_event", on_gpu.words_per_event);
        mark_program_.set_int("u_mask_words", on_gpu.mask_words);
        mark_program_.set_int("u_channels", events.channels());
        mark_program_.set_int("u_row_count", row_count);
        mark_program_.set_word("u_last_sample", samples.last_sample);
        mark_program_.set_int("u_last_place", samples.last_sample % samples.sample_count);
        mark_program_.set_int("u_view_samples", samples.sample_count);
        mark_program_.set_int("u_width", samples.width);
        mark_program_.set_int("u_first_column", ViewColumns(samples).first_on_screen());
        mark_program_.set_int("u_is_sweeping", samples.is_sweeping ? 1 : 0);
        mark_program_.set_int("u_words_per_row", words_per_row(view));
        mark_program_.use();
        ticks_.bind_to(1);
        rows_of_channels_.bind_to(2);
        const std::size_t runs_per_event = on_gpu.mask_words == 0 ? row_count : on_gpu.mask_words;
        glDispatchCompute(groups_of_64(events.count()), static_cast<GLuint>(runs_per_event), 1);
        // Read by the drawing, and emptied by the GPU's clearing before they are marked again.
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    }

    static void draw_callback(const ImDrawList* /*parent_list*/, const ImDrawCmd* command) {
        static_cast<TickRenderer*>(command->UserCallbackData)->draw_rows(command->ClipRect);
    }

    void draw_rows(const ImVec4& clip) const {
        if (!marked_view_.has_value()) {
            return;
        }
        clip_as_imgui(clip);
        draw_program_.set_int("u_width", marked_view_->samples.width);
        draw_program_.set_int("u_words_per_row", words_per_row(*marked_view_));
        draw_program_.set_float("u_row_height", rows_.row_height);
        draw_program_.set_pair("u_origin", rows_.origin);
        draw_program_.set_float("u_row_pitch", rows_.row_pitch);
        draw_program_.set_colour("u_colour", colour_);
        set_window_of(draw_program_);
        draw_program_.use();
        ticks_.bind_to(1);
        glBindVertexArray(empty_vertex_array_);
        constexpr GLsizei corners_per_row = 6;
        glDrawArraysInstanced(GL_TRIANGLES, 0, corners_per_row,
                              static_cast<GLsizei>(marked_view_->channels.size()));
    }
};
