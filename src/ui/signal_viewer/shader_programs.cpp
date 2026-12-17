#pragma once
#include <imgui.h>
#include <concepts>
#include <cstddef>
#include <initializer_list>
#include <iostream>
#include <span>
#include <string>
#include <vector>
#include "glad/gl.h"

// The parts of a shader's source, one after the other, so that shaders can share some of them.
using ShaderSource = std::vector<const char*>;

inline constexpr const char* SHADER_VERSION = "#version 460 core\n";

// Named, so that a caller can't swap the two.
struct DrawingShaders {
    ShaderSource vertex;
    ShaderSource fragment;
};

// A program of shaders. One that can't be made isn't usable, and what the GPU's driver says of it
// goes to the standard error.
class GpuProgram {
public:
    explicit GpuProgram(const ShaderSource& compute_shader)
        : name_(linked_program({compiled_shader(compute_shader, GL_COMPUTE_SHADER)})) {}
    explicit GpuProgram(const DrawingShaders& shaders)
        : name_(linked_program({
              compiled_shader(shaders.vertex, GL_VERTEX_SHADER),
              compiled_shader(shaders.fragment, GL_FRAGMENT_SHADER),
          })) {}
    ~GpuProgram() { glDeleteProgram(name_); }

    GpuProgram(const GpuProgram&) = delete;
    GpuProgram& operator=(const GpuProgram&) = delete;
    GpuProgram(GpuProgram&&) = delete;
    GpuProgram& operator=(GpuProgram&&) = delete;

    [[nodiscard]] bool is_usable() const { return name_ != 0; }

    void use() const { glUseProgram(name_); }

    void set_int(const char* uniform, std::integral auto value) const {
        glProgramUniform1i(name_, location_of(uniform), static_cast<GLint>(value));
    }
    // The lower word of a number that may be longer.
    void set_word(const char* uniform, std::unsigned_integral auto value) const {
        glProgramUniform1ui(name_, location_of(uniform), static_cast<GLuint>(value));
    }
    void set_float(const char* uniform, float value) const {
        glProgramUniform1f(name_, location_of(uniform), value);
    }
    void set_pair(const char* uniform, ImVec2 value) const {
        glProgramUniform2f(name_, location_of(uniform), value.x, value.y);
    }
    void set_colour(const char* uniform, const ImVec4& value) const {
        glProgramUniform4f(name_, location_of(uniform), value.x, value.y, value.z, value.w);
    }
    void set_fours(const char* uniform, std::span<const ImVec4> values) const {
        static_assert(sizeof(ImVec4) == 4 * sizeof(float));
        glProgramUniform4fv(name_, location_of(uniform), static_cast<GLsizei>(values.size()),
                            values.empty() ? nullptr : &values.front().x);
    }

private:
    GLuint name_;

    [[nodiscard]] GLint location_of(const char* uniform) const {
        return glGetUniformLocation(name_, uniform);
    }

    // Deletes the shader and returns 0 if it doesn't compile.
    [[nodiscard]] static GLuint compiled_shader(const ShaderSource& source, GLenum type) {
        const GLuint shader = glCreateShader(type);
        glShaderSource(shader, static_cast<GLsizei>(source.size()), source.data(), nullptr);
        glCompileShader(shader);
        GLint is_compiled = GL_FALSE;
        glGetShaderiv(shader, GL_COMPILE_STATUS, &is_compiled);
        if (is_compiled != GL_FALSE) {
            return shader;
        }
        GLint log_length = 0;
        glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &log_length);
        std::string log(static_cast<std::size_t>(log_length), '\0');
        glGetShaderInfoLog(shader, log_length, nullptr, log.data());
        std::cerr << "a shader of the viewer doesn't compile: " << log << "\n";
        glDeleteShader(shader);
        return 0;
    }

    // Takes the shaders, and returns 0 if one of them is missing or they don't link.
    [[nodiscard]] static GLuint linked_program(std::initializer_list<GLuint> shaders) {
        const GLuint program = glCreateProgram();
        bool has_every_shader = true;
        for (const GLuint shader : shaders) {
            if (shader == 0) {
                has_every_shader = false;
                continue;
            }
            glAttachShader(program, shader);
            glDeleteShader(shader);  // it lives on until the program is deleted
        }
        if (!has_every_shader) {
            glDeleteProgram(program);
            return 0;
        }
        glLinkProgram(program);
        GLint is_linked = GL_FALSE;
        glGetProgramiv(program, GL_LINK_STATUS, &is_linked);
        if (is_linked != GL_FALSE) {
            return program;
        }
        GLint log_length = 0;
        glGetProgramiv(program, GL_INFO_LOG_LENGTH, &log_length);
        std::string log(static_cast<std::size_t>(log_length), '\0');
        glGetProgramInfoLog(program, log_length, nullptr, log.data());
        std::cerr << "a shader program of the viewer doesn't link: " << log << "\n";
        glDeleteProgram(program);
        return 0;
    }
};

// The groups of 64 that each compute shader runs in.
[[nodiscard]] inline GLuint groups_of_64(std::size_t item_count) {
    constexpr std::size_t items_per_group = 64;
    return static_cast<GLuint>((item_count + items_per_group - 1) / items_per_group);
}

// Makes ImGui's clip rectangle the GPU's, inside a callback of ImGui's drawing: its backend keeps
// that of the command before.
inline void clip_as_imgui(const ImVec4& clip) {
    const ImDrawData* const draw_data = ImGui::GetDrawData();
    const ImVec2 position = draw_data->DisplayPos;
    const ImVec2 scale = draw_data->FramebufferScale;
    const float framebuffer_height = draw_data->DisplaySize.y * scale.y;
    glScissor(static_cast<GLint>((clip.x - position.x) * scale.x),
              static_cast<GLint>(framebuffer_height - ((clip.w - position.y) * scale.y)),
              static_cast<GLsizei>((clip.z - clip.x) * scale.x),
              static_cast<GLsizei>((clip.w - clip.y) * scale.y));
}

// What a vertex shader needs to place a pixel of the window.
inline constexpr const char* WINDOW_SHADER_PART = R"glsl(
uniform vec2 u_display_position;
uniform vec2 u_display_size;
const vec2 corners[6] = vec2[6](vec2(0, 0), vec2(1, 0), vec2(0, 1),
                                vec2(0, 1), vec2(1, 0), vec2(1, 1));
vec4 position_of_pixel(vec2 pixel) {
    vec2 device = ((pixel - u_display_position) / u_display_size * 2.0) - 1.0;
    return vec4(device.x, -device.y, 0.0, 1.0);
}
)glsl";

inline void set_window_of(const GpuProgram& program) {
    program.set_pair("u_display_position", ImGui::GetDrawData()->DisplayPos);
    program.set_pair("u_display_size", ImGui::GetDrawData()->DisplaySize);
}
