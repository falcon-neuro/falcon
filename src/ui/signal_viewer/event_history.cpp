#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <utility>
#include <vector>
#include "gpu_buffer.cpp"
#include "shared_capture.cpp"

// The events of one connection that its signal's history reaches back to: of each its sample
// number and, where the event names channels, its channel mask. Both the CPU and the GPU hold
// them, in a ring of the same layout: event n is at place n modulo the room there is.
class EventHistory {
public:
    explicit EventHistory(const SharedSlot& slot)
        : sample_number_offset_(slot.sample_number_offset),
          channel_mask_offset_(slot.channel_mask_offset),
          channels_(slot.channels),
          words_per_event_(
              1 + ((slot.channels + CHANNELS_PER_MASK_WORD - 1) / CHANNELS_PER_MASK_WORD)) {
        make_room_for(fewest_places);
    }

    // 0 for events that name none.
    [[nodiscard]] std::size_t channels() const { return channels_; }

    // The events held are those from first_number() to the one before end_number(). An event keeps
    // its number, and none is given twice.
    [[nodiscard]] std::uint64_t first_number() const { return first_number_; }
    [[nodiscard]] std::uint64_t end_number() const { return end_number_; }
    [[nodiscard]] std::size_t count() const {
        return static_cast<std::size_t>(end_number_ - first_number_);
    }

    [[nodiscard]] std::uint64_t sample_of(std::uint64_t number) const {
        return words_[place_of(number) * words_per_event_];
    }

    struct ChannelOfEvent {
        std::uint64_t number = 0;
        int channel = 0;
    };
    // Whether the event names the channel: always, for events that name none.
    [[nodiscard]] bool is_named(const ChannelOfEvent& asked) const {
        if (channels_ == 0) {
            return true;
        }
        const auto bit = static_cast<std::size_t>(asked.channel);
        const std::uint64_t word = words_[(place_of(asked.number) * words_per_event_) + 1 +
                                          (bit / CHANNELS_PER_MASK_WORD)];
        return ((word >> (bit % CHANNELS_PER_MASK_WORD)) & 1U) != 0;
    }

    // Of an event that isn't held, laid out as Capture shares it.
    [[nodiscard]] std::uint64_t sample_in(std::span<const std::byte> record) const {
        std::uint64_t sample = 0;
        std::memcpy(&sample, record.subspan(sample_number_offset_, sizeof(sample)).data(),
                    sizeof(sample));
        return sample;
    }

    // Laid out so too.
    void add(std::span<const std::byte> record) {
        if (count() == place_count_) {
            make_room_for(2 * place_count_);
        }
        const std::span<std::uint64_t> event =
            std::span(words_).subspan(place_of(end_number_) * words_per_event_, words_per_event_);
        event.front() = sample_in(record);
        const std::span<std::uint64_t> mask = event.subspan(1);
        if (!mask.empty()) {
            std::memcpy(mask.data(), record.subspan(channel_mask_offset_, mask.size_bytes()).data(),
                        mask.size_bytes());
        }
        ++end_number_;
    }

    // Drops the events whose samples a history of this length has no more, up to the first that it
    // has.
    struct Reach {
        std::uint64_t last_sample = 0;
        std::uint64_t history_samples = 0;
    };
    void drop_out_of(const Reach& reach) {
        while (first_number_ < end_number_) {
            const std::uint64_t sample = sample_of(first_number_);
            if (sample > reach.last_sample || reach.last_sample - sample < reach.history_samples) {
                return;
            }
            ++first_number_;
        }
    }

    void clear() { first_number_ = end_number_; }

    struct EventsOfChannel {
        std::uint64_t first_sample = 0;
        std::uint64_t last_sample = 0;
        int channel = 0;
        std::size_t most = 0;
    };
    // The samples of the latest events that lie between these two and name this channel, the latest
    // first.
    [[nodiscard]] std::vector<std::uint64_t> latest_samples(const EventsOfChannel& wanted) const {
        std::vector<std::uint64_t> samples;
        for (std::uint64_t end = end_number_; end > first_number_ && samples.size() < wanted.most;
             --end) {
            const std::uint64_t sample = sample_of(end - 1);
            if (sample >= wanted.first_sample && sample <= wanted.last_sample &&
                is_named({.number = end - 1, .channel = wanted.channel})) {
                samples.push_back(sample);
            }
        }
        return samples;
    }

    // The events as the GPU holds them, words of 32 bits: the sample number, the lower word first,
    // then the mask, the lowest channels first.
    struct OnGpu {
        std::size_t place_count = 0;
        std::size_t first_place = 0;
        std::size_t words_per_event = 0;
        std::size_t mask_words = 0;
    };
    // Hands the GPU the events it hasn't got yet.
    OnGpu bring_to_gpu(GLuint binding) {
        const std::uint64_t first_new = std::max(gpu_end_number_, first_number_);
        const auto new_count = static_cast<std::size_t>(end_number_ - first_new);
        const std::size_t first_place = place_of(first_new);
        const std::size_t count_to_end = std::min(new_count, place_count_ - first_place);
        write_places({.first = first_place, .count = count_to_end});
        write_places({.first = 0, .count = new_count - count_to_end});
        gpu_end_number_ = end_number_;
        buffer_.bind_to(binding);
        constexpr std::size_t gpu_words_per_word = 2;
        return {
            .place_count = place_count_,
            .first_place = place_of(first_number_),
            .words_per_event = words_per_event_ * gpu_words_per_word,
            .mask_words = (words_per_event_ - 1) * gpu_words_per_word,
        };
    }

private:
    static constexpr std::size_t fewest_places = 1024;

    std::size_t sample_number_offset_;
    std::size_t channel_mask_offset_;
    std::size_t channels_;
    std::size_t words_per_event_;
    std::size_t place_count_ = 0;
    std::vector<std::uint64_t> words_;
    std::uint64_t first_number_ = 0;
    std::uint64_t end_number_ = 0;
    // The GPU has the events before this one.
    std::uint64_t gpu_end_number_ = 0;
    GpuBuffer buffer_;

    [[nodiscard]] std::size_t place_of(std::uint64_t number) const {
        return static_cast<std::size_t>(number % place_count_);
    }

    void make_room_for(std::size_t place_count) {
        std::vector<std::uint64_t> words(place_count * words_per_event_);
        for (std::uint64_t number = first_number_; number < end_number_; ++number) {
            std::ranges::copy(
                std::span(words_).subspan(place_of(number) * words_per_event_, words_per_event_),
                words.begin() +
                    static_cast<std::ptrdiff_t>(static_cast<std::size_t>(number % place_count) *
                                                words_per_event_));
        }
        words_ = std::move(words);
        place_count_ = place_count;
        static_cast<void>(buffer_.allocate(std::span(words_).size_bytes()));
        gpu_end_number_ = first_number_;
    }

    struct Places {
        std::size_t first = 0;
        std::size_t count = 0;
    };
    void write_places(const Places& places) const {
        const std::size_t first_word = places.first * words_per_event_;
        buffer_.write(
            first_word * sizeof(std::uint64_t),
            std::as_bytes(std::span(words_).subspan(first_word, places.count * words_per_event_)));
    }
};
