// The insides of os.Root that root.cpp (Go 1.27.3's os/root.go and
// root_openat.go) shares with root_unix.cpp and root_windows.cpp: Go's
// root struct over sysfdType, errSymlink, splitPathInRoot, doInRoot, and
// the calls each system defines (root_unix.go's and root_windows.go's).
#pragma once

#include "internal.hpp"

#include <gopp/os.hpp>

#include <algorithm>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace gopp::os::detail {

// Go's sysfdType: the native type of a file handle (int on Unix,
// syscall::Handle on Windows), so that the helpers below are portable.
#if defined(_WIN32)
using sysfdType = syscall::Handle;
inline void closeSysfd(sysfdType fd) noexcept { (void)syscall::Close(fd); }
#else
using sysfdType = int;
inline void closeSysfd(sysfdType fd) noexcept { ::close(fd); }
#endif

// Go's root: the directory's descriptor or handle, closed when the Root is
// closed and no operation is using it.
struct rootImpl {
    rootImpl(sysfdType fd_, string name_) : name(std::move(name_)), fd(fd_) {}
    ~rootImpl() {
        if (!closed && refs == 0) closeSysfd(fd);
    }
    // The insides of r.
    static rootImpl& of(Root& r) noexcept { return *r.r_; }

    error close() {
        std::lock_guard l(mu);
        if (!closed && refs == 0) closeSysfd(fd);
        closed = true;
        return nullptr;
    }
    error incref() {
        std::lock_guard l(mu);
        if (closed) return ErrClosed;
        refs++;
        return nullptr;
    }
    void decref() {
        std::lock_guard l(mu);
        if (refs <= 0) panic("bad Root refcount");
        refs--;
        if (closed && refs == 0) closeSysfd(fd);
    }

    string name;
    std::mutex mu;  // held only briefly, never across a park
    sysfdType fd;
    int refs = 0;         // number of active operations
    bool closed = false;  // set when closed
};

// Go's rootMaxSymlinks: the most symbolic links followed when resolving a
// name in a Root (8 is __POSIX_SYMLOOP_MAX).
inline constexpr int rootMaxSymlinks = 8;

// Go's errSymlink: an operation found a symbolic link to target, which
// doInRoot follows. Never seen outside os.
struct errSymlink final : errorInterface {
    explicit errSymlink(std::string t) : target(std::move(t)) {}
    string Error() const override { panic("errSymlink is not user-visible"); }
    std::string target;
};

inline const errSymlink* asSymlink(const error& err) { return dynamic_cast<const errSymlink*>(err.get()); }

// Whether err is the syscall::Errno target (Go's err == syscall.EEXIST and
// the like).
inline bool isErrno(const error& err, const error& target) {
    int e = errnoOf(err);
    return e != 0 && e == errnoOf(target);
}

// The result of splitPathInRoot.
struct splitResult {
    std::vector<std::string> parts;
    bool endsInSlash = false;
    error err;
};

// Go's splitPathInRoot: splits a path into components and joins it with
// the given prefix and suffix. The path is relative to a Root, and must not
// be absolute, volume-relative, or "". "." components are removed, except
// in the last component. endsInSlash reports whether the path ends in one
// or more slashes. On Windows the path is cleaned first (rootCleanPath).
splitResult splitPathInRoot(std::string_view s, std::span<const std::string> prefix,
                            std::span<const std::string> suffix);

// Flags for doInRoot.
enum : unsigned {
    // Don't apply special handling for paths which end in one or more
    // slashes.
    doInRootNoHandleTerminalSlash = 1 << 0,
    // The operation is creating a directory: when a path ends in /, the
    // last path component may name a file which does not exist.
    doInRootCreatingDirectory = 1 << 1,
    // Resolve symlinks in the last path component when a path ends in /,
    // even on Windows ("symlink/" is the link target of "symlink"), as
    // POSIX path operations do and most Windows operations don't.
    doInRootAlwaysResolveTerminalSlash = 1 << 2,
};

// The calls each system defines (root_unix.cpp, root_windows.cpp), after
// Go's root_unix.go and root_windows.go.

// Go's openRootNolog (OpenRoot) and openRootInRoot (Root.OpenRoot).
std::pair<ptr<Root>, error> openRootNolog(std::string_view name);
std::pair<ptr<Root>, error> openRootInRoot(Root& r, std::string_view name);
// Go's rootOpenFileNolog: Root.OpenFile.
std::pair<ptr<File>, error> rootOpenFileNolog(Root& r, std::string_view name, int flag, FileMode perm);
// Go's rootOpenDir: name in parent as a directory, without following a
// symbolic link (an errSymlink).
std::pair<sysfdType, error> rootOpenDir(sysfdType parent, const std::string& name);
// Go's rootStat: Root.Stat and Root.Lstat.
std::pair<ptr<FileInfo>, error> rootStat(Root& r, std::string_view name, bool lstat);
// Go's rootSymlink: Root.Symlink.
error rootSymlink(Root& r, std::string_view oldname, std::string_view newname);
// The operations on name in parent (Go's chmodat and friends).
error chmodat(sysfdType parent, const std::string& name, FileMode mode);
error chownat(sysfdType parent, const std::string& name, int uid, int gid);
error lchownat(sysfdType parent, const std::string& name, int uid, int gid);
error chtimesat(sysfdType parent, const std::string& name, time::Time atime, time::Time mtime);
error mkdirat(sysfdType parent, const std::string& name, FileMode perm);
error removeat(sysfdType parent, const std::string& name);
error renameat(sysfdType oldfd, const std::string& oldname, sysfdType newfd, const std::string& newname);
error linkat(sysfdType oldfd, const std::string& oldname, sysfdType newfd, const std::string& newname);
std::pair<std::string, error> readlinkat(sysfdType parent, const std::string& name);
std::pair<ptr<FileInfo>, error> lstatat(sysfdType parent, const std::string& name);
// Go's checkSymlink: errSymlink if name is a symbolic link, otherwise
// origError.
error checkSymlink(sysfdType parent, const std::string& name, error origError);
// Go's isLink: whether fi is a symbolic link (on Windows, or another name
// surrogate reparse point, such as a junction).
bool isLink(const FileInfo& fi);

// Go's isDirectoryLink: whether fi, a link, is a directory link
// (Windows' links are file or directory links; Unix's are neither).
bool isDirectoryLink(const FileInfo& fi);
// Go's removeAllFrom: removes base, and what it holds, in parentFd.
error removeAllFrom(sysfdType parentFd, const std::string& base);

// Go's modeAt: the mode of name in parent, not following a link.
inline std::pair<FileMode, error> modeAt(sysfdType parent, const std::string& name) {
    auto [fi, err] = lstatat(parent, name);
    if (err) return {0, err};
    return {fi->Mode(), nullptr};
}

using OpenDirFunc = std::function<std::pair<sysfdType, error>(sysfdType parent, const std::string& name)>;

// Go's doInRoot: performs an operation on a path in a Root.
//
// It calls f with the FD or handle for the directory containing the last
// path element, the name of the last path element (not including
// slashes), and whether the original path ended in one or more slashes.
// For example, given the path a/b/c it calls f with the FD for a/b and the
// name "c".
//
// It applies special handling for paths ending in a slash: when a path
// ends in a slash (for example "a/b/"), doInRoot checks the final
// component ("b") before calling f. If the final component is a symlink,
// doInRoot resolves it. If the final component is neither a symlink nor a
// directory, doInRoot returns ENOTDIR. doInRootNoHandleTerminalSlash turns
// this off.
//
// If openDirFunc is set, it is called to open intermediate path elements
// (rootOpenDir otherwise). For example, given the path a/b/c openDirFunc
// is called to open a and a/b in turn.
//
// f or openDirFunc may return errSymlink to say that the path element is a
// symlink which should be followed. This can result in f being called
// multiple times with different names. For example, given the path "link"
// which is a symlink to "target", f is called with the path "link",
// returns errSymlink("target"), and is called again with the path
// "target".
//
// If f or openDirFunc return a PathError, doInRoot sets its Path to the
// full path which caused the error.
template <typename T, typename F>
std::pair<T, error> doInRoot(Root& r, std::string_view name, unsigned flags, const OpenDirFunc& openDirFunc, F&& f) {
    rootImpl& root = rootImpl::of(r);
    if (error err = root.incref()) return {T{}, err};
    struct unref {
        rootImpl& r;
        ~unref() { r.decref(); }
    } unref_{root};

    auto [parts, endsInSlash, serr] = splitPathInRoot(name, {}, {});
    if (serr) return {T{}, serr};
    const OpenDirFunc& openDir = openDirFunc ? openDirFunc : OpenDirFunc(rootOpenDir);

    const sysfdType rootfd = root.fd;
    sysfdType dirfd = rootfd;
    struct closer {
        sysfdType& dirfd;
        sysfdType rootfd;
        void reset() {
            if (dirfd != rootfd) closeSysfd(dirfd);
            dirfd = rootfd;
        }
        ~closer() { reset(); }
    } closer_{dirfd, rootfd};

    // When resolving .. path components, we restart path resolution from
    // the root. (We can't openat(dir, "..") to move up to the parent
    // directory, because dir may have moved since we opened it.) To limit
    // how many opens a malicious path can cause us to perform, we set a
    // limit on the total number of path steps and the total number of
    // restarts caused by .. components. If *both* limits are exceeded, we
    // halt the operation.
    constexpr int maxSteps = 255;
    constexpr int maxRestarts = 8;

    std::size_t i = 0;
    int steps = 0;
    int restarts = 0;
    int symlinks = 0;
    for (;;) {
        steps++;
        if (steps > maxSteps && restarts > maxRestarts) return {T{}, syscall::ENAMETOOLONG_};

        if (parts[i] == "..") {
            // Resolve one or more parent ("..") path components.
            //
            // Rewrite the original path, removing the elements eliminated
            // by ".." components, and start over from the beginning.
            restarts++;
            std::size_t end = i + 1;
            while (end < parts.size() && parts[end] == "..") end++;
            std::size_t count = end - i;
            if (count > i) return {T{}, errPathEscapes};
            parts.erase(parts.begin() + std::ptrdiff_t(i - count), parts.begin() + std::ptrdiff_t(end));
            if (parts.empty()) parts = {"."};
            i = 0;
            closer_.reset();
            continue;
        }

        T ret{};
        error err;
        if (parts[i].find('\0') != std::string::npos) {
            // Go's system calls refuse a name with a NUL byte.
            return {T{}, syscall::EINVAL_};
        }
        if (i == parts.size() - 1) {
            // This is the last path element.
            if (endsInSlash && !(flags & doInRootNoHandleTerminalSlash)) {
                auto [fi, lerr] = lstatat(dirfd, parts[i]);
                if (IsNotExist(lerr) && (flags & doInRootCreatingDirectory)) {
                    // The path ends in a slash, the last path component
                    // does not exist, and we are creating a directory.
                    // This is fine.
                    err = nullptr;
                } else if (lerr) {
                    return {T{}, lerr};
                } else if (fi->Mode().Type() == ModeDir) {
                    // OK
                } else if (isLink(*fi)) {
#if defined(_WIN32)
                    if (flags & doInRootAlwaysResolveTerminalSlash) {
                        err = checkSymlink(dirfd, parts[i], syscall::ENOTDIR_);
                    } else if (!isDirectoryLink(*fi)) {
                        err = syscall::ENOTDIR_;
                    }
#else
                    err = checkSymlink(dirfd, parts[i], syscall::ENOTDIR_);
#endif
                } else {
                    return {T{}, syscall::ENOTDIR_};
                }
            }

            // Call f to decide what to do with it. If f returns
            // errSymlink, this element is a symlink which should be
            // followed.
            if (!err) {
                std::tie(ret, err) = f(dirfd, parts[i], endsInSlash);
                if (!err) return {std::move(ret), nullptr};
            }
        } else {
            auto [fd, oerr] = openDir(dirfd, parts[i]);
            err = oerr;
            if (!err) {
                if (dirfd != rootfd) closeSysfd(dirfd);
                dirfd = fd;
            }
        }

        if (!err) {
            i++;
            continue;
        }
        if (auto* e = asSymlink(err)) {
            symlinks++;
            if (symlinks > rootMaxSymlinks) return {T{}, syscall::ELOOP_};
            bool lastPart = i == parts.size() - 1;
            auto split = splitPathInRoot(e->target, std::span(parts).first(i), std::span(parts).subspan(i + 1));
            if (split.err) return {T{}, split.err};
            if (lastPart && split.endsInSlash) {
                // If a link target in the final path component ends in a
                // slash, then the path now ends in a slash.
                endsInSlash = true;
            }
            if (split.parts.size() < i ||
                !std::equal(parts.begin(), parts.begin() + std::ptrdiff_t(i), split.parts.begin())) {
                // Some component in the path which we have already
                // traversed has changed. We need to restart parsing from
                // the root.
                i = 0;
                closer_.reset();
            }
            parts = std::move(split.parts);
            continue;
        }
        if (auto* e = dynamic_cast<const PathError*>(err.get())) {
            // This is strings.Join(parts[:i+1], PathSeparator).
            std::string path = parts[0];
            for (std::size_t k = 1; k <= i && k < parts.size(); k++) path += PathSeparator + parts[k];
            return {T{}, pathError(e->Op.view(), path, e->Err)};
        }
        return {T{}, err};
    }
}

}  // namespace gopp::os::detail
