// MkdirAll, after Go's os/path.go; removeall_unix.cpp and removeall_windows.cpp
// have RemoveAll.
#include "internal.hpp"

#include <string>

namespace gopp::os {

error MkdirAll(std::string_view path, FileMode perm) {
    // Fast path: if it's already a directory, nothing to do.
    auto [dir, err] = Stat(path);
    if (!err) {
        if (dir->IsDir()) return nullptr;
        return detail::pathError("mkdir", path, syscall::ENOTDIR_);
    }

    // Slow path: make sure the parent exists, then make this one.
    std::ptrdiff_t i = static_cast<std::ptrdiff_t>(path.size()) - 1;
    while (i >= 0 && IsPathSeparator(path[static_cast<std::size_t>(i)])) i--;  // skip trailing separators
    while (i >= 0 && !IsPathSeparator(path[static_cast<std::size_t>(i)])) i--;  // skip the last element
    if (i < 0) i = 0;
    // If there is a parent directory, and it isn't the volume name, make
    // sure it exists.
#if defined(_WIN32)
    if (std::string_view parent = path.substr(0, static_cast<std::size_t>(i));
        parent.size() > detail::volumeNameLen(path)) {
#else
    if (std::string_view parent = path.substr(0, static_cast<std::size_t>(i)); !parent.empty()) {
#endif
        if (error err = MkdirAll(parent, perm)) return err;
    }

    if (error err = Mkdir(path, perm)) {
        // Handle arguments like "foo/." by double-checking that the
        // directory doesn't exist.
        auto [dir1, err1] = Lstat(path);
        if (!err1 && dir1->IsDir()) return nullptr;
        return err;
    }
    return nullptr;
}

}  // namespace gopp::os
