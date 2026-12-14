#pragma once
#include <immintrin.h>
#include <array>
#include <concepts>
#include <cstddef>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include "logger.cpp"

// Engine, part 1 of 5: the instruction set, stream types, a sample's header and sample buffers.

// --- Instruction set ---

#ifndef __AVX2__
#error "Falcon needs AVX2: compile with -mavx2 or -march=native"
#endif

#ifndef __FMA__
#error "Falcon needs FMA: compile with -mfma or -march=native"
#endif

#ifdef __AVX512F__
inline constexpr bool HAS_AVX512 = true;
#else
inline constexpr bool HAS_AVX512 = false;
#endif

inline constexpr int FLOATS_PER_SIMD_VECTOR = HAS_AVX512 ? 16 : 8;
using SimdVector = std::conditional_t<HAS_AVX512, __m512, __m256>;

// --- String options ---

// A string a template argument can hold: std::string and pointers to string literals can't be one.
struct Str {
    static constexpr std::size_t capacity = 256;  // bytes, the terminating zero included
    std::array<char, capacity> characters{};

    constexpr Str() = default;

    // consteval, so a string longer than 255 characters is a compile error, never cut.
    consteval Str(const char* text) {
        std::size_t length = 0;
        while (text[length] != '\0') {
            if (length + 1 >= capacity) {
                throw std::length_error("a string option holds at most 255 characters");
            }
            characters[length] = text[length];
            ++length;
        }
    }

    [[nodiscard]] constexpr const char* c_str() const { return characters.data(); }
};

// Whether a text ends in this ending, its capitals taken as small letters: a file copied from
// Windows may say .NCS.
[[nodiscard]] constexpr bool has_ending_in_any_case(std::string_view text,
                                                    std::string_view small_letter_ending) {
    if (text.size() < small_letter_ending.size()) {
        return false;
    }
    const std::string_view text_ending = text.substr(text.size() - small_letter_ending.size());
    for (std::size_t index = 0; index < small_letter_ending.size(); ++index) {
        const char character = text_ending[index];
        const char small_character = character >= 'A' && character <= 'Z'
                                         ? static_cast<char>(character - 'A' + 'a')
                                         : character;
        if (small_character != small_letter_ending[index]) {
            return false;
        }
    }
    return true;
}

// The end of a file's name that tells its kind, e.g. the ".ncs" of FilePath<".ncs">.
template <std::size_t SizeWithZero>
struct FileKind {
    std::array<char, SizeWithZero> characters{};

    // No capitals, since a path's capitals are compared as small letters; and no character that
    // could end the kind or the type where the designer reads it back from the type's name.
    // NOLINTNEXTLINE(modernize-avoid-c-arrays)
    consteval FileKind(const char (&text)[SizeWithZero]) {
        if (SizeWithZero < 3 || text[0] != '.') {
            throw std::invalid_argument("a kind of file starts with a dot, e.g. .ncs");
        }
        for (std::size_t index = 0; index < SizeWithZero - 1; ++index) {
            const char character = text[index];
            const bool is_allowed = (character >= 'a' && character <= 'z') ||
                                    (character >= '0' && character <= '9') || character == '.';
            if (!is_allowed) {
                throw std::invalid_argument(
                    "a kind of file holds small letters, digits and dots only, e.g. .ap.bin");
            }
            characters[index] = character;
        }
    }

    [[nodiscard]] constexpr std::string_view view() const {
        return {characters.data(), SizeWithZero - 1};
    }
};

// A file that must exist and that the processor reads, of one of the kinds named, e.g.
// FilePath<".ncs", ".nrd">. The designer offers a picker of files for an option of this type,
// and a plain text field for a Str.
template <FileKind... Kinds>
struct FilePath : Str {
    static_assert(sizeof...(Kinds) > 0,
                  "a FilePath names the kinds of file it takes, e.g. FilePath<\".ncs\">");

    // So that an options struct that leaves its FilePath out doesn't compile with an empty path.
    FilePath() = delete;

    consteval FilePath(const char* text) : Str(text) {
        const std::string_view path = c_str();
        if (path.empty()) {
            throw std::invalid_argument("no file is chosen for this option");
        }
        if (!(has_ending_in_any_case(path, Kinds.view()) || ...)) {
            std::string message = "the file's name must end in";
            bool is_first_kind = true;
            for (const std::string_view kind : {Kinds.view()...}) {
                message += is_first_kind ? " " : " or ";
                message += kind;
                is_first_kind = false;
            }
            throw std::invalid_argument(message + ", in small or capital letters");
        }
    }
};

// A folder that must exist. The designer offers a picker of folders for an option of this type.
struct DirectoryPath : Str {
    using Str::Str;
};

// --- Streams and samples ---

template <int ChannelCount, double SampleRate, typename SampleType>
struct StreamInfo {
    static_assert(ChannelCount > 0);
    static_assert(SampleRate > 0);
    static_assert(std::same_as<SampleType, float>, "only float32 samples are implemented");

    static constexpr int channels = ChannelCount;
    static constexpr double rate = SampleRate;  // Hz
    using ChannelValue = SampleType;
    // 16 floats are one AVX512 vector, so SIMD loops have no leftover channels.
    static constexpr int padded_channels = (ChannelCount + 15) / 16 * 16;
    static constexpr int simd_vectors = padded_channels / FLOATS_PER_SIMD_VECTOR;
};

// Set by the input processor. Other processors pass it on and never make one up.
struct SampleHeader {
    u64 sample_number = 0;     // counted at the input's rate, derived from the device's clock
    u64 device_timestamp = 0;  // in the device's own unit; processors never calculate with it
    u64 arrival_tsc = 0;       // CPU timestamp counter when the sample arrived
    // Samples lost upstream since the start: the input adds those the device skipped, each ring
    // those it dropped. It only grows, so any later header carries every earlier loss; a processor
    // sees one when the count differs from its previous sample's.
    u64 lost_sample_count = 0;
};

template <typename StreamInfoType>
struct SampleWithHeader {
    SampleHeader header;
    alignas(64)
        std::array<typename StreamInfoType::ChannelValue, StreamInfoType::padded_channels> values;
};

template <typename StreamInfoType>
struct SampleRingWriterEnd;
template <typename StreamInfoType, int slot_count>
struct SampleRing;

// 0 or 1 sample. `sample_` points at the buffer's own storage, or at a ring slot, so nothing is
// copied across rings. Only In, Out and rings reach inside, so a processor that holds a buffer
// directly instead of through In or Out can't use it.
template <typename StreamInfoType>
struct SampleBuffer {
    SampleBuffer() = default;

    // A buffer whose sample also goes to other cores, one per ring: when its producer's call
    // returns, the sample is copied into each of these rings.
    template <int... slot_counts>
    explicit SampleBuffer(SampleRing<StreamInfoType, slot_counts>&... rings) {
        (feed(rings), ...);
    }

    // A copy's `sample_` would still point at the original's storage.
    SampleBuffer(const SampleBuffer&) = delete;
    SampleBuffer& operator=(const SampleBuffer&) = delete;

private:
    template <typename Kind>
    friend struct In;
    template <typename Kind>
    friend struct Out;
    template <typename RingStreamInfoType>
    friend struct SampleRingWriterEnd;
    template <typename RingStreamInfoType, int slot_count>
    friend struct SampleRing;

    void feed(SampleRingWriterEnd<StreamInfoType>& ring) {
        ring.join_fed_rings(first_fed_ring_);
        first_fed_ring_ = &ring;
    }

    SampleWithHeader<StreamInfoType> storage_{};
    SampleWithHeader<StreamInfoType>* sample_ = &storage_;
    int count_ = 0;
    SampleRingWriterEnd<StreamInfoType>* first_fed_ring_ = nullptr;
};
