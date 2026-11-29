#pragma once
#include <optional>
#include <tuple>
#ifdef __cpp_impl_reflection
#include <meta>
#include <type_traits>
#endif
#include "connections.cpp"

// Engine: whether a processor is an input, read from its type. An input processor has outputs
// alone among its connections, which is also how the designer tells one. It sets the rate of its
// core's loop, so a core runs well with one at most.

template <typename Member>
inline constexpr bool IS_INPUT_CONNECTION = false;
template <typename Kind>
inline constexpr bool IS_INPUT_CONNECTION<In<Kind>> = true;
template <typename... Kinds>
inline constexpr bool IS_INPUT_CONNECTION<std::tuple<In<Kinds>...>> = true;
template <typename Member>
inline constexpr bool IS_INPUT_CONNECTION<std::optional<Member>> = IS_INPUT_CONNECTION<Member>;

template <typename Member>
inline constexpr bool IS_OUTPUT_CONNECTION = false;
template <typename Kind>
inline constexpr bool IS_OUTPUT_CONNECTION<Out<Kind>> = true;
template <typename... Kinds>
inline constexpr bool IS_OUTPUT_CONNECTION<std::tuple<Out<Kinds>...>> = true;
template <typename Member>
inline constexpr bool IS_OUTPUT_CONNECTION<std::optional<Member>> = IS_OUTPUT_CONNECTION<Member>;

#ifdef __cpp_impl_reflection

// Not formatted: clang-format doesn't know the reflection operators and would pull them apart.
// clang-format off
template <typename ProcessorType>
[[nodiscard]] consteval bool is_input_processor() {
    bool has_input = false;
    bool has_output = false;
    template for (constexpr std::meta::info member : std::define_static_array(
                      std::meta::nonstatic_data_members_of(
                          ^^typename ProcessorType::Connections,
                          std::meta::access_context::unchecked()))) {
        using MemberType = std::remove_cv_t<typename [:std::meta::type_of(member):]>;
        static_assert(IS_INPUT_CONNECTION<MemberType> || IS_OUTPUT_CONNECTION<MemberType>,
                      "every member of a processor's Connections is an In or an Out");
        has_input = has_input || IS_INPUT_CONNECTION<MemberType>;
        has_output = has_output || IS_OUTPUT_CONNECTION<MemberType>;
    }
    return has_output && !has_input;
}
// clang-format on

#else

// Clang, with which the lint and the editor read the code, has no reflection: to them no processor
// is an input.
template <typename ProcessorType>
[[nodiscard]] consteval bool is_input_processor() {
    return false;
}

#endif
