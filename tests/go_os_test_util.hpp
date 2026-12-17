// Helpers of the tests ported from Go's os package (go_os_*_test.cpp):
// Go's t.TempDir, t.Chdir and newFile, and the like.
#pragma once

#include "os/internal.hpp"

#include <gopp/chan.hpp>
#include <gopp/errors.hpp>
#include <gopp/io.hpp>
#include <gopp/os.hpp>
#include <gopp/runtime.hpp>
#include <gopp/strings.hpp>
#include <gopp/sync.hpp>
#include <gopp/syscall.hpp>
#include <gopp/time.hpp>

#include <gtest/gtest.h>

#if defined(_WIN32)
#include "runtime/windows.hpp"
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <string>
#include <thread>
#include <vector>

#include <functional>

namespace os_test {

using namespace gopp;
using os::File;
using os::FileInfo;
using os::FileMode;

inline std::string str(const string& s) { return std::string(s.view()); }

inline std::string testName() {
    auto* t = testing::UnitTest::GetInstance()->current_test_info();
    return std::string(t->name());
}

// Go's filepath.Join for the simple paths of these tests.
inline std::string join(std::string_view a, std::string_view b) { return os::detail::joinPath(a, b); }

// t.TempDir(): a new directory, removed at the end of the test.
class TempDir {
public:
    TempDir() {
        auto [d, err] = os::MkdirTemp("", "gopp_os_" + testName());
        if (err) ADD_FAILURE() << "MkdirTemp: " << err;
        path_ = str(d);
    }
    ~TempDir() {
        if (error err = os::RemoveAll(path_)) ADD_FAILURE() << "TempDir RemoveAll cleanup: " << err;
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    const std::string& path() const noexcept { return path_; }
    operator std::string_view() const noexcept { return path_; }
    operator const std::string&() const noexcept { return path_; }

private:
    std::string path_;
};

// t.Chdir(dir): changes the working directory until the end of the test.
class Chdir {
public:
    explicit Chdir(std::string_view dir) {
        auto [wd, err] = os::Getwd();
        if (err) ADD_FAILURE() << "Getwd: " << err;
        old_ = str(wd);
        if (error err = os::Chdir(dir)) ADD_FAILURE() << "Chdir: " << err;
    }
    ~Chdir() {
        if (error err = os::Chdir(old_)) ADD_FAILURE() << "Chdir back: " << err;
    }

private:
    std::string old_;
};

// A test's own temporary directory to work in: t.Chdir(t.TempDir()).
struct InTempDir {
    TempDir dir;
    Chdir cd{dir.path()};
};

// Go's newFile: a temporary file, closed and removed at the end of the test.
class NewFile {
public:
    NewFile() {
        auto [f, err] = os::CreateTemp("", "_Go_" + testName());
        if (err) ADD_FAILURE() << err;
        f_ = f;
    }
    ~NewFile() {
        if (error err = f_->Close(); err && !errors::Is(err, os::ErrClosed)) ADD_FAILURE() << err;
        if (error err = os::Remove(f_->Name().view())) ADD_FAILURE() << err;
    }
    File* operator->() const noexcept { return f_.get(); }
    File& operator*() const noexcept { return *f_; }
    const ptr<File>& get() const noexcept { return f_; }

private:
    ptr<File> f_;
};

inline std::span<const byte> b(std::string_view s) { return as_bytes(s); }

// Reads all of f from its current offset.
inline std::string readAll(File& f) {
    auto [data, err] = io::ReadAll(f);
    EXPECT_FALSE(err) << err;
    return std::string(asStringView(data));
}

inline std::string readFile(std::string_view name) {
    auto [data, err] = os::ReadFile(name);
    EXPECT_FALSE(err) << err;
    return std::string(asStringView(data));
}

inline const syscall::Errno* errnoOf(const error& err) { return errors::As<syscall::Errno>(err); }

inline bool isErrno(const error& err, int code) {
    auto* e = errnoOf(err);
    return e && e->Code == code;
}
// Whether err is the Errno code is (syscall::ENOTDIR_ and the like, which
// are Windows' codes or Go's invented ones there).
inline bool isErrno(const error& err, const error& code) {
    auto* c = errnoOf(code);
    return c && isErrno(err, c->Code);
}

// The files of Go's "dot" test directory.
inline const std::vector<std::string> dot = {
    "dir_unix.go", "env.go", "error.go", "file.go", "os_test.go", "types.go", "stat_darwin.go", "stat_linux.go",
};

#if defined(_WIN32)
inline const std::string sfdir = std::string(os::Getenv("SystemRoot").view()) + "\\system32\\drivers\\etc";
inline const std::vector<std::string> sysdirFiles = {"networks", "protocol", "services"};
inline const std::string sfname = "networks";

// Whether the test runs under wine, whose ntdll exports wine_get_version:
// the few checks that depend on what wine doesn't emulate skip there.
inline bool isWine() {
    HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
    return ntdll && ::GetProcAddress(ntdll, "wine_get_version");
}

// Whether the volume of dir supports object ids: without them, as on
// wine's volumes, os's directory entries carry no file ids and SameFile
// can't tell them apart (Go's dir_windows.go reads them the same way).
inline bool volumeHasFileIds(std::string_view dir) {
    std::wstring w(dir.begin(), dir.end());
    HANDLE h = ::CreateFileW(w.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                             OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD flags = 0;
    BOOL ok = ::GetVolumeInformationByHandleW(h, nullptr, 0, nullptr, nullptr, &flags, nullptr, 0);
    ::CloseHandle(h);
    return ok && (flags & FILE_SUPPORTS_OBJECT_IDS);
}
#else
inline const std::string sfdir = "/etc";
inline const std::vector<std::string> sysdirFiles = {"group", "hosts", "passwd"};
inline const std::string sfname = "group";
#endif

inline int64 fileSize(std::string_view name) {
    auto [file, err] = os::Open(name);
    if (err) {
        ADD_FAILURE() << "open failed: " << err;
        return -1;
    }
    auto [n, cerr] = io::Copy(io::Discard(), *file);
    EXPECT_FALSE(cerr) << cerr;
    EXPECT_FALSE(file->Close());
    return n;
}

inline void touch(std::string_view name) {
    auto [f, err] = os::Create(name);
    ASSERT_FALSE(err) << err;
    ASSERT_FALSE(f->Close());
}

// Go's t.Setenv: sets an environment variable until the end of the test.
class Setenv {
public:
    Setenv(const std::string& key, const std::string& value) : key_(key) {
        std::tie(old_, had_) = os::LookupEnv(key);
        EXPECT_FALSE(os::Setenv(key, value));
    }
    ~Setenv() {
        if (had_) os::Setenv(key_, old_);
        else os::Unsetenv(key_);
    }

private:
    std::string key_;
    string old_;
    bool had_ = false;
};

}  // namespace os_test
