#pragma once
#include <imgui.h>
#include <concepts>
#include <utility>
#include "colours.cpp"
#include "icons.cpp"
#include "instrument.cpp"

inline constexpr ImVec4 PRESSED_CARD_COLOUR{0.839f, 0.918f, 0.886f, 1.0f};

// Named, so that a caller can't swap the two.
struct ChoiceBox {
    const char* label;  // ImGui's name for it, which isn't shown
    const char* shown_choice;
};

// A field set into the panel that opens a list to choose from, as wide as ImGui's next item.
// `render_choices` draws what the list holds, while it is open.
template <std::invocable RenderChoices>
void render_choice_box(const ChoiceBox& box, RenderChoices&& render_choices) {
    ImGui::PushStyleColor(ImGuiCol_PopupBg, CARD_COLOUR);
    ImGui::PushStyleColor(ImGuiCol_Border, CARD_BORDER_COLOUR);
    ImGui::PushStyleColor(ImGuiCol_Header, PRESSED_CARD_COLOUR);
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, HOVERED_CARD_COLOUR);
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, PRESSED_CARD_COLOUR);
    ImGui::PushStyleColor(ImGuiCol_Button, HOVERED_INPUT_COLOUR);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ACTIVE_INPUT_COLOUR);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 6.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1.0f);
    // Where the box will stand, and the panel's drawing: while the list is open, the window being
    // drawn is the list's.
    const ImVec2 box_top_left = ImGui::GetCursorScreenPos();
    const ImVec2 box_size(ImGui::CalcItemWidth(), ImGui::GetFrameHeight());
    ImDrawList* panel_draw_list = ImGui::GetWindowDrawList();
    const ImVec2 box_padding = ImGui::GetStyle().FramePadding;
    const ImU32 text_colour = ImGui::GetColorU32(ImGuiCol_Text);
    // ImGui's own arrow button is left out: a chevron stands at the box's right end. Nor does ImGui
    // draw the choice: in a box as low as its text it would cut off what reaches below the line.
    const bool is_list_open = ImGui::BeginCombo(box.label, "", ImGuiComboFlags_NoArrowButton);
    draw_last_item_as_sunken();
    const char* chevron = icon("arrow-down-s-line");
    const ImVec2 chevron_size = ImGui::CalcTextSize(chevron);
    const ImVec2 chevron_top_left(box_top_left.x + box_size.x - box_padding.x - chevron_size.x,
                                  box_top_left.y + ((box_size.y - chevron_size.y) / 2.0f));
    panel_draw_list->AddText(chevron_top_left, ImGui::GetColorU32(FAINT_TEXT_COLOUR), chevron);
    panel_draw_list->PushClipRect(ImVec2(box_top_left.x, box_top_left.y - box_size.y),
                                  ImVec2(chevron_top_left.x, box_top_left.y + (2.0f * box_size.y)),
                                  true);
    panel_draw_list->AddText(ImVec2(box_top_left.x + box_padding.x, box_top_left.y + box_padding.y),
                             text_colour, box.shown_choice);
    panel_draw_list->PopClipRect();
    if (is_list_open) {
        std::forward<RenderChoices>(render_choices)();
        ImGui::EndCombo();
    }
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(7);
}
