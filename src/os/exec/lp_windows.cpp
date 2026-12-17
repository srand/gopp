// exec.LookPath on Windows, after Go 1.27.3's os/exec/lp_windows.go: the
// extensions of %PATHEXT% (.com, .exe, .bat and .cmd without it), the
// working directory searched first unless NoDefaultCurrentDirectoryInExePath
// is set, but a program found there (or through a relative entry of
// %PATH%) is returned with ErrDot, and lookExtensions, which Cmd.Start
// uses to find a program's extension relative to Cmd.Dir.
#if defined(_WIN32)

#include "internal.hpp"

#include <gopp/errors.hpp>
#include <gopp/io/fs.hpp>
#include <gopp/os.hpp>
#include <gopp/os/exec.hpp>
#include <gopp/path/filepath.hpp>
#include <gopp/strings.hpp>

#include <string>
#include <vector>

namespace gopp::os::exec {

namespace {

error chkStat(std::string_view file) {
    auto [d, err] = os::Stat(file);
    if (err) return err;
    if (d->IsDir()) return fs::ErrPermission;
    return nullptr;
}

bool hasExt(std::string_view file) {
    std::size_t i = file.rfind('.');
    if (i == std::string_view::npos) return false;
    std::size_t j = file.find_last_of(":\\/");
    return j == std::string_view::npos || j < i;
}

// Go's findExecutable: file, or file with one of exts.
std::pair<string, error> findExecutable(std::string_view file, const std::vector<std::string>& exts) {
    if (exts.empty()) return {string(file), chkStat(file)};
    if (hasExt(file)) {
        if (!chkStat(file)) return {string(file), nullptr};
        // Keep checking exts below, so that programs with weird names
        // like "foo.bat.exe" will resolve instead of failing.
    }
    for (const std::string& e : exts) {
        std::string f = std::string(file) + e;
        if (!chkStat(f)) return {string(f), nullptr};
    }
    if (hasExt(file)) return {string(), fs::ErrNotExist};
    return {string(), ErrNotFound};
}

// Go's validateLookPath.
error validateLookPath(std::string_view s) {
    if (s.empty() || s == "." || s == "..") return ErrNotFound;
    return nullptr;
}

// Go's pathExt: the extensions of %PATHEXT%, in lower case, with their
// dots.
std::vector<std::string> pathExt() {
    std::vector<std::string> exts;
    string x = os::Getenv("PATHEXT");
    if (x.empty()) return {".com", ".exe", ".bat", ".cmd"};
    string lower = strings::ToLower(x.view());
    std::string_view rest = lower.view();
    for (;;) {
        std::size_t c = rest.find(';');
        std::string_view e = rest.substr(0, c);
        if (!e.empty()) exts.push_back(e[0] == '.' ? std::string(e) : "." + std::string(e));
        if (c == std::string_view::npos) break;
        rest = rest.substr(c + 1);
    }
    return exts;
}

// Go's lookPathExts: LookPath for the extensions exts.
std::pair<string, error> lookPathExts(std::string_view file, const std::vector<std::string>& exts) {
    if (file.find_first_of(":\\/") != std::string_view::npos) {
        auto [f, err] = findExecutable(file, exts);
        if (!err) return {f, nullptr};
        return {string(), make_ptr<Error>(string(file), err)};
    }

    // A NoDefaultCurrentDirectoryInExePath variable, with any value or
    // none, keeps the working directory out of the search (Go's issue
    // 43947).
    string dotf;
    error dotErr;
    if (auto [_, found] = os::LookupEnv("NoDefaultCurrentDirectoryInExePath"); !found) {
        if (auto [f, err] = findExecutable(filepath::Join(".", file).view(), exts); !err) {
            if (!detail::execerrdot()) return {f, nullptr};
            dotf = f;
            dotErr = make_ptr<Error>(string(file), ErrDot);
        }
    }

    string path = os::Getenv("path");
    for (const string& dir : filepath::SplitList(path.view())) {
        // Empty entries are skipped, as PowerShell does (Go's issue 61493).
        if (dir.empty()) continue;
        auto [f, err] = findExecutable(filepath::Join(dir.view(), file).view(), exts);
        if (err) continue;
        if (dotErr) {
            // A program found implicitly in the working directory that is
            // the one %PATH% names goes by %PATH%'s name, without an error
            // (Go's issue 53536); otherwise the implicit one's ErrDot.
            auto [dotfi, dotfiErr] = os::Lstat(dotf.view());
            auto [fi, fiErr] = os::Lstat(f.view());
            if (dotfiErr || fiErr || !os::SameFile(dotfi, fi)) return {dotf, dotErr};
        }
        if (!filepath::IsAbs(f.view())) {
            if (detail::execerrdot()) {
                // The relative path found: with ErrDot, unless the same
                // one was found already.
                if (!dotErr) {
                    dotf = f;
                    dotErr = make_ptr<Error>(string(file), ErrDot);
                }
                continue;
            }
        }
        return {f, nullptr};
    }

    if (dotErr) return {dotf, dotErr};
    return {string(), make_ptr<Error>(string(file), ErrNotFound)};
}

}  // namespace

std::pair<string, error> LookPath(std::string_view file) {
    if (error err = validateLookPath(file)) return {string(), make_ptr<Error>(string(file), err)};
    return lookPathExts(file, pathExt());
}

namespace detail {

std::pair<string, error> lookExtensions(std::string_view pathIn, std::string_view dir) {
    if (error err = validateLookPath(pathIn)) return {string(), make_ptr<Error>(string(pathIn), err)};
    std::string path(pathIn);
    if (filepath::Base(path) == path) path = ".\\" + path;
    std::vector<std::string> exts = pathExt();
    if (string ext = filepath::Ext(path); !ext.empty()) {
        for (const std::string& e : exts) {
            // The path has an extension of PATHEXT: take it as found.
            if (strings::EqualFold(ext.view(), e)) return {string(path), nullptr};
        }
    }
    if (dir.empty()) return lookPathExts(path, exts);
    if (!filepath::VolumeName(path).empty()) return lookPathExts(path, exts);
    if (path.size() > 1 && os::IsPathSeparator(path[0])) return lookPathExts(path, exts);
    string dirandpath = filepath::Join(dir, path);
    // LookPath only adds an extension.
    auto [lp, err] = lookPathExts(dirandpath.view(), exts);
    if (err) return {string(), err};
    std::string_view ext = lp.view();
    if (ext.starts_with(dirandpath.view())) ext.remove_prefix(dirandpath.size());
    return {string(path + std::string(ext)), nullptr};
}

}  // namespace detail

}  // namespace gopp::os::exec

#endif  // _WIN32
