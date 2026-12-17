#pragma once
#include <imgui.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <format>
#include <optional>
#include <string>
#include "../common/colours.cpp"
#include "../common/fonts.cpp"
#include "../common/instrument.cpp"
#include "../pipeline_designer/tooltip.cpp"
#include "../ui_driver/ui_driver_targets.cpp"
#include "channel_spectrum.cpp"
#include "detection_overlay.cpp"
#include "viewer_texts.cpp"

// The plots of one channel, in the panel beside the rows.

inline constexpr int PLOT_LABEL_SIZE = 14;

// Where a plot lies, and the drawing it is in.
struct PlotPlace {
    ImDrawList* draw_list = nullptr;
    ImVec2 top_left;
    ImVec2 size;

    [[nodiscard]] float bottom() const { return top_left.y + size.y; }
    [[nodiscard]] float right() const { return top_left.x + size.x; }

    void draw_vertical_line(float across, const ImVec4& colour) const {
        const float left = std::floor(top_left.x + across);
        draw_list->AddRectFilled(ImVec2(left, top_left.y), ImVec2(left + 1.0f, bottom()),
                                 ImGui::GetColorU32(colour));
    }
    void draw_horizontal_line(float down, const ImVec4& colour) const {
        const float top = std::floor(top_left.y + down);
        draw_list->AddRectFilled(ImVec2(top_left.x, top), ImVec2(right(), top + 1.0f),
                                 ImGui::GetColorU32(colour));
    }
};

// Takes the room for a plot and for a line of labels under it, and draws its ground.
[[nodiscard]] inline PlotPlace begin_plot(ImVec2 size) {
    const PlotPlace plot{
        .draw_list = ImGui::GetWindowDrawList(),
        .top_left = ImGui::GetCursorScreenPos(),
        .size = size,
    };
    ImGui::Dummy(ImVec2(size.x, size.y));
    plot.draw_list->AddRectFilled(plot.top_left, ImVec2(plot.right(), plot.bottom()),
                                  ImGui::GetColorU32(CARD_COLOUR));
    return plot;
}

// A label under a plot, centred on a place along it but never past its ends.
inline void draw_label_under(const PlotPlace& plot, float across, const std::string& text) {
    const float text_width = ImGui::CalcTextSize(text.c_str()).x;
    const float left =
        std::clamp(across - (0.5f * text_width), 0.0f, std::max(plot.size.x - text_width, 0.0f));
    plot.draw_list->AddText(ImVec2(plot.top_left.x + left, plot.bottom() + 2.0f),
                            ImGui::GetColorU32(FAINT_TEXT_COLOUR), text.c_str());
}

inline void leave_room_for_labels_under_plot() {
    ImGui::Dummy(ImVec2(0.0f, ImGui::GetFontSize()));
}

// What a plot says in place of its lines, down where no label is.
inline void draw_note_in(const PlotPlace& plot, float across, const char* note) {
    constexpr float height_over_bottom = 24.0f;
    plot.draw_list->AddText(ImVec2(plot.top_left.x + across, plot.bottom() - height_over_bottom),
                            ImGui::GetColorU32(FAINT_TEXT_COLOUR), note);
}

struct SpectrumPlot {
    float width = 0.0f;
    ImVec4 line_colour;
};

// Draws the power at each frequency, both on logarithmic axes. The mouse over it reads it.
class SpectrumDrawing {
public:
    SpectrumDrawing(const Spectrum& spectrum, const SpectrumPlot& look)
        : spectrum_(&spectrum),
          look_(look),
          plot_(begin_plot(ImVec2(look.width, plot_height))),
          is_hovered_(ImGui::IsItemHovered()),
          tens_across_(std::log10(spectrum.hertz.back() / spectrum.hertz.front())) {
        name_last_item_for_ui_driver({"viewer", "spectrum"});
    }

    // `note` is shown in place of the power while none is known.
    void render(const char* note) const {
        push_ui_font(PLOT_LABEL_SIZE, FontStyle::Regular);
        draw_bands();
        draw_frequencies();
        const std::optional<TensOfPower> shown = shown_tens();
        if (shown.has_value()) {
            draw_powers(*shown);
            draw_line(*shown);
        } else {
            constexpr float note_across = 8.0f;
            draw_note_in(plot_, note_across, note);
        }
        pop_ui_font();
        leave_room_for_labels_under_plot();
        if (is_hovered_ && shown.has_value()) {
            render_reading();
        }
    }

private:
    static constexpr float plot_height = 180.0f;

    const Spectrum* spectrum_;
    SpectrumPlot look_;
    PlotPlace plot_;
    bool is_hovered_;
    float tens_across_;

    // The powers of ten, by their exponents, that the plot's bottom and top stand for.
    struct TensOfPower {
        float lowest = 0.0f;
        float highest = 0.0f;

        [[nodiscard]] float down_of(float tens) const {
            return (highest - tens) / (highest - lowest) * plot_height;
        }
    };

    [[nodiscard]] float across_of(float hertz) const {
        return std::log10(hertz / spectrum_->hertz.front()) / tens_across_ * look_.width;
    }

    void draw_bands() const {
        constexpr ImVec4 band_colour{0.929f, 0.890f, 0.784f, 0.60f};
        struct NamedBand {
            const char* name;
            float lowest_hertz;
            float highest_hertz;
        };
        constexpr std::array bands{
            NamedBand{.name = "theta", .lowest_hertz = 4.0f, .highest_hertz = 12.0f},
            NamedBand{.name = "ripples", .lowest_hertz = 100.0f, .highest_hertz = 250.0f},
        };
        for (const NamedBand& band : bands) {
            if (band.highest_hertz >= spectrum_->hertz.back()) {
                continue;
            }
            const float left = plot_.top_left.x + across_of(band.lowest_hertz);
            const float right = plot_.top_left.x + across_of(band.highest_hertz);
            plot_.draw_list->AddRectFilled(ImVec2(left, plot_.top_left.y),
                                           ImVec2(right, plot_.bottom()),
                                           ImGui::GetColorU32(band_colour));
            const float name_width = ImGui::CalcTextSize(band.name).x;
            plot_.draw_list->AddText(
                ImVec2(0.5f * (left + right - name_width), plot_.top_left.y + 2.0f),
                ImGui::GetColorU32(FAINT_TEXT_COLOUR), band.name);
        }
    }

    // A line at 1 Hz, 10 Hz and so on.
    void draw_frequencies() const {
        struct NamedFrequency {
            const char* name;
            float hertz;
        };
        constexpr std::array frequencies{
            NamedFrequency{.name = "1", .hertz = 1.0f},
            NamedFrequency{.name = "10", .hertz = 10.0f},
            NamedFrequency{.name = "100", .hertz = 100.0f},
            NamedFrequency{.name = "1k", .hertz = 1000.0f},
            NamedFrequency{.name = "10k", .hertz = 10000.0f},
        };
        for (const NamedFrequency& frequency : frequencies) {
            if (frequency.hertz <= spectrum_->hertz.back()) {
                const float across = std::max(across_of(frequency.hertz), 0.0f);
                plot_.draw_vertical_line(across, CARD_BORDER_COLOUR);
                draw_label_under(plot_, across, frequency.name);
            }
        }
    }

    // None where no power is known.
    [[nodiscard]] std::optional<TensOfPower> shown_tens() const {
        constexpr float most_tens = 6.0f;
        std::optional<float> lowest_power;
        std::optional<float> highest_power;
        for (const float power : spectrum_->power) {
            if (power > 0.0f) {
                lowest_power = std::min(lowest_power.value_or(power), power);
                highest_power = std::max(highest_power.value_or(power), power);
            }
        }
        if (!lowest_power.has_value() || !highest_power.has_value()) {
            return std::nullopt;
        }
        const float highest = std::ceil(std::log10(*highest_power));
        return TensOfPower{
            .lowest = std::clamp(std::floor(std::log10(*lowest_power)), highest - most_tens,
                                 highest - 1.0f),
            .highest = highest,
        };
    }

    // A line at each power of ten between the plot's bottom and its top.
    void draw_powers(const TensOfPower& shown) const {
        const int line_count = static_cast<int>(shown.highest - shown.lowest) - 1;
        for (int line = 1; line <= line_count; ++line) {
            constexpr float gap_to_left = 4.0f;
            const float tens = shown.highest - static_cast<float>(line);
            const float down = shown.down_of(tens);
            plot_.draw_horizontal_line(down, CARD_BORDER_COLOUR);
            plot_.draw_list->AddText(ImVec2(plot_.top_left.x + gap_to_left,
                                            plot_.top_left.y + down - ImGui::GetFontSize()),
                                     ImGui::GetColorU32(FAINT_TEXT_COLOUR),
                                     number_text(std::pow(10.0f, tens)).c_str());
        }
    }

    // Piece by piece: ImGui thins a line of one piece where it turns back sharply, at each peak.
    void draw_line(const TensOfPower& shown) const {
        constexpr float line_width = 1.5f;
        const ImU32 colour = ImGui::GetColorU32(look_.line_colour);
        std::optional<ImVec2> point_before;
        for (std::size_t index = 0; index < spectrum_->power.size(); ++index) {
            if (spectrum_->power[index] <= 0.0f) {
                point_before.reset();
                continue;
            }
            const float tens = std::max(std::log10(spectrum_->power[index]), shown.lowest);
            const ImVec2 point(plot_.top_left.x + across_of(spectrum_->hertz[index]),
                               plot_.top_left.y + shown.down_of(tens));
            if (point_before.has_value()) {
                plot_.draw_list->AddLine(*point_before, point, colour, line_width);
            }
            point_before = point;
        }
    }

    void render_reading() const {
        const float across =
            std::clamp(ImGui::GetIO().MousePos.x - plot_.top_left.x, 0.0f, look_.width);
        const auto index = static_cast<std::size_t>(
            std::lround(across / look_.width * static_cast<float>(spectrum_->hertz.size() - 1)));
        plot_.draw_vertical_line(across, FAINT_TEXT_COLOUR);
        std::string text = number_text(spectrum_->hertz[index]) + " Hz";
        if (spectrum_->power[index] >= 0.0f) {
            text += "\n" + number_text(spectrum_->power[index]) + " µV²/Hz";
        }
        render_mouse_tooltip(text.c_str());
    }
};

inline void render_spectrum(const ChannelSpectrum& spectrum, const SpectrumPlot& look) {
    SpectrumDrawing(spectrum.spectrum(), look)
        .render(spectrum.is_usable() ? "Not enough signal yet." : "The GPU can't measure it.");
}

// How a plot of detections is drawn, and what it stands for.
struct DetectionPlot {
    float width = 0.0f;
    float microvolts_per_half_height = 0.0f;
    // Around the event.
    float seconds_before = 0.0f;
    float seconds_after = 0.0f;
    ImVec4 trace_colour;
    ImVec4 event_colour;
};

inline constexpr float DETECTION_PLOT_HEIGHT = 200.0f;

// Draws the detections that the overlay was updated with, one on top of the other.
inline void render_detections(DetectionOverlay& overlay, const DetectionPlot& look) {
    constexpr float alpha_of_one_event = 0.25f;
    const PlotPlace plot = begin_plot(ImVec2(look.width, DETECTION_PLOT_HEIGHT));
    push_ui_font(PLOT_LABEL_SIZE, FontStyle::Regular);
    const float across_of_event =
        look.seconds_before / (look.seconds_before + look.seconds_after) * look.width;
    plot.draw_horizontal_line(0.5f * DETECTION_PLOT_HEIGHT, CARD_BORDER_COLOUR);
    plot.draw_vertical_line(across_of_event, look.event_colour);
    if (overlay.event_count() > 0) {
        ImVec4 faint_trace = look.trace_colour;
        faint_trace.w = alpha_of_one_event;
        plot.draw_list->PushClipRect(plot.top_left, ImVec2(plot.right(), plot.bottom()), true);
        overlay.draw(plot.draw_list,
                     {
                         .top_left = plot.top_left,
                         .size = plot.size,
                         .microvolts_per_half_height = look.microvolts_per_half_height,
                         .event_colour = faint_trace,
                         .mean_colour = TEXT_COLOUR,
                     });
        plot.draw_list->PopClipRect();
    } else {
        constexpr float gap_to_event_line = 8.0f;
        draw_note_in(plot, across_of_event + gap_to_event_line,
                     overlay.is_usable() ? "None in view or before." : "The GPU can't draw them.");
    }
    plot.draw_list->AddText(
        ImVec2(plot.top_left.x + 4.0f, plot.top_left.y + 2.0f),
        ImGui::GetColorU32(FAINT_TEXT_COLOUR),
        std::format("±{} µV", number_text(look.microvolts_per_half_height)).c_str());
    draw_label_under(plot, 0.0f, seconds_text(-look.seconds_before));
    draw_label_under(plot, across_of_event, "0");
    draw_label_under(plot, look.width, seconds_text(look.seconds_after));
    pop_ui_font();
    leave_room_for_labels_under_plot();
}
