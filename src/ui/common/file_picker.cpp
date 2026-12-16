#pragma once
#include <imgui.h>
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>
#include "../pipeline_designer/tooltip.cpp"
#include "../ui_driver/ui_driver_targets.cpp"
#include "colours.cpp"
#include "core/file_kinds.cpp"
#include "fonts.cpp"
#include "icons.cpp"
#include "instrument.cpp"

// A picker of files or of folders that Falcon draws itself, over the whole window, so that the
// tests of the UI drive it as they drive the rest.

enum class PickedKind : std::uint8_t { File, Folder };

struct FolderEntry {
    std::string name;
    bool is_folder = false;
};

// What a folder holds, without its hidden entries, whose names start with a dot.
struct FolderListing {
    std::filesystem::path folder;
    std::vector<FolderEntry> entries;  // folders first, then files, each by name
    std::string error;                 // why the folder can't be read; empty for one that can
};

// Whether one entry is listed before another: a folder before a file, then by name with upper
// and lower case alike.
[[nodiscard]] inline bool is_listed_before(const FolderEntry& first, const FolderEntry& second) {
    if (first.is_folder != second.is_folder) {
        return first.is_folder;
    }
    const auto lower_case = [](char character) {
        const bool is_upper_case = character >= 'A' && character <= 'Z';
        return is_upper_case ? static_cast<char>(character - 'A' + 'a') : character;
    };
    const bool is_before_by_letters = std::ranges::lexicographical_compare(
        first.name, second.name, std::ranges::less{}, lower_case, lower_case);
    const bool is_after_by_letters = std::ranges::lexicographical_compare(
        second.name, first.name, std::ranges::less{}, lower_case, lower_case);
    if (is_before_by_letters || is_after_by_letters) {
        return is_before_by_letters;
    }
    return first.name < second.name;
}

// Reads a folder from the disk, which may take long, e.g. on a network drive that doesn't answer.
[[nodiscard]] inline FolderListing listing_of_folder(const std::filesystem::path& folder) {
    FolderListing listing{.folder = folder, .entries = {}, .error = {}};
    std::error_code error;
    std::filesystem::directory_iterator entry(folder, error);
    const std::filesystem::directory_iterator end;
    while (!error && entry != end) {
        std::string name = entry->path().filename().string();
        if (!name.starts_with('.')) {
            std::error_code type_error;
            const bool is_folder = entry->is_directory(type_error);
            listing.entries.push_back({.name = std::move(name), .is_folder = is_folder});
        }
        entry.increment(error);
    }
    if (error) {
        listing.error = error.message();
    }
    std::ranges::sort(listing.entries, is_listed_before);
    return listing;
}

// The listing of the first of these folders that can be read, or the last one's reason.
[[nodiscard]] inline FolderListing listing_of_first_readable(
    const std::vector<std::filesystem::path>& folders) {
    FolderListing listing{.folder = {}, .entries = {}, .error = "no folder to read"};
    for (const std::filesystem::path& folder : folders) {
        listing = listing_of_folder(folder);
        if (listing.error.empty()) {
            break;
        }
    }
    return listing;
}

// Reads folders beside the UI's thread, which never waits for the disk. Each read has a thread
// of its own, left to end by itself: a read that never ends, e.g. on a network drive that is
// gone, then holds up neither a later read nor the picker's end. Only the latest read counts.
class FolderReader {
public:
    // The listing of the first of these folders that can be read, in place of any read before.
    void read(std::vector<std::filesystem::path> folders) {
        ++latest_read_number_;
        const std::uint64_t read_number = latest_read_number_;
        {
            const std::scoped_lock lock(shared_->mutex);
            shared_->latest_read_number = read_number;
            shared_->listing.reset();
        }
        try {
            std::thread([shared = shared_, folders = std::move(folders), read_number] {
                FolderListing listing = listing_of_first_readable(folders);
                const std::scoped_lock lock(shared->mutex);
                if (shared->latest_read_number == read_number) {
                    shared->listing = std::move(listing);
                }
            }).detach();
        } catch (const std::system_error& error) {
            const std::scoped_lock lock(shared_->mutex);
            shared_->listing = FolderListing{
                .folder = {},
                .entries = {},
                .error = std::format("no thread could be started to read it: {}", error.what()),
            };
        }
    }

    // The latest read's listing, once and only once it is done.
    [[nodiscard]] std::optional<FolderListing> take() {
        const std::scoped_lock lock(shared_->mutex);
        return std::exchange(shared_->listing, std::nullopt);
    }

private:
    struct Shared {
        std::mutex mutex;
        std::uint64_t latest_read_number = 0;
        std::optional<FolderListing> listing;
    };

    std::shared_ptr<Shared> shared_ = std::make_shared<Shared>();
    std::uint64_t latest_read_number_ = 0;
};

// The picker: the folder it shows with a key that goes up from it, what that folder holds, and
// Cancel with Open, or Choose this folder. A click on a folder goes into it; a click on a file
// picks it, and a double click opens it. Escape cancels and Enter opens. A file of a kind that
// isn't taken is greyed and can't be picked. A picker of folders lists no file.
class FilePicker {
public:
    // Opens the picker in the next frame, on the first of these folders that can be read. Each is
    // taken from the working directory if it is relative. The file kinds are the ends of the names
    // of the files that can be picked, in small letters, e.g. ".ncs", or "*" for any file; a
    // picker of folders needs none.
    void open(PickedKind kind, std::span<const char* const> file_kinds,
              const std::vector<std::filesystem::path>& start_folders) {
        kind_ = kind;
        file_kinds_.assign(file_kinds.begin(), file_kinds.end());
        is_open_ = true;
        is_opening_asked_ = true;
        std::vector<std::filesystem::path> absolute_folders;
        for (const std::filesystem::path& folder : start_folders) {
            std::error_code error;
            const std::filesystem::path absolute_folder = std::filesystem::absolute(folder, error);
            if (!error) {
                absolute_folders.push_back(absolute_folder.lexically_normal());
            }
        }
        read(absolute_folders);
    }

    [[nodiscard]] bool is_open() const { return is_open_; }

    // Draws the picker while it is open. Returns the path that is chosen, absolute, in the frame
    // it is chosen, which closes the picker.
    [[nodiscard]] std::optional<std::filesystem::path> render() {
        if (!is_open_) {
            return std::nullopt;
        }
        if (std::optional<FolderListing> listing = reader_.take()) {
            shown_ = std::move(*listing);
            is_reading_ = false;
        }
        if (is_opening_asked_) {
            ImGui::OpenPopup(popup_name);
            is_opening_asked_ = false;
        }
        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        const ImVec2 size{std::min(widest, viewport->WorkSize.x * share_of_window),
                          std::min(highest, viewport->WorkSize.y * share_of_window)};
        ImGui::SetNextWindowPos(viewport->GetWorkCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(size, ImGuiCond_Always);
        ImGui::PushStyleColor(ImGuiCol_PopupBg, CARD_COLOUR);
        ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, dimmed_window_colour);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, padding);
        push_ui_font(PANEL_TEXT_SIZE, FontStyle::Regular);
        std::optional<std::filesystem::path> chosen;
        // ImGui's flags are signed ints by its API
        // NOLINTNEXTLINE(bugprone-signed-bitwise)
        constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                           ImGuiWindowFlags_NoMove |
                                           ImGuiWindowFlags_NoSavedSettings;
        if (ImGui::BeginPopupModal(popup_name, nullptr, flags)) {
            name_rectangle_for_ui_driver({"file_picker"}, rectangle_of_window());
            render_title();
            render_folder_row();
            ImGui::Dummy(ImVec2(0.0f, gap));
            const float footer_height =
                ImGui::GetFrameHeight() + gap + (2.0f * ImGui::GetStyle().ItemSpacing.y);
            render_entries(ImVec2(0.0f, ImGui::GetContentRegionAvail().y - footer_height), chosen);
            ImGui::Dummy(ImVec2(0.0f, gap));
            render_footer(chosen);
            if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                close();
            } else if (ImGui::IsKeyPressed(ImGuiKey_Enter) ||
                       ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)) {
                if (std::optional<std::filesystem::path> path = path_to_open()) {
                    chosen = std::move(path);
                }
            }
            if (chosen.has_value()) {
                close();
            }
            if (!is_open_) {
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        } else {
            is_open_ = false;
        }
        pop_ui_font();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(2);
        return chosen;
    }

private:
    static constexpr const char* popup_name = "##file_picker";
    static constexpr float widest = 760.0f;
    static constexpr float highest = 560.0f;
    static constexpr float share_of_window = 0.85f;
    static constexpr ImVec2 padding{18.0f, 16.0f};
    static constexpr float gap = 10.0f;
    static constexpr ImVec4 dimmed_window_colour{0.10f, 0.09f, 0.08f, 0.35f};
    static constexpr ImVec4 hovered_row_colour = HOVERED_CARD_COLOUR;
    static constexpr ImVec4 picked_row_colour{0.839f, 0.918f, 0.886f, 1.0f};
    static constexpr ImVec4 list_colour = SIDE_PANEL_COLOUR;

    void read(std::vector<std::filesystem::path> folders) {
        folder_being_read_ = folders.empty() ? std::filesystem::path() : folders.front();
        shown_.reset();
        picked_name_.clear();
        is_reading_ = true;
        reader_.read(std::move(folders));
    }

    void close() {
        is_open_ = false;
        shown_.reset();
        picked_name_.clear();
        is_reading_ = false;
    }

    [[nodiscard]] const std::filesystem::path& shown_folder() const {
        return shown_.has_value() ? shown_->folder : folder_being_read_;
    }

    // The path that Open, or Choose this folder, gives now; none while there is nothing to give.
    [[nodiscard]] std::optional<std::filesystem::path> path_to_open() const {
        if (!shown_.has_value() || !shown_->error.empty()) {
            return std::nullopt;
        }
        if (kind_ == PickedKind::Folder) {
            return shown_->folder;
        }
        if (picked_name_.empty()) {
            return std::nullopt;
        }
        return shown_->folder / picked_name_;
    }

    [[nodiscard]] bool is_taken(std::string_view file_name) const {
        return std::ranges::any_of(file_kinds_, [file_name](const std::string& file_kind) {
            return is_of_file_kind(file_name, file_kind);
        });
    }

    // The kinds of file taken, in words, e.g. ".ncs or .nrd".
    [[nodiscard]] std::string file_kinds_text() const {
        std::string text;
        for (const std::string& file_kind : file_kinds_) {
            if (!text.empty()) {
                text += " or ";
            }
            text += file_kind;
        }
        return text;
    }

    void render_title() const {
        push_ui_font(PANEL_TEXT_SIZE, FontStyle::Bold);
        ImGui::TextUnformatted(kind_ == PickedKind::File ? "Choose a file" : "Choose a folder");
        pop_ui_font();
        ImGui::Dummy(ImVec2(0.0f, gap));
    }

    // The key that goes up to the folder that holds the one shown, and the folder shown.
    void render_folder_row() {
        const std::filesystem::path& folder = shown_folder();
        const bool has_parent =
            shown_.has_value() && folder.has_parent_path() && folder.parent_path() != folder;
        ImGui::BeginDisabled(!has_parent);
        const std::string up_label = std::format("{} Up", icon("arrow-up-line"));
        const bool is_up_clicked = instrument_key(up_label.c_str());
        ImGui::EndDisabled();
        name_last_item_for_ui_driver({"file_picker", "up"});
        if (is_up_clicked && has_parent) {
            read({folder.parent_path()});
        }
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        const std::string folder_text = folder.string();
        ImGui::TextUnformatted(folder_text.c_str());
        name_last_item_for_ui_driver({"file_picker", "folder"}, folder_text);
    }

    // What the folder shown holds, in a list that scrolls; or that it is being read, is empty or
    // can't be read.
    void render_entries(ImVec2 size, std::optional<std::filesystem::path>& chosen) {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, list_colour);
        ImGui::PushStyleColor(ImGuiCol_Header, picked_row_colour);
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, hovered_row_colour);
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, picked_row_colour);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(gap / 2.0f, gap / 2.0f));
        // ImGui's flags are signed ints by its API
        // NOLINTNEXTLINE(bugprone-signed-bitwise)
        ImGui::BeginChild("##entries", size,
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
        name_rectangle_for_ui_driver({"file_picker", "entries"}, rectangle_of_window());
        if (is_reading_ || !shown_.has_value()) {
            render_faint_line("Reading the folder...");
        } else if (!shown_->error.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, FAILURE_COLOUR);
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextUnformatted(
                std::format("Can't read this folder: {}", shown_->error).c_str());
            name_last_item_for_ui_driver({"file_picker", "error"}, shown_->error);
            ImGui::PopTextWrapPos();
            ImGui::PopStyleColor();
        } else {
            render_entry_rows(*shown_, chosen);
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(4);
    }

    // The rows of what a folder holds, of which only those in sight are drawn.
    void render_entry_rows(const FolderListing& listing,
                           std::optional<std::filesystem::path>& chosen) {
        std::vector<const FolderEntry*> listed;
        for (const FolderEntry& entry : listing.entries) {
            if (entry.is_folder || kind_ == PickedKind::File) {
                listed.push_back(&entry);
            }
        }
        if (listed.empty()) {
            render_faint_line(kind_ == PickedKind::File ? "This folder is empty."
                                                        : "This folder holds no folder.");
            return;
        }
        RowClick click;
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(listed.size()));
        while (clipper.Step()) {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                const FolderEntry& entry = *listed.at(static_cast<std::size_t>(row));
                if (render_entry_row(entry, row)) {
                    click = take_click_on(listing, entry);
                }
            }
        }
        clipper.End();
        if (click.file_to_open.has_value()) {
            chosen = std::move(click.file_to_open);
        } else if (click.folder_to_enter.has_value()) {
            // Only once the rows are drawn: reading a folder lets go of the listing they are
            // drawn from.
            read({*click.folder_to_enter});
        }
    }

    // One row, its icon and its name, greyed with the reason in its tooltip for a file that isn't
    // taken. Returns whether it was clicked, which a greyed one never is.
    [[nodiscard]] bool render_entry_row(const FolderEntry& entry, int row) const {
        const std::string label =
            std::format("{} {}##{}", entry.is_folder ? icon("folder-line") : icon("file-line"),
                        entry.name, row);
        const bool is_picked = !entry.is_folder && entry.name == picked_name_;
        const bool is_greyed = !entry.is_folder && !is_taken(entry.name);
        ImGui::BeginDisabled(is_greyed);
        const bool is_clicked =
            ImGui::Selectable(label.c_str(), is_picked, ImGuiSelectableFlags_AllowDoubleClick);
        ImGui::EndDisabled();
        const std::string why_greyed =
            is_greyed ? std::format("Not a {} file.", file_kinds_text()) : std::string();
        name_last_item_for_ui_driver({"file_picker", "entry", entry.name}, why_greyed);
        if (is_greyed) {
            render_item_tooltip(why_greyed.c_str());
        }
        return is_clicked;
    }

    // What a click on a row asks for.
    struct RowClick {
        std::optional<std::filesystem::path> folder_to_enter;
        std::optional<std::filesystem::path> file_to_open;
    };

    // A click on a folder goes into it; one on a file picks it, and a double click opens it.
    [[nodiscard]] RowClick take_click_on(const FolderListing& listing, const FolderEntry& entry) {
        if (entry.is_folder) {
            return {.folder_to_enter = listing.folder / entry.name, .file_to_open = std::nullopt};
        }
        // The first click of a double click may have gone into this folder, and then says nothing
        // of the file that came under the mouse.
        const bool is_already_picked = entry.name == picked_name_;
        picked_name_ = entry.name;
        if (is_already_picked && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            return {.folder_to_enter = std::nullopt, .file_to_open = listing.folder / entry.name};
        }
        return {};
    }

    // Cancel and Open, or Choose this folder, at the right end.
    void render_footer(std::optional<std::filesystem::path>& chosen) {
        const char* const open_label = kind_ == PickedKind::File ? "Open" : "Choose this folder";
        const ImGuiStyle& style = ImGui::GetStyle();
        const float open_width = ImGui::CalcTextSize(open_label).x + (2.0f * style.FramePadding.x);
        const float cancel_width = ImGui::CalcTextSize("Cancel").x + (2.0f * style.FramePadding.x);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x -
                             open_width - style.ItemSpacing.x - cancel_width);
        if (instrument_key("Cancel")) {
            close();
        }
        name_last_item_for_ui_driver({"file_picker", "cancel"});
        ImGui::SameLine();
        const std::optional<std::filesystem::path> path = path_to_open();
        ImGui::BeginDisabled(!path.has_value());
        const bool is_open_clicked = instrument_key(open_label);
        ImGui::EndDisabled();
        name_last_item_for_ui_driver({"file_picker", "open"});
        if (is_open_clicked && path.has_value()) {
            chosen = path;
        }
    }

    // Where the window being drawn lies, on the screen.
    [[nodiscard]] static ScreenRectangle rectangle_of_window() {
        const ImVec2 top_left = ImGui::GetWindowPos();
        const ImVec2 size = ImGui::GetWindowSize();
        return {
            .top_left = top_left,
            .bottom_right = ImVec2(top_left.x + size.x, top_left.y + size.y),
        };
    }

    static void render_faint_line(const char* text) {
        ImGui::PushStyleColor(ImGuiCol_Text, FAINT_TEXT_COLOUR);
        ImGui::TextUnformatted(text);
        ImGui::PopStyleColor();
    }

    PickedKind kind_ = PickedKind::File;
    std::vector<std::string> file_kinds_;
    bool is_open_ = false;
    bool is_opening_asked_ = false;
    bool is_reading_ = false;
    FolderReader reader_;
    // What the latest read asked for first, shown above the list until the read is done.
    std::filesystem::path folder_being_read_;
    std::optional<FolderListing> shown_;
    std::string picked_name_;  // the file picked in the folder shown; empty for none
};
