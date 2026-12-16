#pragma once
#include <algorithm>
#include <functional>
#include <string_view>

// Whether a file's name ends in a kind such as ".ncs", in small or capital letters: a file copied
// from Windows may say .NCS. Every file is of the kind "*". The compiler's check of a FilePath
// and the designer's file picker both ask here, so the picker offers exactly what compiles.
[[nodiscard]] constexpr bool is_of_file_kind(std::string_view file_name,
                                             std::string_view file_kind) {
    if (file_kind == "*") {
        return true;
    }
    if (file_name.size() < file_kind.size()) {
        return false;
    }
    const auto small_letter = [](char character) {
        const bool is_capital = character >= 'A' && character <= 'Z';
        return is_capital ? static_cast<char>(character - 'A' + 'a') : character;
    };
    const std::string_view ending = file_name.substr(file_name.size() - file_kind.size());
    return std::ranges::equal(ending, file_kind, std::ranges::equal_to{}, small_letter);
}
