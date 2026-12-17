#pragma once
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "../common/json_reader.cpp"

// One connection of a Capture, as its shared block describes it.
struct SharedSlot {
    std::string name;
    bool is_sample_stream = false;
    std::size_t channels = 0;  // of a sample stream, or of an event's channel mask; 0 without one
    double rate = 0;           // Hz, of a sample stream
    std::size_t sample_number_offset = 0;  // of an event, in its record
    std::size_t channel_mask_offset = 0;   // of an event that has a channel mask, in its record
    std::size_t record_bytes = 0;
    std::size_t count_offset = 0;
    std::size_t records_offset = 0;
    std::size_t ring_records = 0;
};

// A channel mask is u64 words, channel c at bit c % 64 of word c / 64.
inline constexpr std::size_t CHANNELS_PER_MASK_WORD = 64;

// What take_new_records() brought: the records numbered from first_number on, one after the other.
struct NewRecords {
    std::uint64_t first_number = 0;
    std::size_t record_count = 0;
    // Records between the last call and this one that were overwritten before they were read.
    std::uint64_t lost_count = 0;
};

// The block that a Capture of the run that goes on shares, mapped read-only, so that the UI can't
// disturb the run. Its layout is in the first comment of src/processors/capture.cpp.
class SharedCapture {
public:
    // Fails while the block can't be read yet, e.g. while Capture is still writing its first
    // line, as well as for a file that isn't a Capture's block.
    [[nodiscard]] static std::expected<SharedCapture, std::string> open(
        const std::filesystem::path& path) {
        const int descriptor = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (descriptor < 0) {
            return std::unexpected("can't be opened");
        }
        struct stat status{};
        const bool has_status = fstat(descriptor, &status) == 0;
        const auto byte_count = has_status ? static_cast<std::size_t>(status.st_size) : 0;
        void* address = MAP_FAILED;
        if (byte_count > 0) {
            address = mmap(nullptr, byte_count, PROT_READ, MAP_SHARED, descriptor, 0);
        }
        static_cast<void>(close(descriptor));
        if (address == MAP_FAILED) {
            return std::unexpected("is empty, or can't be mapped");
        }
        SharedCapture capture(path.filename().string(),
                              Mapping(static_cast<const std::byte*>(address), Unmapper{byte_count}),
                              byte_count);
        std::optional<std::string> problem = capture.read_description();
        if (problem.has_value()) {
            return std::unexpected(std::move(*problem));
        }
        return capture;
    }

    // The Capture's name in the pipeline.
    [[nodiscard]] const std::string& name() const { return name_; }

    [[nodiscard]] std::span<const SharedSlot> slots() const { return slots_; }

    // How many records the slot has had since the run started.
    [[nodiscard]] std::uint64_t count(std::size_t slot_index) const {
        // The mapping is read-only, which a load never writes to.
        auto* const count_address =
            const_cast<std::uint64_t*>(reinterpret_cast<const std::uint64_t*>(
                mapping_.get() + slots_[slot_index].count_offset));
        return std::atomic_ref<std::uint64_t>(*count_address).load(std::memory_order_acquire);
    }

    // The oldest record of the slot that its ring still holds whole. Record n shares its place with
    // record n + ring_records, which Capture may be writing as long as the count is
    // n + ring_records.
    [[nodiscard]] std::uint64_t oldest_intact_number(std::size_t slot_index) const {
        return oldest_intact_at(count(slot_index), slots_[slot_index].ring_records);
    }

    // The number of the latest sample of a slot of samples; none before the first.
    [[nodiscard]] std::optional<std::uint64_t> last_sample_number(std::size_t slot_index) const {
        const std::uint64_t record_count = count(slot_index);
        if (record_count == 0) {
            return std::nullopt;
        }
        const SharedSlot& slot = slots_[slot_index];
        const std::size_t place = (record_count - 1) % slot.ring_records;
        std::uint64_t sample_number = 0;
        std::memcpy(&sample_number,
                    mapping_.get() + slot.records_offset + (place * slot.record_bytes),
                    sizeof(sample_number));
        return sample_number;
    }

    // Copies into `records` the slot's records from number `next_number` to the latest, and moves
    // `next_number` past them. Capture never waits, so the oldest of them may be overwritten
    // while they are copied: those are dropped and counted as lost, as are records that were
    // overwritten before this call.
    NewRecords take_new_records(std::size_t slot_index, std::uint64_t& next_number,
                                std::vector<std::byte>& records) const {
        const SharedSlot& slot = slots_[slot_index];
        const std::uint64_t ring_records = slot.ring_records;
        const std::uint64_t count_before = count(slot_index);
        records.clear();
        if (count_before <= next_number) {
            return {.first_number = next_number, .record_count = 0, .lost_count = 0};
        }
        const std::uint64_t first_number =
            std::max(next_number, oldest_intact_at(count_before, ring_records));
        const auto copied_count = static_cast<std::size_t>(count_before - first_number);
        records.resize(copied_count * slot.record_bytes);
        const std::size_t first_place = first_number % ring_records;
        const std::size_t count_to_ring_end =
            std::min(copied_count, static_cast<std::size_t>(ring_records) - first_place);
        const std::byte* const ring = mapping_.get() + slot.records_offset;
        std::memcpy(records.data(), ring + (first_place * slot.record_bytes),
                    count_to_ring_end * slot.record_bytes);
        std::memcpy(records.data() + (count_to_ring_end * slot.record_bytes), ring,
                    (copied_count - count_to_ring_end) * slot.record_bytes);
        // The copy above must be done before the count is read again.
        std::atomic_thread_fence(std::memory_order_acquire);
        const std::uint64_t kept_first_number =
            std::min(std::max(first_number, oldest_intact_at(count(slot_index), ring_records)),
                     count_before);
        const auto dropped_count = static_cast<std::size_t>(kept_first_number - first_number);
        records.erase(records.begin(), records.begin() + static_cast<std::ptrdiff_t>(
                                                             dropped_count * slot.record_bytes));
        const std::uint64_t lost_count = kept_first_number - next_number;
        next_number = count_before;
        return {
            .first_number = kept_first_number,
            .record_count = copied_count - dropped_count,
            .lost_count = lost_count,
        };
    }

private:
    struct Unmapper {
        std::size_t byte_count = 0;
        void operator()(const std::byte* address) const noexcept {
            static_cast<void>(munmap(const_cast<std::byte*>(address), byte_count));
        }
    };
    using Mapping = std::unique_ptr<const std::byte, Unmapper>;

    // A line longer than this is no Capture's.
    static constexpr std::size_t longest_description = 1 << 20;

    std::string name_;
    Mapping mapping_;
    std::size_t byte_count_ = 0;
    std::vector<SharedSlot> slots_;

    [[nodiscard]] static std::uint64_t oldest_intact_at(std::uint64_t record_count,
                                                        std::uint64_t ring_records) {
        return record_count >= ring_records ? record_count - ring_records + 1 : 0;
    }

    SharedCapture(std::string name, Mapping mapping, std::size_t byte_count)
        : name_(std::move(name)), mapping_(std::move(mapping)), byte_count_(byte_count) {}

    // Reads the first line into slots_, and checks that every count and ring lies inside the
    // block, past that line. Returns what is wrong, if anything.
    [[nodiscard]] std::optional<std::string> read_description() {
        const std::string_view block(reinterpret_cast<const char*>(mapping_.get()),
                                     std::min(byte_count_, longest_description));
        const std::size_t line_end = block.find('\n');
        if (line_end == std::string_view::npos) {
            return "has no first line yet";
        }
        const std::optional<JsonValue> description = JsonReader::read(block.substr(0, line_end));
        if (!description.has_value()) {
            return "has a first line that isn't JSON";
        }
        const std::string* const format = description->string_member("format");
        const JsonValue* const version = description->member("version");
        if (format == nullptr || *format != "falcon_shared_capture" || version == nullptr ||
            version->as_size() != 1) {
            return "isn't a Capture's block of version 1";
        }
        const JsonValue* const slot_list = description->member("slots");
        if (slot_list == nullptr || slot_list->as_array() == nullptr) {
            return "lists no connections";
        }
        for (const JsonValue& slot_value : *slot_list->as_array()) {
            std::expected<SharedSlot, std::string> slot = read_slot(slot_value, line_end + 1);
            if (!slot.has_value()) {
                return std::move(slot.error());
            }
            slots_.push_back(std::move(*slot));
        }
        return std::nullopt;
    }

    [[nodiscard]] std::expected<SharedSlot, std::string> read_slot(
        const JsonValue& slot_value, std::size_t first_free_byte) const {
        const std::string* const name = slot_value.string_member("name");
        const std::string* const kind = slot_value.string_member("kind");
        if (name == nullptr || kind == nullptr) {
            return std::unexpected("has a connection without a name or a kind");
        }
        SharedSlot slot{.name = *name};
        if (*kind != "samples" && *kind != "events") {
            return std::unexpected(std::format("has {} of an unknown kind", slot.name));
        }
        slot.is_sample_stream = *kind == "samples";
        const auto size_member = [&slot_value](std::string_view member_name) {
            const JsonValue* const member = slot_value.member(member_name);
            return member != nullptr ? member->as_size() : std::nullopt;
        };
        const std::optional<std::size_t> record_bytes = size_member("record_bytes");
        const std::optional<std::size_t> count_offset = size_member("count_offset");
        const std::optional<std::size_t> records_offset = size_member("records_offset");
        const std::optional<std::size_t> ring_records = size_member("ring_records");
        if (!record_bytes.has_value() || !count_offset.has_value() || !records_offset.has_value() ||
            !ring_records.has_value() || *record_bytes == 0 || *ring_records == 0) {
            return std::unexpected(std::format("doesn't say where the ring of {} lies", slot.name));
        }
        slot.record_bytes = *record_bytes;
        slot.count_offset = *count_offset;
        slot.records_offset = *records_offset;
        slot.ring_records = *ring_records;
        if (slot.is_sample_stream) {
            const std::optional<std::size_t> channels = size_member("channels");
            const JsonValue* const rate_value = slot_value.member("rate");
            const std::optional<double> rate =
                rate_value != nullptr ? rate_value->as_double() : std::nullopt;
            if (!channels.has_value() || *channels == 0 || !rate.has_value() || !(*rate > 0) ||
                slot.record_bytes != sizeof(std::uint64_t) + (*channels * sizeof(float))) {
                return std::unexpected(std::format("has samples of {} it can't read", slot.name));
            }
            slot.channels = *channels;
            slot.rate = *rate;
        } else if (!read_event_fields(slot_value, slot)) {
            return std::unexpected(std::format("has events of {} it can't read", slot.name));
        }
        const bool is_count_inside = byte_count_ >= sizeof(std::uint64_t) &&
                                     slot.count_offset >= first_free_byte &&
                                     slot.count_offset % alignof(std::uint64_t) == 0 &&
                                     slot.count_offset <= byte_count_ - sizeof(std::uint64_t);
        const bool is_ring_inside =
            slot.records_offset >= first_free_byte && slot.records_offset <= byte_count_ &&
            slot.ring_records <= (byte_count_ - slot.records_offset) / slot.record_bytes;
        if (!is_count_inside || !is_ring_inside) {
            return std::unexpected(std::format("has the ring of {} outside the block", slot.name));
        }
        return slot;
    }

    // Finds an event's sample number and its channel mask, if it has one. False unless the sample
    // number is there and both lie inside the record.
    [[nodiscard]] static bool read_event_fields(const JsonValue& slot_value, SharedSlot& slot) {
        const JsonValue* const fields = slot_value.member("fields");
        if (fields == nullptr || fields->as_array() == nullptr) {
            return false;
        }
        bool has_sample_number = false;
        for (const JsonValue& field : *fields->as_array()) {
            const std::string* const name = field.string_member("name");
            const std::string* const type = field.string_member("type");
            const JsonValue* const offset_value = field.member("offset");
            const JsonValue* const count_value = field.member("count");
            if (name == nullptr || type == nullptr || offset_value == nullptr ||
                count_value == nullptr) {
                return false;
            }
            const std::optional<std::size_t> offset = offset_value->as_size();
            const std::optional<std::size_t> count = count_value->as_size();
            if (!offset.has_value() || !count.has_value() || *offset > slot.record_bytes) {
                return false;
            }
            const std::size_t words_to_record_end =
                (slot.record_bytes - *offset) / sizeof(std::uint64_t);
            if (*name == "header.sample_number") {
                if (*type != "u64" || words_to_record_end < 1) {
                    return false;
                }
                slot.sample_number_offset = *offset;
                has_sample_number = true;
            } else if (*type == "channel_mask" && slot.channels == 0) {
                if (*count == 0 || *count > words_to_record_end * CHANNELS_PER_MASK_WORD) {
                    return false;
                }
                slot.channel_mask_offset = *offset;
                slot.channels = *count;
            }
        }
        return has_sample_number;
    }
};
