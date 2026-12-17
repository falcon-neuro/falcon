#pragma once
#include <cstddef>
#include <optional>
#include <span>
#include <vector>
#include "glad/gl.h"

// A piece of the GPU's memory that shaders read and write.
class GpuBuffer {
public:
    GpuBuffer() { glGenBuffers(1, &name_); }
    ~GpuBuffer() { glDeleteBuffers(1, &name_); }

    GpuBuffer(const GpuBuffer&) = delete;
    GpuBuffer& operator=(const GpuBuffer&) = delete;
    GpuBuffer(GpuBuffer&&) = delete;
    GpuBuffer& operator=(GpuBuffer&&) = delete;

    [[nodiscard]] GLuint name() const { return name_; }
    [[nodiscard]] std::size_t byte_count() const { return byte_count_; }

    // Gives it this size, and forgets what it held. Returns false where the GPU lacks the memory.
    [[nodiscard]] bool allocate(std::size_t byte_count) {
        forget_gl_errors();
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, name_);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(byte_count), nullptr,
                     GL_DYNAMIC_DRAW);
        const bool has_memory = glGetError() == GL_NO_ERROR;
        byte_count_ = has_memory ? byte_count : 0;
        return has_memory;
    }

    // Has room for this many bytes afterwards. Says whether it was made anew, so that it holds
    // nothing any more.
    bool make_room_for(std::size_t byte_count) {
        if (byte_count <= byte_count_) {
            return false;
        }
        static_cast<void>(allocate(byte_count));
        return true;
    }

    void write(std::size_t first_byte, std::span<const std::byte> bytes) const {
        if (bytes.empty()) {
            return;
        }
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, name_);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, static_cast<GLintptr>(first_byte),
                        static_cast<GLsizeiptr>(bytes.size()), bytes.data());
    }

    void fill_with(float value) const {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, name_);
        glClearBufferData(GL_SHADER_STORAGE_BUFFER, GL_R32F, GL_RED, GL_FLOAT, &value);
    }

    struct Floats {
        std::size_t first = 0;
        std::size_t count = 0;
    };
    void fill_with(float value, Floats where) const {
        if (where.count == 0) {
            return;
        }
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, name_);
        glClearBufferSubData(
            GL_SHADER_STORAGE_BUFFER, GL_R32F, static_cast<GLintptr>(where.first * sizeof(float)),
            static_cast<GLsizeiptr>(where.count * sizeof(float)), GL_RED, GL_FLOAT, &value);
    }

    void fill_with_zero_words() const {
        constexpr GLuint zero = 0;
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, name_);
        glClearBufferData(GL_SHADER_STORAGE_BUFFER, GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT,
                          &zero);
    }

    // Copies from it what `values` has room for. It waits for the GPU, which a picture that moves
    // can't afford.
    template <typename Value>
    void read(std::size_t first_byte, std::span<Value> values) const {
        if (values.empty()) {
            return;
        }
        glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, name_);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, static_cast<GLintptr>(first_byte),
                           static_cast<GLsizeiptr>(values.size_bytes()), values.data());
    }

    void bind_to(GLuint binding) const {
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, binding, name_);
    }

private:
    GLuint name_ = 0;
    std::size_t byte_count_ = 0;

    // So that the next glGetError() tells of what is called after this.
    static void forget_gl_errors() {
        constexpr int most_errors_kept = 16;
        for (int error_count = 0; error_count < most_errors_kept; ++error_count) {
            if (glGetError() == GL_NO_ERROR) {
                return;
            }
        }
    }
};

// Numbers that a shader works out for the CPU. They are read once the GPU is done with them, so
// that no frame waits for it.
class GpuAnswer {
public:
    explicit GpuAnswer(std::size_t number_count) : number_count_(number_count) {
        static_cast<void>(buffer_.allocate(number_count * sizeof(float)));
    }
    ~GpuAnswer() { glDeleteSync(fence_); }

    GpuAnswer(const GpuAnswer&) = delete;
    GpuAnswer& operator=(const GpuAnswer&) = delete;
    GpuAnswer(GpuAnswer&&) = delete;
    GpuAnswer& operator=(GpuAnswer&&) = delete;

    [[nodiscard]] const GpuBuffer& buffer() const { return buffer_; }

    // Whether the shader was started and its numbers weren't taken yet. It must not be started
    // again before they are.
    [[nodiscard]] bool is_awaited() const { return fence_ != nullptr; }

    // Called once the shader that writes the numbers is started.
    void await() { fence_ = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0); }

    // The numbers, once; none while the GPU still works on them.
    [[nodiscard]] std::optional<std::vector<float>> take() {
        if (fence_ == nullptr) {
            return std::nullopt;
        }
        const GLenum outcome = glClientWaitSync(fence_, GL_SYNC_FLUSH_COMMANDS_BIT, 0);
        if (outcome == GL_TIMEOUT_EXPIRED) {
            return std::nullopt;
        }
        glDeleteSync(fence_);
        fence_ = nullptr;
        std::vector<float> numbers(number_count_);
        buffer_.read(0, std::span(numbers));
        return numbers;
    }

private:
    std::size_t number_count_;
    GpuBuffer buffer_;
    GLsync fence_ = nullptr;
};
