// x/sys/windows/registry, after golang.org/x/sys v0.49.0's
// windows/registry (key.go, value.go): the Reg* calls of advapi32. Linux's
// builds compile this file to nothing.
#if defined(_WIN32)

#include <gopp/sys/windows/registry.hpp>

#include <gopp/io.hpp>

#include <windows.h>

#include <cstring>
#include <vector>

namespace gopp::registry {

static_assert(ALL_ACCESS_ == KEY_ALL_ACCESS && READ_ == KEY_READ && WRITE_ == KEY_WRITE && EXECUTE_ == KEY_EXECUTE &&
              QUERY_VALUE_ == KEY_QUERY_VALUE && ENUMERATE_SUB_KEYS_ == KEY_ENUMERATE_SUB_KEYS &&
              WOW64_64KEY_ == KEY_WOW64_64KEY && WOW64_32KEY_ == KEY_WOW64_32KEY);
static_assert(SZ_ == REG_SZ && EXPAND_SZ_ == REG_EXPAND_SZ && BINARY_ == REG_BINARY && DWORD_ == REG_DWORD &&
              MULTI_SZ_ == REG_MULTI_SZ && QWORD_ == REG_QWORD);

const error ErrShortBuffer = syscall::errnoError(ERROR_MORE_DATA);
const error ErrNotExist = syscall::ERROR_FILE_NOT_FOUND_;
const error ErrUnexpectedType = errors::detail::forever(errors::New("unexpected key value type"));

namespace {

HKEY hk(Key k) noexcept { return reinterpret_cast<HKEY>(k.Value); }

// The error of a Reg* call's result.
gopp::error regErr(LSTATUS e) { return e == ERROR_SUCCESS ? nullptr : syscall::errnoError(static_cast<int>(e)); }

std::pair<std::vector<uint16>, gopp::error> wide(std::string_view s) { return syscall::UTF16FromString(s); }

const wchar_t* wp(const std::vector<uint16>& v) { return reinterpret_cast<const wchar_t*>(v.data()); }

// x/sys's getValue: the value's data and type, in a buffer that grows
// until it fits.
std::tuple<std::vector<uint8>, uint32, gopp::error> getValue(Key k, std::string_view name, std::size_t size) {
    auto [p, err] = wide(name);
    if (err) return {{}, 0, err};
    std::vector<uint8> buf(size);
    for (;;) {
        DWORD t = 0, n = static_cast<DWORD>(buf.size());
        LSTATUS e = ::RegQueryValueExW(hk(k), wp(p), nullptr, &t, buf.data(), &n);
        if (e == ERROR_SUCCESS) {
            buf.resize(n);
            return {std::move(buf), t, nullptr};
        }
        if (e != ERROR_MORE_DATA || n <= buf.size()) return {{}, 0, regErr(e)};
        buf.resize(n);
    }
}

std::span<const uint16> utf16(const std::vector<uint8>& data) {
    return {reinterpret_cast<const uint16*>(data.data()), data.size() / 2};
}

gopp::error setValue(Key k, std::string_view name, uint32 valtype, const void* data, std::size_t len) {
    auto [p, err] = wide(name);
    if (err) return err;
    return regErr(::RegSetValueExW(hk(k), wp(p), 0, valtype, static_cast<const BYTE*>(data), static_cast<DWORD>(len)));
}

gopp::error setStringValue(Key k, std::string_view name, uint32 valtype, std::string_view value) {
    auto [v, err] = wide(value);
    if (err) return err;
    return setValue(k, name, valtype, v.data(), v.size() * 2);
}

// The names RegEnumKeyExW or RegEnumValueW (enumValues) give, at most n
// if n > 0.
std::pair<std::vector<string>, gopp::error> readNames(Key k, int n, bool enumValues, std::size_t bufLen) {
    std::vector<string> names;
    std::vector<wchar_t> buf(bufLen < 256 ? 256 : bufLen);
    for (DWORD i = 0;; i++) {
        if (n > 0 && names.size() == static_cast<std::size_t>(n)) return {std::move(names), nullptr};
        DWORD l;
        for (;;) {
            l = static_cast<DWORD>(buf.size());
            LSTATUS e = enumValues ? ::RegEnumValueW(hk(k), i, buf.data(), &l, nullptr, nullptr, nullptr, nullptr)
                                   : ::RegEnumKeyExW(hk(k), i, buf.data(), &l, nullptr, nullptr, nullptr, nullptr);
            if (e == ERROR_SUCCESS) break;
            if (e == ERROR_MORE_DATA) {
                buf.resize(2 * buf.size());
                continue;
            }
            if (e == ERROR_NO_MORE_ITEMS) {
                if (n > 0 && static_cast<std::size_t>(n) > names.size()) return {std::move(names), io::EOF_};
                return {std::move(names), nullptr};
            }
            return {std::move(names), regErr(e)};
        }
        names.push_back(syscall::UTF16ToString(std::span<const uint16>(reinterpret_cast<const uint16*>(buf.data()), l)));
    }
}

}  // namespace

time::Time KeyInfo::ModTime() const {
    uint64 hsec = uint64(lastWriteTime.HighDateTime) << 32 | lastWriteTime.LowDateTime;
    int64 sec = static_cast<int64>(hsec / 10000000) - 11644473600LL;
    int64 nsec = static_cast<int64>(hsec % 10000000) * 100;
    return time::Unix(sec, nsec);
}

gopp::error Key::Close() const { return regErr(::RegCloseKey(hk(*this))); }

std::pair<std::vector<string>, gopp::error> Key::ReadSubKeyNames(int n) const { return readNames(*this, n, false, 256); }

std::pair<std::vector<string>, gopp::error> Key::ReadValueNames(int n) const {
    auto [ki, err] = Stat();
    if (err) return {{}, err};
    return readNames(*this, n, true, ki.MaxValueNameLen + 1);
}

std::pair<KeyInfo, gopp::error> Key::Stat() const {
    KeyInfo ki;
    FILETIME ft{};
    LSTATUS e = ::RegQueryInfoKeyW(hk(*this), nullptr, nullptr, nullptr, reinterpret_cast<LPDWORD>(&ki.SubKeyCount),
                                   reinterpret_cast<LPDWORD>(&ki.MaxSubKeyLen), nullptr,
                                   reinterpret_cast<LPDWORD>(&ki.ValueCount),
                                   reinterpret_cast<LPDWORD>(&ki.MaxValueNameLen),
                                   reinterpret_cast<LPDWORD>(&ki.MaxValueLen), nullptr, &ft);
    if (e != ERROR_SUCCESS) return {{}, regErr(e)};
    ki.lastWriteTime = syscall::Filetime{ft.dwLowDateTime, ft.dwHighDateTime};
    return {ki, nullptr};
}

std::tuple<int, uint32, gopp::error> Key::GetValue(std::string_view name, std::span<byte> buf) const {
    auto [p, err] = wide(name);
    if (err) return {0, 0, err};
    DWORD t = 0, n = static_cast<DWORD>(buf.size());
    LSTATUS e = ::RegQueryValueExW(hk(*this), wp(p), nullptr, &t, buf.empty() ? nullptr : buf.data(), &n);
    return {static_cast<int>(n), t, regErr(e)};
}

std::tuple<string, uint32, gopp::error> Key::GetStringValue(std::string_view name) const {
    auto [data, typ, err] = getValue(*this, name, 64);
    if (err) return {{}, typ, err};
    if (typ != SZ_ && typ != EXPAND_SZ_) return {{}, typ, ErrUnexpectedType};
    std::span<const uint16> u = utf16(data);
    // Up to the first NUL, as Go's UTF16ToString.
    for (std::size_t i = 0; i < u.size(); i++) {
        if (u[i] == 0) {
            u = u.first(i);
            break;
        }
    }
    return {syscall::UTF16ToString(u), typ, nullptr};
}

std::tuple<std::vector<string>, uint32, gopp::error> Key::GetStringsValue(std::string_view name) const {
    auto [data, typ, err] = getValue(*this, name, 64);
    if (err) return {{}, typ, err};
    if (typ != MULTI_SZ_) return {{}, typ, ErrUnexpectedType};
    std::span<const uint16> p = utf16(data);
    std::vector<string> val;
    if (p.empty()) return {std::move(val), typ, nullptr};
    if (p.back() == 0) p = p.first(p.size() - 1);  // the terminating NUL
    std::size_t from = 0;
    for (std::size_t i = 0; i < p.size(); i++) {
        if (p[i] == 0) {
            val.push_back(syscall::UTF16ToString(p.subspan(from, i - from)));
            from = i + 1;
        }
    }
    return {std::move(val), typ, nullptr};
}

std::tuple<uint64, uint32, gopp::error> Key::GetIntegerValue(std::string_view name) const {
    auto [data, typ, err] = getValue(*this, name, 8);
    if (err) return {0, typ, err};
    switch (typ) {
    case DWORD_: {
        if (data.size() != 4) return {0, typ, errors::New("DWORD value is not 4 bytes long")};
        uint32 v;
        std::memcpy(&v, data.data(), 4);
        return {v, DWORD_, nullptr};
    }
    case QWORD_: {
        if (data.size() != 8) return {0, typ, errors::New("QWORD value is not 8 bytes long")};
        uint64 v;
        std::memcpy(&v, data.data(), 8);
        return {v, QWORD_, nullptr};
    }
    default:
        return {0, typ, ErrUnexpectedType};
    }
}

std::tuple<slice<byte>, uint32, gopp::error> Key::GetBinaryValue(std::string_view name) const {
    auto [data, typ, err] = getValue(*this, name, 64);
    if (err) return {{}, typ, err};
    if (typ != BINARY_) return {{}, typ, ErrUnexpectedType};
    slice<byte> b = slice<byte>::make(data.size(), data.size());
    if (!data.empty()) std::memcpy(b.data(), data.data(), data.size());
    return {b, typ, nullptr};
}

gopp::error Key::SetStringValue(std::string_view name, std::string_view value) const {
    return setStringValue(*this, name, SZ_, value);
}

gopp::error Key::SetExpandStringValue(std::string_view name, std::string_view value) const {
    return setStringValue(*this, name, EXPAND_SZ_, value);
}

gopp::error Key::SetStringsValue(std::string_view name, std::span<const string> value) const {
    std::vector<uint16> v;
    for (const string& s : value) {
        if (s.view().find('\0') != std::string_view::npos) return errors::New("string cannot have 0 inside");
        auto [w, err] = wide(s.view());
        if (err) return err;
        v.insert(v.end(), w.begin(), w.end());  // with its NUL
    }
    v.push_back(0);
    return setValue(*this, name, MULTI_SZ_, v.data(), v.size() * 2);
}

gopp::error Key::SetDWordValue(std::string_view name, uint32 value) const {
    return setValue(*this, name, DWORD_, &value, 4);
}

gopp::error Key::SetQWordValue(std::string_view name, uint64 value) const {
    return setValue(*this, name, QWORD_, &value, 8);
}

gopp::error Key::SetBinaryValue(std::string_view name, std::span<const byte> value) const {
    return setValue(*this, name, BINARY_, value.data(), value.size());
}

gopp::error Key::DeleteValue(std::string_view name) const {
    auto [p, err] = wide(name);
    if (err) return err;
    return regErr(::RegDeleteValueW(hk(*this), wp(p)));
}

std::pair<Key, gopp::error> OpenKey(Key k, std::string_view path, uint32 access) {
    auto [p, err] = wide(path);
    if (err) return {Key(), err};
    HKEY sub = nullptr;
    if (LSTATUS e = ::RegOpenKeyExW(hk(k), wp(p), 0, access, &sub); e != ERROR_SUCCESS) return {Key(), regErr(e)};
    return {Key(reinterpret_cast<syscall::Handle>(sub)), nullptr};
}

std::tuple<Key, bool, gopp::error> CreateKey(Key k, std::string_view path, uint32 access) {
    auto [p, err] = wide(path);
    if (err) return {Key(), false, err};
    HKEY sub = nullptr;
    DWORD d = 0;
    LSTATUS e = ::RegCreateKeyExW(hk(k), wp(p), 0, nullptr, REG_OPTION_NON_VOLATILE, access, nullptr, &sub, &d);
    if (e != ERROR_SUCCESS) return {Key(), false, regErr(e)};
    return {Key(reinterpret_cast<syscall::Handle>(sub)), d == REG_OPENED_EXISTING_KEY, nullptr};
}

gopp::error DeleteKey(Key k, std::string_view path) {
    auto [p, err] = wide(path);
    if (err) return err;
    return regErr(::RegDeleteKeyW(hk(k), wp(p)));
}

std::pair<string, gopp::error> ExpandString(std::string_view value) {
    if (value.empty()) return {{}, nullptr};
    auto [p, err] = wide(value);
    if (err) return {{}, err};
    std::vector<wchar_t> r(100);
    for (;;) {
        DWORD n = ::ExpandEnvironmentStringsW(wp(p), r.data(), static_cast<DWORD>(r.size()));
        if (n == 0) return {{}, syscall::GetLastError()};
        if (n <= r.size()) {
            // n counts the terminating NUL.
            return {syscall::UTF16ToString(std::span<const uint16>(reinterpret_cast<const uint16*>(r.data()), n - 1)),
                    nullptr};
        }
        r.resize(n);
    }
}

}  // namespace gopp::registry

#endif  // _WIN32
