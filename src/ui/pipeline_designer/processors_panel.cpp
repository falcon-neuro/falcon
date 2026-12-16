#pragma once
#include <imgui.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include "../common/colours.cpp"
#include "../common/fonts.cpp"
#include "../common/icons.cpp"
#include "../ui_driver/ui_driver_targets.cpp"
#include "all_processors.cpp"
#include "processor_icons.cpp"
#include "tooltip.cpp"

// What a processor dragged out of the panel carries: its place in ALL_PROCESSORS, a std::size_t.
inline constexpr const char* PROCESSOR_TYPE_PAYLOAD = "falcon_processor_type";

[[nodiscard]] inline const char* port_kind_name(PortKind kind) {
    switch (kind) {
        case PortKind::Samples:
            return "samples";
        case PortKind::Events:
            return "events";
        case PortKind::State:
            return "a state value";
        case PortKind::Any:
            return "samples or events";
    }
    return "";
}

// Lists every processor Falcon was built with, grouped by kind. A processor is dragged from here
// into a core of the pipeline designer.
class ProcessorsPanel {
public:
    // As wide as the card with the longest name needs.
    [[nodiscard]] static float width() {
        push_ui_font(PANEL_TEXT_SIZE, FontStyle::Regular);
        float longest_name = 0.0f;
        for (const ProcessorDescription& processor : ALL_PROCESSORS) {
            longest_name = std::max(longest_name, ImGui::CalcTextSize(processor.name).x);
        }
        const float grip_width = ImGui::CalcTextSize(icon("draggable")).x;
        pop_ui_font();
        const float card_width = text_inset + icon_size + gap_after_icon + longest_name +
                                 gap_before_grip + grip_width + text_inset;
        return card_width + (ImGui::GetStyle().WindowPadding.x * 2.0f);
    }

    static void render() {
        push_ui_font(PANEL_TEXT_SIZE, FontStyle::Regular);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                            ImVec2(ImGui::GetStyle().ItemSpacing.x, gap_between_rows));
        render_title();
        render_group("Inputs", ProcessorKind::Input);
        render_group("Operators", ProcessorKind::Operator);
        render_group("Outputs", ProcessorKind::Output);
        ImGui::PopStyleVar();
        pop_ui_font();
    }

private:
    static constexpr ImVec4 faint_colour{0.431f, 0.396f, 0.341f, 1.0f};
    static constexpr ImVec4 hovered_row_colour{0.902f, 0.957f, 0.937f, 1.0f};
    static constexpr ImVec4 pressed_row_colour{0.839f, 0.918f, 0.886f, 1.0f};
    static constexpr float row_rounding = 6.0f;
    static constexpr float row_border_width = 1.0f;
    static constexpr float row_height = 30.0f;
    static constexpr float gap_between_rows = 5.0f;
    // How far right of the panel's padding the titles and the processors' icons start, so that a
    // card has room left of its icon.
    static constexpr float text_inset = 6.0f;
    // An icon is shown in the size of the grid it is drawn on, where its strokes are sharpest.
    static constexpr float icon_size = 24.0f;
    static constexpr float gap_after_icon = 8.0f;
    // Wider than a scrollbar, which takes its room from the cards in a low window: the longest
    // name then still ends left of the grip.
    static constexpr float gap_before_grip = 16.0f;
    static constexpr float gap_above_group = 14.0f;
    static constexpr float half = 0.5f;

    static void move_cursor_to_text_inset() {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + text_inset);
    }

    // The panel's name and, fainter, how many processors Falcon was built with.
    static void render_title() {
        constexpr float gap_before_count = 8.0f;
        move_cursor_to_text_inset();
        render_styled_text("Processors", PANEL_TEXT_SIZE, FontStyle::Bold, TEXT_COLOUR);
        ImGui::SameLine(0.0f, gap_before_count);
        const std::string count = std::format("{}", ALL_PROCESSORS.size());
        render_styled_text(count.c_str(), PANEL_TEXT_SIZE, FontStyle::Regular, faint_colour);
    }

    // The processors of one kind under its title, or nothing when Falcon has none of that kind.
    static void render_group(const char* title, ProcessorKind kind) {
        bool is_title_shown = false;
        for (std::size_t processor_index = 0; processor_index < ALL_PROCESSORS.size();
             ++processor_index) {
            const ProcessorDescription& processor = ALL_PROCESSORS.at(processor_index);
            if (processor_kind(processor) != kind) {
                continue;
            }
            if (!is_title_shown) {
                ImGui::Dummy(ImVec2(0.0f, gap_above_group));
                move_cursor_to_text_inset();
                render_styled_text(title, PANEL_NOTE_SIZE, FontStyle::Regular, faint_colour);
                is_title_shown = true;
            }
            render_processor(processor, processor_index);
        }
    }

    // A card that looks like a block of the pipeline, as a thing to pick up and put down there.
    static void render_processor(const ProcessorDescription& processor,
                                 std::size_t processor_index) {
        ImGui::PushID(processor.name);
        ImGui::PushStyleColor(ImGuiCol_Button, CARD_COLOUR);
        ImGui::PushStyleColor(ImGuiCol_Border, CARD_BORDER_COLOUR);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hovered_row_colour);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, pressed_row_colour);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, row_rounding);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, row_border_width);
        ImGui::Button("##row", ImVec2(ImGui::GetContentRegionAvail().x, row_height));
        name_last_item_for_ui_driver({"panel", processor.name});
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(4);
        draw_contents_of_last_row(processor);
        render_drag_source(processor, processor_index);
        ImGui::PopID();
    }

    // The processor's icon and name and, at the card's right, a grip, which says that the card can
    // be dragged. A processor without an icon keeps the icon's room, so that the names stand in
    // one column.
    static void draw_contents_of_last_row(const ProcessorDescription& processor) {
        const ImVec2 row_top_left = ImGui::GetItemRectMin();
        const float icon_left = row_top_left.x + text_inset;
        const float icon_top = row_top_left.y + ((row_height - icon_size) * half);
        const float text_top = row_top_left.y + ((row_height - ImGui::GetTextLineHeight()) * half);
        const char* grip = icon("draggable");
        const float grip_left =
            ImGui::GetItemRectMax().x - text_inset - ImGui::CalcTextSize(grip).x;
        ImDrawList* draw_list = ImGui::GetWindowDrawList();
        draw_picture(draw_list, icon_of_processor(processor),
                     {
                         .top_left = ImVec2(icon_left, icon_top),
                         .size = ImVec2(icon_size, icon_size),
                     },
                     TEXT_COLOUR);
        draw_list->AddText(ImVec2(icon_left + icon_size + gap_after_icon, text_top),
                           ImGui::GetColorU32(TEXT_COLOUR), processor.name);
        draw_list->AddText(ImVec2(grip_left, text_top), ImGui::GetColorU32(faint_colour), grip);
    }

    // The dragged processor's name follows the mouse in a tooltip of ImGui's own.
    static void render_drag_source(const ProcessorDescription& processor,
                                   std::size_t processor_index) {
        ImGui::PushStyleColor(ImGuiCol_PopupBg, TOOLTIP_BACKGROUND);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, TOOLTIP_PADDING);
        if (ImGui::BeginDragDropSource()) {
            ImGui::SetDragDropPayload(PROCESSOR_TYPE_PAYLOAD, &processor_index,
                                      sizeof(processor_index));
            push_ui_font(TOOLTIP_TEXT_SIZE, FontStyle::Regular);
            ImGui::TextUnformatted(processor.name);
            pop_ui_font();
            ImGui::EndDragDropSource();
        }
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    }
};
