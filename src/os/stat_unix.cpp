// Stat, Lstat and SameFile, after Go's os/stat_unix.go,
// stat_linux.go and stat_darwin.go.
#include "internal.hpp"
#include "../syscall/internal.hpp"

#include <fcntl.h>
#include <sys/stat.h>

namespace gopp::os {

namespace detail {

void fillFileStat(fileStat& fs, std::string_view name) {
    // filepathlite.Base: the last element, without trailing slashes.
    while (name.size() > 1 && name.back() == '/') name.remove_suffix(1);
    if (auto i = name.rfind('/'); i != std::string_view::npos && name.size() > 1) name = name.substr(i + 1);
    if (name.empty()) name = ".";
    fs.name = string(name);
    fs.size = fs.sys.Size;
#if defined(__APPLE__)
    const syscall::Timespec& mtim = fs.sys.Mtimespec;
#else
    const syscall::Timespec& mtim = fs.sys.Mtim;
#endif
    fs.modTime = time::Time::Unix(mtim.Sec, mtim.Nsec);
    FileMode m = fs.sys.Mode & 0777;
    switch (fs.sys.Mode & S_IFMT) {
    case S_IFBLK: m |= ModeDevice; break;
#if defined(__APPLE__)
    case S_IFWHT: m |= ModeDevice; break;
#endif
    case S_IFCHR: m |= ModeDevice | ModeCharDevice; break;
    case S_IFDIR: m |= ModeDir; break;
    case S_IFIFO: m |= ModeNamedPipe; break;
    case S_IFLNK: m |= ModeSymlink; break;
    case S_IFREG: break;
    case S_IFSOCK: m |= ModeSocket; break;
    }
    if (fs.sys.Mode & S_ISGID) m |= ModeSetgid;
    if (fs.sys.Mode & S_ISUID) m |= ModeSetuid;
    if (fs.sys.Mode & S_ISVTX) m |= ModeSticky;
    fs.mode = m;
}

std::pair<ptr<FileInfo>, error> lstatat(File& f, fileImpl& fi, std::string_view name) {
    std::string p;
    auto st = make_ptr<fileStat>();
    error e = cpath(name, p) ? fi.pfd.Fstatat(p.c_str(), &st->sys, AT_SYMLINK_NOFOLLOW) : errnoError(EINVAL);
    if (e) {
        if (e == poll::ErrFileClosing) e = ErrClosed;
        return {nullptr, pathError("fstatat", joinPath(f.Name().view(), name), e)};
    }
    fillFileStat(*st, name);
    return {st, nullptr};
}

}  // namespace detail

namespace {

std::pair<ptr<FileInfo>, error> statPath(std::string_view op, std::string_view name, int flags) {
    std::string p;
    if (!detail::cpath(name, p)) return {nullptr, detail::pathError(op, name, detail::errnoError(EINVAL))};
    auto st = make_ptr<detail::fileStat>();
    if (int e = syscall::detail::statat(AT_FDCWD, p.c_str(), &st->sys, flags)) {
        return {nullptr, detail::pathError(op, name, detail::errnoError(e))};
    }
    detail::fillFileStat(*st, name);
    return {st, nullptr};
}

}  // namespace

std::pair<ptr<FileInfo>, error> Stat(std::string_view name) {
    return statPath("stat", name, 0);
}

std::pair<ptr<FileInfo>, error> Lstat(std::string_view name) {
    return statPath("lstat", name, AT_SYMLINK_NOFOLLOW);
}

std::pair<ptr<FileInfo>, error> File::Stat() {
    auto st = make_ptr<detail::fileStat>();
    if (error e = f_->pfd.Fstat(&st->sys)) return {nullptr, wrapErr("stat", std::move(e))};
    detail::fillFileStat(*st, f_->name.view());
    return {st, nullptr};
}

bool SameFile(const ptr<FileInfo>& fi1, const ptr<FileInfo>& fi2) noexcept {
    auto* a = dynamic_cast<const detail::fileStat*>(fi1.get());
    auto* b = dynamic_cast<const detail::fileStat*>(fi2.get());
    if (!a || !b) return false;
    return a->sys.Dev == b->sys.Dev && a->sys.Ino == b->sys.Ino;
}

}  // namespace gopp::os
