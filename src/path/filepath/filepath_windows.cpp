// path/filepath on Windows, ported from Go 1.27.3's path/filepath/
// path.go, path_windows.go, match.go, symlink.go and symlink_windows.go,
// and internal/filepathlite's path.go and path_windows.go: '\' and '/'
// separate elements, a path may start with a volume name (C:, a UNC share
// \\host\share, a device path \\.\ or \\?\), and names compare without
// case.
#if defined(_WIN32)

#include <gopp/os.hpp>
#include <gopp/path/filepath.hpp>
#include <gopp/strings.hpp>
#include <gopp/syscall.hpp>
#include <gopp/unicode/utf8.hpp>

#include "internal.hpp"

#include "../../runtime/windows.hpp"

#include <algorithm>
#include <string>

namespace gopp::filepath {

namespace {

const error errInvalidPath = errors::detail::forever(errors::New("invalid path"));

bool isPathSeparator(char c) noexcept { return c == '\\' || c == '/'; }

char toUpper(char c) noexcept { return 'a' <= c && c <= 'z' ? static_cast<char>(c - ('a' - 'A')) : c; }

bool equalFold(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); i++) {
        if (toUpper(a[i]) != toUpper(b[i])) return false;
    }
    return true;
}

// Go's cutPath: path split at its first separator.
std::tuple<std::string_view, std::string_view, bool> cutPath(std::string_view path) {
    for (std::size_t i = 0; i < path.size(); i++) {
        if (isPathSeparator(path[i])) return {path.substr(0, i), path.substr(i + 1), true};
    }
    return {path, {}, false};
}

// Go's pathHasPrefixFold: whether s starts with prefix, ignoring case and
// taking either separator for one, followed by a separator or nothing.
bool pathHasPrefixFold(std::string_view s, std::string_view prefix) {
    if (s.size() < prefix.size()) return false;
    for (std::size_t i = 0; i < prefix.size(); i++) {
        if (isPathSeparator(prefix[i])) {
            if (!isPathSeparator(s[i])) return false;
        } else if (toUpper(prefix[i]) != toUpper(s[i])) {
            return false;
        }
    }
    return !(s.size() > prefix.size() && !isPathSeparator(s[prefix.size()]));
}

// Go's uncLen: the length of the \\host\share prefix of path, its
// separators starting at prefixLen.
std::size_t uncLen(std::string_view path, std::size_t prefixLen) {
    int count = 0;
    for (std::size_t i = prefixLen; i < path.size(); i++) {
        if (isPathSeparator(path[i])) {
            if (++count == 2) return i;
        }
    }
    return path.size();
}

// Go's validVolumeNameLen: n, unless the first n bytes of path have a ".."
// element.
std::size_t validVolumeNameLen(std::string_view path, std::size_t n) {
    for (std::string_view p = path.substr(0, n); !p.empty();) {
        auto [part, rest, _] = cutPath(p);
        if (part == "..") return 0;
        p = rest;
    }
    return n;
}

bool isReservedBaseName(std::string_view name) {
    if (name.size() == 3) {
        std::string u{toUpper(name[0]), toUpper(name[1]), toUpper(name[2])};
        if (u == "CON" || u == "PRN" || u == "AUX" || u == "NUL") return true;
    }
    if (name.size() >= 4) {
        std::string u{toUpper(name[0]), toUpper(name[1]), toUpper(name[2])};
        if (u == "COM" || u == "LPT") {
            if (name.size() == 4 && '1' <= name[3] && name[3] <= '9') return true;
            // Superscript ¹, ² and ³ are digits too.
            std::string_view rest = name.substr(3);
            return rest == "\u00b2" || rest == "\u00b3" || rest == "\u00b9";
        }
    }
    if (name.size() == 6 && name[5] == '$' && equalFold(name, "CONIN$")) return true;
    if (name.size() == 7 && name[6] == '$' && equalFold(name, "CONOUT$")) return true;
    return false;
}

// The \\?\ and \\.\ prefixes.
std::string replaceByte(std::string_view s, char from, char to) {
    std::string r(s);
    std::replace(r.begin(), r.end(), from, to);
    return r;
}

// Go's lazybuf, for Clean.
struct lazybuf {
    std::string_view path;
    std::string buf;
    bool haveBuf = false;
    std::size_t w = 0;
    std::string_view volAndPath;
    std::size_t volLen = 0;

    char index(std::size_t i) const { return haveBuf ? buf[i] : path[i]; }
    void append(char c) {
        if (!haveBuf) {
            if (w < path.size() && path[w] == c) {
                w++;
                return;
            }
            buf.assign(path.size(), '\0');
            std::copy(path.begin(), path.begin() + static_cast<std::ptrdiff_t>(w), buf.begin());
            haveBuf = true;
        }
        if (w >= buf.size()) buf.resize(w + 1);
        buf[w] = c;
        w++;
    }
    void prepend(std::string_view prefix) {
        if (!haveBuf) {
            buf.assign(path.substr(0, w));
            haveBuf = true;
        }
        buf.insert(0, prefix);
        w += prefix.size();
    }
    std::string str() const {
        if (!haveBuf) return std::string(volAndPath.substr(0, volLen + w));
        return std::string(volAndPath.substr(0, volLen)) + buf.substr(0, w);
    }
};

// Go's postClean: keeps Clean from making a relative path absolute ("a:"
// becomes ".\a:") or a device path ("\??\x" becomes "\.\??\x").
void postClean(lazybuf& out) {
    if (out.volLen != 0 || !out.haveBuf) return;
    for (std::size_t i = 0; i < out.w; i++) {
        char c = out.buf[i];
        if (isPathSeparator(c)) break;
        if (c == ':') {
            out.prepend(".\\");
            return;
        }
    }
    if (out.w >= 3 && isPathSeparator(out.buf[0]) && out.buf[1] == '?' && out.buf[2] == '?') out.prepend("\\.");
}

}  // namespace

std::size_t detail::volumeNameLen(std::string_view path) noexcept {
    if (path.size() >= 2 && path[1] == ':') return 2;
    if (path.empty() || !isPathSeparator(path[0])) return 0;
    if (pathHasPrefixFold(path, "\\\\.") || pathHasPrefixFold(path, "\\\\?") || pathHasPrefixFold(path, "\\??")) {
        // Device paths: \\.\, \\?\ or \??\.
        if (path.size() == 3) return 3;  // exactly \\., \\?, or \??
        if (pathHasPrefixFold(path.substr(4), "UNC")) return validVolumeNameLen(path, uncLen(path, 8));
        auto [_, rest, ok] = cutPath(path.substr(4));
        if (!ok) return validVolumeNameLen(path, path.size());
        return validVolumeNameLen(path, path.size() - rest.size() - 1);
    }
    if (path.size() >= 2 && isPathSeparator(path[1])) return validVolumeNameLen(path, uncLen(path, 2));
    return 0;
}

bool detail::isReservedName(std::string_view name) {
    // The name up to a ':' or '.', without trailing spaces.
    std::string_view base = name;
    for (std::size_t i = 0; i < base.size(); i++) {
        if (base[i] == ':' || base[i] == '.') {
            base = base.substr(0, i);
            break;
        }
    }
    while (!base.empty() && base.back() == ' ') base.remove_suffix(1);
    if (!isReservedBaseName(base)) return false;
    if (base.size() == name.size()) return true;
    // A suffix ("NUL.txt", "NUL: ") may or may not make it a device: ask.
    auto [p, err] = syscall::UTF16FromString(name);
    if (err) return false;
    using fn = ULONG(NTAPI*)(PCWSTR);
    static fn isDos = [] {
        HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
        return ntdll ? reinterpret_cast<fn>(reinterpret_cast<void*>(::GetProcAddress(ntdll, "RtlIsDosDeviceName_U")))
                     : nullptr;
    }();
    return isDos && isDos(reinterpret_cast<PCWSTR>(p.data())) > 0;
}

string Clean(std::string_view path0) {
    std::string_view originalPath = path0;
    std::size_t volLen = detail::volumeNameLen(path0);
    std::string_view path = path0.substr(volLen);
    if (path.empty()) {
        if (volLen > 1 && isPathSeparator(originalPath[0]) && isPathSeparator(originalPath[1])) {
            // Should be UNC.
            return FromSlash(originalPath);
        }
        return string(std::string(originalPath) + ".");
    }
    bool rooted = isPathSeparator(path[0]);
    // Invariants: reading from path; r is the index of the next byte to
    // process. Writing to out; w is the index of the next byte to write.
    // dotdot is the index in out where .. must stop.
    std::size_t n = path.size();
    lazybuf out{path, {}, false, 0, originalPath, volLen};
    std::size_t r = 0, dotdot = 0;
    if (rooted) {
        out.append('\\');
        r = dotdot = 1;
    }
    while (r < n) {
        if (isPathSeparator(path[r])) {
            // Empty path element.
            r++;
        } else if (path[r] == '.' && (r + 1 == n || isPathSeparator(path[r + 1]))) {
            // . element.
            r++;
        } else if (path[r] == '.' && path[r + 1] == '.' && (r + 2 == n || isPathSeparator(path[r + 2]))) {
            // .. element: remove to the last separator.
            r += 2;
            if (out.w > dotdot) {
                // Can backtrack.
                out.w--;
                while (out.w > dotdot && !isPathSeparator(out.index(out.w))) out.w--;
            } else if (!rooted) {
                // Can't backtrack, but not rooted, so append .. element.
                if (out.w > 0) out.append('\\');
                out.append('.');
                out.append('.');
                dotdot = out.w;
            }
        } else {
            // A real path element: add a separator if needed.
            if ((rooted && out.w != 1) || (!rooted && out.w != 0)) out.append('\\');
            // Copy the element.
            for (; r < n && !isPathSeparator(path[r]); r++) out.append(path[r]);
        }
    }
    // Turn an empty string into ".".
    if (out.w == 0) out.append('.');
    postClean(out);
    return FromSlash(out.str());
}

string ToSlash(std::string_view path) { return string(replaceByte(path, '\\', '/')); }

string FromSlash(std::string_view path) { return string(replaceByte(path, '/', '\\')); }

string VolumeName(std::string_view path) { return FromSlash(path.substr(0, detail::volumeNameLen(path))); }

bool IsAbs(std::string_view path) {
    std::size_t l = detail::volumeNameLen(path);
    if (l == 0) return false;
    // If the volume name starts with a double slash, this is an absolute
    // path.
    if (isPathSeparator(path[0]) && isPathSeparator(path[1])) return true;
    path = path.substr(l);
    return !path.empty() && isPathSeparator(path[0]);
}

std::pair<string, string> Split(std::string_view path) {
    std::size_t vol = detail::volumeNameLen(path);
    std::ptrdiff_t i = static_cast<std::ptrdiff_t>(path.size()) - 1;
    while (i >= static_cast<std::ptrdiff_t>(vol) && !isPathSeparator(path[static_cast<std::size_t>(i)])) i--;
    std::size_t k = static_cast<std::size_t>(i + 1);
    return {string(path.substr(0, k)), string(path.substr(k))};
}

string Ext(std::string_view path) {
    for (std::ptrdiff_t i = static_cast<std::ptrdiff_t>(path.size()) - 1;
         i >= 0 && !isPathSeparator(path[static_cast<std::size_t>(i)]); i--) {
        if (path[static_cast<std::size_t>(i)] == '.') return string(path.substr(static_cast<std::size_t>(i)));
    }
    return {};
}

string Base(std::string_view path) {
    if (path.empty()) return string::fromStatic(".");
    // Strip trailing slashes.
    while (!path.empty() && isPathSeparator(path.back())) path.remove_suffix(1);
    // Throw away the volume name.
    path = path.substr(detail::volumeNameLen(path));
    // Find the last element.
    std::ptrdiff_t i = static_cast<std::ptrdiff_t>(path.size()) - 1;
    while (i >= 0 && !isPathSeparator(path[static_cast<std::size_t>(i)])) i--;
    if (i >= 0) path = path.substr(static_cast<std::size_t>(i) + 1);
    // If empty now, it had only slashes.
    if (path.empty()) return string::fromStatic("\\");
    return string(path);
}

string Dir(std::string_view path) {
    std::size_t vol = detail::volumeNameLen(path);
    std::ptrdiff_t i = static_cast<std::ptrdiff_t>(path.size()) - 1;
    while (i >= static_cast<std::ptrdiff_t>(vol) && !isPathSeparator(path[static_cast<std::size_t>(i)])) i--;
    string dir = Clean(path.substr(vol, static_cast<std::size_t>(i + 1) - vol));
    if (dir == "." && vol > 2) {
        // Must be UNC.
        return string(path.substr(0, vol));
    }
    return string(std::string(path.substr(0, vol)) + std::string(dir.view()));
}

string Join(std::span<const std::string_view> elem) {
    std::string b;
    char lastChar = 0;
    for (std::string_view e : elem) {
        if (b.empty()) {
            // Add the first non-empty path element unchanged.
        } else if (isPathSeparator(lastChar)) {
            // If the path ends in a slash, strip any leading slashes from
            // the next path element to avoid creating a UNC path (any path
            // starting with "\\") from non-UNC elements. The correct
            // behavior for Join when the first element is an incomplete
            // UNC path (for example, "\\") is underspecified: just keep
            // the slashes.
            while (!e.empty() && isPathSeparator(e[0])) e.remove_prefix(1);
            // Don't make "\" + "??\a" into the device path "\??\a".
            if (b.size() == 1 && e.starts_with("??") && (e.size() == 2 || isPathSeparator(e[2]))) b += ".\\";
        } else if (lastChar == ':') {
            // If the path ends in a colon, keep the path relative to the
            // current directory on a drive and don't add a separator.
            // "C:" + "a" is "C:a", not "C:\a".
        } else {
            // Otherwise, add a separator.
            b += '\\';
            lastChar = '\\';
        }
        if (!e.empty()) {
            b += e;
            lastChar = e.back();
        }
    }
    if (b.empty()) return {};
    return Clean(b);
}

bool HasPrefix(std::string_view p, std::string_view prefix) {
    if (p.starts_with(prefix)) return true;
    return strings::ToLower(p).view().starts_with(strings::ToLower(prefix).view());
}

bool IsLocal(std::string_view path) {
    if (path.empty()) return false;
    if (isPathSeparator(path[0])) {
        // Path rooted in the current drive.
        return false;
    }
    if (path.find(':') != std::string_view::npos) {
        // Colons are only valid when marking a drive letter ("C:foo").
        // Rejecting any path with a colon is conservative but safe.
        return false;
    }
    bool hasDots = false;  // contains . or .. path elements
    for (std::string_view p = path; !p.empty();) {
        auto [part, rest, _] = cutPath(p);
        p = rest;
        if (part == "." || part == "..") hasDots = true;
        if (detail::isReservedName(part)) return false;
    }
    string cleaned = hasDots ? Clean(path) : string(path);
    if (cleaned == ".." || cleaned.view().starts_with("..\\")) return false;
    return true;
}

std::pair<string, error> Localize(std::string_view path) {
    if (!fs::ValidPath(path)) return {{}, errInvalidPath};
    for (char c : path) {
        if (c == ':' || c == '\\' || c == '\0') return {{}, errInvalidPath};
    }
    bool containsSlash = false;
    for (std::string_view p = path; !p.empty();) {
        std::string_view element;
        if (auto i = p.find('/'); i == std::string_view::npos) {
            element = p;
            p = {};
        } else {
            containsSlash = true;
            element = p.substr(0, i);
            p = p.substr(i + 1);
        }
        if (detail::isReservedName(element)) return {{}, errInvalidPath};
    }
    if (containsSlash) return {FromSlash(path), nullptr};
    return {string(path), nullptr};
}

slice<string> SplitList(std::string_view path) {
    // The same as on Unix, but quotes can protect the separator ';' in an
    // element, and are removed.
    if (path.empty()) return slice<string>::make(0);
    slice<string> list = slice<string>::make(0);
    std::size_t start = 0;
    bool quo = false;
    for (std::size_t i = 0; i < path.size(); i++) {
        char c = path[i];
        if (c == '"') quo = !quo;
        else if (c == ListSeparator && !quo) {
            list = append(list, string(path.substr(start, i - start)));
            start = i + 1;
        }
    }
    list = append(list, string(path.substr(start)));
    for (auto& s : list) s = strings::ReplaceAll(s, "\"", "");
    return list;
}

// ---------------------------------------------------------------------------
// Match and Glob: '\' is a separator, not an escape.

namespace {

// Go's scanChunk.
std::tuple<bool, std::string_view, std::string_view> scanChunk(std::string_view pattern) {
    bool star = false;
    while (!pattern.empty() && pattern[0] == '*') {
        pattern.remove_prefix(1);
        star = true;
    }
    bool inrange = false;
    for (std::size_t i = 0; i < pattern.size(); i++) {
        switch (pattern[i]) {
        case '[': inrange = true; break;
        case ']': inrange = false; break;
        case '*':
            if (!inrange) return {star, pattern.substr(0, i), pattern.substr(i)};
            break;
        }
    }
    return {star, pattern, {}};
}

// Go's getEsc, without escapes.
std::tuple<rune, std::string_view, error> getEsc(std::string_view chunk) {
    if (chunk.empty() || chunk[0] == '-' || chunk[0] == ']') return {0, chunk, ErrBadPattern};
    auto [r, n] = utf8::DecodeRuneInString(chunk);
    error err;
    if (r == utf8::RuneError && n == 1) err = ErrBadPattern;
    std::string_view nchunk = chunk.substr(static_cast<std::size_t>(n));
    if (nchunk.empty()) err = ErrBadPattern;
    return {r, nchunk, err};
}

// Go's matchChunk.
std::tuple<std::string_view, bool, error> matchChunk(std::string_view chunk, std::string_view s) {
    // failed records whether the match has failed. After the match fails,
    // the loop continues on processing chunk, checking that the pattern is
    // well-formed but no longer reading s.
    bool failed = false;
    while (!chunk.empty()) {
        failed = failed || s.empty();
        switch (chunk[0]) {
        case '[': {
            // Character class.
            rune r = 0;
            if (!failed) {
                auto [rr, n] = utf8::DecodeRuneInString(s);
                r = rr;
                s.remove_prefix(static_cast<std::size_t>(n));
            }
            chunk.remove_prefix(1);
            // Possibly negated.
            bool negated = false;
            if (!chunk.empty() && chunk[0] == '^') {
                negated = true;
                chunk.remove_prefix(1);
            }
            // Parse all ranges.
            bool match = false;
            int nrange = 0;
            for (;;) {
                if (!chunk.empty() && chunk[0] == ']' && nrange > 0) {
                    chunk.remove_prefix(1);
                    break;
                }
                auto [lo, rest, err] = getEsc(chunk);
                if (err) return {{}, false, err};
                chunk = rest;
                rune hi = lo;
                if (chunk[0] == '-') {
                    auto [h, rest2, err2] = getEsc(chunk.substr(1));
                    if (err2) return {{}, false, err2};
                    hi = h;
                    chunk = rest2;
                }
                match = match || (lo <= r && r <= hi);
                nrange++;
            }
            failed = failed || match == negated;
            break;
        }
        case '?':
            if (!failed) {
                failed = s[0] == Separator;
                auto [_, n] = utf8::DecodeRuneInString(s);
                s.remove_prefix(static_cast<std::size_t>(n));
            }
            chunk.remove_prefix(1);
            break;
        default:
            if (!failed) {
                failed = chunk[0] != s[0];
                s.remove_prefix(1);
            }
            chunk.remove_prefix(1);
            break;
        }
    }
    if (failed) return {{}, false, nullptr};
    return {s, true, nullptr};
}

bool hasMeta(std::string_view path) { return strings::ContainsAny(path, "*?["); }

// Go's cleanGlobPathWindows.
std::pair<std::size_t, std::string> cleanGlobPathWindows(std::string_view path) {
    std::size_t vollen = detail::volumeNameLen(path);
    if (path.empty()) return {0, "."};
    if (vollen + 1 == path.size() && isPathSeparator(path.back())) return {vollen + 1, std::string(path)};  // /, \, C:\ and C:/
    if (vollen == path.size() && path.size() == 2) return {vollen, std::string(path) + "."};  // convert C: into C:.
    if (vollen >= path.size()) vollen = path.size() - 1;
    return {vollen, std::string(path.substr(0, path.size() - 1))};  // chop off trailing separator
}

std::pair<std::vector<string>, error> globWithLimit(std::string_view pattern, int depth) {
    // Check pattern is well-formed.
    constexpr int pathSeparatorsLimit = 10000;
    if (depth == pathSeparatorsLimit) return {{}, ErrBadPattern};
    if (auto [_, err] = Match(pattern, ""); err) return {{}, err};
    if (!hasMeta(pattern)) {
        if (auto [_, err] = os::Lstat(pattern); err) return {{}, nullptr};
        return {{string(pattern)}, nullptr};
    }
    auto [dir0, file] = Split(pattern);
    auto [volumeLen, dir] = cleanGlobPathWindows(dir0.view());
    std::vector<string> matches;
    if (!hasMeta(std::string_view(dir).substr(volumeLen))) {
        auto err = detail::glob(dir, file.view(), matches);
        return {matches, err};
    }
    // Prevent infinite recursion. See issue 15879.
    if (dir == pattern) return {{}, ErrBadPattern};
    auto [m, err] = globWithLimit(dir, depth + 1);
    if (err) return {{}, err};
    for (const auto& d : m) {
        if (auto gerr = detail::glob(d.view(), file.view(), matches)) return {matches, gerr};
    }
    return {matches, nullptr};
}

}  // namespace

std::pair<bool, error> Match(std::string_view pattern, std::string_view name) {
    while (!pattern.empty()) {
        auto [star, chunk, rest] = scanChunk(pattern);
        pattern = rest;
        if (star && chunk.empty()) {
            // Trailing * matches the rest, unless it has a separator.
            return {name.find(Separator) == std::string_view::npos, nullptr};
        }
        // Look for a match at the current position.
        auto [t, ok, err] = matchChunk(chunk, name);
        // If we're the last chunk, make sure we've exhausted the name,
        // otherwise we'll give a false result even if we could still match
        // using the star.
        if (ok && (t.empty() || !pattern.empty())) {
            name = t;
            continue;
        }
        if (err) return {false, err};
        bool matched = false;
        if (star) {
            // Look for a match skipping i+1 bytes. Can't skip a separator.
            for (std::size_t i = 0; i < name.size() && name[i] != Separator; i++) {
                auto [t2, ok2, err2] = matchChunk(chunk, name.substr(i + 1));
                if (ok2) {
                    // If we're the last chunk, make sure we exhausted the
                    // name.
                    if (pattern.empty() && !t2.empty()) continue;
                    name = t2;
                    matched = true;
                    break;
                }
                if (err2) return {false, err2};
            }
        }
        if (matched) continue;
        return {false, nullptr};
    }
    return {name.empty(), nullptr};
}

std::pair<std::vector<string>, error> Glob(std::string_view pattern) { return globWithLimit(pattern, 0); }

std::pair<string, error> Abs(std::string_view path) {
    if (path.empty()) {
        // syscall.FullPath fails on an empty path: use ".".
        path = ".";
    }
    auto [fullPath, err] = syscall::FullPath(path);
    if (err) return {{}, err};
    return {Clean(fullPath), nullptr};
}

std::pair<string, error> Rel(std::string_view basePath, std::string_view targPath) {
    string baseVol = VolumeName(basePath);
    string targVol = VolumeName(targPath);
    string base0 = Clean(basePath);
    string targ0 = Clean(targPath);
    if (equalFold(targ0.view(), base0.view())) return {string::fromStatic("."), nullptr};
    std::string_view base = base0.view().substr(baseVol.size());
    std::string_view targ = targ0.view().substr(targVol.size());
    if (base == ".") {
        base = {};
    } else if (base.empty() && detail::volumeNameLen(baseVol.view()) > 2 /* isUNC */) {
        // Treat any targetpath matching `\\host\share` basepath as absolute
        // path.
        base = "\\";
    }
    // Can't use IsAbs - `\a` and `a` are both relative in Windows.
    bool baseSlashed = !base.empty() && base[0] == Separator;
    bool targSlashed = !targ.empty() && targ[0] == Separator;
    auto cant = [&] {
        return std::pair<string, error>{
            {}, errors::New("Rel: can't make " + string(targPath) + " relative to " + string(basePath))};
    };
    if (baseSlashed != targSlashed || !equalFold(baseVol.view(), targVol.view())) return cant();
    // Position base[b0:bi] and targ[t0:ti] at the first differing elements.
    std::size_t bl = base.size(), tl = targ.size();
    std::size_t b0 = 0, bi = 0, t0 = 0, ti = 0;
    for (;;) {
        while (bi < bl && base[bi] != Separator) bi++;
        while (ti < tl && targ[ti] != Separator) ti++;
        if (!equalFold(targ.substr(t0, ti - t0), base.substr(b0, bi - b0))) break;
        if (bi < bl) bi++;
        if (ti < tl) ti++;
        b0 = bi;
        t0 = ti;
    }
    if (base.substr(b0, bi - b0) == "..") return cant();
    if (b0 != bl) {
        // Base elements left. Must go up before going down.
        auto seps = std::count(base.begin() + static_cast<std::ptrdiff_t>(b0), base.begin() + static_cast<std::ptrdiff_t>(bl), Separator);
        std::string buf = "..";
        for (decltype(seps) i = 0; i < seps; i++) buf += "\\..";
        if (t0 != tl) {
            buf += Separator;
            buf += targ.substr(t0);
        }
        return {Clean(buf), nullptr};
    }
    return {string(targ.substr(t0)), nullptr};
}

// ---------------------------------------------------------------------------
// EvalSymlinks

namespace {

// Go's walkSymlinks.
std::pair<string, error> walkSymlinks(std::string_view path0) {
    std::string path(path0);
    std::size_t volLen = detail::volumeNameLen(path);
    const std::string pathSeparator(1, '\\');
    if (volLen < path.size() && isPathSeparator(path[volLen])) volLen++;
    std::string vol = path.substr(0, volLen);
    std::string dest = vol;
    int linksWalked = 0;
    for (std::size_t start = volLen, end = volLen; start < path.size(); start = end) {
        while (start < path.size() && isPathSeparator(path[start])) start++;
        end = start;
        while (end < path.size() && !isPathSeparator(path[end])) end++;
        // On Windows, "." can be a symlink. We look it up, and use the
        // value if it is absolute.
        bool isWindowsDot = std::string_view(path).substr(detail::volumeNameLen(path)) == ".";
        std::string_view part = std::string_view(path).substr(start, end - start);
        if (end == start) {
            // No more path components.
            break;
        } else if (part == "." && !isWindowsDot) {
            // Ignore path component ".".
            continue;
        } else if (part == "..") {
            // Back up to previous component if possible. Note that volLen
            // includes any leading slash.
            isize r = isize(dest.size()) - 1;
            for (; r >= isize(volLen); r--) {
                if (isPathSeparator(dest[std::size_t(r)])) break;
            }
            if (r < isize(volLen) || std::string_view(dest).substr(std::size_t(r) + 1) == "..") {
                // Either path has no slashes (it's empty or just "C:") or it
                // ends in a ".." we had to keep. Either way, keep this "..".
                if (dest.size() > volLen) dest += pathSeparator;
                dest += "..";
            } else {
                // Discard everything since the last slash.
                dest.resize(std::size_t(r));
            }
            continue;
        }
        // Ordinary path component. Add it to result.
        if (dest.size() > detail::volumeNameLen(dest) && !isPathSeparator(dest.back())) dest += pathSeparator;
        dest += part;
        // Resolve symlink.
        auto [fi, err] = os::Lstat(dest);
        if (err) return {{}, err};
        if (!(fi->Mode() & fs::ModeSymlink)) {
            if (!fi->Mode().IsDir() && end < path.size()) return {{}, syscall::ENOTDIR_};
            continue;
        }
        // Found symlink.
        if (++linksWalked > 255) return {{}, errors::New("EvalSymlinks: too many links")};
        auto [link0, lerr] = os::Readlink(dest);
        if (lerr) return {{}, lerr};
        std::string link(link0.view());
        if (isWindowsDot && !IsAbs(link)) {
            // On Windows, if "." is a relative symlink, just return ".".
            break;
        }
        path = link + path.substr(end);
        std::size_t v = detail::volumeNameLen(link);
        if (v > 0) {
            // Symlink to drive name is an absolute path.
            if (v < link.size() && isPathSeparator(link[v])) v++;
            vol = link.substr(0, v);
            dest = vol;
            end = vol.size();
        } else if (!link.empty() && isPathSeparator(link[0])) {
            // Symlink to absolute path.
            dest = link.substr(0, 1);
            end = 1;
            vol = link.substr(0, 1);
            volLen = 1;
        } else {
            // Symlink to relative path; replace last path component in
            // dest.
            isize r = isize(dest.size()) - 1;
            for (; r >= isize(volLen); r--) {
                if (isPathSeparator(dest[std::size_t(r)])) break;
            }
            if (r < isize(volLen)) dest = vol;
            else dest.resize(std::size_t(r));
            end = 0;
        }
    }
    return {Clean(dest), nullptr};
}

// Go's normVolumeName: the volume name, upper-cased unless it's UNC.
std::string normVolumeName(std::string_view path) {
    std::string volume(VolumeName(path).view());
    if (volume.size() > 2) return volume;  // isUNC
    return std::string(strings::ToUpper(volume).view());
}

// Go's normBase: the name of the last element of path as the file system
// spells it.
std::pair<std::string, error> normBase(std::string_view path) {
    auto [p, err] = syscall::UTF16FromString(path);
    if (err) return {{}, err};
    WIN32_FIND_DATAW data;
    HANDLE h = ::FindFirstFileW(reinterpret_cast<LPCWSTR>(p.data()), &data);
    if (h == INVALID_HANDLE_VALUE) return {{}, syscall::errnoError(static_cast<int>(::GetLastError()))};
    ::FindClose(h);
    return {std::string(syscall::UTF16ToString(std::span<const uint16>(reinterpret_cast<const uint16*>(data.cFileName),
                                                                       std::wcslen(data.cFileName)))
                            .view()),
            nullptr};
}

bool baseIsDotDot(std::string_view path) {
    auto i = path.rfind(Separator);
    return path.substr(i == std::string_view::npos ? 0 : i + 1) == "..";
}

// Go's toNorm: path with its volume name and elements spelled as the file
// system has them.
std::pair<string, error> toNorm(std::string_view path0) {
    if (path0.empty()) return {string(path0), nullptr};
    std::string volume = normVolumeName(path0);
    std::string_view path = path0.substr(volume.size());
    // Skip special cases.
    if (path.empty() || path == "." || path == "\\") return {string(volume + std::string(path)), nullptr};
    std::string normPath;
    for (;;) {
        if (baseIsDotDot(path)) {
            normPath = std::string(path) + "\\" + normPath;
            break;
        }
        auto [name, err] = normBase(volume + std::string(path));
        if (err) return {{}, err};
        normPath = name + "\\" + normPath;
        auto i = path.rfind(Separator);
        if (i == std::string_view::npos) break;
        if (i == 0) {  // `\Go` or `C:\Go`
            normPath = "\\" + normPath;
            break;
        }
        path = path.substr(0, i);
    }
    normPath.pop_back();  // remove trailing '\'
    return {string(volume + normPath), nullptr};
}

}  // namespace

std::pair<string, error> EvalSymlinks(std::string_view path) {
    auto [newpath, err] = walkSymlinks(path);
    if (err) return {{}, err};
    return toNorm(newpath.view());
}

}  // namespace gopp::filepath

#endif  // _WIN32
