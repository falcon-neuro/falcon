#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include "glad/gl.h"
#include "imgui.h"
#include "signal_renderer.cpp"

// Draws the channels of one sample stream as Capture shares it, on the GPU: a compute pass puts
// each new record's values into a history per channel, which holds the last history_samples
// samples and is written over from its start again once full, as an oscilloscope sweeps; a second
// pass reduces each column of pixels to its lowest and highest value, drawn as a bar.

// A record is its sample number, two words, then one float per channel.
constexpr const char* SCATTER_RECORDS_SHADER = R"glsl(
#version 460 core
layout(local_size_x = 64, local_size_y = 1) in;
layout(std430, binding = 0) readonly buffer Records { uint record_words[]; };
layout(std430, binding = 1) writeonly buffer History { float history[]; };
uniform int u_record_count;
uniform int u_channels;
uniform int u_history_samples;
uniform int u_write_position;
void main() {
    int record_index = int(gl_GlobalInvocationID.x);
    int channel = int(gl_GlobalInvocationID.y);
    if (record_index >= u_record_count || channel >= u_channels) return;
    int words_per_record = 2 + u_channels;
    float value = uintBitsToFloat(record_words[record_index * words_per_record + 2 + channel]);
    int place = (u_write_position + record_index) % u_history_samples;
    history[channel * u_history_samples + place] = value;
}
)glsl";

// The bar of a column is the pixels between its highest and its lowest value, counted from the
// row's top, a higher value higher up. A few columns after the latest sample stay empty, where
// the sweep is.
constexpr const char* REDUCE_COLUMNS_SHADER = R"glsl(
#version 460 core
layout(local_size_x = 256, local_size_y = 1) in;
layout(std430, binding = 1) readonly buffer History { float history[]; };
layout(std430, binding = 2) writeonly buffer Bars { vec2 bars[]; };
uniform int u_history_samples;
uniform int u_channels;
uniform int u_width;
uniform int u_write_position;
uniform float u_microvolts_per_half_row;
uniform float u_row_height;
void main() {
    int column = int(gl_GlobalInvocationID.x);
    int channel = int(gl_GlobalInvocationID.y);
    if (column >= u_width || channel >= u_channels) return;
    float samples_per_column = float(u_history_samples) / float(u_width);
    int first = clamp(int(float(column) * samples_per_column), 0, u_history_samples - 1);
    int end = clamp(int(float(column + 1) * samples_per_column), first + 1, u_history_samples);
    float lowest = 3.4e38;
    float highest = -3.4e38;
    for (int place = first; place < end; ++place) {
        float value = history[channel * u_history_samples + place];
        lowest = min(lowest, value);
        highest = max(highest, value);
    }
    float half_row = 0.5 * u_row_height;
    float top = clamp(half_row - (highest / u_microvolts_per_half_row * half_row), 0.0, u_row_height - 1.0);
    float bottom = clamp(half_row - (lowest / u_microvolts_per_half_row * half_row), 0.0, u_row_height - 1.0);
    int sweep_column = int(float(u_write_position) / samples_per_column);
    bool is_in_sweep_gap = column >= sweep_column && column < sweep_column + 4;
    bars[channel * u_width + column] = is_in_sweep_gap ? vec2(0.0, -1.0) : vec2(floor(top), floor(bottom));
}
)glsl";

// No vertex buffer: gl_VertexID picks the column and the corner of its bar, gl_InstanceID the
// channel.
constexpr const char* TRACE_VERTEX_SHADER = R"glsl(
#version 460 core
layout(std430, binding = 2) readonly buffer Bars { vec2 bars[]; };
uniform int u_width;
uniform int u_first_channel;
uniform vec2 u_origin;
uniform float u_row_pitch;
uniform vec2 u_display_position;
uniform vec2 u_display_size;
const vec2 corners[6] = vec2[6](vec2(0, 0), vec2(1, 0), vec2(0, 1),
                                vec2(0, 1), vec2(1, 0), vec2(1, 1));
void main() {
    int column = gl_VertexID / 6;
    vec2 corner = corners[gl_VertexID % 6];
    vec2 bar = bars[(u_first_channel + gl_InstanceID) * u_width + column];
    float pixel_x = u_origin.x + float(column) + corner.x;
    float pixel_y = u_origin.y + (float(gl_InstanceID) * u_row_pitch) + mix(bar.x, bar.y + 1.0, corner.y);
    vec2 device = ((vec2(pixel_x, pixel_y) - u_display_position) / u_display_size * 2.0) - 1.0;
    gl_Position = vec4(device.x, -device.y, 0.0, 1.0);
}
)glsl";

constexpr const char* TRACE_FRAGMENT_SHADER = R"glsl(
#version 460 core
uniform vec4 u_colour;
out vec4 fragment_colour;
void main() {
    fragment_colour = u_colour;
}
)glsl";

class TraceRenderer {
public:
    // The widest view, in pixels, that the bars have room for.
    static constexpr int widest_view = 8192;

    // Named, so that a caller can't swap the two.
    struct Stream {
        std::size_t channels = 0;
        // The most records add_records() is given at once.
        std::size_t largest_upload = 0;
    };

    explicit TraceRenderer(Stream stream)
        : channels_(stream.channels),
          largest_upload_(std::max<std::size_t>(stream.largest_upload, 1)) {
        scatter_program_ =
            SignalShaders::compile_shader_program(SCATTER_RECORDS_SHADER, GL_COMPUTE_SHADER);
        reduce_program_ =
            SignalShaders::compile_shader_program(REDUCE_COLUMNS_SHADER, GL_COMPUTE_SHADER);
        draw_program_ = SignalShaders::compile_render_program({
            .vertex = TRACE_VERTEX_SHADER,
            .fragment = TRACE_FRAGMENT_SHADER,
        });
        glGenBuffers(1, &records_buffer_);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, records_buffer_);
        glBufferData(GL_SHADER_STORAGE_BUFFER,
                     static_cast<GLsizeiptr>(largest_upload_ * record_bytes()), nullptr,
                     GL_STREAM_DRAW);
        glGenBuffers(1, &history_buffer_);
        glGenBuffers(1, &bars_buffer_);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, bars_buffer_);
        glBufferData(
            GL_SHADER_STORAGE_BUFFER,
            static_cast<GLsizeiptr>(std::size_t{widest_view} * channels_ * 2 * sizeof(float)),
            nullptr, GL_DYNAMIC_DRAW);
        glGenVertexArrays(1, &empty_vertex_array_);
    }

    ~TraceRenderer() {
        glDeleteBuffers(1, &records_buffer_);
        glDeleteBuffers(1, &history_buffer_);
        glDeleteBuffers(1, &bars_buffer_);
        glDeleteVertexArrays(1, &empty_vertex_array_);
        glDeleteProgram(scatter_program_);
        glDeleteProgram(reduce_program_);
        glDeleteProgram(draw_program_);
    }

    TraceRenderer(const TraceRenderer&) = delete;
    TraceRenderer& operator=(const TraceRenderer&) = delete;
    TraceRenderer(TraceRenderer&&) = delete;
    TraceRenderer& operator=(TraceRenderer&&) = delete;

    // Whether every shader compiled, without which nothing is drawn.
    [[nodiscard]] bool is_usable() const {
        return scatter_program_ != 0 && reduce_program_ != 0 && draw_program_ != 0;
    }

    // Empties the history, which then holds this many samples of each channel.
    void set_history_samples(std::size_t history_samples) {
        history_samples_ = std::max<std::size_t>(history_samples, 1);
        write_position_ = 0;
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, history_buffer_);
        glBufferData(GL_SHADER_STORAGE_BUFFER,
                     static_cast<GLsizeiptr>(channels_ * history_samples_ * sizeof(float)), nullptr,
                     GL_DYNAMIC_DRAW);
        const float zero = 0.0f;
        glClearBufferData(GL_SHADER_STORAGE_BUFFER, GL_R32F, GL_RED, GL_FLOAT, &zero);
    }

    // Records laid out as Capture shares them, one after the other.
    void add_records(std::span<const std::byte> records, std::size_t record_count) {
        if (!is_usable() || history_samples_ == 0 || record_count == 0) {
            return;
        }
        // Only the latest that the history has room for would remain.
        const std::size_t kept_count = std::min({record_count, history_samples_, largest_upload_});
        const std::size_t skipped_count = record_count - kept_count;
        write_position_ = (write_position_ + skipped_count) % history_samples_;
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, records_buffer_);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0,
                        static_cast<GLsizeiptr>(kept_count * record_bytes()),
                        records.subspan(skipped_count * record_bytes()).data());
        glUseProgram(scatter_program_);
        glUniform1i(glGetUniformLocation(scatter_program_, "u_record_count"),
                    static_cast<GLint>(kept_count));
        glUniform1i(glGetUniformLocation(scatter_program_, "u_channels"),
                    static_cast<GLint>(channels_));
        glUniform1i(glGetUniformLocation(scatter_program_, "u_history_samples"),
                    static_cast<GLint>(history_samples_));
        glUniform1i(glGetUniformLocation(scatter_program_, "u_write_position"),
                    static_cast<GLint>(write_position_));
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, records_buffer_);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, history_buffer_);
        constexpr std::size_t records_per_group = 64;
        glDispatchCompute(
            static_cast<GLuint>((kept_count + records_per_group - 1) / records_per_group),
            static_cast<GLuint>(channels_), 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
        write_position_ = (write_position_ + kept_count) % history_samples_;
    }

    // Named, so that a caller can't swap two of them.
    struct View {
        int width = 0;  // pixels
        float row_height = 0.0f;
        // What the distance from a row's middle to its top stands for.
        float microvolts_per_half_row = 0.0f;
    };

    // Reduces the history to one bar per column of the view.
    void reduce(View view) {
        width_ = std::clamp(view.width, 0, widest_view);
        const float microvolts_per_half_row = view.microvolts_per_half_row;
        const float row_height = view.row_height;
        if (!is_usable() || width_ == 0 || history_samples_ == 0) {
            return;
        }
        glUseProgram(reduce_program_);
        glUniform1i(glGetUniformLocation(reduce_program_, "u_history_samples"),
                    static_cast<GLint>(history_samples_));
        glUniform1i(glGetUniformLocation(reduce_program_, "u_channels"),
                    static_cast<GLint>(channels_));
        glUniform1i(glGetUniformLocation(reduce_program_, "u_width"), width_);
        glUniform1i(glGetUniformLocation(reduce_program_, "u_write_position"),
                    static_cast<GLint>(write_position_));
        glUniform1f(glGetUniformLocation(reduce_program_, "u_microvolts_per_half_row"),
                    microvolts_per_half_row);
        glUniform1f(glGetUniformLocation(reduce_program_, "u_row_height"), row_height);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, history_buffer_);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, bars_buffer_);
        constexpr int columns_per_group = 256;
        glDispatchCompute(static_cast<GLuint>((width_ + columns_per_group - 1) / columns_per_group),
                          static_cast<GLuint>(channels_), 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    }

    // Queues the bars of channels first_channel to first_channel + channel_count - 1 into ImGui's
    // drawing, so that they are clipped as the window is; the first row's top left is `origin`.
    void add_draw_callback(ImDrawList* draw_list, int first_channel, int channel_count,
                           ImVec2 origin, float row_pitch, ImVec4 colour) {
        draw_settings_ = {
            .first_channel = first_channel,
            .channel_count = channel_count,
            .origin = origin,
            .row_pitch = row_pitch,
            .colour = colour,
        };
        draw_list->AddCallback(&TraceRenderer::draw_callback, this);
        // ImGui defines this sentinel as an int-to-pointer cast
        // NOLINTNEXTLINE(performance-no-int-to-ptr)
        draw_list->AddCallback(ImDrawCallback_ResetRenderState, nullptr);
    }

private:
    struct DrawSettings {
        int first_channel = 0;
        int channel_count = 0;
        ImVec2 origin;
        float row_pitch = 0.0f;
        ImVec4 colour;
    };

    std::size_t channels_;
    std::size_t largest_upload_;
    std::size_t history_samples_ = 0;
    std::size_t write_position_ = 0;
    int width_ = 0;
    DrawSettings draw_settings_;
    GLuint scatter_program_ = 0;
    GLuint reduce_program_ = 0;
    GLuint draw_program_ = 0;
    GLuint records_buffer_ = 0;
    GLuint history_buffer_ = 0;
    GLuint bars_buffer_ = 0;
    GLuint empty_vertex_array_ = 0;

    [[nodiscard]] std::size_t record_bytes() const {
        return sizeof(std::uint64_t) + (channels_ * sizeof(float));
    }

    static void draw_callback(const ImDrawList* /*parent_list*/, const ImDrawCmd* command) {
        static_cast<TraceRenderer*>(command->UserCallbackData)->draw(command->ClipRect);
    }

    void draw(const ImVec4& clip) const {
        const DrawSettings& settings = draw_settings_;
        if (!is_usable() || settings.channel_count <= 0 || width_ <= 0) {
            return;
        }
        const ImDrawData* const draw_data = ImGui::GetDrawData();
        const ImVec2 position = draw_data->DisplayPos;
        const ImVec2 size = draw_data->DisplaySize;
        const ImVec2 scale = draw_data->FramebufferScale;
        // ImGui's backend keeps the scissor of the command before a callback.
        const float framebuffer_height = size.y * scale.y;
        glScissor(static_cast<GLint>((clip.x - position.x) * scale.x),
                  static_cast<GLint>(framebuffer_height - ((clip.w - position.y) * scale.y)),
                  static_cast<GLsizei>((clip.z - clip.x) * scale.x),
                  static_cast<GLsizei>((clip.w - clip.y) * scale.y));
        glUseProgram(draw_program_);
        glBindVertexArray(empty_vertex_array_);
        glUniform1i(glGetUniformLocation(draw_program_, "u_width"), width_);
        glUniform1i(glGetUniformLocation(draw_program_, "u_first_channel"), settings.first_channel);
        glUniform2f(glGetUniformLocation(draw_program_, "u_origin"), settings.origin.x,
                    settings.origin.y);
        glUniform1f(glGetUniformLocation(draw_program_, "u_row_pitch"), settings.row_pitch);
        glUniform2f(glGetUniformLocation(draw_program_, "u_display_position"), position.x,
                    position.y);
        glUniform2f(glGetUniformLocation(draw_program_, "u_display_size"), size.x, size.y);
        glUniform4f(glGetUniformLocation(draw_program_, "u_colour"), settings.colour.x,
                    settings.colour.y, settings.colour.z, settings.colour.w);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, bars_buffer_);
        glDrawArraysInstanced(GL_TRIANGLES, 0, 6 * width_, settings.channel_count);
    }
};
