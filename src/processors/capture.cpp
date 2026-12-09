#pragma once
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <concepts>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <type_traits>
#include <vector>
#include "../core/engine.cpp"

// Capture: writes what all its connections bring, samples and events alike, into one file in the
// run's directory. The file starts with one line of JSON that names each connection and says how
// its records are laid out. Chunks follow, each a u32 for the connection, a u32 for the number of
// records, then that many records of that connection. A sample's record is its number as a u64
// and its channels' values in order as float32. An event's record is the event's bytes as they
// are in memory, and the first line lists the event's fields, each with its name, type, place,
// size and count, so a reader finds them without knowing the event's type. All little-endian.
// Writing to a file can block, so it runs on a core that isn't realtime, behind rings.
//
// Capture also writes every record into a block of shared memory for the UI, in
// /dev/shm/falcon/<pipeline>/<run>/<Capture's name>. The block starts with the file's first line,
// whose format is falcon_shared_capture and whose every slot also gives count_offset,
// records_offset and ring_records. At count_offset lies a u64, the count of the slot's records
// written so far; at records_offset, a ring of its ring_records latest records, record n at place
// n modulo ring_records. Capture writes a record, then raises the count with release order, and
// never waits for the UI: record n is overwritten as record n + ring_records is written, so a
// reader that sees count c after copying record n keeps it only if n + ring_records > c.

// The UI may stall for up to a second without missing a sample.
inline constexpr double SHARED_RING_SECONDS = 1.0;
inline constexpr std::size_t SHARED_RING_EVENTS = 1024;

// SHARED_RING_SECONDS of a stream's samples, rounded up, at least one.
[[nodiscard]] constexpr std::size_t shared_ring_samples(double rate) {
    const double samples = rate * SHARED_RING_SECONDS;
    const auto whole_samples = static_cast<std::size_t>(samples);
    const std::size_t rounded_up_samples =
        static_cast<double>(whole_samples) < samples ? whole_samples + 1 : whole_samples;
    return std::max<std::size_t>(rounded_up_samples, 1);
}

[[nodiscard]] constexpr std::size_t round_up_to_multiple(std::size_t value, std::size_t multiple) {
    return (value + multiple - 1) / multiple * multiple;
}

// How one connection of a Capture is written.
struct CaptureSlotFormat {
    bool is_sample_stream = false;
    int channels = 0;  // of a sample stream
    double rate = 0;   // Hz, of a sample stream
    std::size_t record_bytes = 0;
    std::size_t chunk_records = 0;       // how many records are gathered before they are written
    std::span<const EventField> fields;  // of an event
    std::size_t shared_ring_records = 0;
};

// Defined for each kind of connection a Capture can write.
template <typename Kind>
struct CaptureSlotFormatOf;

template <typename StreamInfoType>
struct CaptureSlotFormatOf<SampleBuffer<StreamInfoType>> {
    // 1024 samples are about 30 ms at 30 kHz: few chunks for a reader to walk through, and little
    // lost if the run is killed.
    static constexpr CaptureSlotFormat value{
        .is_sample_stream = true,
        .channels = StreamInfoType::channels,
        .rate = StreamInfoType::rate,
        .record_bytes =
            sizeof(u64) + (static_cast<std::size_t>(StreamInfoType::channels) * sizeof(float)),
        .chunk_records = 1024,
        .fields = {},
        .shared_ring_records = shared_ring_samples(StreamInfoType::rate),
    };
};

template <std::derived_from<Event> EventType, int Capacity>
struct CaptureSlotFormatOf<EventBuffer<EventType, Capacity>> {
    static_assert(std::is_trivially_copyable_v<EventType>,
                  "an event is written as its bytes, so it must be a plain struct");

    // Events are rare, so a pass's events are written at once, never held back for a full chunk.
    static constexpr CaptureSlotFormat value{
        .is_sample_stream = false,
        .record_bytes = sizeof(EventType),
        .chunk_records = static_cast<std::size_t>(Capacity),
        .fields = EVENT_FIELDS<EventType>,
        .shared_ring_records = SHARED_RING_EVENTS,
    };
};

template <typename Kind>
concept CapturableKind = requires { CaptureSlotFormatOf<Kind>::value; };

// How each slot of a list is written, in the list's order. Defined only for a list whose every
// slot is of a kind a Capture can write.
template <typename SlotList>
struct CaptureSlotFormatsOf;

template <SlotName... names, CapturableKind... Kinds>
struct CaptureSlotFormatsOf<Slots<Slot<names, Kinds>...>> {
    static constexpr std::array<CaptureSlotFormat, sizeof...(Kinds)> value{
        CaptureSlotFormatOf<Kinds>::value...};
};

template <typename SlotList>
concept CapturableSlots = requires { CaptureSlotFormatsOf<SlotList>::value; };

// The UI is another process, which can't share a lock-based atomic.
static_assert(std::atomic_ref<u64>::is_always_lock_free);

// A file in /dev/shm that a processor shares with the UI, mapped while it exists and removed with
// it.
class SharedMemoryBlock {
public:
    SharedMemoryBlock(ProcessorName processor_name, const std::filesystem::path& path,
                      std::size_t byte_count)
        : path_(path.string()) {
        const int descriptor =
            open(path_.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, S_IRUSR | S_IWUSR);
        if (descriptor < 0) {
            fail(processor_name, "can't create {}: {}", path_.c_str(),
                 std::generic_category().message(errno).c_str());
        }
        // tmpfs takes a page only when it is first written, and a full /dev/shm then kills the run
        // with SIGBUS; reserving every page now fails here instead.
        const int reserve_error = posix_fallocate(descriptor, 0, static_cast<off_t>(byte_count));
        void* address = MAP_FAILED;
        int map_error = 0;
        if (reserve_error == 0) {
            // MAP_POPULATE, so that no page fault comes once the run goes on.
            address = mmap(nullptr, byte_count, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE,
                           descriptor, 0);
            map_error = errno;
        }
        static_cast<void>(close(descriptor));
        if (reserve_error != 0 || address == MAP_FAILED) {
            static_cast<void>(unlink(path_.c_str()));
            fail(processor_name, "can't reserve {} bytes of shared memory in {}: {}", byte_count,
                 path_.c_str(),
                 std::generic_category()
                     .message(reserve_error != 0 ? reserve_error : map_error)
                     .c_str());
        }
        bytes_ = {static_cast<std::byte*>(address), byte_count};
    }

    ~SharedMemoryBlock() {
        static_cast<void>(munmap(bytes_.data(), bytes_.size()));
        static_cast<void>(unlink(path_.c_str()));
    }

    SharedMemoryBlock(const SharedMemoryBlock&) = delete;
    SharedMemoryBlock& operator=(const SharedMemoryBlock&) = delete;
    SharedMemoryBlock(SharedMemoryBlock&&) = delete;
    SharedMemoryBlock& operator=(SharedMemoryBlock&&) = delete;

    [[nodiscard]] std::span<std::byte> bytes() const { return bytes_; }

private:
    std::string path_;
    std::span<std::byte> bytes_;
};

struct CaptureOptions {
    /// The name of the file, in the run's directory. A name only, without a folder.
    Str file_name = "recording.bin";
};

/// Writes everything its connections bring, samples and events alike, into one file in the run's
/// directory, to look at after the run. Writing to a file can stall, so it belongs on a core that
/// isn't realtime.
template <CapturableSlots Inputs, CaptureOptions options = CaptureOptions{}>
struct Capture {
    static constexpr std::size_t slot_count = SLOT_NAMES<Inputs>.size();

    static_assert(slot_count > 0, "Capture needs at least one connection");
    static_assert(is_file_name(options.file_name),
                  "file_name is a name inside the run's directory, without a /");

    struct Connections {
        /// Whatever is to be recorded: any number of connections, each bringing samples or events.
        /// Of an event, every field is written. The file calls each one by its connection's name.
        InputSlots<Inputs> inputs;
    };

    explicit Capture(ProcessorName processor_name)
        : name(processor_name, this),
          shared_block_(processor_name, shared_memory_path(processor_name),
                        shared_layout_.total_bytes) {
        for (std::size_t slot_index = 0; slot_index < slot_count; ++slot_index) {
            const CaptureSlotFormat& format = slot_formats[slot_index];
            slots_[slot_index].staged_records.resize(format.chunk_records * format.record_bytes);
        }
        path_ = (run_directory() / options.file_name.c_str()).string();
        file_ = create_file(name, path_);
        const std::string file_line = description({});
        if (std::fwrite(file_line.data(), 1, file_line.size(), file_.get()) != file_line.size()) {
            fail(name, "can't write to {}: {}", path_.c_str(),
                 std::system_category().message(errno).c_str());
        }
        const std::string shared_line = description(shared_layout_.rings);
        if (shared_line.size() > shared_layout_.rings[0].count_offset) {
            throw std::logic_error("the shared block's first line overlaps its counts");
        }
        std::memcpy(shared_block_.bytes().data(), shared_line.data(), shared_line.size());
        log(name, "recording {} connections to {}", slot_count, path_.c_str());
    }

    // A destructor must not throw, so a failure to write the last records is warned.
    ~Capture() {
        bool is_complete = true;
        for (std::size_t slot_index = 0; slot_index < slot_count; ++slot_index) {
            is_complete = write_chunk(slot_index) && is_complete;
        }
        is_complete = std::fclose(file_.release()) == 0 && is_complete;
        if (!is_complete) {
            warn(name, "can't finish writing {}, which may lack its last records", path_.c_str());
            return;
        }
        for (std::size_t slot_index = 0; slot_index < slot_count; ++slot_index) {
            log(name, "recorded {} records of {} to {}", slots_[slot_index].recorded_count,
                SLOT_NAMES<Inputs>[slot_index].c_str(), path_.c_str());
        }
    }

    Capture(const Capture&) = delete;
    Capture& operator=(const Capture&) = delete;
    Capture(Capture&&) = delete;
    Capture& operator=(Capture&&) = delete;

    RegisteredName name;

    void process(Connections connections) {
        std::size_t slot_index = 0;
        template for (const auto& input : connections.inputs) {
            stage(slot_index, input);
            ++slot_index;
        }
    }

private:
    struct FileCloser {
        void operator()(std::FILE* file) const noexcept { static_cast<void>(std::fclose(file)); }
    };

    // The records of one connection that wait to be written as its next chunk.
    struct StagedSlot {
        std::vector<std::byte> staged_records;
        std::size_t staged_count = 0;
        u64 recorded_count = 0;
    };

    // Where one connection's ring lies in the shared block, in bytes from the block's start.
    struct SharedRing {
        std::size_t count_offset = 0;
        std::size_t records_offset = 0;
    };

    struct SharedLayout {
        std::array<SharedRing, slot_count> rings{};
        std::size_t total_bytes = 0;
    };

    static constexpr std::array<CaptureSlotFormat, slot_count> slot_formats =
        CaptureSlotFormatsOf<Inputs>::value;

    std::array<StagedSlot, slot_count> slots_;
    std::string path_;
    std::unique_ptr<std::FILE, FileCloser> file_;
    // Before shared_block_, whose size it gives.
    const SharedLayout shared_layout_ = lay_out_shared_block();
    SharedMemoryBlock shared_block_;

    // The first line, then each count on a line of its own, then each ring, all starting
    // BYTES_BETWEEN_CORES apart.
    [[nodiscard]] static SharedLayout lay_out_shared_block() {
        SharedLayout layout;
        // The line's length doesn't depend on the offsets in it, so it is measured with zeros.
        std::size_t offset =
            round_up_to_multiple(description(layout.rings).size(), BYTES_BETWEEN_CORES);
        for (SharedRing& ring : layout.rings) {
            ring.count_offset = offset;
            offset += BYTES_BETWEEN_CORES;
        }
        for (std::size_t slot_index = 0; slot_index < slot_count; ++slot_index) {
            const CaptureSlotFormat& format = slot_formats[slot_index];
            layout.rings[slot_index].records_offset = offset;
            offset = round_up_to_multiple(
                offset + (format.shared_ring_records * format.record_bytes), BYTES_BETWEEN_CORES);
        }
        layout.total_bytes = offset;
        return layout;
    }

    // "x" makes fopen fail if the file exists, so a second Capture with the same file name can't
    // overwrite the first's recording.
    [[nodiscard]] static std::unique_ptr<std::FILE, FileCloser> create_file(
        ProcessorName processor_name, const std::string& path) {
        std::FILE* const file = std::fopen(path.c_str(), "wbx");
        if (file == nullptr) {
            fail(processor_name, "can't create {}: {}", path.c_str(),
                 std::system_category().message(errno).c_str());
        }
        return std::unique_ptr<std::FILE, FileCloser>(file);
    }

    // The file's first line, without rings, or the shared block's, with them. A slot's name goes
    // into the JSON as it is: a SlotName holds nothing JSON would escape. An offset is padded with
    // spaces to the width of the largest u64, so that the line's length doesn't depend on the
    // offsets, which depend on it.
    [[nodiscard]] static std::string description(std::span<const SharedRing> shared_rings) {
        const bool is_shared_block = !shared_rings.empty();
        std::string description =
            is_shared_block ? R"({"format": "falcon_shared_capture", "version": 1, "slots": [)"
                            : R"({"format": "falcon_recording", "version": 2, "slots": [)";
        for (std::size_t slot_index = 0; slot_index < slot_count; ++slot_index) {
            const CaptureSlotFormat& format = slot_formats[slot_index];
            const char* const slot_name = SLOT_NAMES<Inputs>[slot_index].c_str();
            if (slot_index > 0) {
                description += ", ";
            }
            if (format.is_sample_stream) {
                description +=
                    std::format(R"({{"name": "{}", "kind": "samples", "channels": {}, "rate": {}, )"
                                R"("record_bytes": {})",
                                slot_name, format.channels, format.rate, format.record_bytes);
            } else {
                description += std::format(
                    R"({{"name": "{}", "kind": "events", "record_bytes": {}, "fields": [)",
                    slot_name, format.record_bytes);
                const char* separator = "";
                for (const EventField& field : format.fields) {
                    description += std::format(
                        R"({}{{"name": "{}", "type": "{}", "offset": {}, "bytes": {}, "count": {}}})",
                        separator, field.name, field_type_name(field.type), field.offset,
                        field.bytes, field.count);
                    separator = ", ";
                }
                description += ']';
            }
            if (is_shared_block) {
                description += std::format(
                    R"(, "count_offset": {:>20}, "records_offset": {:>20}, "ring_records": {})",
                    shared_rings[slot_index].count_offset, shared_rings[slot_index].records_offset,
                    format.shared_ring_records);
            }
            description += '}';
        }
        description += "]}\n";
        return description;
    }

    template <typename StreamInfoType>
    void stage(std::size_t slot_index, const SampleInputBuffer<StreamInfoType>& input) {
        if (input.is_empty()) {
            return;
        }
        alignas(64) std::array<float, StreamInfoType::padded_channels> values{};
        for (int simd_vector_index = 0; simd_vector_index < StreamInfoType::simd_vectors;
             ++simd_vector_index) {
            float* const vector_values = &values[static_cast<std::size_t>(simd_vector_index) *
                                                 static_cast<std::size_t>(FLOATS_PER_SIMD_VECTOR)];
            // auto, not SimdVector: a type that depends on the template keeps the other
            // instruction set's branch from being compiled.
            const auto loaded_values = input.load(simd_vector_index);
            if constexpr (HAS_AVX512) {
                _mm512_store_ps(vector_values, loaded_values);
            } else {
                _mm256_store_ps(vector_values, loaded_values);
            }
        }

        std::byte* const record = next_record(slot_index);
        const u64 sample_number = input.header.sample_number;
        std::memcpy(record, &sample_number, sizeof(sample_number));
        // Only the real channels: padding channels are not part of the stream.
        std::memcpy(record + sizeof(sample_number), values.data(),
                    static_cast<std::size_t>(StreamInfoType::channels) * sizeof(float));
        finish_record(slot_index);
    }

    template <std::derived_from<Event> EventType, int Capacity>
    void stage(std::size_t slot_index, const EventInputBuffer<EventType, Capacity>& input) {
        if (input.is_empty()) {
            return;
        }
        for (const EventType& event : input) {
            std::memcpy(next_record(slot_index), &event, sizeof(EventType));
            finish_record(slot_index);
        }
        write_chunk_or_fail(slot_index);
    }

    [[nodiscard]] std::byte* next_record(std::size_t slot_index) {
        StagedSlot& slot = slots_[slot_index];
        return &slot.staged_records[slot.staged_count * slot_formats[slot_index].record_bytes];
    }

    void finish_record(std::size_t slot_index) {
        share_record(slot_index);
        StagedSlot& slot = slots_[slot_index];
        ++slot.staged_count;
        ++slot.recorded_count;
        if (slot.staged_count == slot_formats[slot_index].chunk_records) {
            write_chunk_or_fail(slot_index);
        }
    }

    // Copies the record being staged into the slot's ring, then raises its count: the UI takes a
    // record only once the count includes it.
    void share_record(std::size_t slot_index) {
        const CaptureSlotFormat& format = slot_formats[slot_index];
        const SharedRing& ring = shared_layout_.rings[slot_index];
        const u64 count = slots_[slot_index].recorded_count;
        std::byte* const block = shared_block_.bytes().data();
        std::memcpy(block + ring.records_offset +
                        ((count % format.shared_ring_records) * format.record_bytes),
                    next_record(slot_index), format.record_bytes);
        std::atomic_ref<u64>(*reinterpret_cast<u64*>(block + ring.count_offset))
            .store(count + 1, std::memory_order_release);
    }

    // Writes a connection's waiting records as one chunk, if it has any. Returns whether the
    // write succeeded.
    [[nodiscard]] bool write_chunk(std::size_t slot_index) {
        StagedSlot& slot = slots_[slot_index];
        if (slot.staged_count == 0) {
            return true;
        }
        const std::array<u32, 2> chunk_header{
            static_cast<u32>(slot_index),
            static_cast<u32>(slot.staged_count),
        };
        const std::size_t byte_count = slot.staged_count * slot_formats[slot_index].record_bytes;
        slot.staged_count = 0;
        return std::fwrite(chunk_header.data(), sizeof(u32), chunk_header.size(), file_.get()) ==
                   chunk_header.size() &&
               std::fwrite(slot.staged_records.data(), 1, byte_count, file_.get()) == byte_count;
    }

    void write_chunk_or_fail(std::size_t slot_index) {
        if (!write_chunk(slot_index)) {
            fail(name, "can't write to {}: {}", path_.c_str(),
                 std::system_category().message(errno).c_str());
        }
    }
};
