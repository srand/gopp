// The insides of path/filepath, shared by its sources and os.
#pragma once

#include <gopp/errors.hpp>
#include <gopp/path/filepath.hpp>
#include <gopp/string.hpp>

#include <cstddef>
#include <string_view>
#include <vector>

namespace gopp::filepath::detail {

// Glob's glob: appends the names in dir that match pattern, sorted, to
// matches; I/O errors are ignored.
error glob(std::string_view dir, std::string_view pattern, std::vector<string>& matches);

#if defined(_WIN32)
// internal/filepathlite's VolumeNameLen: the length of path's volume name
// (C:, \\host\share, \\?\C:, ...).
std::size_t volumeNameLen(std::string_view path) noexcept;
// internal/filepathlite's isReservedName: whether name is a DOS device
// name (CON, NUL, COM1, ...), which can't be a file's.
bool isReservedName(std::string_view name);
#endif

}  // namespace gopp::filepath::detail
