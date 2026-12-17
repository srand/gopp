// os.Root on Windows, ported from Go 1.27.3's os/root_windows.go: the
// Root's handle and the calls on names relative to a directory handle
// (internal/syscall/windows's Openat and friends, through NtCreateFile),
// with removeall_at.go's removeAllFrom for Root.RemoveAll. The portable
// parts are root.cpp's and root_openat.hpp's.
#if defined(_WIN32)

#include "root_openat.hpp"
#include "../syscall/internal_windows.hpp"

#include <gopp/io.hpp>
#include <gopp/path/filepath.hpp>

#include "../runtime/windows.hpp"

#include <string>

namespace gopp::os::detail {

namespace {

namespace windows = syscall::windows;

error lastErr() {
    DWORD e = ::GetLastError();
    return syscall::errnoError(static_cast<int>(e ? e : ERROR_INVALID_FUNCTION));
}

// Go's readReparseLinkAt: the target of the link name in dirfd.
std::pair<std::string, error> readReparseLinkAt(sysfdType dirfd, const std::string& name) {
    auto [h, err] = windows::openReparsePointAt(dirfd, name);
    if (err) return {{}, err};
    auto r = readReparseLinkHandle(h);
    closeSysfd(h);
    return r;
}

// Go's openat: windows.Openat without following a reparse point anywhere
// in name; a link as the last element is an errSymlink.
std::pair<sysfdType, error> openat(sysfdType dirfd, const std::string& name, uint64 flag, FileMode perm) {
    auto [h, err] = windows::Openat(dirfd, name, flag | syscall::O_CLOEXEC_ | windows::O_NOFOLLOW_ANY_, syscallMode(perm));
    if (isErrno(err, syscall::ELOOP_) || isErrno(err, syscall::ENOTDIR_)) {
        if (auto [link, lerr] = readReparseLinkAt(dirfd, name); !lerr) {
            return {syscall::InvalidHandle, make_ptr<errSymlink>(std::move(link))};
        }
    }
    return {h, err};
}

// Go's newRoot: a Root of fd, which it closes if fd isn't a directory.
std::pair<ptr<Root>, error> newRoot(sysfdType fd, string name) {
    // Check that this is a directory. If we get any errors here, ignore
    // them; worst case we create a Root which returns errors when you try
    // to use it.
    syscall::ByHandleFileInformation fi;
    if (!syscall::GetFileInformationByHandle(fd, &fi) && !(fi.FileAttributes & syscall::FILE_ATTRIBUTE_DIRECTORY_)) {
        closeSysfd(fd);
        return {nullptr, pathError("open", name.view(), errors::New("not a directory"))};
    }
    return {make_ptr<Root>(std::make_unique<rootImpl>(fd, std::move(name))), nullptr};
}

error removefileat(sysfdType dirfd, const std::string& name) {
    return windows::Deleteat(dirfd, name, windows::FILE_NON_DIRECTORY_FILE_);
}

error removedirat(sysfdType dirfd, const std::string& name) {
    return windows::Deleteat(dirfd, name, windows::FILE_DIRECTORY_FILE_);
}

// Go's openDirAt (removeall_at.go): name in dirfd as a File, if it's a
// directory and not a link to one.
std::pair<ptr<File>, error> openDirAt(sysfdType dirfd, const std::string& name) {
    auto [fd, err] = rootOpenDir(dirfd, name);
    if (err) return {nullptr, err};
    // Go's newDirFile.
    return {newFile(fd, string(name), fileKind::openFile, false), nullptr};
}

}  // namespace

std::pair<std::string, error> rootCleanPath(std::string_view s, std::span<const std::string> prefix,
                                            std::span<const std::string> suffix) {
    // rootCleanPath uses GetFullPathName to perform lexical path cleaning.
    //
    // On Windows, file names are lexically cleaned at the start of a file
    // operation. For example, on Windows the path `a\..\b` is exactly
    // equivalent to `b` alone, even if `a` does not exist or is not a
    // directory. GetFullPathName does the cleaning, which keeps the subtle
    // behaviors consistent with the system's (`a\.\` cleans to `a\`).
    //
    // GetFullPathName operates on absolute paths, and our input path is
    // relative. We make the path absolute by prepending a fixed prefix of
    // \\?\?\. We detect paths which use .. components to escape the root
    // by ensuring the cleaned path still begins with \\?\?\. We catch the
    // corner case of a path which includes a ..\?\. component by rejecting
    // any input paths which contain a ?, which is not a valid character in
    // a Windows filename.
    if (s.find('?') != s.npos) return {{}, windows::ERROR_INVALID_NAME_};

    constexpr std::string_view fixedPrefix = "\\\\?\\?";
    std::string buf(fixedPrefix);
    for (const std::string& p : prefix) {
        buf += '\\';
        buf += p;
    }
    buf += '\\';
    buf += s;
    for (const std::string& p : suffix) {
        buf += '\\';
        buf += p;
    }

    auto [full, err] = syscall::FullPath(buf);
    if (err) return {{}, err};
    std::string_view r = full.view();
    if (!r.starts_with(fixedPrefix)) return {{}, errPathEscapes};
    r.remove_prefix(fixedPrefix.size());
    if (r.starts_with('\\')) r.remove_prefix(1);
    if (r.empty()) r = ".";

    if (!filepath::IsLocal(r)) return {{}, errPathEscapes};
    return {std::string(r), nullptr};
}

std::pair<ptr<Root>, error> openRootNolog(std::string_view name) {
    if (name.empty()) return {nullptr, pathError("open", name, syscall::ENOENT_)};
    std::string path = fixLongPath(name);
    auto [fd, err] = syscall::Open(path, syscall::O_RDONLY_ | syscall::O_CLOEXEC_, 0);
    if (err) return {nullptr, pathError("open", name, err)};
    return newRoot(fd, string(name));
}

std::pair<ptr<Root>, error> openRootInRoot(Root& r, std::string_view name) {
    auto [fd, err] = doInRoot<sysfdType>(r, name, 0, nullptr, [&](sysfdType parent, const std::string& n, bool) {
        return rootOpenDir(parent, n);
    });
    if (err) return {nullptr, pathError("openat", name, err)};
    return newRoot(fd, string(joinPath(r.Name().view(), name)));
}

std::pair<ptr<File>, error> rootOpenFileNolog(Root& root, std::string_view name, int flag0, FileMode perm) {
    uint64 flag = static_cast<uint32>(flag0);
    auto [fd, err] = doInRoot<sysfdType>(root, name, doInRootNoHandleTerminalSlash, nullptr,
                                         [&](sysfdType parent, const std::string& n, bool endsInSlash) {
                                             if (endsInSlash) flag |= windows::O_DIRECTORY_;
                                             return openat(parent, n, flag, perm);
                                         });
    if (err) return {nullptr, pathError("openat", name, err)};
    bool nonblocking = (flag & windows::O_FILE_FLAG_OVERLAPPED_) != 0;
    ptr<File> f = newFile(fd, string(joinPath(root.Name().view(), name)), fileKind::openFile, nonblocking);
    fileImpl::of(*f).appendMode = (flag0 & O_APPEND_) != 0;
    return {f, nullptr};
}

std::pair<sysfdType, error> rootOpenDir(sysfdType parent, const std::string& name) {
    auto [h, err] = openat(parent, name, uint64(syscall::O_RDONLY_ | syscall::O_CLOEXEC_) | windows::O_DIRECTORY_, 0);
    if (isErrno(err, syscall::ERROR_FILE_NOT_FOUND_)) {
        // Windows returns:
        //   - ERROR_PATH_NOT_FOUND if any path component before the leaf
        //     does not exist or is not a directory.
        //   - ERROR_FILE_NOT_FOUND if the leaf does not exist.
        //
        // This differs from Unix behavior, which is:
        //   - ENOENT if any path component does not exist, including the
        //     leaf.
        //   - ENOTDIR if any path component before the leaf is not a
        //     directory.
        //
        // We map syscall.ENOENT to ERROR_FILE_NOT_FOUND and syscall.ENOTDIR
        // to ERROR_PATH_NOT_FOUND, but the Windows errors don't quite
        // match. For consistency with os.Open, convert ERROR_FILE_NOT_FOUND
        // here into ERROR_PATH_NOT_FOUND, since we're opening a non-leaf
        // path component.
        err = syscall::ERROR_PATH_NOT_FOUND_;
    }
    return {h, err};
}

std::pair<ptr<FileInfo>, error> rootStat(Root& r, std::string_view name, bool lstat) {
    unsigned flags = 0;
    if (lstat) {
        // Follow symlinks in the last path component when the path ends
        // with a path separator. This is not the usual behavior for Windows
        // path resolution, but empirically os.Lstat behaves this way.
        flags = doInRootAlwaysResolveTerminalSlash;
    }
    auto [fi, err] = doInRoot<ptr<FileInfo>>(
        r, name, flags, nullptr, [&](sysfdType parent, const std::string& n, bool) -> std::pair<ptr<FileInfo>, error> {
            auto [fd, oerr] = openat(parent, n, windows::O_FILE_FLAG_OPEN_REPARSE_POINT_, 0);
            if (oerr) return {nullptr, oerr};
            struct closer {
                sysfdType fd;
                ~closer() { closeSysfd(fd); }
            } closer_{fd};
            auto [fi, serr] = statHandle(name, fd);
            if (serr) return {nullptr, serr};
            if (!lstat && static_cast<const fileStat*>(fi.get())->isReparseTagNameSurrogate()) {
                auto [link, lerr] = readReparseLinkHandle(fd);
                if (lerr) return {nullptr, lerr};
                return {nullptr, make_ptr<errSymlink>(std::move(link))};
            }
            return {fi, nullptr};
        });
    if (err) return {nullptr, pathError("statat", name, err)};
    return {fi, nullptr};
}

error rootSymlink(Root& r, std::string_view oldname0, std::string_view newname) {
    if (oldname0.empty()) return syscall::EINVAL_;

    // Windows treats / and \ as equivalent almost everywhere, but not in
    // symlink targets. Match os.Symlink behavior and convert / to \.
    std::string oldname(filepath::FromSlash(oldname0).view());

    // CreateSymbolicLinkW converts volume-relative paths into absolute
    // ones. Do the same.
    if (volumeNameLen(oldname) > 0 && !filepath::IsAbs(oldname)) {
        if (auto [p, err] = syscall::FullPath(oldname); !err) oldname = std::string(p.view());
    }

    // If oldname can be resolved to a directory in the root, create a
    // directory link. Otherwise, create a file link.
    windows::SymlinkatFlags flags = 0;
    if (volumeNameLen(oldname) == 0 && !IsPathSeparator(oldname[0])) {
        // oldname is a path relative to the directory containing newname.
        // Prepend newname's directory to it to make a path relative to the
        // root. For example, if oldname=old and newname=a\new,
        // destPath=a\old.
        std::string destPath = oldname;
        if (std::string dir = dirname(newname); dir != ".") destPath = dir + "\\" + oldname;
        if (auto [fi, err] = r.Stat(destPath); !err && fi->IsDir()) flags |= windows::SYMLINKAT_DIRECTORY_;
    }

    // Empirically, CreateSymbolicLinkW appears to set the relative flag iff
    // the target does not contain a volume name.
    if (volumeNameLen(oldname) == 0) flags |= windows::SYMLINKAT_RELATIVE_;

    auto [_, err] = doInRoot<int>(r, newname, 0, nullptr, [&](sysfdType parent, const std::string& n, bool) {
        return std::pair<int, error>{0, windows::Symlinkat(oldname, parent, n, flags)};
    });
    if (err) return make_ptr<LinkError>(string("symlinkat"), string(oldname), string(newname), err);
    return nullptr;
}

error chmodat(sysfdType parent, const std::string& name, FileMode mode) {
    // Currently, on Windows os.Chmod("symlink") will act on "symlink", not
    // on any file it points to. This may or may not be the desired
    // behavior (go.dev/issue/71492); for now, be consistent with
    // os.Symlink. O_FILE_FLAG_OPEN_REPARSE_POINT opens the named file
    // itself, not any file that it links to.
    auto [h, err] = windows::Openat(parent, name,
                                    uint64(syscall::O_CLOEXEC_) | windows::O_FILE_FLAG_OPEN_REPARSE_POINT_ |
                                        windows::O_WRITE_ATTRS_,
                                    0);
    if (err) return err;
    struct closer {
        sysfdType fd;
        ~closer() { closeSysfd(fd); }
    } closer_{h};

    syscall::ByHandleFileInformation d;
    if (error e = syscall::GetFileInformationByHandle(h, &d)) return e;
    uint32 attrs = d.FileAttributes;
    if (uint32(mode) & syscall::S_IWRITE_) {
        attrs &= ~syscall::FILE_ATTRIBUTE_READONLY_;
    } else {
        attrs |= syscall::FILE_ATTRIBUTE_READONLY_;
    }
    if (attrs == d.FileAttributes) return nullptr;

    FILE_BASIC_INFO fbi{};
    fbi.FileAttributes = attrs;
    if (!::SetFileInformationByHandle(reinterpret_cast<HANDLE>(h), FileBasicInfo, &fbi, sizeof(fbi))) return lastErr();
    return nullptr;
}

error chownat(sysfdType, const std::string&, int, int) {
    return syscall::EWINDOWS_;  // matches syscall.Chown
}

error lchownat(sysfdType, const std::string&, int, int) {
    return syscall::EWINDOWS_;  // matches syscall.Lchown
}

error mkdirat(sysfdType dirfd, const std::string& name, FileMode perm) {
    return windows::Mkdirat(dirfd, name, syscallMode(perm));
}

error removeat(sysfdType dirfd, const std::string& name) { return windows::Deleteat(dirfd, name, 0); }

error chtimesat(sysfdType dirfd, const std::string& name, time::Time atime, time::Time mtime) {
    auto [h, err] = windows::Openat(dirfd, name,
                                    uint64(syscall::O_CLOEXEC_) | windows::O_NOFOLLOW_ANY_ | windows::O_WRITE_ATTRS_, 0);
    if (isErrno(err, syscall::ELOOP_) || isErrno(err, syscall::ENOTDIR_)) {
        if (auto [link, lerr] = readReparseLinkAt(dirfd, name); !lerr) return make_ptr<errSymlink>(std::move(link));
    }
    if (err) return err;
    struct closer {
        sysfdType fd;
        ~closer() { closeSysfd(fd); }
    } closer_{h};
    syscall::Filetime a{}, w{};
    if (!atime.IsZero()) a = syscall::NsecToFiletime(atime.UnixNano());
    if (!mtime.IsZero()) w = syscall::NsecToFiletime(mtime.UnixNano());
    FILETIME fa{a.LowDateTime, a.HighDateTime};
    FILETIME fw{w.LowDateTime, w.HighDateTime};
    if (!::SetFileTime(reinterpret_cast<HANDLE>(h), nullptr, &fa, &fw)) return lastErr();
    return nullptr;
}

error renameat(sysfdType oldfd, const std::string& oldname, sysfdType newfd, const std::string& newname) {
    return windows::Renameat(oldfd, oldname, newfd, newname);
}

error linkat(sysfdType oldfd, const std::string& oldname, sysfdType newfd, const std::string& newname) {
    return windows::Linkat(oldfd, oldname, newfd, newname);
}

error checkSymlink(sysfdType parent, const std::string& name, error origError) {
    auto [link, err] = readlinkat(parent, name);
    if (err) return origError;
    return make_ptr<errSymlink>(std::move(link));
}

std::pair<std::string, error> readlinkat(sysfdType dirfd, const std::string& name) {
    auto [fd, err] = openat(dirfd, name, windows::O_FILE_FLAG_OPEN_REPARSE_POINT_, 0);
    if (err) return {{}, err};
    auto r = readReparseLinkHandle(fd);
    closeSysfd(fd);
    return r;
}

std::pair<ptr<FileInfo>, error> lstatat(sysfdType parent, const std::string& name) {
    auto [fd, err] = openat(parent, name, windows::O_FILE_FLAG_OPEN_REPARSE_POINT_, 0);
    if (err) return {nullptr, err};
    auto r = statHandle(name, fd);
    closeSysfd(fd);
    return r;
}

// isLink reports whether fi is a symlink or other surrogate reparse point
// (such as a junction).
bool isLink(const FileInfo& fi) {
    auto* fs = dynamic_cast<const fileStat*>(&fi);
    return fs && fs->isReparseTagNameSurrogate();
}

// isDirectoryLink reports whether fi (assumed to be a link) is a directory
// link. Windows links come in two flavors: file and directory.
bool isDirectoryLink(const FileInfo& fi) {
    auto* fs = dynamic_cast<const fileStat*>(&fi);
    return fs && (fs->FileAttributes & syscall::FILE_ATTRIBUTE_DIRECTORY_);
}

error removeAllFrom(sysfdType parentFd, const std::string& base) {
    // Simple case: if Unlink (aka remove) works, we're done.
    error err = removefileat(parentFd, base);
    if (!err || IsNotExist(err)) return nullptr;

    // EISDIR means that we have a directory, and we need to remove its
    // contents. EPERM or EACCES means that we don't have write permission
    // on the parent directory, but this entry might still be a directory
    // whose contents need to be removed. Otherwise just return the error.
    if (!isErrno(err, syscall::EISDIR_) && !isErrno(err, syscall::EPERM_) && !isErrno(err, syscall::EACCES_)) {
        return pathError("unlinkat", base, err);
    }
    error uErr = err;

    // Remove the directory's entries.
    error recurseErr;
    for (;;) {
        constexpr int reqSize = 1024;
        std::size_t respSize = 0;

        // Open the directory to recurse into.
        auto [file, oerr] = openDirAt(parentFd, base);
        if (oerr) {
            if (IsNotExist(oerr)) return nullptr;
            if (isErrno(oerr, syscall::ENOTDIR_)) {
                // Not a directory; return the error from the removefileat.
                return pathError("unlinkat", base, uErr);
            }
            // An errSymlink is not a user-visible error.
            recurseErr = pathError("openfdat", base, asSymlink(oerr) ? uErr : oerr);
            break;
        }
        sysfdType fd = fileImpl::of(*file).pfd.Sysfd();

        for (;;) {
            int numErr = 0;
            auto [names, readErr] = file->Readdirnames(reqSize);
            // Errors other than EOF should stop us from continuing.
            if (readErr && readErr != io::EOF_) {
                file->Close();
                if (IsNotExist(readErr)) return nullptr;
                return pathError("readdirnames", base, readErr);
            }
            respSize = names.size();
            for (const string& name : names) {
                if (error e = removeAllFrom(fd, std::string(name.view()))) {
                    if (auto* pe = dynamic_cast<const PathError*>(e.get())) {
                        e = pathError(pe->Op.view(), base + PathSeparator + std::string(pe->Path.view()), pe->Err);
                    }
                    numErr++;
                    if (!recurseErr) recurseErr = e;
                }
            }
            // If we can delete any entry, break to start a new iteration.
            // Otherwise, we discard current names, get next entries and try
            // deleting them.
            if (numErr != reqSize) break;
        }

        // Removing files from the directory may have caused the OS to
        // reshuffle it. Simply calling Readdirnames again may skip some
        // entries. The only reliable way to avoid this is to close and
        // re-open the directory. See issue 20841.
        file->Close();

        // Finish when the end of the directory is reached.
        if (respSize < static_cast<std::size_t>(reqSize)) break;
    }

    // Remove the directory itself.
    error unlinkError = removedirat(parentFd, base);
    if (!unlinkError || IsNotExist(unlinkError)) return nullptr;
    if (recurseErr) return recurseErr;
    return pathError("unlinkat", base, unlinkError);
}

}  // namespace gopp::os::detail

#endif  // _WIN32
