// The registry package of golang.org/x/sys (x/sys/windows/registry):
// keys and their values.
//
//     auto [k, err] = registry::OpenKey(registry::LOCAL_MACHINE_,
//                                       R"(SOFTWARE\Microsoft\Windows NT\CurrentVersion)",
//                                       registry::QUERY_VALUE_);
//     if (err) ...
//     auto [s, typ, gerr] = k.GetStringValue("SystemRoot");
//     k.Close();
//
// Its constants carry a trailing _, as Go's constants that are C macros
// do in go++ (READ, DWORD, ... are windows.h's names). Left out of x/sys's
// package: OpenRemoteKey, GetMUIStringValue and its loader.
#pragma once

#if defined(_WIN32)

#ifndef GOPP_MODULE
#include <gopp/base.hpp>
#include <gopp/errors.hpp>
#include <gopp/syscall.hpp>
#include <gopp/time.hpp>

#include <span>
#include <string_view>
#include <tuple>
#include <vector>
#endif

namespace gopp::registry {

// registry.ALL_ACCESS and friends: a key's access rights.
inline constexpr uint32 ALL_ACCESS_ = 0xf003f;
inline constexpr uint32 CREATE_LINK_ = 0x00020;
inline constexpr uint32 CREATE_SUB_KEY_ = 0x00004;
inline constexpr uint32 ENUMERATE_SUB_KEYS_ = 0x00008;
inline constexpr uint32 EXECUTE_ = 0x20019;
inline constexpr uint32 NOTIFY_ = 0x00010;
inline constexpr uint32 QUERY_VALUE_ = 0x00001;
inline constexpr uint32 READ_ = 0x20019;
inline constexpr uint32 SET_VALUE_ = 0x00002;
inline constexpr uint32 WOW64_32KEY_ = 0x00200;
inline constexpr uint32 WOW64_64KEY_ = 0x00100;
inline constexpr uint32 WRITE_ = 0x20006;

// registry.NONE and friends: the types of values.
inline constexpr uint32 NONE_ = 0;
inline constexpr uint32 SZ_ = 1;
inline constexpr uint32 EXPAND_SZ_ = 2;
inline constexpr uint32 BINARY_ = 3;
inline constexpr uint32 DWORD_ = 4;
inline constexpr uint32 DWORD_BIG_ENDIAN_ = 5;
inline constexpr uint32 LINK_ = 6;
inline constexpr uint32 MULTI_SZ_ = 7;
inline constexpr uint32 RESOURCE_LIST_ = 8;
inline constexpr uint32 FULL_RESOURCE_DESCRIPTOR_ = 9;
inline constexpr uint32 RESOURCE_REQUIREMENTS_LIST_ = 10;
inline constexpr uint32 QWORD_ = 11;

// registry.ErrShortBuffer: syscall's ERROR_MORE_DATA.
extern const error ErrShortBuffer;
// registry.ErrNotExist: a key or value that doesn't exist,
// syscall's ERROR_FILE_NOT_FOUND (which errors::Is takes for
// fs::ErrNotExist).
extern const error ErrNotExist;
// registry.ErrUnexpectedType: a Get*Value of a value of another type.
extern const error ErrUnexpectedType;

// registry.KeyInfo: a key's statistics (Key::Stat).
struct KeyInfo {
    uint32 SubKeyCount = 0;
    uint32 MaxSubKeyLen = 0;  // the longest subkey's name, in UTF-16 units
    uint32 ValueCount = 0;
    uint32 MaxValueNameLen = 0;  // the longest value's name, in UTF-16 units
    uint32 MaxValueLen = 0;      // the longest value's data, in bytes
    syscall::Filetime lastWriteTime{};

    // registry.(*KeyInfo).ModTime: the key's last write.
    time::Time ModTime() const;
};

// registry.Key: an open key (an HKEY), or one of the predefined roots.
// Close what OpenKey and CreateKey return.
struct Key {
    syscall::Handle Value = 0;

    constexpr Key() noexcept = default;
    constexpr explicit Key(syscall::Handle h) noexcept : Value(h) {}
    friend constexpr bool operator==(Key, Key) noexcept = default;

    // registry.(Key).Close
    gopp::error Close() const;
    // registry.(Key).ReadSubKeyNames: the names of the key's subkeys, at
    // most n of them if n > 0 (with io::EOF_ if there are fewer), as
    // os.File.Readdirnames.
    std::pair<std::vector<string>, gopp::error> ReadSubKeyNames(int n) const;
    // registry.(Key).ReadValueNames: the names of its values, likewise.
    std::pair<std::vector<string>, gopp::error> ReadValueNames(int n) const;
    // registry.(Key).Stat
    std::pair<KeyInfo, gopp::error> Stat() const;

    // registry.(Key).GetValue: the value's data, into buf, and type; n is
    // its size in bytes. ErrShortBuffer and the size if buf is too small;
    // with an empty buf only the size and type.
    std::tuple<int, uint32, gopp::error> GetValue(std::string_view name, std::span<byte> buf) const;
    // registry.(Key).GetStringValue: the SZ_ or EXPAND_SZ_ value name (the
    // default value for ""), not expanded (ExpandString does that), with
    // its type; ErrNotExist if there is none, ErrUnexpectedType and the
    // type for another type.
    std::tuple<string, uint32, gopp::error> GetStringValue(std::string_view name) const;
    // registry.(Key).GetStringsValue: a MULTI_SZ_ value.
    std::tuple<std::vector<string>, uint32, gopp::error> GetStringsValue(std::string_view name) const;
    // registry.(Key).GetIntegerValue: a DWORD_ or QWORD_ value.
    std::tuple<uint64, uint32, gopp::error> GetIntegerValue(std::string_view name) const;
    // registry.(Key).GetBinaryValue: a BINARY_ value.
    std::tuple<slice<byte>, uint32, gopp::error> GetBinaryValue(std::string_view name) const;

    // registry.(Key).SetStringValue: sets name to an SZ_ value (without
    // NULs).
    gopp::error SetStringValue(std::string_view name, std::string_view value) const;
    // registry.(Key).SetExpandStringValue
    gopp::error SetExpandStringValue(std::string_view name, std::string_view value) const;
    // registry.(Key).SetStringsValue: a MULTI_SZ_ value.
    gopp::error SetStringsValue(std::string_view name, std::span<const string> value) const;
    // registry.(Key).SetDWordValue
    gopp::error SetDWordValue(std::string_view name, uint32 value) const;
    // registry.(Key).SetQWordValue
    gopp::error SetQWordValue(std::string_view name, uint64 value) const;
    // registry.(Key).SetBinaryValue
    gopp::error SetBinaryValue(std::string_view name, std::span<const byte> value) const;
    // registry.(Key).DeleteValue
    gopp::error DeleteValue(std::string_view name) const;
};

// registry.CLASSES_ROOT and friends: the predefined keys.
inline constexpr Key CLASSES_ROOT_{0x80000000};
inline constexpr Key CURRENT_USER_{0x80000001};
inline constexpr Key LOCAL_MACHINE_{0x80000002};
inline constexpr Key USERS_{0x80000003};
inline constexpr Key PERFORMANCE_DATA_{0x80000004};
inline constexpr Key CURRENT_CONFIG_{0x80000005};

// registry.OpenKey: opens the subkey path (\-separated) of k with access.
// ErrNotExist if it doesn't exist.
std::pair<Key, gopp::error> OpenKey(Key k, std::string_view path, uint32 access);
// registry.CreateKey: creates the subkey path of k, or opens it if it
// exists (openedExisting).
std::tuple<Key, bool, gopp::error> CreateKey(Key k, std::string_view path, uint32 access);
// registry.DeleteKey: deletes the subkey path of k and its values; it
// must have no subkeys.
gopp::error DeleteKey(Key k, std::string_view path);
// registry.ExpandString: value with its %VARIABLE%s expanded
// (ExpandEnvironmentStrings), for EXPAND_SZ_ values.
std::pair<string, gopp::error> ExpandString(std::string_view value);

}  // namespace gopp::registry

#endif  // _WIN32
