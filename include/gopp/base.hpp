// Basic types shared by all packages.
#pragma once

// The module interfaces (modules/) import these instead.
#ifndef GOPP_MODULE
#include <cstddef>
#include <cstdint>
#include <source_location>
#include <string_view>
#if defined(__APPLE__)
#include <meta>
#include <type_traits>
#endif
#endif

namespace gopp {

using byte = std::uint8_t;
using rune = std::int32_t;
using int8 = std::int8_t;
using int16 = std::int16_t;
using int32 = std::int32_t;
using int64 = std::int64_t;
using uint8 = std::uint8_t;
using uint16 = std::uint16_t;
using uint32 = std::uint32_t;
using uint64 = std::uint64_t;
using uintptr = std::uintptr_t;

// Go's int: the size of a pointer.
using isize = std::ptrdiff_t;

// Go's struct{}: the element type of channels used for signalling.
struct empty {
    friend constexpr bool operator==(empty, empty) noexcept { return true; }
};

// Stops the program with a message, like an unrecovered Go panic.
[[noreturn]] void panic(std::string_view msg) noexcept;

namespace detail {
// std::source_location::current(), for default arguments: where the call
// is. On macOS it is a copy in an object of its own: GCC 16 gives what
// current() refers to an assembler-local label there, which the linker
// takes for a part of the data before it, and moves the address when it
// drops that data as a duplicate (docs/macos-port.md).
consteval std::source_location here(std::source_location loc = std::source_location::current()) {
#if defined(__APPLE__)
    using impl = std::remove_cvref_t<decltype(*__builtin_source_location())>;
    return std::source_location::current(std::define_static_object(
        impl{std::define_static_string(std::string_view(loc.file_name())),
             std::define_static_string(std::string_view(loc.function_name())), loc.line(), loc.column()}));
#else
    return loc;
#endif
}
}  // namespace detail

}  // namespace gopp
