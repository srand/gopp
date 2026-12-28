// os.File on Linux and macOS and the calls on paths, after Go's os/file_unix.go and
// file_posix.go.
#include "internal.hpp"

#include "../runtime/runtime.hpp"

#include <gopp/io.hpp>
#include <gopp/os.hpp>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <functional>
#include <string>

namespace gopp::os {

static_assert(O_RDONLY_ == O_RDONLY && O_WRONLY_ == O_WRONLY && O_RDWR_ == O_RDWR && O_CREATE_ == O_CREAT &&
              O_EXCL_ == O_EXCL && O_TRUNC_ == O_TRUNC && O_APPEND_ == O_APPEND && O_SYNC_ == O_SYNC);

namespace {

using detail::syscallMode;

bool setNonblock(int fd, bool nonblocking) {
    int fl = ::fcntl(fd, F_GETFL);
    if (fl < 0) return false;
    int nfl = nonblocking ? fl | O_NONBLOCK : fl & ~O_NONBLOCK;
    return nfl == fl || ::fcntl(fd, F_SETFL, nfl) == 0;
}

// The standard streams: made before main and never freed.
File& stdFile(int fd, const char* name) {
    int fl = ::fcntl(fd, F_GETFL);
    if (fl < 0) fl = 0;
    auto impl = std::make_unique<detail::fileImpl>(fd, string(name));
    impl->stdoutOrErr = fd == 1 || fd == 2;
    impl->appendMode = fl & O_APPEND;
    struct stat st;
    impl->pfd.setRegular(::fstat(fd, &st) == 0 && (S_ISREG(st.st_mode) || S_ISBLK(st.st_mode)));
    if (fl & O_NONBLOCK) {
        // Go makes a non-blocking descriptor pollable; the poller can't be
        // used before main, so it's registered on first use.
        impl->nonblock.store(true, std::memory_order_relaxed);
        impl->lazyPoll.store(true, std::memory_order_relaxed);
    }
    File* f = new File(std::move(impl));
    f->addRef();
    return *f;
}

}  // namespace

File& Stdin = stdFile(0, "/dev/stdin");
File& Stdout = stdFile(1, "/dev/stdout");
File& Stderr = stdFile(2, "/dev/stderr");

namespace detail {

ptr<File> newFile(int fd, string name, fileKind kind, bool nonBlocking, bool appendMode) {
    auto impl = std::make_unique<fileImpl>(fd, std::move(name));
    impl->stdoutOrErr = fd == 1 || fd == 2;
    impl->appendMode = appendMode;
    bool pollable = kind == fileKind::openFile || kind == fileKind::pipe || nonBlocking;
    struct stat st;
    bool haveSt = kind != fileKind::pipe && ::fstat(fd, &st) == 0;
#if defined(__APPLE__)
    // kqueue takes regular files and directories, but doesn't report them
    // properly, nor FIFOs: closing the last writer causes no event for the
    // readers. A descriptor that OpenFile didn't open is added all the same,
    // as in Go: whoever passed it knows what it's for.
    if (haveSt && (S_ISREG(st.st_mode) || S_ISDIR(st.st_mode) || S_ISFIFO(st.st_mode)) && kind == fileKind::openFile) {
        pollable = false;
    }
#else
    // epoll refuses regular files and directories; Go lets it fail on
    // Linux, but asking first saves two fcntls and an epoll_ctl.
    if (haveSt && (S_ISREG(st.st_mode) || S_ISDIR(st.st_mode)) && kind == fileKind::openFile && !nonBlocking) {
        pollable = false;
    }
#endif
    impl->pfd.setRegular(haveSt && (S_ISREG(st.st_mode) || S_ISBLK(st.st_mode)));
    bool clearNonblock = false;
    if (pollable) {
        if (nonBlocking) {
            impl->nonblock.store(true, std::memory_order_relaxed);
        } else if (setNonblock(fd, true)) {
            impl->nonblock.store(true, std::memory_order_relaxed);
            clearNonblock = true;
        } else {
            pollable = false;
        }
    }
    if (impl->pfd.Init(pollable) && clearNonblock) {
        if (setNonblock(fd, false)) impl->nonblock.store(false, std::memory_order_relaxed);
    }
    return make_ptr<File>(std::move(impl));
}

mode_t syscallMode(FileMode m) {
    mode_t o = static_cast<mode_t>(uint32(m.Perm()));
    if (m & ModeSetuid) o |= S_ISUID;
    if (m & ModeSetgid) o |= S_ISGID;
    if (m & ModeSticky) o |= S_ISVTX;
    return o;
}

void chtimesUtimes(time::Time atime, time::Time mtime, timespec ts[2]) {
    auto set = [](timespec& t, const time::Time& tm) {
        if (tm.IsZero()) {
            t.tv_sec = 0;
            t.tv_nsec = UTIME_OMIT;
        } else {
            int64 ns = tm.UnixNano();
            t.tv_sec = ns / 1000000000;
            t.tv_nsec = ns % 1000000000;
            if (t.tv_nsec < 0) {
                t.tv_sec--;
                t.tv_nsec += 1000000000;
            }
        }
    };
    set(ts[0], atime);
    set(ts[1], mtime);
}

}  // namespace detail

uintptr File::Fd() {
    f_->ready();
    if (f_->nonblock.exchange(false)) f_->pfd.SetBlocking();
    return static_cast<uintptr>(static_cast<intptr_t>(f_->pfd.Sysfd()));
}

ptr<File> NewFile(uintptr fd, string name) {
    int fdi = static_cast<int>(static_cast<intptr_t>(fd));
    if (fdi < 0) return nullptr;
    int fl = ::fcntl(fdi, F_GETFL);
    if (fl < 0) fl = 0;
    return detail::newFile(fdi, std::move(name), detail::fileKind::newFile, fl & O_NONBLOCK, fl & O_APPEND);
}

#if defined(__APPLE__)

namespace {

// Go's setStickyBit: according to sticky(8), neither open(2) nor mkdir(2)
// creates a file with the sticky bit set on macOS, so it's added to the
// permission bits afterwards.
error setStickyBit(std::string_view name) {
    auto [fi, err] = Stat(name);
    if (err) return err;
    return Chmod(name, fi->Mode() | ModeSticky);
}

}  // namespace

#endif

std::pair<ptr<File>, error> OpenFile(std::string_view name, int flag, FileMode perm) {
#if defined(__APPLE__)
    bool setSticky = (flag & O_CREATE_) && (perm & ModeSticky) && IsNotExist(Stat(name).second);
#endif
    std::string p;
    if (!detail::cpath(name, p)) return {nullptr, detail::pathError("open", name, detail::errnoError(EINVAL))};
    int e;
    int fd = detail::openAt(AT_FDCWD, p.c_str(), flag | O_CLOEXEC, syscallMode(perm), &e);
    if (e) return {nullptr, detail::pathError("open", name, detail::errnoError(e))};
#if defined(__APPLE__)
    if (setSticky) setStickyBit(name);
#endif
    return {detail::newFile(fd, string(name), detail::fileKind::openFile, flag & O_NONBLOCK, flag & O_APPEND), nullptr};
}

namespace {

// A call on one path that fails with a PathError.
template <typename F>
error pathCall(std::string_view op, std::string_view name, F&& f) {
    std::string p;
    if (!detail::cpath(name, p)) return detail::pathError(op, name, detail::errnoError(EINVAL));
    if (int e = detail::sys([&] { return f(p.c_str()); })) return detail::pathError(op, name, detail::errnoError(e));
    return nullptr;
}

// A call on two paths that fails with a LinkError: f(old, new), of
// runtime/fileio.hpp.
template <typename F>
error linkCall(std::string_view op, std::string_view oldname, std::string_view newname, F&& f) {
    std::string o, n;
    int e = 0;
    if (!detail::cpath(oldname, o) || !detail::cpath(newname, n)) {
        e = EINVAL;
    } else {
        e = static_cast<int>(-f(o.c_str(), n.c_str()));
    }
    if (e) return make_ptr<LinkError>(string(op), string(oldname), string(newname), detail::errnoError(e));
    return nullptr;
}

}  // namespace

error Mkdir(std::string_view name, FileMode perm) {
    std::string p;
    if (!detail::cpath(name, p)) return detail::pathError("mkdir", name, detail::errnoError(EINVAL));
    mode_t mode = syscallMode(perm);
    long r = runtime::fileMkdir(p.c_str(), mode);
    if (r < 0) return detail::pathError("mkdir", name, detail::errnoError(static_cast<int>(-r)));
#if defined(__APPLE__)
    if (perm & ModeSticky) {
        if (error err = setStickyBit(name)) {
            Remove(name);
            return err;
        }
    }
#endif
    return nullptr;
}

error Chdir(std::string_view dir) {
    return pathCall("chdir", dir, [](const char* p) { return ::chdir(p); });
}

error Remove(std::string_view name) {
    // unlink, then rmdir: which one fits is unknown, and asking would race.
    std::string p;
    if (!detail::cpath(name, p)) return detail::pathError("remove", name, detail::errnoError(EINVAL));
    int e = detail::unlinkAt(AT_FDCWD, p.c_str(), 0);
    if (e == 0) return nullptr;
    int e1 = detail::unlinkAt(AT_FDCWD, p.c_str(), AT_REMOVEDIR);
    if (e1 == 0) return nullptr;
    // Both failed: report rmdir's error unless it's ENOTDIR, which means
    // unlink's is the one that matters.
    if (e1 != ENOTDIR) e = e1;
    return detail::pathError("remove", name, detail::errnoError(e));
}

error Rename(std::string_view oldpath, std::string_view newpath) {
    // rename(2) replaces an empty directory; Go doesn't.
    if (auto [fi, err] = Lstat(newpath); !err && fi->IsDir()) {
        auto [ofi, oerr] = Lstat(oldpath);
        if (oerr) {
            error e = oerr;
            if (auto* pe = dynamic_cast<const PathError*>(e.get())) e = pe->Err;
            return make_ptr<LinkError>(string("rename"), string(oldpath), string(newpath), e);
        }
        if (newpath == oldpath || !SameFile(fi, ofi)) {
            return make_ptr<LinkError>(string("rename"), string(oldpath), string(newpath), detail::errnoError(EEXIST));
        }
    }
    return linkCall("rename", oldpath, newpath, runtime::fileRename);
}

error Truncate(std::string_view name, int64 size) {
    return pathCall("truncate", name, [&](const char* p) { return ::truncate(p, size); });
}

error Chmod(std::string_view name, FileMode mode) {
    return pathCall("chmod", name, [&](const char* p) { return ::chmod(p, syscallMode(mode)); });
}

error Chown(std::string_view name, int uid, int gid) {
    return pathCall("chown", name, [&](const char* p) {
        return ::chown(p, static_cast<uid_t>(uid), static_cast<gid_t>(gid));
    });
}

error Lchown(std::string_view name, int uid, int gid) {
    return pathCall("lchown", name, [&](const char* p) {
        return ::lchown(p, static_cast<uid_t>(uid), static_cast<gid_t>(gid));
    });
}

error Chtimes(std::string_view name, time::Time atime, time::Time mtime) {
    timespec ts[2];
    detail::chtimesUtimes(atime, mtime, ts);
    return pathCall("chtimes", name, [&](const char* p) { return ::utimensat(AT_FDCWD, p, ts, 0); });
}

error Link(std::string_view oldname, std::string_view newname) {
    return linkCall("link", oldname, newname, runtime::fileLink);
}

error Symlink(std::string_view oldname, std::string_view newname) {
    return linkCall("symlink", oldname, newname, runtime::fileSymlink);
}

std::pair<string, error> Readlink(std::string_view name) {
    std::string p;
    if (!detail::cpath(name, p)) return {{}, detail::pathError("readlink", name, detail::errnoError(EINVAL))};
    for (std::size_t len = 128;; len *= 2) {
        std::string b(len, '\0');
        ssize_t n = 0;
        int e = detail::sys([&] { return n = ::readlink(p.c_str(), b.data(), len); });
        if (e) return {{}, detail::pathError("readlink", name, detail::errnoError(e))};
        if (static_cast<std::size_t>(n) < len) return {string(b.data(), static_cast<std::size_t>(n)), nullptr};
    }
}

string TempDir() {
    string dir = Getenv("TMPDIR");
    if (dir.empty()) dir = string::fromStatic("/tmp");
    return dir;
}

std::tuple<ptr<File>, ptr<File>, error> Pipe() {
    int p[2];
#if defined(__APPLE__)
    // macOS has no pipe2: ForkLock keeps a child from inheriting the
    // descriptors in between (Go's pipe_unix.go).
    {
        syscall::ForkLock.RLock();
        int e = ::pipe(p) < 0 ? errno : 0;
        if (!e) {
            ::fcntl(p[0], F_SETFD, FD_CLOEXEC);
            ::fcntl(p[1], F_SETFD, FD_CLOEXEC);
        }
        syscall::ForkLock.RUnlock();
        if (e) return {nullptr, nullptr, NewSyscallError("pipe", detail::errnoError(e))};
    }
#else
    if (::pipe2(p, O_CLOEXEC) < 0) return {nullptr, nullptr, NewSyscallError("pipe2", detail::errnoError(errno))};
#endif
    return {detail::newFile(p[0], string::fromStatic("|0"), detail::fileKind::pipe, false),
            detail::newFile(p[1], string::fromStatic("|1"), detail::fileKind::pipe, false), nullptr};
}

int Getpagesize() noexcept { return static_cast<int>(::sysconf(_SC_PAGESIZE)); }

}  // namespace gopp::os
