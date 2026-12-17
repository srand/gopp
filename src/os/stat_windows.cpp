// Stat, Lstat and SameFile on Windows, after Go 1.27.3's os/stat_windows.go
// and types_windows.go.
#if defined(_WIN32)

#include "internal.hpp"

#include <gopp/errors.hpp>
#include <gopp/path/filepath.hpp>

#include "../runtime/windows.hpp"

#include <mutex>
#include <string>
#include <vector>

namespace gopp::os {

namespace {

constexpr uint32 ioReparseTagMountPoint = 0xA0000003;
constexpr uint32 ioReparseTagSymlink = 0xA000000C;
constexpr uint32 ioReparseTagDedup = 0x80000013;
constexpr uint32 ioReparseTagAfUnix = 0x80000023;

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

syscall::Filetime ft(const FILETIME& f) { return syscall::Filetime{f.dwLowDateTime, f.dwHighDateTime}; }

// CreateFileW without access, for metadata.
HANDLE openForStat(const std::vector<uint16>& p, DWORD access, DWORD flags) {
    runtime::blockingCall b;
    return ::CreateFileW(wp(p), access, 0, nullptr, OPEN_EXISTING, flags, nullptr);
}

}  // namespace

namespace detail {

FileMode fileStat::Mode() const {
    FileMode m = (FileAttributes & syscall::FILE_ATTRIBUTE_READONLY_) ? FileMode(0444) : FileMode(0666);
    // Windows' notion of a directory or pipe applies to a name surrogate's
    // target, not the reparse point itself.
    if (!isReparseTagNameSurrogate()) {
        if (FileAttributes & syscall::FILE_ATTRIBUTE_DIRECTORY_) m |= ModeDir | FileMode(0111);
        switch (filetype) {
        case syscall::FILE_TYPE_PIPE_: m |= ModeNamedPipe; break;
        case syscall::FILE_TYPE_CHAR_: m |= ModeDevice | ModeCharDevice; break;
        }
    }
    if (FileAttributes & syscall::FILE_ATTRIBUTE_REPARSE_POINT_) {
        switch (ReparseTag) {
        case ioReparseTagSymlink: m |= ModeSymlink; break;
        case ioReparseTagAfUnix: m |= ModeSocket; break;
        case ioReparseTagDedup:
            // A deduplicated file is a regular file to its users.
            break;
        default:
            // Other reparse points, junctions (mount points) included,
            // aren't links Go follows (as of Go 1.23): irregular.
            m |= ModeIrregular;
            break;
        }
    }
    return m;
}

void fileStat::fillSys() noexcept {
    sys_.FileAttributes = FileAttributes;
    sys_.CreationTime = CreationTime;
    sys_.LastAccessTime = LastAccessTime;
    sys_.LastWriteTime = LastWriteTime;
    sys_.FileSizeHigh = FileSizeHigh;
    sys_.FileSizeLow = FileSizeLow;
}

error fileStat::saveInfoFromPath(std::string_view p) {
    path = std::string(p);
    if (!filepath::IsAbs(p)) {
        auto [full, err] = syscall::FullPath(p);
        if (err) return pathError("FullPath", p, err);
        path = std::string(full.view());
    }
    name = filepath::Base(p);
    return nullptr;
}

error fileStat::loadFileId() const {
    std::lock_guard l(mu);
    if (path.empty()) return nullptr;  // already done
    std::string p = appendNameToPath ? fixLongPath(path + "\\" + std::string(name.view())) : path;
    std::vector<uint16> w;
    if (!wide(p, w)) return syscall::EINVAL_;
    HANDLE h = openForStat(w, 0, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT);
    if (h == INVALID_HANDLE_VALUE) return lastErr();
    BY_HANDLE_FILE_INFORMATION i;
    BOOL ok = ::GetFileInformationByHandle(h, &i);
    error err = ok ? nullptr : lastErr();
    ::CloseHandle(h);
    if (err) return err;
    path.clear();
    vol = i.dwVolumeSerialNumber;
    idxhi = i.nFileIndexHigh;
    idxlo = i.nFileIndexLow;
    return nullptr;
}

std::pair<ptr<FileInfo>, error> statHandle(std::string_view name, syscall::Handle h) {
    auto [t, err] = syscall::GetFileType(h);
    if (err) return {nullptr, pathError("GetFileType", name, err)};
    auto fs = make_ptr<fileStat>();
    fs->name = filepath::Base(name);
    fs->filetype = t;
    if (t == syscall::FILE_TYPE_PIPE_ || t == syscall::FILE_TYPE_CHAR_) {
        fs->fillSys();
        return {fs, nullptr};
    }
    syscall::ByHandleFileInformation d;
    if (error e = syscall::GetFileInformationByHandle(h, &d)) {
        return {nullptr, pathError("GetFileInformationByHandle", name, e)};
    }
    if (d.FileAttributes & syscall::FILE_ATTRIBUTE_REPARSE_POINT_) {
        FILE_ATTRIBUTE_TAG_INFO ti{};
        if (!::GetFileInformationByHandleEx(reinterpret_cast<HANDLE>(h), FileAttributeTagInfo, &ti, sizeof(ti))) {
            return {nullptr, pathError("GetFileInformationByHandleEx", name, lastErr())};
        }
        fs->ReparseTag = ti.ReparseTag;
    }
    fs->FileAttributes = d.FileAttributes;
    fs->CreationTime = d.CreationTime;
    fs->LastAccessTime = d.LastAccessTime;
    fs->LastWriteTime = d.LastWriteTime;
    fs->FileSizeHigh = d.FileSizeHigh;
    fs->FileSizeLow = d.FileSizeLow;
    fs->vol = d.VolumeSerialNumber;
    fs->idxhi = d.FileIndexHigh;
    fs->idxlo = d.FileIndexLow;
    fs->fillSys();
    return {fs, nullptr};
}

}  // namespace detail

namespace {

// Go's stat: Stat and Lstat, which follows a name surrogate (a symbolic
// link, a junction) if followSurrogates.
std::pair<ptr<FileInfo>, error> stat(std::string_view funcname, std::string_view name, bool followSurrogates) {
    if (name.empty()) return {nullptr, detail::pathError(funcname, name, syscall::ERROR_PATH_NOT_FOUND_)};
    std::vector<uint16> namep;
    if (!wide(detail::fixLongPath(name), namep)) return {nullptr, detail::pathError(funcname, name, syscall::EINVAL_)};

    // GetFileAttributesEx is the fastest way to get a file's attributes,
    // but it doesn't follow links: only use it for files that aren't
    // reparse points.
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    BOOL ok;
    {
        runtime::blockingCall b;
        ok = ::GetFileAttributesExW(wp(namep), GetFileExInfoStandard, &fa);
    }
    error err = ok ? nullptr : lastErr();
    if (err && errors::Is(err, ErrNotExist)) return {nullptr, detail::pathError("GetFileAttributesEx", name, err)};
    auto fromAttrs = [&](DWORD attrs, const FILETIME& c, const FILETIME& a, const FILETIME& w, DWORD hi,
                         DWORD lo) -> std::pair<ptr<FileInfo>, error> {
        auto fs = make_ptr<detail::fileStat>();
        fs->FileAttributes = attrs;
        fs->CreationTime = ft(c);
        fs->LastAccessTime = ft(a);
        fs->LastWriteTime = ft(w);
        fs->FileSizeHigh = hi;
        fs->FileSizeLow = lo;
        fs->fillSys();
        if (error e = fs->saveInfoFromPath(name)) return {nullptr, e};
        return {fs, nullptr};
    };
    if (!err && !(fa.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        return fromAttrs(fa.dwFileAttributes, fa.ftCreationTime, fa.ftLastAccessTime, fa.ftLastWriteTime,
                         fa.nFileSizeHigh, fa.nFileSizeLow);
    }

    // A file another process has open without sharing (like
    // C:\pagefile.sys) can't be opened: FindFirstFile still sees it.
    if (detail::errnoOf(err) == ERROR_SHARING_VIOLATION) {
        WIN32_FIND_DATAW fd;
        HANDLE sh = ::FindFirstFileW(wp(namep), &fd);
        if (sh == INVALID_HANDLE_VALUE) return {nullptr, detail::pathError("FindFirstFile", name, lastErr())};
        ::FindClose(sh);
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            return fromAttrs(fd.dwFileAttributes, fd.ftCreationTime, fd.ftLastAccessTime, fd.ftLastWriteTime,
                             fd.nFileSizeHigh, fd.nFileSizeLow);
        }
    }

    // Open the file, or the reparse point itself, and use its handle.
    DWORD flags = FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT;
    HANDLE h = openForStat(namep, 0, flags);
    if (h == INVALID_HANDLE_VALUE && ::GetLastError() == ERROR_INVALID_PARAMETER) {
        // Some devices (CON) need an access mode.
        h = openForStat(namep, GENERIC_READ, flags);
    }
    if (h == INVALID_HANDLE_VALUE) return {nullptr, detail::pathError("CreateFile", name, lastErr())};
    auto [fi, serr] = detail::statHandle(name, reinterpret_cast<syscall::Handle>(h));
    ::CloseHandle(h);
    if (!serr && followSurrogates && static_cast<detail::fileStat*>(fi.get())->isReparseTagNameSurrogate()) {
        // A name surrogate: follow it, letting Windows resolve the
        // reparse points along the way.
        h = openForStat(namep, 0, FILE_FLAG_BACKUP_SEMANTICS);
        if (h == INVALID_HANDLE_VALUE) return {nullptr, detail::pathError("CreateFile", name, lastErr())};
        auto r = detail::statHandle(name, reinterpret_cast<syscall::Handle>(h));
        ::CloseHandle(h);
        return r;
    }
    return {fi, serr};
}

}  // namespace

std::pair<ptr<FileInfo>, error> File::Stat() { return detail::statHandle(f_->name.view(), f_->pfd.Sysfd()); }

std::pair<ptr<FileInfo>, error> Stat(std::string_view name) { return stat("Stat", name, true); }

std::pair<ptr<FileInfo>, error> Lstat(std::string_view name) {
    // A trailing separator means the directory a link leads to, as on
    // Unix.
    bool followSurrogates = !name.empty() && IsPathSeparator(name.back());
    return stat("Lstat", name, followSurrogates);
}

bool SameFile(const ptr<FileInfo>& fi1, const ptr<FileInfo>& fi2) noexcept {
    auto* a = dynamic_cast<const detail::fileStat*>(fi1.get());
    auto* b = dynamic_cast<const detail::fileStat*>(fi2.get());
    if (!a || !b) return false;
    if (a->loadFileId() || b->loadFileId()) return false;
    return a->vol == b->vol && a->idxhi == b->idxhi && a->idxlo == b->idxlo;
}

}  // namespace gopp::os

#endif  // _WIN32
