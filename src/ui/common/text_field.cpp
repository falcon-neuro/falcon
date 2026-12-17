#pragma once
#include <imgui.h>
#include <cstddef>
#include <string>
#include "instrument.cpp"

// Gives ImGui a larger buffer when the text that a field edits, a std::string, outgrows it.
inline int grow_edited_text(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* edited_text = static_cast<std::string*>(data->UserData);
        edited_text->resize(static_cast<std::size_t>(data->BufTextLen));
        data->Buf = edited_text->data();
    }
    return 0;
}

// A text field that edits a string of any length. Returns whether its text was changed.
inline bool render_text_field(const char* label, std::string& text) {
    const bool is_changed =
        ImGui::InputText(label, text.data(), text.capacity() + 1,
                         ImGuiInputTextFlags_CallbackResize, grow_edited_text, &text);
    draw_last_item_as_sunken();
    return is_changed;
}
