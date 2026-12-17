#pragma once
#include <algorithm>
#include <cstdint>
#include <optional>

// The samples of a stream that are in view, and how they are laid out.
struct SamplesInView {
    int width = 1;  // pixels
    std::uint64_t sample_count = 1;
    std::uint64_t last_sample = 0;
    // As an oscilloscope does: sample n is drawn at place n modulo the samples in view, over what
    // the sweep before left there. A view that doesn't sweep has its last sample at its right end.
    bool is_sweeping = true;

    bool operator==(const SamplesInView&) const = default;
};

// Which column of pixels shows which samples. Columns are counted in two ways: as the sweep lays
// them out, wherever the view ends, and as they stand on the screen. The two are the same while
// the view sweeps. A view that doesn't is the same columns turned, so that moving it changes only
// the columns that other samples come into.
class ViewColumns {
public:
    explicit ViewColumns(const SamplesInView& view) : view_(view) {
        if (!view_.is_sweeping) {
            const int column_of_last = column_of_place(view_.last_sample % view_.sample_count);
            first_on_screen_ = (column_of_last + 1) % view_.width;
        }
    }

    // The place that the sample after the last one gets, where the oldest in view is.
    [[nodiscard]] std::uint64_t place_after_last() const {
        return (view_.last_sample + 1) % view_.sample_count;
    }

    // The column of the sweep that stands first on the screen.
    [[nodiscard]] int first_on_screen() const { return first_on_screen_; }

    // The sweep's column of a place, the last one for the view's end.
    [[nodiscard]] int column_of_place(std::uint64_t place) const {
        const std::uint64_t column =
            place * static_cast<std::uint64_t>(view_.width) / view_.sample_count;
        return std::min(static_cast<int>(column), view_.width - 1);
    }

    // The sweep's column at a column of the screen.
    [[nodiscard]] int column_at(int screen_column) const {
        return (screen_column + first_on_screen_) % view_.width;
    }

    // The column of the screen that shows a sample; none for a sample outside the view.
    [[nodiscard]] std::optional<int> screen_column_of(std::uint64_t sample) const {
        if (sample > view_.last_sample || view_.last_sample - sample >= view_.sample_count) {
            return std::nullopt;
        }
        const int column = column_of_place(sample % view_.sample_count);
        const int screen_column = (column - first_on_screen_ + view_.width) % view_.width;
        if (has_only_latest(screen_column) &&
            view_.last_sample - sample >= view_.sample_count / 2) {
            return std::nullopt;
        }
        return screen_column;
    }

    // How many samples before the last one in view the sample in the middle of a column of the
    // screen lies.
    [[nodiscard]] std::uint64_t age_at(int screen_column) const {
        const auto width = static_cast<std::uint64_t>(view_.width);
        const auto column = static_cast<std::uint64_t>(column_at(screen_column));
        const std::uint64_t place = ((2 * column) + 1) * view_.sample_count / (2 * width);
        const std::uint64_t last_place = view_.last_sample % view_.sample_count;
        const std::uint64_t age = (last_place + view_.sample_count - place) % view_.sample_count;
        if (view_.is_sweeping) {
            return age;
        }
        if (has_only_latest(screen_column)) {
            return age >= view_.sample_count / 2 ? 0 : age;
        }
        // In a view of fewer samples than columns, those from the last sample to the place after
        // it are empty, and stand before the oldest.
        return age == 0 ? view_.sample_count - 1 : age;
    }

private:
    SamplesInView view_;
    int first_on_screen_ = 0;

    // Whether a column of the screen is the one where the view ends and begins anew. The oldest
    // samples may lie in it too, but it shows the latest alone.
    [[nodiscard]] bool has_only_latest(int screen_column) const {
        return !view_.is_sweeping && screen_column == view_.width - 1;
    }
};
