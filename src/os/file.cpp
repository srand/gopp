// os.File and the calls on paths that all systems share, after Go's
// os/file.go and file_posix.go; file_unix.cpp and file_windows.cpp have
// the rest.
#include "internal.hpp"

#include "../runtime/runtime.hpp"

#include <gopp/io.hpp>
#include <gopp/os.hpp>

#include <algorithm>
#include <functional>
#include <mutex>
#include <string>

namespace gopp::os {

namespace {

const error errWriteAtInAppendMode = errors::detail::forever(errors::New("os: invalid use of WriteAt on file opened with O_APPEND"));

}  // namespace

namespace detail {

std::string joinPath(std::string_view dir, std::string_view name) {
    std::string s(dir);
    if (s.empty() || !IsPathSeparator(s.back())) s += PathSeparator;
    s += name;
    return s;
}

}  // namespace detail

File::File(std::unique_ptr<detail::fileImpl> impl) noexcept : f_(std::move(impl)) {}

File::~File() = default;

const string& File::Name() const noexcept { return f_->name; }

error File::wrapErr(std::string_view op, error err) const {
    if (!err || err == io::EOF_) return err;
    if (err == poll::ErrFileClosing) err = ErrClosed;
    return detail::pathError(op, f_->name.view(), std::move(err));
}

std::pair<isize, error> File::Read(std::span<byte> p) {
    f_->ready();
    auto [n, e] = f_->pfd.Read(p);
    return {n, wrapErr("read", std::move(e))};
}

std::pair<isize, error> File::ReadAt(std::span<byte> p, int64 off) {
    if (off < 0) return {0, detail::pathError("readat", f_->name.view(), errors::New("negative offset"))};
    f_->ready();
    isize n = 0;
    while (!p.empty()) {
        auto [m, e] = f_->pfd.Pread(p, off);
        if (e) return {n, wrapErr("read", std::move(e))};
        n += m;
        p = p.subspan(static_cast<std::size_t>(m));
        off += m;
    }
    return {n, nullptr};
}

std::pair<isize, error> File::Write(std::span<const byte> p) {
    f_->ready();
    auto [n, e] = f_->pfd.Write(p);
    if (n < 0) n = 0;
    error err;
    if (static_cast<std::size_t>(n) != p.size()) err = io::ErrShortWrite;
#if !defined(_WIN32)
    // Go's epipecheck: a broken standard output or error kills the program
    // with SIGPIPE, as it would a C program. (Windows has no SIGPIPE.)
    if (f_->stdoutOrErr && detail::errnoOf(e) == EPIPE) runtime::sigpipe();
#endif
    if (e) err = wrapErr("write", std::move(e));
    return {n, err};
}

std::pair<isize, error> File::WriteString(std::string_view s) { return Write(as_bytes(s)); }

std::pair<isize, error> File::WriteAt(std::span<const byte> p, int64 off) {
    if (f_->appendMode) return {0, errWriteAtInAppendMode};
    if (off < 0) return {0, detail::pathError("writeat", f_->name.view(), errors::New("negative offset"))};
    f_->ready();
    isize n = 0;
    while (!p.empty()) {
        auto [m, e] = f_->pfd.Pwrite(p, off);
        n += m;
        if (e) return {n, wrapErr("write", std::move(e))};
        p = p.subspan(static_cast<std::size_t>(m));
        off += m;
    }
    return {n, nullptr};
}

std::pair<int64, error> File::Seek(int64 offset, int whence) {
    {
        // Seeking restarts reading the directory.
        std::lock_guard l(f_->dirMu);
        f_->dir.reset();
    }
    auto [r, e] = f_->pfd.Seek(offset, whence);
    if (e) return {0, wrapErr("seek", std::move(e))};
    return {r, nullptr};
}

error File::Close() {
    {
        std::lock_guard l(f_->dirMu);
        f_->dir.reset();
    }
    if (error e = f_->pfd.Close()) {
        if (e == poll::ErrFileClosing) e = ErrClosed;
        return detail::pathError("close", f_->name.view(), std::move(e));
    }
    return nullptr;
}

error File::Sync() { return wrapErr("sync", f_->pfd.Fsync()); }
error File::Truncate(int64 size) { return wrapErr("truncate", f_->pfd.Ftruncate(size)); }
error File::Chmod(FileMode mode) { return wrapErr("chmod", f_->pfd.Fchmod(detail::syscallMode(mode))); }
error File::Chown(int uid, int gid) { return wrapErr("chown", f_->pfd.Fchown(uid, gid)); }
error File::Chdir() { return wrapErr("chdir", f_->pfd.Fchdir()); }

namespace {

// Deadline errors aren't wrapped, as in Go; a closed file's is ErrClosed.
error deadlineError(error e) { return e == poll::ErrFileClosing ? ErrClosed : e; }

}  // namespace

error File::SetDeadline(time::Time t) {
    f_->ready();
    return deadlineError(f_->pfd.SetDeadline(t, 'r' + 'w'));
}

error File::SetReadDeadline(time::Time t) {
    f_->ready();
    return deadlineError(f_->pfd.SetDeadline(t, 'r'));
}

error File::SetWriteDeadline(time::Time t) {
    f_->ready();
    return deadlineError(f_->pfd.SetDeadline(t, 'w'));
}

std::pair<ptr<File>, error> Open(std::string_view name) { return OpenFile(name, O_RDONLY_, 0); }

std::pair<ptr<File>, error> Create(std::string_view name) {
    return OpenFile(name, O_RDWR_ | O_CREATE_ | O_TRUNC_, 0666);
}

std::pair<slice<byte>, error> ReadFile(std::string_view name) {
    auto [f, err] = Open(name);
    if (err) return {slice<byte>(), err};
    int64 statSize = 0;
    if (auto [fi, e] = f->Stat(); !e) statSize = fi->Size();
    auto r = detail::readFileContents(statSize, [&](std::span<byte> p) { return f->Read(p); });
    f->Close();
    return r;
}

namespace detail {

std::pair<slice<byte>, error> readFileContents(int64 statSize,
                                                 const std::function<std::pair<isize, error>(std::span<byte>)>& read) {
    // Room for the whole file and a byte for the read at its end, at least
    // 512 bytes: /proc's files claim size 0 but don't work if read in small
    // pieces.
    constexpr std::size_t minBuf = 512;
    bool zeroSize = statSize == 0;
    std::size_t size = static_cast<std::size_t>(statSize) + 1;
    if (size < minBuf) size = minBuf;
    slice<byte> data = slice<byte>::make(0, size);
    for (;;) {
        auto [n, e] = read(std::span<byte>(data.data() + data.len(), data.cap() - data.len()));
        data = data.Sub(0, data.len() + static_cast<std::size_t>(n));
        if (e) {
            if (e == io::EOF_) e = nullptr;
            return {data, e};
        }
        // Out of capacity, or a /proc-like zero-sized file: grow, so that
        // reads of zero-sized files always get a buffer of at least 512.
        std::size_t capRemain = data.cap() - data.len();
        if (capRemain == 0 || (zeroSize && capRemain < minBuf)) {
            slice<byte> grown = slice<byte>::make(data.len(), data.cap() + std::max(data.cap(), minBuf));
            std::copy(data.begin(), data.end(), grown.begin());
            data = std::move(grown);
        }
    }
}

}  // namespace detail

error WriteFile(std::string_view name, std::span<const byte> data, FileMode perm) {
    auto [f, err] = OpenFile(name, O_WRONLY_ | O_CREATE_ | O_TRUNC_, perm);
    if (err) return err;
    err = f->Write(data).second;
    if (error err1 = f->Close(); err1 && !err) err = err1;
    return err;
}

error WriteFile(std::string_view name, std::string_view data, FileMode perm) {
    return WriteFile(name, as_bytes(data), perm);
}

}  // namespace gopp::os
