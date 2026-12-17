// Walk, WalkDir and the directory reading of Glob, ported from Go 1.27.3's
// path/filepath/path.go and match.go, which all systems share;
// filepath_unix.cpp and filepath_windows.cpp have the rest.
#include <gopp/os.hpp>
#include <gopp/path/filepath.hpp>
#include <gopp/strings.hpp>
#include <gopp/syscall.hpp>

#include "internal.hpp"

#include <algorithm>
#include <string>

namespace gopp::filepath {

const error ErrBadPattern = errors::detail::forever(errors::New("syntax error in pattern"));

namespace {

// The names in the directory, sorted.
std::pair<std::vector<string>, error> readDirNames(std::string_view dirname) {
    auto [f, err] = os::Open(dirname);
    if (err) return {{}, err};
    auto [names, rerr] = f->Readdirnames(-1);
    f->Close();
    if (rerr) return {{}, rerr};
    std::sort(names.begin(), names.end());
    return {names, nullptr};
}

error walkDir(std::string_view path, const ptr<fs::DirEntry>& d, const fs::WalkDirFunc& walkDirFn) {
    if (auto err = walkDirFn(path, d, nullptr); err || !d->IsDir()) {
        if (err == SkipDir && d->IsDir()) {
            // Successfully skipped directory.
            err = nullptr;
        }
        return err;
    }

    auto [dirs, err] = os::ReadDir(path);
    if (err) {
        // Second call, to report ReadDir error.
        err = walkDirFn(path, d, err);
        if (err) {
            if (err == SkipDir && d->IsDir()) err = nullptr;
            return err;
        }
    }

    for (const auto& d1 : dirs) {
        string path1 = Join(path, d1->Name());
        if (auto err1 = walkDir(path1, d1, walkDirFn)) {
            if (err1 == SkipDir) break;
            return err1;
        }
    }
    return nullptr;
}

error walk(std::string_view path, const ptr<fs::FileInfo>& info, const WalkFunc& walkFn) {
    if (!info->IsDir()) return walkFn(path, info, nullptr);

    auto [names, err] = readDirNames(path);
    error err1 = walkFn(path, info, err);
    // If err != nil, walk can't walk into this directory. err1 != nil
    // means walkFn want walk to skip this directory or stop walking.
    // Therefore, if one of err and err1 isn't nil, walk will return.
    if (err || err1) {
        // The caller's behavior is controlled by the return value, which
        // is decided by walkFn. walkFn may ignore err and return nil. If
        // walkFn returns SkipDir or SkipAll, it will be handled by the
        // caller. So walk should return whatever walkFn returns.
        return err1;
    }

    for (const auto& name : names) {
        string filename = Join(path, name);
        auto [fileInfo, lerr] = os::Lstat(filename);
        if (lerr) {
            if (auto werr = walkFn(filename, fileInfo, lerr); werr && werr != SkipDir) return werr;
        } else {
            if (auto werr = walk(filename, fileInfo, walkFn)) {
                if (!fileInfo->IsDir() || werr != SkipDir) return werr;
            }
        }
    }
    return nullptr;
}

// Searches for files matching pattern in the directory dir and appends
// them to matches. If the directory cannot be opened, it returns the
// existing matches. New matches are added in lexicographical order.
}  // namespace

error detail::glob(std::string_view dir, std::string_view pattern, std::vector<string>& matches) {
    auto [fi, err] = os::Stat(dir);
    if (err) return nullptr;  // ignore I/O error
    if (!fi->IsDir()) return nullptr;  // ignore I/O error
    auto [d, oerr] = os::Open(dir);
    if (oerr) return nullptr;  // ignore I/O error
    auto names = d->Readdirnames(-1).first;
    d->Close();
    std::sort(names.begin(), names.end());
    for (const auto& n : names) {
        auto [matched, merr] = Match(pattern, n);
        if (merr) return merr;
        if (matched) matches.push_back(Join(dir, n));
    }
    return nullptr;
}

error WalkDir(std::string_view root, const fs::WalkDirFunc& fn) {
    auto [info, err] = os::Lstat(root);
    if (err) {
        err = fn(root, nullptr, err);
    } else {
        err = walkDir(root, fs::FileInfoToDirEntry(info), fn);
    }
    if (err == SkipDir || err == SkipAll) return nullptr;
    return err;
}

error Walk(std::string_view root, const WalkFunc& fn) {
    auto [info, err] = os::Lstat(root);
    if (err) {
        err = fn(root, nullptr, err);
    } else {
        err = walk(root, info, fn);
    }
    if (err == SkipDir || err == SkipAll) return nullptr;
    return err;
}

}  // namespace gopp::filepath
