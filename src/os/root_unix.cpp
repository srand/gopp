// os.Root on Linux, ported from Go 1.27.3's os/root_unix.go: the Root's
// descriptor and the *at system calls. The portable parts are root.cpp's
// and root_openat.hpp's.
#include "root_openat.hpp"
#include "../syscall/internal.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <string>

namespace gopp::os::detail {

namespace {

error errnoOr(int e) { return e ? errnoError(e) : nullptr; }

bool isNoFollowErr(int e) { return e == ELOOP || e == EMLINK; }

// openat(2), as a blocking call, retried after EINTR; the descriptor, or -1
// and the errno.
int openat(int dirfd, const std::string& name, int flags, mode_t mode, int* e) {
    int fd = -1;
    *e = sys([&] { return fd = ::openat(dirfd, name.c_str(), flags, mode); });
    return *e ? -1 : fd;
}

std::pair<ptr<FileInfo>, error> lstatatWithName(int parent, std::string_view origName, const std::string& name) {
    auto fs = make_ptr<fileStat>();
    if (int e = syscall::detail::statat(parent, name.c_str(), &fs->sys, AT_SYMLINK_NOFOLLOW)) {
        return {nullptr, errnoError(e)};
    }
    fillFileStat(*fs, origName);
    return {fs, nullptr};
}

// Go's newRoot: a Root of fd, which it closes if fd isn't a directory.
std::pair<ptr<Root>, error> newRoot(int fd, string name) {
    fileStat fs;
    int e = syscall::detail::statat(fd, "", &fs.sys, AT_EMPTY_PATH);
    fillFileStat(fs, name.view());
    if (e == 0 && !fs.IsDir()) {
        ::close(fd);
        return {nullptr, pathError("open", name.view(), errors::New("not a directory"))};
    }
    return {make_ptr<Root>(std::make_unique<rootImpl>(fd, std::move(name))), nullptr};
}

// On systems which use fchmodat, fchownat, etc., we have a race condition:
// when "name" is a symlink, Root.Chmod("name") should act on the target of
// that link. However, fchmodat doesn't allow us to chmod a file only if it
// is not a symlink; the AT_SYMLINK_NOFOLLOW parameter causes the operation
// to act on the symlink itself.
//
// We do the best we can by first checking to see if the target of the
// operation is a symlink, and only attempting the fchmodat if it is not. If
// the target is replaced between the check and the fchmodat, we will chmod
// the symlink rather than following it.
//
// This race condition is unfortunate, but does not permit escaping a root:
// we may act on the wrong file, but that file will be contained within the
// root.
error afterResolvingSymlink(int parent, const std::string& name, const std::function<error()>& f) {
    if (error err = checkSymlink(parent, name, nullptr)) return err;
    return f();
}

error symlinkat(std::string_view oldname, int newfd, const std::string& newname) {
    std::string old;
    if (!cpath(oldname, old)) return errnoError(EINVAL);
    return errnoOr(sys([&] { return ::symlinkat(old.c_str(), newfd, newname.c_str()); }));
}

}  // namespace

std::pair<ptr<Root>, error> openRootNolog(std::string_view name) {
    std::string p;
    if (!cpath(name, p)) return {nullptr, pathError("open", name, errnoError(EINVAL))};
    int e;
    int fd = openat(AT_FDCWD, p, O_RDONLY | O_CLOEXEC, 0, &e);
    if (e) return {nullptr, pathError("open", name, errnoError(e))};
    return newRoot(fd, string(name));
}

std::pair<ptr<Root>, error> openRootInRoot(Root& r, std::string_view name) {
    auto [fd, err] = doInRoot<int>(r, name, 0, nullptr, [&](int parent, const std::string& n, bool) -> std::pair<int, error> {
        int e;
        int fd = openat(parent, n, O_RDONLY | O_NOFOLLOW | O_CLOEXEC, 0, &e);
        if (!e) return {fd, nullptr};
        error err = errnoError(e);
        if (isNoFollowErr(e)) err = checkSymlink(parent, n, err);
        return {-1, err};
    });
    if (err) return {nullptr, pathError("openat", name, err)};
    return newRoot(fd, string(joinPath(r.Name().view(), name)));
}

std::pair<ptr<File>, error> rootOpenFileNolog(Root& r, std::string_view name, int flag, FileMode perm) {
    auto [fd, err] = doInRoot<int>(r, name, 0, nullptr, [&](int parent, const std::string& n, bool) -> std::pair<int, error> {
        int e;
        int openFlag = O_NOFOLLOW | O_CLOEXEC | flag;
        int fd = openat(parent, n, openFlag, mode_t(uint32(perm)), &e);
        if (!e) return {fd, nullptr};
        error err = errnoError(e);
        // Never follow symlinks when O_CREATE|O_EXCL, no matter what error
        // the OS returns.
        bool isCreateExcl = (flag & (O_CREATE_ | O_EXCL_)) == (O_CREATE_ | O_EXCL_);
        if (!isCreateExcl && (isNoFollowErr(e) || e == ENOTDIR)) err = checkSymlink(parent, n, err);
        // When an O_CREAT|O_EXCL file creation fails with ELOOP, the file
        // being created is a symlink: report that it exists.
        if (isCreateExcl && e == ELOOP) err = errnoError(EEXIST);
        return {-1, err};
    });
    if (err) return {nullptr, pathError("openat", name, err)};
    ptr<File> f = newFile(fd, string(joinPath(r.Name().view(), name)), fileKind::openFile, flag & O_NONBLOCK,
                          flag & O_APPEND_);
    fileImpl::of(*f).inRoot = true;
    return {f, nullptr};
}

std::pair<int, error> rootOpenDir(int parent, const std::string& name) {
    int e;
    int fd = openat(parent, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_DIRECTORY, 0, &e);
    if (isNoFollowErr(e) || e == ENOTDIR) return {-1, checkSymlink(parent, name, errnoError(e))};
    // ENOTSUP and EOPNOTSUPP are often, but not always, the same errno.
    // Translate both to ENOTDIR, since this indicates a non-terminal path
    // component was not a directory.
    if (e == ENOTSUP || e == EOPNOTSUPP) return {-1, errnoError(ENOTDIR)};
    if (e) return {-1, errnoError(e)};
    return {fd, nullptr};
}

std::pair<ptr<FileInfo>, error> rootStat(Root& r, std::string_view name, bool lstat) {
    auto [fi, err] = doInRoot<ptr<FileInfo>>(r, name, 0, nullptr,
                                             [&](int parent, const std::string& n, bool) -> std::pair<ptr<FileInfo>, error> {
                                                 auto [fi, err] = lstatatWithName(parent, name, n);
                                                 if (err) return {nullptr, err};
                                                 if (!lstat && (fi->Mode() & ModeSymlink)) {
                                                     return {nullptr, checkSymlink(parent, n, errnoError(ELOOP))};
                                                 }
                                                 return {fi, nullptr};
                                             });
    if (err) return {nullptr, pathError("statat", name, err)};
    return {fi, nullptr};
}

error rootSymlink(Root& r, std::string_view oldname, std::string_view newname) {
    auto [_, err] = doInRoot<int>(r, newname, 0, nullptr, [&](int parent, const std::string& n, bool) {
        return std::pair<int, error>{0, symlinkat(oldname, parent, n)};
    });
    if (err) return make_ptr<LinkError>(string("symlinkat"), string(oldname), string(newname), err);
    return nullptr;
}

error chmodat(int parent, const std::string& name, FileMode mode) {
    return afterResolvingSymlink(parent, name, [&] {
        // fchmodat with AT_SYMLINK_NOFOLLOW (Go's unix.Fchmodat), through
        // fchmodat2 where the kernel has it.
        return errnoOr(sys([&] { return ::fchmodat(parent, name.c_str(), syscallMode(mode), AT_SYMLINK_NOFOLLOW); }));
    });
}

error chownat(int parent, const std::string& name, int uid, int gid) {
    return afterResolvingSymlink(parent, name, [&] {
        return errnoOr(sys([&] { return ::fchownat(parent, name.c_str(), uid_t(uid), gid_t(gid), AT_SYMLINK_NOFOLLOW); }));
    });
}

error lchownat(int parent, const std::string& name, int uid, int gid) {
    return errnoOr(sys([&] { return ::fchownat(parent, name.c_str(), uid_t(uid), gid_t(gid), AT_SYMLINK_NOFOLLOW); }));
}

error chtimesat(int parent, const std::string& name, time::Time atime, time::Time mtime) {
    return afterResolvingSymlink(parent, name, [&] {
        timespec ts[2];
        chtimesUtimes(atime, mtime, ts);
        return errnoOr(sys([&] { return ::utimensat(parent, name.c_str(), ts, AT_SYMLINK_NOFOLLOW); }));
    });
}

error mkdirat(int fd, const std::string& name, FileMode perm) {
    return errnoOr(sys([&] { return ::mkdirat(fd, name.c_str(), syscallMode(perm)); }));
}

error removeat(int fd, const std::string& name) {
    // The system call interface forces us to know whether name is a file or
    // directory. Try both.
    int e = unlinkAt(fd, name.c_str(), 0);
    if (e == 0) return nullptr;
    int e1 = unlinkAt(fd, name.c_str(), AT_REMOVEDIR);
    if (e1 == 0) return nullptr;
    // Both failed. See RemoveAll's comments: report the more interesting
    // error.
    if (e1 != ENOTDIR) return errnoError(e1);
    return errnoError(e);
}

error renameat(int oldfd, const std::string& oldname, int newfd, const std::string& newname) {
    return errnoOr(sys([&] { return ::renameat(oldfd, oldname.c_str(), newfd, newname.c_str()); }));
}

error linkat(int oldfd, const std::string& oldname, int newfd, const std::string& newname) {
    return errnoOr(sys([&] { return ::linkat(oldfd, oldname.c_str(), newfd, newname.c_str(), 0); }));
}

std::pair<ptr<FileInfo>, error> lstatat(int parent, const std::string& name) {
    return lstatatWithName(parent, name, name);
}

error checkSymlink(int parent, const std::string& name, error origError) {
    auto [link, err] = readlinkat(parent, name);
    if (err) return origError;
    return make_ptr<errSymlink>(std::move(link));
}

std::pair<std::string, error> readlinkat(int fd, const std::string& name) {
    for (std::size_t len = 128;; len *= 2) {
        std::string b(len, '\0');
        ssize_t n = 0;
        int e = sys([&] { return n = ::readlinkat(fd, name.c_str(), b.data(), len); });
        if (e == ERANGE) continue;
        if (e) return {{}, errnoError(e)};
        n = std::max<ssize_t>(n, 0);
        if (std::size_t(n) < len) {
            b.resize(std::size_t(n));
            return {b, nullptr};
        }
    }
}

bool isLink(const FileInfo& fi) { return (fi.Mode() & ModeSymlink) != 0; }

// isDirectoryLink always returns false, because Unix systems don't have
// separate symlink types for files and directories.
bool isDirectoryLink(const FileInfo&) { return false; }

}  // namespace gopp::os::detail
