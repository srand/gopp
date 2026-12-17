// os.File on Windows and the calls on paths, after Go 1.27.3's
// os/file_windows.go, file_posix.go and path_windows.go. Files are
// HANDLEs. As in Go, os::OpenFile opens them for synchronous I/O, whose
// calls block their thread (which hands its processor to another
// meanwhile), unless the flag has syscall::FILE_FLAG_OVERLAPPED_, which
// makes the File use the runtime's completion port; os::Pipe's pipes are
// synchronous too.
#if defined(_WIN32)

#include "internal.hpp"

#include <gopp/io.hpp>
#include <gopp/os.hpp>
#include <gopp/path/filepath.hpp>
#include <gopp/syscall.hpp>

#include "../runtime/windows.hpp"

#include <winioctl.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace gopp::os {

namespace {

// A path for a W call: false if it holds a NUL.
bool wide(std::string_view s, std::vector<uint16>& out) {
    auto [w, err] = syscall::UTF16FromString(s);
    if (err) return false;
    out = std::move(w);
    return true;
}

const wchar_t* wp(const std::vector<uint16>& v) { return reinterpret_cast<const wchar_t*>(v.data()); }

error lastErr() {
    DWORD e = ::GetLastError();
    return syscall::errnoError(static_cast<int>(e ? e : ERROR_INVALID_FUNCTION));
}

// Runs a Win32 call that may block as a blocking call; its BOOL.
template <typename F>
bool blockingWin(F&& f) {
    runtime::blockingCall b;
    return f();
}

// windows.IsNonblock: whether h was opened for overlapped I/O (neither
// FILE_SYNCHRONOUS_IO_ALERT nor _NONALERT in its mode).
bool isNonblock(HANDLE h) {
    struct IoStatusBlock {
        union {
            LONG Status;
            PVOID Pointer;
        };
        ULONG_PTR Information;
    };
    using fn = LONG(NTAPI*)(HANDLE, IoStatusBlock*, PVOID, ULONG, int);
    static fn query = [] {
        HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
        return ntdll ? reinterpret_cast<fn>(reinterpret_cast<void*>(::GetProcAddress(ntdll, "NtQueryInformationFile")))
                     : nullptr;
    }();
    if (!query) return false;
    constexpr int fileModeInformation = 16;
    constexpr ULONG fileSynchronousIoAlert = 0x10, fileSynchronousIoNonalert = 0x20;
    IoStatusBlock iosb{};
    ULONG mode = 0;
    if (query(h, &iosb, &mode, sizeof(mode), fileModeInformation) < 0) return false;
    return (mode & (fileSynchronousIoAlert | fileSynchronousIoNonalert)) == 0;
}

// The standard streams: made before main and never freed.
File& stdFile(DWORD which, const char* name) {
    HANDLE h = ::GetStdHandle(which);
    syscall::Handle sh = h ? reinterpret_cast<syscall::Handle>(h) : syscall::InvalidHandle;
    ptr<File> f = detail::newFile(sh, string(name), detail::fileKind::newFile, false);
    detail::fileImpl::of(*f).stdoutOrErr = which != STD_INPUT_HANDLE;
    File* raw = f.get();
    raw->addRef();
    return *raw;
}

}  // namespace

File& Stdin = stdFile(STD_INPUT_HANDLE, "/dev/stdin");
File& Stdout = stdFile(STD_OUTPUT_HANDLE, "/dev/stdout");
File& Stderr = stdFile(STD_ERROR_HANDLE, "/dev/stderr");

namespace detail {

ptr<File> newFile(syscall::Handle h, string name, fileKind kind, bool nonBlocking) {
    poll::fileKind typ = poll::fileKind::file;
    HANDLE wh = reinterpret_cast<HANDLE>(h);
    switch (kind) {
    case fileKind::newFile:
    case fileKind::openFile: {
        auto [t, err] = syscall::GetFileType(h);
        if (err || t == syscall::FILE_TYPE_CHAR_) {
            DWORD m;
            if (::GetConsoleMode(wh, &m)) typ = poll::fileKind::console;
        } else if (t == syscall::FILE_TYPE_PIPE_) {
            typ = poll::fileKind::pipe;
        }
        if (kind == fileKind::newFile && wh != ::GetStdHandle(STD_INPUT_HANDLE)) nonBlocking = isNonblock(wh);
        break;
    }
    case fileKind::pipe: typ = poll::fileKind::pipe; break;
    case fileKind::console: typ = poll::fileKind::console; break;
    }
    auto impl = std::make_unique<fileImpl>(h, std::move(name));
    // A failure leaves the handle synchronous, as in Go, which ignores it.
    (void)impl->pfd.Init(typ, nonBlocking, kind == fileKind::newFile);
    return make_ptr<File>(std::move(impl));
}

uint32 syscallMode(FileMode m) { return uint32(m.Perm()); }

std::string fixLongPath(std::string_view path) {
    // Windows 10 1607 and later take long paths when the process says so
    // in its manifest and the system allows them; Go checks that
    // (windows.CanUseLongPaths). go++ doesn't, and adds the prefix to the
    // paths that need it, as Go does without long path support.
    if (path.size() >= 4) {
        if (path.substr(0, 4) == "\\??\\") return std::string(path);
        if (IsPathSeparator(path[0]) && IsPathSeparator(path[1]) && path[2] == '?' && IsPathSeparator(path[3])) {
            return std::string(path);
        }
    }
    std::size_t pathLength = path.size();
    if (!filepath::IsAbs(path)) {
        auto [wd, err] = syscall::Getwd();
        pathLength += wd.size() + 1;
    }
    // MAX_PATH is 260, but a directory's path must leave room for an 8.3
    // name: 248.
    if (pathLength < 248) return std::string(path);
    bool isUNC = false, isDevice = false;
    if (path.size() >= 2 && IsPathSeparator(path[0]) && IsPathSeparator(path[1])) {
        if (path.size() >= 4 && path[2] == '.' && IsPathSeparator(path[3])) {
            isDevice = true;  // \\.\device
        } else {
            isUNC = true;  // \\server\share
        }
    }
    auto [full, err] = syscall::FullPath(path);
    if (err) return std::string(path);
    std::string f(full.view());
    if (isUNC) return "\\\\?\\UNC\\" + f.substr(2);
    if (isDevice) return f;
    return "\\\\?\\" + f;
}

std::pair<std::string_view, std::string_view> splitPath(std::string_view path) {
    if (path.empty()) return {".", "."};
    // Keep the volume name and its root separator.
    std::size_t prefixlen = volumeNameLen(path);
    if (path.size() > prefixlen && IsPathSeparator(path[prefixlen])) {
        if (prefixlen == 0) {
            prefixlen = 1;
        } else if (path[prefixlen - 1] == ':') {
            prefixlen++;
        }
    }
    // Remove trailing slashes.
    std::ptrdiff_t i = static_cast<std::ptrdiff_t>(path.size()) - 1;
    std::ptrdiff_t pl = static_cast<std::ptrdiff_t>(prefixlen);
    while (i >= pl && IsPathSeparator(path[std::size_t(i)])) i--;
    path = path.substr(0, std::size_t(i + 1));
    // The base name.
    while (i >= pl && !IsPathSeparator(path[std::size_t(i)])) i--;
    std::string_view basename = path.substr(std::size_t(i + 1));
    if (basename.empty()) basename = ".";
    // The directory, without trailing slashes.
    while (i >= pl && IsPathSeparator(path[std::size_t(i)])) i--;
    std::string_view dirname = path.substr(0, std::size_t(i + 1));
    if (dirname.empty()) dirname = ".";
    return {dirname, basename};
}

std::string dirname(std::string_view path) {
    std::size_t vol = volumeNameLen(path);
    std::ptrdiff_t i = static_cast<std::ptrdiff_t>(path.size()) - 1;
    while (i >= std::ptrdiff_t(vol) && !IsPathSeparator(path[std::size_t(i)])) i--;
    std::string dir(path.substr(vol, std::size_t(i + 1) - vol));
    if (dir.size() > 1 && IsPathSeparator(dir.back())) dir.pop_back();
    if (dir.empty()) dir = ".";
    return std::string(path.substr(0, vol)) + dir;
}

}  // namespace detail

uintptr File::Fd() {
    // Taken off the completion port, so that it can be used directly.
    // File.Fd has no error to report a failure with: it's up to the caller
    // not to call it with I/O in flight.
    (void)f_->pfd.DisassociateIOCP();
    return f_->pfd.Sysfd();
}

ptr<File> NewFile(uintptr fd, string name) {
    if (fd == syscall::InvalidHandle) return nullptr;
    return detail::newFile(fd, std::move(name), detail::fileKind::newFile, false);
}

std::pair<ptr<File>, error> OpenFile(std::string_view name, int flag, FileMode perm) {
    if (name.empty()) return {nullptr, detail::pathError("open", name, syscall::ENOENT_)};
    std::string path = detail::fixLongPath(name);
    auto [h, err] = syscall::Open(path, flag | syscall::O_CLOEXEC_, detail::syscallMode(perm));
    if (err) return {nullptr, detail::pathError("open", name, err)};
    bool nonblocking = (flag & syscall::FILE_FLAG_OVERLAPPED_) != 0;
    ptr<File> f = detail::newFile(h, string(name), detail::fileKind::openFile, nonblocking);
    detail::fileImpl::of(*f).appendMode = (flag & O_APPEND_) != 0;
    return {f, nullptr};
}

error Mkdir(std::string_view name, FileMode perm) {
    if (error e = syscall::Mkdir(detail::fixLongPath(name), detail::syscallMode(perm))) {
        return detail::pathError("mkdir", name, e);
    }
    return nullptr;
}

error Chdir(std::string_view dir) {
    if (error e = syscall::Chdir(dir)) return detail::pathError("chdir", dir, e);
    return nullptr;
}

error Remove(std::string_view name) {
    std::vector<uint16> p;
    if (!wide(detail::fixLongPath(name), p)) return detail::pathError("remove", name, syscall::EINVAL_);
    // Go first tries to remove the name as a file; if that fails, as a
    // directory, and works out which error to report from there.
    if (blockingWin([&] { return ::DeleteFileW(wp(p)); })) return nullptr;
    error e = lastErr();
    if (blockingWin([&] { return ::RemoveDirectoryW(wp(p)); })) return nullptr;
    error e1 = lastErr();
    if (detail::errnoOf(e1) != detail::errnoOf(e)) {
        DWORD a = ::GetFileAttributesW(wp(p));
        if (a == INVALID_FILE_ATTRIBUTES) {
            e = lastErr();
        } else if (a & FILE_ATTRIBUTE_DIRECTORY) {
            e = e1;
        } else if (a & FILE_ATTRIBUTE_READONLY) {
            // A read-only file can't be deleted: make it writable first.
            if (::SetFileAttributesW(wp(p), a & ~DWORD(FILE_ATTRIBUTE_READONLY))) {
                if (blockingWin([&] { return ::DeleteFileW(wp(p)); })) return nullptr;
                e = lastErr();
            }
        }
    }
    return detail::pathError("remove", name, e);
}

error Rename(std::string_view oldpath, std::string_view newpath) {
    // windows.Rename: MoveFileEx, which replaces newpath unless it's a
    // directory.
    std::vector<uint16> from, to;
    error e;
    if (!wide(detail::fixLongPath(oldpath), from) || !wide(detail::fixLongPath(newpath), to)) {
        e = syscall::EINVAL_;
    } else if (!blockingWin([&] { return ::MoveFileExW(wp(from), wp(to), MOVEFILE_REPLACE_EXISTING); })) {
        e = lastErr();
    }
    if (e) return make_ptr<LinkError>(string("rename"), string(oldpath), string(newpath), e);
    return nullptr;
}

error Truncate(std::string_view name, int64 size) {
    auto [f, e] = OpenFile(name, O_WRONLY_, 0666);
    if (e) return e;
    error e1 = f->Truncate(size);
    f->Close();
    return e1;
}

error Chmod(std::string_view name, FileMode mode) {
    if (error e = syscall::Chmod(detail::fixLongPath(name), detail::syscallMode(mode))) {
        return detail::pathError("chmod", name, e);
    }
    return nullptr;
}

error Chown(std::string_view name, int, int) { return detail::pathError("chown", name, syscall::EWINDOWS_); }

error Lchown(std::string_view name, int, int) { return detail::pathError("lchown", name, syscall::EWINDOWS_); }

error Chtimes(std::string_view name, time::Time atime, time::Time mtime) {
    syscall::Timespec ts[2];
    auto set = [](syscall::Timespec& t, const time::Time& tm) {
        if (tm.IsZero()) t = syscall::Timespec{-1, -1};  // _UTIME_OMIT
        else t = syscall::NsecToTimespec(tm.UnixNano());
    };
    set(ts[0], atime);
    set(ts[1], mtime);
    if (error e = syscall::UtimesNano(detail::fixLongPath(name), ts)) return detail::pathError("chtimes", name, e);
    return nullptr;
}

error Link(std::string_view oldname, std::string_view newname) {
    std::vector<uint16> o, n;
    error e;
    if (!wide(detail::fixLongPath(newname), n) || !wide(detail::fixLongPath(oldname), o)) {
        e = syscall::EINVAL_;
    } else if (!blockingWin([&] { return ::CreateHardLinkW(wp(n), wp(o), nullptr); })) {
        e = lastErr();
    }
    if (e) return make_ptr<LinkError>(string("link"), string(oldname), string(newname), e);
    return nullptr;
}

error Symlink(std::string_view oldname0, std::string_view newname) {
    // '/' doesn't work in a link's content.
    std::string oldname(filepath::FromSlash(oldname0).view());
    // Whether the link is to a directory: the destination, relative to
    // the link's directory, or its volume.
    std::string destpath = oldname;
    if (detail::volumeNameLen(oldname) == 0) {
        if (!oldname.empty() && IsPathSeparator(oldname[0])) {
            // Relative to the volume of newname.
            if (auto v = filepath::VolumeName(newname); !v.empty()) destpath = std::string(v.view()) + oldname;
        } else {
            destpath = detail::dirname(newname) + "\\" + oldname;
        }
    }
    auto [fi, serr] = Stat(destpath);
    bool isdir = !serr && fi->IsDir();
    auto linkErr = [&](error e) {
        return make_ptr<LinkError>(string("symlink"), string(oldname), string(newname), std::move(e));
    };
    std::vector<uint16> n, o;
    if (!wide(detail::fixLongPath(newname), n)) return linkErr(syscall::EINVAL_);
    // A relative link's content stays relative: fixLongPath would make it
    // absolute.
    if (!wide(filepath::IsAbs(oldname) ? detail::fixLongPath(oldname) : oldname, o)) return linkErr(syscall::EINVAL_);
    DWORD flags = SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE;
    if (isdir) flags |= SYMBOLIC_LINK_FLAG_DIRECTORY;
    if (!::CreateSymbolicLinkW(wp(n), wp(o), flags)) {
        // Windows before 10 1703 doesn't know the unprivileged flag.
        flags &= ~DWORD(SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE);
        if (!::CreateSymbolicLinkW(wp(n), wp(o), flags)) return linkErr(lastErr());
    }
    return nullptr;
}

namespace {

// The reparse data of a symbolic link or junction (ntifs.h's
// REPARSE_DATA_BUFFER, which user-mode headers don't have).
struct reparseDataHeader {
    ULONG ReparseTag;
    USHORT ReparseDataLength;
    USHORT Reserved;
};
struct symlinkReparseBuffer {
    USHORT SubstituteNameOffset;
    USHORT SubstituteNameLength;
    USHORT PrintNameOffset;
    USHORT PrintNameLength;
    ULONG Flags;
};
struct mountPointReparseBuffer {
    USHORT SubstituteNameOffset;
    USHORT SubstituteNameLength;
    USHORT PrintNameOffset;
    USHORT PrintNameLength;
};
constexpr ULONG ioReparseTagMountPoint = 0xA0000003;
constexpr ULONG ioReparseTagSymlink = 0xA000000C;
constexpr ULONG symlinkFlagRelative = 1;
constexpr DWORD maximumReparseDataBufferSize = 16 * 1024;

// Go's normaliseLinkPath: \??\C:\foo is C:\foo, \??\UNC\foo is \\foo, and
// \??\Volume{abc}\ is \\?\Volume{abc}\.
std::string normaliseLinkPath(std::string path) {
    if (path.size() < 4 || path.substr(0, 4) != "\\??\\") return path;  // unexpected: as it is
    std::string s = path.substr(4);
    if (s.size() >= 2 && s[1] == ':') return s;
    if (s.size() >= 4 && s.substr(0, 4) == "UNC\\") return "\\\\" + s.substr(4);
    return "\\\\?\\" + s;
}

// The path in a reparse buffer: off and len are in bytes from pathBuffer.
std::string reparsePath(const byte* pathBuffer, const byte* end, USHORT off, USHORT len) {
    if (pathBuffer + off + len > end) return {};
    std::vector<uint16> u(len / 2);
    std::memcpy(u.data(), pathBuffer + off, len / 2 * 2);
    return std::string(syscall::UTF16ToString(u).view());
}

std::pair<std::string, error> readReparseLink(std::string_view path) {
    std::vector<uint16> p;
    if (!wide(path, p)) return {{}, syscall::EINVAL_};
    // FILE_FLAG_OPEN_REPARSE_POINT: the link itself, not where it leads.
    HANDLE h = ::CreateFileW(wp(p), 0, 0, nullptr, OPEN_EXISTING,
                             FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {{}, lastErr()};
    auto r = detail::readReparseLinkHandle(reinterpret_cast<syscall::Handle>(h));
    ::CloseHandle(h);
    return r;
}

}  // namespace

std::pair<std::string, error> detail::readReparseLinkHandle(syscall::Handle fd) {
    HANDLE h = reinterpret_cast<HANDLE>(fd);
    std::vector<byte> buf(maximumReparseDataBufferSize);
    DWORD bytesReturned = 0;
    BOOL ok = blockingWin([&] {
        return ::DeviceIoControl(h, FSCTL_GET_REPARSE_POINT, nullptr, 0, buf.data(), static_cast<DWORD>(buf.size()),
                                 &bytesReturned, nullptr);
    });
    if (!ok) return {{}, lastErr()};
    const byte* end = buf.data() + bytesReturned;
    reparseDataHeader hdr;
    std::memcpy(&hdr, buf.data(), sizeof(hdr));
    const byte* body = buf.data() + sizeof(hdr);
    switch (hdr.ReparseTag) {
    case ioReparseTagSymlink: {
        symlinkReparseBuffer rb;
        std::memcpy(&rb, body, sizeof(rb));
        std::string s = reparsePath(body + sizeof(rb), end, rb.SubstituteNameOffset, rb.SubstituteNameLength);
        if (rb.Flags & symlinkFlagRelative) return {s, nullptr};
        return {normaliseLinkPath(s), nullptr};
    }
    case ioReparseTagMountPoint: {
        mountPointReparseBuffer rb;
        std::memcpy(&rb, body, sizeof(rb));
        return {normaliseLinkPath(reparsePath(body + sizeof(rb), end, rb.SubstituteNameOffset, rb.SubstituteNameLength)),
                nullptr};
    }
    default:
        // Another kind of reparse point: not a link.
        return {{}, syscall::ENOENT_};
    }
}

std::pair<string, error> Readlink(std::string_view name) {
    auto [s, err] = readReparseLink(detail::fixLongPath(name));
    if (err) return {{}, detail::pathError("readlink", name, err)};
    return {string(s), nullptr};
}

string TempDir() {
    // GetTempPath2W (Windows 11, and 10 since 2022) where it exists, as Go.
    using fn = DWORD(WINAPI*)(DWORD, LPWSTR);
    static fn getTempPath = [] {
        HMODULE k = ::GetModuleHandleW(L"kernel32.dll");
        auto f = k ? reinterpret_cast<fn>(reinterpret_cast<void*>(::GetProcAddress(k, "GetTempPath2W"))) : nullptr;
        return f ? f : &::GetTempPathW;
    }();
    DWORD n = MAX_PATH;
    for (;;) {
        std::vector<uint16> b(n);
        n = getTempPath(static_cast<DWORD>(b.size()), reinterpret_cast<LPWSTR>(b.data()));
        if (n > b.size()) continue;
        if (n == 3 && b[1] == ':' && b[2] == '\\') {
            // Do nothing for paths like "C:\".
        } else if (n > 0 && b[n - 1] == '\\') {
            // Otherwise remove the terminating backslash.
            n--;
        }
        return syscall::UTF16ToString(std::span<const uint16>(b.data(), n));
    }
}

std::tuple<ptr<File>, ptr<File>, error> Pipe() {
    syscall::Handle p[2];
    if (error e = syscall::Pipe(p)) return {nullptr, nullptr, NewSyscallError("pipe", e)};
    return {detail::newFile(p[0], string::fromStatic("|0"), detail::fileKind::pipe, false),
            detail::newFile(p[1], string::fromStatic("|1"), detail::fileKind::pipe, false), nullptr};
}

int Getpagesize() noexcept { return syscall::Getpagesize(); }

// ---------------------------------------------------------------------------
// SyscallConn, ReadFrom and WriteTo: Windows has no copy_file_range,
// splice or sendfile for files; io::Copy's loop does the work (Go's
// genericReadFrom and genericWriteTo).

namespace {

class rawConn final : public syscall::RawConn {
public:
    rawConn(ptr<File> f, poll::FD& pfd) : f_(std::move(f)), pfd_(pfd) {}

    error Control(std::function<void(uintptr)> fn) override { return wrap("control", pfd_.RawControl(fn)); }
    error Read(std::function<bool(uintptr)> fn) override { return wrap("read", pfd_.RawRead(fn)); }
    error Write(std::function<bool(uintptr)> fn) override { return wrap("write", pfd_.RawWrite(fn)); }

private:
    error wrap(std::string_view op, error err) {
        if (!err) return nullptr;
        if (err == poll::ErrFileClosing) err = ErrClosed;
        return detail::pathError(op, f_->Name().view(), err);
    }
    ptr<File> f_;  // keeps the file, and so pfd_, alive
    poll::FD& pfd_;
};

struct writerOnly final : io::Writer {
    io::Writer& w;
    explicit writerOnly(io::Writer& w_) : w(w_) {}
    std::pair<isize, error> Write(std::span<const byte> p) override { return w.Write(p); }
};

struct readerOnly final : io::Reader {
    io::Reader& r;
    explicit readerOnly(io::Reader& r_) : r(r_) {}
    std::pair<isize, error> Read(std::span<byte> p) override { return r.Read(p); }
};

}  // namespace

std::pair<ptr<syscall::RawConn>, error> File::SyscallConn() {
    return {make_ptr<rawConn>(ptr<File>(this), f_->pfd), nullptr};
}

std::pair<int64, error> File::ReadFrom(io::Reader& r) {
    writerOnly w(*this);
    return io::Copy(w, r);
}

std::pair<int64, error> File::WriteTo(io::Writer& w) {
    readerOnly r(*this);
    return io::Copy(w, r);
}

}  // namespace gopp::os

#endif  // _WIN32
