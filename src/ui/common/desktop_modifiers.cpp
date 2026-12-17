#pragma once
#include <imgui.h>
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

// The modifiers that the keys held down make on the desktop, as GLFW_MOD_ bits. GLFW itself hands
// them over with a key or a mouse button only, never with the wheel, so CMakeLists.txt builds this
// function into it.
extern "C" int falcon_glfw_modifiers();

// What ImGui's GLFW backend calls where its code says glfwGetKey (see CMakeLists.txt). The backend
// asks for the physical keys Ctrl, Shift, Alt and Super, which a keyboard option of the desktop may
// have given another meaning, e.g. Ctrl and Alt swapped.
extern "C" int falcon_key_state(GLFWwindow* window, int key) {
    const auto state_of = [](int modifier) {
        // GLFW's modifiers are signed ints by its API
        // NOLINTNEXTLINE(bugprone-signed-bitwise)
        return (falcon_glfw_modifiers() & modifier) != 0 ? GLFW_PRESS : GLFW_RELEASE;
    };
    switch (key) {
        case GLFW_KEY_LEFT_CONTROL:
        case GLFW_KEY_RIGHT_CONTROL:
            return state_of(GLFW_MOD_CONTROL);
        case GLFW_KEY_LEFT_SHIFT:
        case GLFW_KEY_RIGHT_SHIFT:
            return state_of(GLFW_MOD_SHIFT);
        case GLFW_KEY_LEFT_ALT:
        case GLFW_KEY_RIGHT_ALT:
            return state_of(GLFW_MOD_ALT);
        case GLFW_KEY_LEFT_SUPER:
        case GLFW_KEY_RIGHT_SUPER:
            return state_of(GLFW_MOD_SUPER);
        default:
            return glfwGetKey(window, key);
    }
}

// Tells ImGui of modifiers that changed since the last frame. The backend alone tells it too late:
// when a modifier's key goes down, the desktop says only after the key what the key means.
class DesktopModifiers {
public:
    void hand_to_imgui(GLFWwindow* window) {
        // GLFW keeps the modifiers of the moment the window lost the keyboard.
        const bool has_keyboard = glfwGetWindowAttrib(window, GLFW_FOCUSED) == GLFW_TRUE;
        const int modifiers = has_keyboard ? falcon_glfw_modifiers() : 0;
        if (modifiers == handed_over_) {
            return;
        }
        handed_over_ = modifiers;
        ImGuiIO& imgui_io = ImGui::GetIO();
        // GLFW's modifiers are signed ints by its API
        // NOLINTBEGIN(bugprone-signed-bitwise)
        imgui_io.AddKeyEvent(ImGuiMod_Ctrl, (modifiers & GLFW_MOD_CONTROL) != 0);
        imgui_io.AddKeyEvent(ImGuiMod_Shift, (modifiers & GLFW_MOD_SHIFT) != 0);
        imgui_io.AddKeyEvent(ImGuiMod_Alt, (modifiers & GLFW_MOD_ALT) != 0);
        imgui_io.AddKeyEvent(ImGuiMod_Super, (modifiers & GLFW_MOD_SUPER) != 0);
        // NOLINTEND(bugprone-signed-bitwise)
    }

private:
    int handed_over_ = 0;
};
