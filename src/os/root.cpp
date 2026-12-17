// os.Root, ported from Go 1.27.3's os/root.go and root_openat.go: the
// Root methods, the operations every system shares (rootChmod, rootMkdir,
// ...), splitPathInRoot and Root.FS. The system calls are root_unix.cpp's
// and root_windows.cpp's; doInRoot is in root_openat.hpp.
#include "root_openat.hpp"

#include <gopp/io.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace gopp::os {

namespace detail {

const error errPathEscapes = errors::detail::forever(errors::New("path escapes from parent"));

#if defined(_WIN32)
// Go's rootCleanPath, in root_windows.cpp: s, joined with prefix and
// suffix, cleaned lexically by GetFullPathName.
std::pair<std::string, error> rootCleanPath(std::string_view s, std::span<const std::string> prefix,
                                            std::span<const std::string> suffix);
#endif

splitResult splitPathInRoot(std::string_view s, std::span<const std::string> prefix,
                            std::span<const std::string> suffix) {
    if (s.empty()) return {{}, false, errors::New("empty path")};
    if (IsPathSeparator(s[0])) return {{}, false, errPathEscapes};

#if defined(_WIN32)
    // Windows cleans paths before opening them.
    auto [cleaned, cerr] = rootCleanPath(s, prefix, suffix);
    if (cerr) return {{}, false, cerr};
    s = cleaned;
    prefix = {};
    suffix = {};
#endif

    splitResult r;
    r.parts.assign(prefix.begin(), prefix.end());
    std::size_t i = 0, j = 1;
    for (;;) {
        if (j < s.size() && !IsPathSeparator(s[j])) {
            // Keep looking for the end of this component.
            j++;
            continue;
        }
        r.parts.emplace_back(s.substr(i, j - i));
        // Advance to the next component, or end of the path.
        std::size_t partEnd = j;
        while (j < s.size() && IsPathSeparator(s[j])) j++;
        if (j == s.size()) {
            // If this is the last path component, check for any trailing
            // path separators.
            r.endsInSlash = partEnd < s.size();
            break;
        }
        if (r.parts.back() == ".") {
            // Remove "." components, except at the end.
            r.parts.pop_back();
        }
        i = j;
    }
    if (!suffix.empty() && !r.parts.empty() && r.parts.back() == ".") {
        // Remove a trailing "." component if we're joining to a suffix.
        r.parts.pop_back();
    }
    r.parts.insert(r.parts.end(), suffix.begin(), suffix.end());
    return r;
}

}  // namespace detail

namespace {

using detail::asSymlink;
using detail::doInRoot;
using detail::isErrno;
using detail::OpenDirFunc;
using detail::pathError;
using detail::sysfdType;

bool endsWithDot(std::string_view path) {
    if (path == ".") return true;
    return path.size() >= 2 && path.back() == '.' && IsPathSeparator(path[path.size() - 2]);
}

// Go's underlyingError: the error of a PathError, LinkError or
// SyscallError.
error underlyingError(const error& err) {
    if (auto* e = dynamic_cast<const PathError*>(err.get())) return e->Err;
    if (auto* e = dynamic_cast<const LinkError*>(err.get())) return e->Err;
    if (auto* e = dynamic_cast<const SyscallError*>(err.get())) return e->Err;
    return err;
}

error unsupportedMode(std::string_view op, std::string_view name) {
    return pathError(op, name, errors::New("unsupported file mode"));
}

// Go's isValidRootFSPath: whether name may be passed to a Root.FS method.
bool isValidRootFSPath(std::string_view name) {
    if (!fs::ValidPath(name)) return false;
#if defined(_WIN32)
    // fs.FS paths are /-separated. On Windows, reject the path if it
    // contains any \ separators. Other forms of invalid path (for example,
    // "NUL") are handled by Root's usual file lookup mechanisms.
    if (name.find('\\') != name.npos) return false;
#endif
    return true;
}

// Go's rootFS: a Root as an fs.FS.
class rootFS final : public fs::StatFS, public fs::ReadFileFS, public fs::ReadDirFS, public fs::ReadLinkFS {
public:
    explicit rootFS(ptr<Root> r) : r_(std::move(r)) {}

    std::pair<ptr<fs::File>, error> Open(std::string_view name) override {
        if (!isValidRootFSPath(name)) return {nullptr, pathError("open", name, ErrInvalid)};
        auto [f, err] = r_->Open(name);
        if (err) return {nullptr, err};
        return {f, nullptr};
    }

    std::pair<std::vector<ptr<DirEntry>>, error> ReadDir(std::string_view name) override {
        if (!isValidRootFSPath(name)) return {{}, pathError("readdir", name, ErrInvalid)};
        // This isn't efficient: We just open a regular file and ReadDir it.
        auto [f, err] = r_->Open(name);
        if (err) return {{}, err};
        auto [dirs, rerr] = f->ReadDir(-1);
        f->Close();
        std::ranges::sort(dirs, [](const ptr<DirEntry>& a, const ptr<DirEntry>& b) {
            return a->Name().view() < b->Name().view();
        });
        return {dirs, rerr};
    }

    std::pair<slice<byte>, error> ReadFile(std::string_view name) override {
        if (!isValidRootFSPath(name)) return {{}, pathError("readfile", name, ErrInvalid)};
        return r_->ReadFile(name);
    }

    std::pair<string, error> ReadLink(std::string_view name) override {
        if (!isValidRootFSPath(name)) return {{}, pathError("readlink", name, ErrInvalid)};
        return r_->Readlink(name);
    }

    std::pair<ptr<FileInfo>, error> Stat(std::string_view name) override {
        if (!isValidRootFSPath(name)) return {nullptr, pathError("stat", name, ErrInvalid)};
        return r_->Stat(name);
    }

    std::pair<ptr<FileInfo>, error> Lstat(std::string_view name) override {
        if (!isValidRootFSPath(name)) return {nullptr, pathError("lstat", name, ErrInvalid)};
        return r_->Lstat(name);
    }

private:
    ptr<Root> r_;
};

}  // namespace

Root::Root(std::unique_ptr<detail::rootImpl> impl) noexcept : r_(std::move(impl)) {}

Root::~Root() = default;

const string& Root::Name() const noexcept { return r_->name; }

error Root::Close() { return r_->close(); }

std::pair<ptr<Root>, error> OpenRoot(std::string_view name) { return detail::openRootNolog(name); }

std::pair<ptr<File>, error> OpenInRoot(std::string_view dir, std::string_view name) {
    auto [r, err] = OpenRoot(dir);
    if (err) return {nullptr, err};
    auto res = r->Open(name);
    r->Close();
    return res;
}

std::pair<ptr<File>, error> Root::Open(std::string_view name) { return OpenFile(name, O_RDONLY_, 0); }

std::pair<ptr<File>, error> Root::Create(std::string_view name) {
    return OpenFile(name, O_RDWR_ | O_CREATE_ | O_TRUNC_, 0666);
}

std::pair<ptr<File>, error> Root::OpenFile(std::string_view name, int flag, FileMode perm) {
    if ((perm & FileMode(0777)) != perm) return {nullptr, unsupportedMode("openat", name)};
    return detail::rootOpenFileNolog(*this, name, flag, perm);
}

std::pair<ptr<Root>, error> Root::OpenRoot(std::string_view name) { return detail::openRootInRoot(*this, name); }

error Root::Chmod(std::string_view name, FileMode mode) {
    auto [_, err] = doInRoot<int>(*this, name, 0, nullptr, [&](sysfdType parent, const std::string& n, bool) {
        return std::pair<int, error>{0, detail::chmodat(parent, n, mode)};
    });
    if (err) return pathError("chmodat", name, err);
    return nullptr;
}

error Root::Chown(std::string_view name, int uid, int gid) {
    auto [_, err] = doInRoot<int>(*this, name, 0, nullptr, [&](sysfdType parent, const std::string& n, bool) {
        return std::pair<int, error>{0, detail::chownat(parent, n, uid, gid)};
    });
    if (err) return pathError("chownat", name, err);
    return nullptr;
}

error Root::Lchown(std::string_view name, int uid, int gid) {
    auto [_, err] = doInRoot<int>(*this, name, 0, nullptr, [&](sysfdType parent, const std::string& n, bool) {
        return std::pair<int, error>{0, detail::lchownat(parent, n, uid, gid)};
    });
    if (err) return pathError("lchownat", name, err);
    return nullptr;
}

error Root::Chtimes(std::string_view name, time::Time atime, time::Time mtime) {
    auto [_, err] = doInRoot<int>(*this, name, 0, nullptr, [&](sysfdType parent, const std::string& n, bool) {
        return std::pair<int, error>{0, detail::chtimesat(parent, n, atime, mtime)};
    });
    if (err) return pathError("chtimesat", name, err);
    return nullptr;
}

error Root::Mkdir(std::string_view name, FileMode perm) {
    if ((perm & FileMode(0777)) != perm) return unsupportedMode("mkdirat", name);
    // Linux and Windows don't follow "symlink" on "mkdir symlink/". (POSIX
    // says that the trailing slash should cause resolution to follow the
    // symlink, but Go matches the platform's semantics.)
    unsigned flags = detail::doInRootCreatingDirectory | detail::doInRootNoHandleTerminalSlash;
    auto [_, err] = doInRoot<int>(*this, name, flags, nullptr, [&](sysfdType parent, const std::string& n, bool) {
        return std::pair<int, error>{0, detail::mkdirat(parent, n, perm)};
    });
    if (err) return pathError("mkdirat", name, err);
    return nullptr;
}

error Root::MkdirAll(std::string_view fullname, FileMode perm) {
    if ((perm & FileMode(0777)) != perm) return unsupportedMode("mkdirat", fullname);
    // doInRoot opens each path element in turn. openDirFunc opens all but
    // the last path component; it replaces the usual one, which just opens
    // directories, with one that creates missing directories along the way.
    OpenDirFunc openDirFunc = [&](sysfdType parent, const std::string& name) -> std::pair<sysfdType, error> {
        for (int attempt = 0; attempt < 2; attempt++) {
            auto [fd, err] = detail::rootOpenDir(parent, name);
            if (!err || asSymlink(err)) return {fd, err};
            if (attempt > 0 || !IsNotExist(err)) return {sysfdType{}, pathError("openat", "", err)};
            // Try again on EEXIST, because the directory may have been
            // created by another process or thread between the rootOpenDir
            // and mkdirat calls.
            if (error merr = detail::mkdirat(parent, name, perm); merr && !isErrno(merr, syscall::EEXIST_)) {
                return {sysfdType{}, pathError("mkdirat", "", merr)};
            }
        }
        panic("unreachable");
    };
    // openLastComponentFunc opens the last path component.
    auto openLastComponentFunc = [&](sysfdType parent, const std::string& name, bool) -> std::pair<int, error> {
        error err = detail::mkdirat(parent, name, perm);
        if (isErrno(err, syscall::EEXIST_)) {
            auto [lfi, e] = detail::lstatat(parent, name);
            if (!e) {
                if (lfi->Mode().IsDir()) {
                    // The target of MkdirAll is an existing directory.
                    err = nullptr;
                } else if (detail::isLink(*lfi)) {
                    // The target of MkdirAll is a symlink or junction. For consistency
                    // with os.MkdirAll, succeed if the link resolves to a
                    // directory. We don't return errSymlink here, because
                    // we don't want to create the link target if it doesn't
                    // exist.
                    auto [fi, e2] = Stat(fullname);
                    if (!e2 && fi->Mode().IsDir()) err = nullptr;
                    else if (!e2) err = syscall::ENOTDIR_;
                    // EPERM, ELOOP, etc., probably more useful than EEXIST.
                    else if (!IsNotExist(e2)) err = e2;
                }
            }
        }
        if (!err || asSymlink(err)) return {0, err};
        return {0, pathError("mkdirat", "", err)};
    };
    unsigned flags = detail::doInRootCreatingDirectory | detail::doInRootNoHandleTerminalSlash;  // see Mkdir
    auto [_, err] = doInRoot<int>(*this, fullname, flags, openDirFunc, openLastComponentFunc);
    if (err && !dynamic_cast<const PathError*>(err.get())) err = pathError("mkdirat", fullname, err);
    return err;
}

std::pair<string, error> Root::Readlink(std::string_view name) {
    auto [target, err] = doInRoot<std::string>(*this, name, 0, nullptr, [&](sysfdType parent, const std::string& n, bool) {
        return detail::readlinkat(parent, n);
    });
    if (err) return {{}, pathError("readlinkat", name, err)};
    return {string(target), nullptr};
}

error Root::Remove(std::string_view name) {
    auto [_, err] = doInRoot<int>(*this, name, 0, nullptr, [&](sysfdType parent, const std::string& n, bool) {
        return std::pair<int, error>{0, detail::removeat(parent, n)};
    });
    if (err) return pathError("removeat", name, err);
    return nullptr;
}

error Root::RemoveAll(std::string_view name) {
    // Consistency with os.RemoveAll: Strip trailing /s from the name, so
    // RemoveAll("not_a_directory/") succeeds.
    while (!name.empty() && IsPathSeparator(name.back())) name.remove_suffix(1);
    if (endsWithDot(name)) {
        // Consistency with os.RemoveAll: Return EINVAL when trying to
        // remove .
        return pathError("RemoveAll", name, syscall::EINVAL_);
    }
    auto [_, err] = doInRoot<int>(*this, name, 0, nullptr, [&](sysfdType parent, const std::string& n, bool) {
        return std::pair<int, error>{0, detail::removeAllFrom(parent, n)};
    });
    if (IsNotExist(err)) return nullptr;
    if (err) return pathError("RemoveAll", name, underlyingError(err));
    return nullptr;
}

std::pair<ptr<FileInfo>, error> Root::Stat(std::string_view name) { return detail::rootStat(*this, name, false); }

std::pair<ptr<FileInfo>, error> Root::Lstat(std::string_view name) { return detail::rootStat(*this, name, true); }

error Root::Rename(std::string_view oldname, std::string_view newname) {
    auto [_, err] = doInRoot<int>(*this, oldname, 0, nullptr, [&](sysfdType oldparent, const std::string& oldn, bool) {
        unsigned flags = detail::doInRootCreatingDirectory;
#if defined(_WIN32)
        flags |= detail::doInRootNoHandleTerminalSlash;
#endif
        auto [_2, err] = doInRoot<int>(
            *this, newname, flags, nullptr,
            [&](sysfdType newparent, const std::string& newn, [[maybe_unused]] bool newEndsInSlash) -> std::pair<int, error> {
#if !defined(_WIN32)
                if (newEndsInSlash) {
                    auto [oldMode, merr] = detail::modeAt(oldparent, oldn);
                    if (merr) return {0, merr};
                    if (oldMode.Type() != ModeDir) return {0, syscall::ENOTDIR_};
                }
#endif
                // Same checks as applied by rename (in file_unix.go).
                auto [fi, lerr] = detail::lstatat(newparent, newn);
                if (!lerr && fi->IsDir()) {
                    auto [ofi, oerr] = detail::lstatat(oldparent, oldn);
                    if (oerr) return {0, oerr};
                    if (newn == oldn || !SameFile(fi, ofi)) return {0, syscall::EEXIST_};
                }
                return {0, detail::renameat(oldparent, oldn, newparent, newn)};
            });
        return std::pair<int, error>{0, err};
    });
    if (err) return make_ptr<LinkError>(string("renameat"), string(oldname), string(newname), err);
    return nullptr;
}

error Root::Link(std::string_view oldname, std::string_view newname) {
    auto [_, err] = doInRoot<int>(*this, oldname, 0, nullptr, [&](sysfdType oldparent, const std::string& oldn, bool) {
        unsigned flags = 0;
#if defined(_WIN32)
        // Windows doesn't pay attention to trailing slashes in the link
        // target.
        flags |= detail::doInRootNoHandleTerminalSlash;
#endif
        auto [_2, err] = doInRoot<int>(*this, newname, flags, nullptr, [&](sysfdType newparent, const std::string& newn, bool) {
            return std::pair<int, error>{0, detail::linkat(oldparent, oldn, newparent, newn)};
        });
        return std::pair<int, error>{0, err};
    });
    if (err) return make_ptr<LinkError>(string("linkat"), string(oldname), string(newname), err);
    return nullptr;
}

error Root::Symlink(std::string_view oldname, std::string_view newname) {
    return detail::rootSymlink(*this, oldname, newname);
}

std::pair<slice<byte>, error> Root::ReadFile(std::string_view name) {
    auto [f, err] = Open(name);
    if (err) return {{}, err};
    int64 statSize = 0;
    if (auto [fi, e] = f->Stat(); !e) statSize = fi->Size();
    auto r = detail::readFileContents(statSize, [&](std::span<byte> p) { return f->Read(p); });
    f->Close();
    return r;
}

error Root::WriteFile(std::string_view name, std::span<const byte> data, FileMode perm) {
    auto [f, err] = OpenFile(name, O_WRONLY_ | O_CREATE_ | O_TRUNC_, perm);
    if (err) return err;
    auto [n, werr] = f->Write(data);
    error cerr = f->Close();
    return werr ? werr : cerr;
}

error Root::WriteFile(std::string_view name, std::string_view data, FileMode perm) {
    return WriteFile(name, as_bytes(data), perm);
}

ptr<fs::FS> Root::FS() { return make_ptr<rootFS>(ptr<Root>(this)); }

}  // namespace gopp::os
