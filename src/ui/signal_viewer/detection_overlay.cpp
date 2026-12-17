#pragma once
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>
#include "event_history.cpp"
#include "glad/gl.h"
#include "gpu_buffer.cpp"
#include "shader_programs.cpp"
#include "signal_history.cpp"

// Cuts the samples around each event out of the history. Where they are more than the points that
// are drawn, each two points take in as many samples as the next two, and are the lowest and the
// highest of them, so that no spike gets lost. `means` has the mean of the samples of each point.
inline constexpr const char* CUT_DETECTIONS_SHADER = R"glsl(
layout(local_size_x = 64, local_size_y = 1) in;
layout(std430, binding = 0) readonly buffer EventAges { int event_ages[]; };
layout(std430, binding = 2) writeonly buffer Points { float points[]; };
layout(std430, binding = 3) writeonly buffer Means { float means[]; };
uniform int u_channel;
uniform int u_event_count;
uniform int u_point_count;
uniform int u_window_samples;
uniform int u_samples_before;
void main() {
    int point = int(gl_GlobalInvocationID.x);
    int event = int(gl_GlobalInvocationID.y);
    if (point >= u_point_count || event >= u_event_count) return;
    int first_age = event_ages[event] + u_samples_before;
    int place = event * u_point_count + point;
    if (u_point_count == u_window_samples) {
        float value = value_before_last(u_channel, first_age - point);
        points[place] = value;
        means[place] = value;
        return;
    }
    int pair_count = u_point_count / 2;
    int first = (point / 2) * u_window_samples / pair_count;
    int end = (point / 2 + 1) * u_window_samples / pair_count;
    float lowest = no_sample;
    float highest = -no_sample;
    float sum = 0.0;
    int value_count = 0;
    for (int index = first; index < end; ++index) {
        float value = value_before_last(u_channel, first_age - index);
        if (!is_sample(value)) continue;
        lowest = min(lowest, value);
        highest = max(highest, value);
        sum += value;
        ++value_count;
    }
    points[place] = value_count == 0 ? no_sample : point % 2 == 0 ? lowest : highest;
    means[place] = value_count == 0 ? no_sample : sum / float(value_count);
}
)glsl";

// The mean over the events, which follows the events' own points.
inline constexpr const char* AVERAGE_DETECTIONS_SHADER = R"glsl(
layout(local_size_x = 64, local_size_y = 1) in;
layout(std430, binding = 2) writeonly buffer Points { float points[]; };
layout(std430, binding = 3) readonly buffer Means { float means[]; };
uniform int u_event_count;
uniform int u_point_count;
void main() {
    int point = int(gl_GlobalInvocationID.x);
    if (point >= u_point_count) return;
    float sum = 0.0;
    int value_count = 0;
    for (int event = 0; event < u_event_count; ++event) {
        float value = means[event * u_point_count + point];
        if (value < 3.0e38) {
            sum += value;
            ++value_count;
        }
    }
    points[u_event_count * u_point_count + point] =
        value_count == 0 ? 3.4e38 : sum / float(value_count);
}
)glsl";

// A piece of a line for each two points that follow each other: the strip of pixels between them,
// as high as the line there and a little more. Strips meet but don't overlap, so a line that is
// partly clear has no darker places at its points.
inline constexpr const char* DETECTIONS_VERTEX_SHADER = R"glsl(
layout(std430, binding = 2) readonly buffer Points { float points[]; };
uniform int u_first_line;
uniform int u_point_count;
uniform vec2 u_origin;
uniform vec2 u_size;
uniform float u_microvolts_per_half_height;
uniform float u_half_line_width;
out vec2 pixel;
flat out vec2 line_start;
flat out vec2 line_end;
vec2 pixel_of(int point, float value) {
    return vec2(float(point) / float(u_point_count - 1) * u_size.x,
                0.5 * u_size.y * (1.0 - value / u_microvolts_per_half_height));
}
void main() {
    int point = gl_VertexID / 6;
    vec2 corner = corners[gl_VertexID % 6];
    int line = (u_first_line + gl_InstanceID) * u_point_count;
    float value = points[line + point];
    float value_after = points[line + point + 1];
    if (value >= 3.0e38 || value_after >= 3.0e38) {
        gl_Position = vec4(2.0, 2.0, 0.0, 1.0);
        return;
    }
    line_start = pixel_of(point, value);
    line_end = pixel_of(point + 1, value_after);
    float beyond = u_half_line_width + 1.0;
    pixel = vec2(mix(line_start.x, line_end.x, corner.x),
                 mix(min(line_start.y, line_end.y) - beyond, max(line_start.y, line_end.y) + beyond,
                     corner.y));
    gl_Position = position_of_pixel(u_origin + pixel);
}
)glsl";

inline constexpr const char* DETECTIONS_FRAGMENT_SHADER = R"glsl(
uniform float u_half_line_width;
uniform vec4 u_colour;
in vec2 pixel;
flat in vec2 line_start;
flat in vec2 line_end;
out vec4 fragment_colour;
void main() {
    vec2 along = line_end - line_start;
    float line_height = line_start.y + along.y * (pixel.x - line_start.x) / along.x;
    float distance_to_line = abs(pixel.y - line_height) * along.x / length(along);
    float coverage = clamp(u_half_line_width + 0.5 - distance_to_line, 0.0, 1.0);
    if (coverage <= 0.0) discard;
    fragment_colour = vec4(u_colour.rgb, u_colour.a * coverage);
}
)glsl";

// The signal of one channel around each of its last events, one on top of the other, with their
// mean.
class DetectionOverlay {
public:
    static constexpr std::size_t most_events = 50;

    DetectionOverlay()
        : cut_program_({SHADER_VERSION, HISTORY_SHADER_PART, CUT_DETECTIONS_SHADER}),
          average_program_({SHADER_VERSION, AVERAGE_DETECTIONS_SHADER}),
          draw_program_(DrawingShaders{
              .vertex = {SHADER_VERSION, WINDOW_SHADER_PART, DETECTIONS_VERTEX_SHADER},
              .fragment = {SHADER_VERSION, DETECTIONS_FRAGMENT_SHADER},
          }) {
        glGenVertexArrays(1, &empty_vertex_array_);
        static_cast<void>(event_ages_.allocate(most_events * sizeof(int)));
    }
    ~DetectionOverlay() { glDeleteVertexArrays(1, &empty_vertex_array_); }

    DetectionOverlay(const DetectionOverlay&) = delete;
    DetectionOverlay& operator=(const DetectionOverlay&) = delete;
    DetectionOverlay(DetectionOverlay&&) = delete;
    DetectionOverlay& operator=(DetectionOverlay&&) = delete;

    // The samples shown around an event, which is the one after `samples_before`.
    struct Window {
        std::size_t samples_before = 0;
        std::size_t samples_after = 0;
        bool operator==(const Window&) const = default;
    };

    struct View {
        int channel = 0;
        std::uint64_t samples_back = 0;
        Window window;
        int width = 0;     // pixels
        double now = 0.0;  // seconds
    };

    // Takes the last events whose whole window lies in view or before it, a few times a second.
    void update(const HistoryToRead& history, const EventHistory& events, const View& view) {
        constexpr double seconds_between_updates = 0.1;
        const Cut wanted{
            .channel = view.channel,
            .window = view.window,
            .width = view.width,
            .buffer = history.buffer,
        };
        if (wanted == cut_ && view.now < next_time_) {
            return;
        }
        cut_ = wanted;
        next_time_ = view.now + seconds_between_updates;
        event_count_ = 0;
        const std::uint64_t view_end = history.last_number - view.samples_back;
        const std::uint64_t window_samples =
            view.window.samples_before + view.window.samples_after + 1;
        const std::uint64_t oldest = history.last_number - (history.held_samples - 1);
        if (!is_usable() || view.width < fewest_points || window_samples < 2 ||
            view.samples_back + window_samples > history.held_samples) {
            return;
        }
        const std::vector<std::uint64_t> samples = events.latest_samples({
            .first_sample = oldest + view.window.samples_before,
            .last_sample = view_end - view.window.samples_after,
            .channel = view.channel,
            .most = most_events,
        });
        if (samples.empty()) {
            return;
        }
        std::vector<int> ages;
        ages.reserve(samples.size());
        for (const std::uint64_t sample : samples) {
            ages.push_back(static_cast<int>(history.last_number - sample));
        }
        event_count_ = ages.size();
        event_ages_.write(0, std::as_bytes(std::span(ages)));
        cut_out(history, static_cast<std::size_t>(window_samples));
    }

    // Whether every shader compiled, without which nothing is drawn.
    [[nodiscard]] bool is_usable() const {
        return cut_program_.is_usable() && average_program_.is_usable() &&
               draw_program_.is_usable();
    }

    [[nodiscard]] std::size_t event_count() const { return event_count_; }

    struct Plot {
        ImVec2 top_left;
        ImVec2 size;
        float microvolts_per_half_height = 0.0f;
        ImVec4 event_colour;
        ImVec4 mean_colour;
    };

    void draw(ImDrawList* draw_list, const Plot& plot) {
        if (event_count_ == 0) {
            return;
        }
        plot_ = plot;
        draw_list->AddCallback(&DetectionOverlay::draw_callback, this);
        // ImGui defines this sentinel as an int-to-pointer cast
        // NOLINTNEXTLINE(performance-no-int-to-ptr)
        draw_list->AddCallback(ImDrawCallback_ResetRenderState, nullptr);
    }

    // The mean over the events, point by point. It waits for the GPU: only for tests.
    [[nodiscard]] std::vector<float> mean() const {
        std::vector<float> values(event_count_ == 0 ? 0 : point_count_);
        points_.read(event_count_ * point_count_ * sizeof(float), std::span(values));
        return values;
    }

private:
    static constexpr int fewest_points = 8;

    // What the points on the GPU were cut out for.
    struct Cut {
        int channel = -1;
        Window window;
        int width = 0;
        GLuint buffer = 0;
        bool operator==(const Cut&) const = default;
    };

    GpuProgram cut_program_;
    GpuProgram average_program_;
    GpuProgram draw_program_;
    GpuBuffer event_ages_;
    GpuBuffer points_;
    GpuBuffer means_;
    GLuint empty_vertex_array_ = 0;
    Cut cut_;
    std::size_t event_count_ = 0;
    std::size_t point_count_ = 0;
    double next_time_ = 0.0;
    Plot plot_;

    void cut_out(const HistoryToRead& history, std::size_t window_samples) {
        // At most one for each pixel across, and an even number where they go in pairs.
        const std::size_t most_points = static_cast<std::size_t>(cut_.width) / 2 * 2;
        point_count_ = std::min(window_samples, most_points);
        static_cast<void>(points_.make_room_for((most_events + 1) * point_count_ * sizeof(float)));
        static_cast<void>(means_.make_room_for(most_events * point_count_ * sizeof(float)));
        history.bind_to(cut_program_, 0);
        cut_program_.set_int("u_channel", cut_.channel);
        cut_program_.set_int("u_event_count", event_count_);
        cut_program_.set_int("u_point_count", point_count_);
        cut_program_.set_int("u_window_samples", window_samples);
        cut_program_.set_int("u_samples_before", cut_.window.samples_before);
        cut_program_.use();
        event_ages_.bind_to(0);
        points_.bind_to(2);
        means_.bind_to(3);
        glDispatchCompute(groups_of_64(point_count_), static_cast<GLuint>(event_count_), 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
        average_program_.set_int("u_event_count", event_count_);
        average_program_.set_int("u_point_count", point_count_);
        average_program_.use();
        glDispatchCompute(groups_of_64(point_count_), 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    }

    static void draw_callback(const ImDrawList* /*parent_list*/, const ImDrawCmd* command) {
        static_cast<DetectionOverlay*>(command->UserCallbackData)->draw_lines(command->ClipRect);
    }

    void draw_lines(const ImVec4& clip) const {
        constexpr float half_event_line_width = 0.5f;
        constexpr float half_mean_line_width = 1.25f;
        clip_as_imgui(clip);
        draw_program_.set_int("u_point_count", point_count_);
        draw_program_.set_pair("u_origin", plot_.top_left);
        draw_program_.set_pair("u_size", plot_.size);
        draw_program_.set_float("u_microvolts_per_half_height", plot_.microvolts_per_half_height);
        set_window_of(draw_program_);
        draw_program_.use();
        points_.bind_to(2);
        glBindVertexArray(empty_vertex_array_);
        const auto corner_count = static_cast<GLsizei>(6 * (point_count_ - 1));
        draw_program_.set_int("u_first_line", 0);
        draw_program_.set_float("u_half_line_width", half_event_line_width);
        draw_program_.set_colour("u_colour", plot_.event_colour);
        glDrawArraysInstanced(GL_TRIANGLES, 0, corner_count, static_cast<GLsizei>(event_count_));
        draw_program_.set_int("u_first_line", event_count_);
        draw_program_.set_float("u_half_line_width", half_mean_line_width);
        draw_program_.set_colour("u_colour", plot_.mean_colour);
        glDrawArraysInstanced(GL_TRIANGLES, 0, corner_count, 1);
    }
};
