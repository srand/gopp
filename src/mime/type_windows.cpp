// The system's MIME types on Windows, after Go 1.27.3's mime/type_windows.go:
// the "Content Type" of the extensions under HKEY_CLASSES_ROOT.
#if defined(_WIN32)

#include "internal.hpp"

#include <gopp/syscall.hpp>

#include "runtime/windows.hpp"

#include <string>
#include <vector>

namespace gopp::mime::internal {

namespace {

string fromUTF16(const wchar_t* p, std::size_t n) {
    return syscall::UTF16ToString(std::span(reinterpret_cast<const uint16*>(p), n));
}

// The names of HKEY_CLASSES_ROOT's subkeys (Go's ReadSubKeyNames).
std::vector<string> classesRootSubKeyNames() {
    std::vector<string> names;
    std::vector<wchar_t> buf(256);  // a key's name is at most 255 characters
    for (DWORD i = 0;; i++) {
        DWORD n = static_cast<DWORD>(buf.size());
        LSTATUS r = ::RegEnumKeyExW(HKEY_CLASSES_ROOT, i, buf.data(), &n, nullptr, nullptr, nullptr, nullptr);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS) continue;
        names.push_back(fromUTF16(buf.data(), n));
    }
    return names;
}

// The "Content Type" string of the subkey name, or empty.
std::pair<string, bool> contentType(const string& name) {
    auto [name16, err] = syscall::UTF16FromString(name.view());
    if (err) return {};
    HKEY k;
    if (::RegOpenKeyExW(HKEY_CLASSES_ROOT, reinterpret_cast<const wchar_t*>(name16.data()), 0, KEY_READ, &k) !=
        ERROR_SUCCESS) {
        return {};
    }
    DWORD type = 0, size = 0;
    std::pair<string, bool> v;
    if (::RegQueryValueExW(k, L"Content Type", nullptr, &type, nullptr, &size) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ)) {
        std::vector<wchar_t> buf(size / sizeof(wchar_t) + 1);
        if (::RegQueryValueExW(k, L"Content Type", nullptr, &type, reinterpret_cast<BYTE*>(buf.data()), &size) ==
            ERROR_SUCCESS) {
            std::size_t n = size / sizeof(wchar_t);
            while (n > 0 && buf[n - 1] == 0) n--;
            v = {fromUTF16(buf.data(), n), true};
        }
    }
    ::RegCloseKey(k);
    return v;
}

}  // namespace

void initMimeWindows() {
    for (const string& name : classesRootSubKeyNames()) {
        std::string_view n = name.view();
        if (n.size() < 2 || n[0] != '.') continue;  // looking for extensions only
        auto [v, ok] = contentType(name);
        if (!ok) continue;
        // The registry sometimes records that ".js" is text/plain
        // (go.dev/issue/32350); Go ignores that.
        if (n == ".js" && (v.view() == "text/plain" || v.view() == "text/plain; charset=utf-8")) continue;
        setExtensionType(n, v.view());
    }
}

}  // namespace gopp::mime::internal

#endif  // _WIN32
