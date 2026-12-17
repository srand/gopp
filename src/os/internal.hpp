// The insides of os::File, shared by the os sources and tests: what all
// systems share here, the rest in internal_unix.hpp and
// internal_windows.hpp.
#pragma once

#if defined(_WIN32)
#include "internal_windows.hpp"
#else
#include "internal_unix.hpp"
#endif

#include <gopp/os.hpp>
#include <gopp/syscall.hpp>

#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace gopp::os {

namespace detail {

inline error errnoError(int e) { return syscall::errnoError(e); }

// The errno of err if it's a syscall::Errno, otherwise 0.
inline int errnoOf(const error& err) {
    auto* e = dynamic_cast<const syscall::Errno*>(err.get());
    return e ? e->Code : 0;
}

inline ptr<PathError> pathError(std::string_view op, std::string_view path, error err) {
    return make_ptr<PathError>(string(op), string(path), std::move(err));
}

// Go's readFileContents: reads a file of statSize bytes, by stat, with
// read.
std::pair<slice<byte>, error> readFileContents(int64 statSize,
                                                 const std::function<std::pair<isize, error>(std::span<byte>)>& read);

// The error of a CreateTemp or MkdirTemp pattern with a '/'.
extern const error errPatternHasSeparator;

// Go's joinPath.
std::string joinPath(std::string_view dir, std::string_view name);

// Go's errPathEscapes: the error of a Root operation whose name leads out
// of the Root (export_test's ErrPathEscapes).
extern const error errPathEscapes;

}  // namespace detail

}  // namespace gopp::os
