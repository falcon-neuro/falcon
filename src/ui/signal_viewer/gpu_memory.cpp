#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <fstream>
#include <string>
#include <string_view>
#include "glad/gl.h"

// What the GPU's driver says of its memory, through two extensions. glad loads neither, so their
// names are written here, without the GL_ that a glad which loads them would define.
inline constexpr GLenum NVX_DEDICATED_VIDEO_MEMORY = 0x9047;          // GL_NVX_gpu_memory_info
inline constexpr GLenum NVX_CURRENT_AVAILABLE_VIDEO_MEMORY = 0x9049;  // GL_NVX_gpu_memory_info
inline constexpr GLenum ATI_VERTEX_BUFFER_FREE_MEMORY = 0x87FB;       // GL_ATI_meminfo

[[nodiscard]] inline bool has_gl_extension(std::string_view name) {
    GLint extension_count = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &extension_count);
    for (GLint extension_index = 0; extension_index < extension_count; ++extension_index) {
        const GLubyte* const extension =
            glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(extension_index));
        if (extension != nullptr && name == reinterpret_cast<const char*>(extension)) {
            return true;
        }
    }
    return false;
}

// The computer's memory that programs can still take, or 0 where Linux doesn't say.
[[nodiscard]] inline std::size_t free_main_memory_kilobytes() {
    std::ifstream file("/proc/meminfo");
    std::string name;
    std::size_t kilobytes = 0;
    std::string unit;
    while (file >> name >> kilobytes) {
        if (name == "MemAvailable:") {
            return kilobytes;
        }
        std::getline(file, unit);
    }
    return 0;
}

// The memory that is free now for what the GPU draws from. Of a graphics card, that is its own. A
// GPU built into the CPU has a small part of the computer's memory set aside for it and takes
// more from the rest, which is as fast.
[[nodiscard]] inline std::size_t free_gpu_memory_bytes() {
    constexpr std::size_t bytes_per_kilobyte = 1024;
    // Any GPU of a machine fit for Falcon has this much where its driver doesn't say.
    constexpr std::size_t assumed_free_kilobytes = std::size_t{512} * 1024;
    constexpr GLint least_of_a_graphics_card_kilobytes = 2 * 1024 * 1024;
    const bool has_nvx = has_gl_extension("GL_NVX_gpu_memory_info");
    GLint own_kilobytes = least_of_a_graphics_card_kilobytes;
    GLint free_kilobytes = 0;
    if (has_nvx) {
        glGetIntegerv(NVX_DEDICATED_VIDEO_MEMORY, &own_kilobytes);
        glGetIntegerv(NVX_CURRENT_AVAILABLE_VIDEO_MEMORY, &free_kilobytes);
    }
    if (has_gl_extension("GL_ATI_meminfo")) {
        // The GPU's own free memory and its largest block, then both of the memory it shares with
        // the CPU.
        std::array<GLint, 4> free_memory{};
        glGetIntegerv(ATI_VERTEX_BUFFER_FREE_MEMORY, free_memory.data());
        free_kilobytes = free_memory[0];
        if (own_kilobytes < least_of_a_graphics_card_kilobytes) {
            const std::size_t free_shared_kilobytes =
                static_cast<std::size_t>(std::max(free_memory[2], 0));
            return std::min(free_shared_kilobytes, free_main_memory_kilobytes()) *
                   bytes_per_kilobyte;
        }
    }
    return (free_kilobytes > 0 ? static_cast<std::size_t>(free_kilobytes)
                               : assumed_free_kilobytes) *
           bytes_per_kilobyte;
}

// The most that one buffer read by a shader may hold.
[[nodiscard]] inline std::size_t largest_shader_buffer_bytes() {
    GLint64 largest_bytes = 0;
    glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &largest_bytes);
    return static_cast<std::size_t>(std::max<GLint64>(largest_bytes, 0));
}
