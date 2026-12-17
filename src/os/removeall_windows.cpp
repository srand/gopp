// RemoveAll on Windows, after Go 1.27.3's os/removeall_noat.go: by path,
// as Windows has no unlinkat.
#if defined(_WIN32)

#include "internal.hpp"

#include <gopp/io.hpp>

#include <string>

namespace gopp::os {

namespace {

bool endsWithDot(std::string_view path) {
    if (path == ".") return true;
    return path.size() >= 2 && path.back() == '.' && IsPathSeparator(path[path.size() - 2]);
}

}  // namespace

error RemoveAll(std::string_view path) {
    if (path.empty()) {
        // Fail silently to retain compatibility with previous behavior
        // of RemoveAll. See issue 28830.
        return nullptr;
    }
    // The rmdir system call permits removing "." on Plan 9, so we don't
    // permit it to remain consistent with the "at" implementation of
    // RemoveAll.
    while (path.size() > 1 && IsPathSeparator(path.back())) path.remove_suffix(1);
    if (endsWithDot(path)) return detail::pathError("RemoveAll", path, syscall::EINVAL_);

    // Simple case: if Remove works, we're done.
    error err = Remove(path);
    if (!err || IsNotExist(err)) return nullptr;

    // Otherwise, is this a directory we need to recurse into?
    auto [dir, serr] = Lstat(path);
    if (serr) {
        if (auto* pe = dynamic_cast<const PathError*>(serr.get());
            pe && (IsNotExist(pe->Err) || pe->Err == syscall::ENOTDIR_)) {
            return nullptr;
        }
        return serr;
    }
    if (!dir->IsDir()) {
        // Not a directory; return the error from Remove.
        return err;
    }

    // Remove contents & return first error.
    err = nullptr;
    for (;;) {
        auto [fd, oerr] = Open(path);
        if (oerr) {
            if (IsNotExist(oerr)) {
                // Already deleted by someone else.
                return nullptr;
            }
            return oerr;
        }
        constexpr int reqSize = 1024;
        std::vector<string> names;
        error readErr;
        for (;;) {
            int numErr = 0;
            std::tie(names, readErr) = fd->Readdirnames(reqSize);
            for (const string& name : names) {
                error err1 = RemoveAll(std::string(path) + PathSeparator + std::string(name.view()));
                if (!err) err = err1;
                if (err1) numErr++;
            }
            // If we can delete any entry, break to start new iteration.
            // Otherwise, we discard current names, get next entries and
            // try deleting them.
            if (numErr != reqSize) break;
        }
        // Removing files from the directory may have caused the OS to
        // reshuffle it. Simply calling Readdirnames again may skip some
        // entries. The only reliable way to avoid this is to close and
        // re-open the directory. See issue 20841.
        fd->Close();
        if (readErr == io::EOF_) break;
        // If Readdirnames returned an error, use it.
        if (!err) err = readErr;
        if (names.empty()) break;
        // We don't want to re-open unnecessarily, so if we got fewer than
        // request names from Readdirnames, try to simply remove the
        // directory now. If that succeeds, we are done.
        if (names.size() < reqSize) {
            error err1 = Remove(path);
            if (!err1 || IsNotExist(err1)) return nullptr;
            if (err) {
                // We got some error removing the directory contents, and
                // since we read fewer names than we requested there
                // probably aren't more files to remove. Don't loop
                // around to read the directory again. We'll probably just
                // get the same error.
                return err;
            }
        }
    }

    // Remove directory.
    error err1 = Remove(path);
    if (!err1 || IsNotExist(err1)) return nullptr;
    if (IsPermission(err1)) {
        // A read-only directory: make it writable and try again.
        if (auto [fs, serr2] = Stat(path); !serr2) {
            if (!Chmod(path, FileMode(0200 | uint32(fs->Mode())))) err1 = Remove(path);
        }
    }
    if (!err) err = err1;
    return err;
}

}  // namespace gopp::os

#endif  // _WIN32
