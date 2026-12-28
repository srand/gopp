// exec.LookPath on Unix, after Go's os/exec/lp_unix.go.
#include "../internal.hpp"
#include "internal.hpp"

#include <gopp/errors.hpp>
#include <gopp/io/fs.hpp>
#include <gopp/os.hpp>
#include <gopp/os/exec.hpp>
#include <gopp/syscall.hpp>

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <string>

namespace gopp::os::exec {

namespace {

// Go's findExecutable.
error findExecutable(std::string_view file) {
    auto [d, err] = os::Stat(file);
    if (err) return err;
    FileMode m = d->Mode();
    if (m.IsDir()) return syscall::EISDIR_;
    std::string f(file);
    // Asks with the effective ids, as the kernel's exec does.
#if defined(__APPLE__)
    if (::faccessat(AT_FDCWD, f.c_str(), X_OK, AT_EACCESS) == 0) return nullptr;
#else
    if (::eaccess(f.c_str(), X_OK) == 0) return nullptr;
#endif
    int e = errno;
    if (e != ENOSYS && e != EPERM) return syscall::errnoError(e);
    if (uint32(m) & 0111) return nullptr;
    return fs::ErrPermission;
}

}  // namespace

std::pair<string, error> LookPath(std::string_view file) {
    // Go's validateLookPath.
    if (file.empty() || file == "." || file == "..") return {string(), make_ptr<Error>(string(file), ErrNotFound)};
    if (file.find('/') != std::string_view::npos) {
        if (error err = findExecutable(file)) return {string(), make_ptr<Error>(string(file), err)};
        return {string(file), nullptr};
    }
    string path = os::Getenv("PATH");
    std::string_view rest = path.view();
    // Go's filepath.SplitList: an empty $PATH has no entries.
    while (!rest.empty()) {
        std::size_t c = rest.find(os::PathListSeparator);
        std::string_view dir = rest.substr(0, c);
        if (dir.empty()) dir = ".";  // Unix shell semantics: an empty entry is the working directory
        std::string p = detail::cleanPath(os::detail::joinPath(dir, file));
        if (!findExecutable(p)) {
            if (p[0] != '/' && detail::execerrdot()) return {string(p), make_ptr<Error>(string(file), ErrDot)};
            return {string(p), nullptr};
        }
        if (c == std::string_view::npos) break;
        rest = rest.substr(c + 1);
    }
    return {string(), make_ptr<Error>(string(file), ErrNotFound)};
}

}  // namespace gopp::os::exec
