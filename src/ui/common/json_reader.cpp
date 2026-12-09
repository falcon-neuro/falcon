#pragma once
#include <charconv>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

// Reads JSON text into a tree, refusing anything that isn't JSON.

struct JsonMember;

struct JsonValue {
    // A number keeps its text, so that a u64 is read whole: a double holds only 53 bits.
    struct Number {
        std::string text;
    };
    using Array = std::vector<JsonValue>;
    using Object = std::vector<JsonMember>;
    std::variant<std::nullptr_t, bool, Number, std::string, Array, Object> value;

    [[nodiscard]] const JsonValue* member(std::string_view name) const;

    // The member's text, or null where the member is missing or isn't a string.
    [[nodiscard]] const std::string* string_member(std::string_view name) const;

    [[nodiscard]] const std::string* as_string() const { return std::get_if<std::string>(&value); }
    [[nodiscard]] const Array* as_array() const { return std::get_if<Array>(&value); }

    // Only a whole number without a sign, which fits.
    [[nodiscard]] std::optional<std::size_t> as_size() const {
        const Number* const number = std::get_if<Number>(&value);
        if (number == nullptr) {
            return std::nullopt;
        }
        std::size_t result = 0;
        const char* const end = number->text.data() + number->text.size();
        const auto [stop, error] = std::from_chars(number->text.data(), end, result);
        if (error != std::errc() || stop != end) {
            return std::nullopt;
        }
        return result;
    }

    [[nodiscard]] std::optional<double> as_double() const {
        const Number* const number = std::get_if<Number>(&value);
        if (number == nullptr) {
            return std::nullopt;
        }
        double result = 0;
        const char* const end = number->text.data() + number->text.size();
        const auto [stop, error] = std::from_chars(number->text.data(), end, result);
        if (error != std::errc() || stop != end) {
            return std::nullopt;
        }
        return result;
    }
};

struct JsonMember {
    std::string name;
    JsonValue value;
};

inline const JsonValue* JsonValue::member(std::string_view name) const {
    const Object* const object = std::get_if<Object>(&value);
    if (object == nullptr) {
        return nullptr;
    }
    for (const JsonMember& found : *object) {
        if (found.name == name) {
            return &found.value;
        }
    }
    return nullptr;
}

inline const std::string* JsonValue::string_member(std::string_view name) const {
    const JsonValue* const found = member(name);
    return found != nullptr ? found->as_string() : nullptr;
}

class JsonReader {
public:
    // The whole text must be one value, with nothing but whitespace around it.
    [[nodiscard]] static std::optional<JsonValue> read(std::string_view text) {
        JsonReader reader(text);
        std::optional<JsonValue> value = reader.read_value(0);
        reader.skip_whitespace();
        if (!value.has_value() || reader.position_ != text.size()) {
            return std::nullopt;
        }
        return value;
    }

private:
    // Deeper text is refused rather than read with a recursion that could overflow the stack.
    static constexpr int deepest_nesting = 64;

    std::string_view text_;
    std::size_t position_ = 0;

    explicit JsonReader(std::string_view text) : text_(text) {}

    [[nodiscard]] bool is_at_end() const { return position_ >= text_.size(); }
    [[nodiscard]] char current() const { return text_[position_]; }

    void skip_whitespace() {
        while (!is_at_end() &&
               (current() == ' ' || current() == '\t' || current() == '\n' || current() == '\r')) {
            ++position_;
        }
    }

    [[nodiscard]] bool take(char expected) {
        skip_whitespace();
        if (is_at_end() || current() != expected) {
            return false;
        }
        ++position_;
        return true;
    }

    [[nodiscard]] bool take_word(std::string_view word) {
        if (text_.substr(position_, word.size()) != word) {
            return false;
        }
        position_ += word.size();
        return true;
    }

    [[nodiscard]] std::optional<JsonValue> read_value(int nesting) {
        if (nesting > deepest_nesting) {
            return std::nullopt;
        }
        skip_whitespace();
        if (is_at_end()) {
            return std::nullopt;
        }
        const char first = current();
        if (first == '{') {
            return read_object(nesting);
        }
        if (first == '[') {
            return read_array(nesting);
        }
        if (first == '"') {
            std::optional<std::string> text = read_string();
            if (!text.has_value()) {
                return std::nullopt;
            }
            return JsonValue{.value = std::move(*text)};
        }
        if (take_word("true")) {
            return JsonValue{.value = true};
        }
        if (take_word("false")) {
            return JsonValue{.value = false};
        }
        if (take_word("null")) {
            return JsonValue{.value = nullptr};
        }
        return read_number();
    }

    [[nodiscard]] std::optional<JsonValue> read_object(int nesting) {
        ++position_;  // the {
        JsonValue::Object object;
        if (take('}')) {
            return JsonValue{.value = std::move(object)};
        }
        do {
            skip_whitespace();
            std::optional<std::string> name = read_string();
            if (!name.has_value() || !take(':')) {
                return std::nullopt;
            }
            std::optional<JsonValue> member_value = read_value(nesting + 1);
            if (!member_value.has_value()) {
                return std::nullopt;
            }
            object.push_back({.name = std::move(*name), .value = std::move(*member_value)});
        } while (take(','));
        if (!take('}')) {
            return std::nullopt;
        }
        return JsonValue{.value = std::move(object)};
    }

    [[nodiscard]] std::optional<JsonValue> read_array(int nesting) {
        ++position_;  // the [
        JsonValue::Array array;
        if (take(']')) {
            return JsonValue{.value = std::move(array)};
        }
        do {
            std::optional<JsonValue> element = read_value(nesting + 1);
            if (!element.has_value()) {
                return std::nullopt;
            }
            array.push_back(std::move(*element));
        } while (take(','));
        if (!take(']')) {
            return std::nullopt;
        }
        return JsonValue{.value = std::move(array)};
    }

    // Escapes of a character by its code (\u) are refused: Falcon writes none.
    [[nodiscard]] std::optional<std::string> read_string() {
        if (is_at_end() || current() != '"') {
            return std::nullopt;
        }
        ++position_;
        std::string text;
        while (!is_at_end()) {
            const char character = current();
            ++position_;
            if (character == '"') {
                return text;
            }
            if (static_cast<unsigned char>(character) < 0x20) {
                return std::nullopt;
            }
            if (character != '\\') {
                text += character;
                continue;
            }
            if (is_at_end()) {
                return std::nullopt;
            }
            const char escaped = current();
            ++position_;
            switch (escaped) {
                case '"':
                case '\\':
                case '/':
                    text += escaped;
                    break;
                case 'b':
                    text += '\b';
                    break;
                case 'f':
                    text += '\f';
                    break;
                case 'n':
                    text += '\n';
                    break;
                case 'r':
                    text += '\r';
                    break;
                case 't':
                    text += '\t';
                    break;
                default:
                    return std::nullopt;
            }
        }
        return std::nullopt;
    }

    // Takes the characters a number may hold; whether they make one is checked when it is read.
    [[nodiscard]] std::optional<JsonValue> read_number() {
        const std::size_t start = position_;
        while (!is_at_end() &&
               ((current() >= '0' && current() <= '9') || current() == '-' || current() == '+' ||
                current() == '.' || current() == 'e' || current() == 'E')) {
            ++position_;
        }
        if (position_ == start) {
            return std::nullopt;
        }
        JsonValue::Number number{
            .text = std::string(text_.substr(start, position_ - start)),
        };
        return JsonValue{
            .value = std::move(number),
        };
    }
};
