// os.DirFS and os.CopyFS, ported from Go 1.27.3's os/file.go and os/dir.go.
#include "internal.hpp"

#include <gopp/io.hpp>

#include <string>

namespace gopp::os {

namespace {

// Go's filepathlite.Localize: the system's path of a valid io/fs path;
// false if it has none (a NUL; on Windows also ':', '\\' or a reserved
// name such as NUL or COM1).
std::pair<std::string, bool> localize(std::string_view name) {
    if (!fs::ValidPath(name)) return {{}, false};
#if defined(_WIN32)
    for (char c : name) {
        if (c == ':' || c == '\\' || c == '\0') return {{}, false};
    }
    std::string r(name);
    for (std::size_t start = 0; start <= r.size();) {
        std::size_t end = r.find('/', start);
        if (end == std::string::npos) end = r.size();
        if (filepath::detail::isReservedName(std::string_view(r).substr(start, end - start))) return {{}, false};
        if (end < r.size()) r[end] = '\\';
        start = end + 1;
    }
    return {r, true};
#else
    if (name.find('\0') != name.npos) return {{}, false};
    return {std::string(name), true};
#endif
}

// err, with name as its path where it's a PathError (Go assigns Path).
error renamed(error err, std::string_view name) {
    if (auto* pe = errors::As<PathError>(err); pe && pe == err.get()) {
        return make_ptr<PathError>(pe->Op, string(name), pe->Err);
    }
    return err;
}

class dirFS final : public fs::StatFS, public fs::ReadFileFS, public fs::ReadDirFS, public fs::ReadLinkFS {
public:
    explicit dirFS(string dir) : dir_(std::move(dir)) {}

    std::pair<ptr<fs::File>, error> Open(std::string_view name) override {
        auto [fullname, err] = join(name);
        if (err) return {nullptr, detail::pathError("open", name, err)};
        auto [f, oerr] = os::Open(fullname);
        if (oerr) return {nullptr, renamed(oerr, name)};
        return {f, nullptr};
    }

    std::pair<slice<byte>, error> ReadFile(std::string_view name) override {
        auto [fullname, err] = join(name);
        if (err) return {{}, detail::pathError("readfile", name, err)};
        auto [b, rerr] = os::ReadFile(fullname);
        if (rerr) return {{}, renamed(rerr, name)};
        return {b, nullptr};
    }

    std::pair<std::vector<ptr<fs::DirEntry>>, error> ReadDir(std::string_view name) override {
        auto [fullname, err] = join(name);
        if (err) return {{}, detail::pathError("readdir", name, err)};
        auto [entries, rerr] = os::ReadDir(fullname);
        if (rerr) return {{}, renamed(rerr, name)};
        return {entries, nullptr};
    }

    std::pair<ptr<fs::FileInfo>, error> Stat(std::string_view name) override {
        auto [fullname, err] = join(name);
        if (err) return {nullptr, detail::pathError("stat", name, err)};
        auto [fi, serr] = os::Stat(fullname);
        if (serr) return {nullptr, renamed(serr, name)};
        return {fi, nullptr};
    }

    std::pair<ptr<fs::FileInfo>, error> Lstat(std::string_view name) override {
        auto [fullname, err] = join(name);
        if (err) return {nullptr, detail::pathError("lstat", name, err)};
        auto [fi, serr] = os::Lstat(fullname);
        if (serr) return {nullptr, renamed(serr, name)};
        return {fi, nullptr};
    }

    std::pair<string, error> ReadLink(std::string_view name) override {
        auto [fullname, err] = join(name);
        if (err) return {{}, detail::pathError("readlink", name, err)};
        auto [target, rerr] = os::Readlink(fullname);
        if (rerr) return {{}, renamed(rerr, name)};
        return {target, nullptr};
    }

private:
    // join returns the path for name in dir.
    std::pair<std::string, error> join(std::string_view name) const {
        std::string_view dir = dir_.view();
        if (dir.empty()) return {{}, errors::New("os: DirFS with empty root")};
        auto [local, ok] = localize(name);
        if (!ok) return {{}, ErrInvalid};
        if (IsPathSeparator(dir.back())) return {std::string(dir) + local, nullptr};
        return {std::string(dir) + PathSeparator + local, nullptr};
    }

    string dir_;
};

}  // namespace

ptr<fs::FS> DirFS(std::string_view dir) { return make_ptr<dirFS>(string(dir)); }

error CopyFS(std::string_view dir, fs::FS& fsys) {
    return fs::WalkDir(fsys, ".", [&](std::string_view path, const ptr<DirEntry>& d, error err) -> error {
        if (err) return err;
        auto [local, ok] = localize(path);
        if (!ok) return ErrInvalid;
        std::string newPath = detail::joinPath(dir, local);

        FileMode type = d->Type();
        if (type == ModeDir) return MkdirAll(newPath, 0777);
        if (type == ModeSymlink) {
            auto [target, lerr] = fs::ReadLink(fsys, path);
            if (lerr) return lerr;
            return Symlink(target.view(), newPath);
        }
        if (type == FileMode(0)) {
            auto [r, oerr] = fsys.Open(path);
            if (oerr) return oerr;
            auto [info, serr] = r->Stat();
            if (serr) {
                r->Close();
                return serr;
            }
            auto [w, werr] = OpenFile(newPath, O_CREATE_ | O_EXCL_ | O_WRONLY_, FileMode(0666) | (info->Mode() & FileMode(0777)));
            if (werr) {
                r->Close();
                return werr;
            }
            if (auto [n, cerr] = io::Copy(*w, *r); cerr) {
                w->Close();
                r->Close();
                return detail::pathError("Copy", newPath, cerr);
            }
            r->Close();
            return w->Close();
        }
        return detail::pathError("CopyFS", path, ErrInvalid);
    });
}

}  // namespace gopp::os
