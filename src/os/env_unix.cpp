// The environment on Linux, after Go's syscall/env_unix.go, and the user's
// directories, after os/file.go.
//
// Go keeps a copy of the environment; go++ uses the C library's, so that C
// code sees the changes too. A lock orders the calls of this package, as
// getenv(3) isn't safe while another thread calls setenv(3).
#include <gopp/errors.hpp>
#include <gopp/os.hpp>
#include <gopp/sync.hpp>
#include <gopp/syscall.hpp>

#include <cerrno>
#include <cstdlib>
#include <string>
#include <unistd.h>

#if defined(__APPLE__)
#include <crt_externs.h>
#endif

namespace gopp::os {

namespace {

sync::RWMutex envLock;

char** environment() noexcept {
#if defined(__APPLE__)
    return *_NSGetEnviron();
#else
    return environ;
#endif
}

}  // namespace

std::pair<string, bool> LookupEnv(std::string_view key) {
    if (key.empty() || key.find('\0') != std::string_view::npos) return {string(), false};
    std::string k(key);
    envLock.RLock();
    const char* v = std::getenv(k.c_str());
    std::pair<string, bool> r = v ? std::pair<string, bool>{string(v), true} : std::pair<string, bool>{string(), false};
    envLock.RUnlock();
    return r;
}

error Setenv(std::string_view key, std::string_view value) {
    if (key.empty() || key.find_first_of(std::string_view("=\0", 2)) != std::string_view::npos ||
        value.find('\0') != std::string_view::npos) {
        return NewSyscallError("setenv", syscall::EINVAL_);
    }
    std::string k(key), v(value);
    envLock.Lock();
    int r = ::setenv(k.c_str(), v.c_str(), 1);
    int e = errno;
    envLock.Unlock();
    if (r < 0) return NewSyscallError("setenv", syscall::errnoError(e));
    return nullptr;
}

error Unsetenv(std::string_view key) {
    // Go's Unsetenv of a key that can't be set does nothing.
    if (key.empty() || key.find_first_of(std::string_view("=\0", 2)) != std::string_view::npos) return nullptr;
    std::string k(key);
    envLock.Lock();
    ::unsetenv(k.c_str());
    envLock.Unlock();
    return nullptr;
}

void Clearenv() {
    envLock.Lock();
#if defined(__APPLE__)
    // macOS has no clearenv(3).
    while (char** e = environment()) {
        if (!*e) break;
        std::string_view kv(*e);
        std::string k(kv.substr(0, kv.find('=')));
        if (::unsetenv(k.c_str()) < 0) {  // not a variable: drop the lot
            *e = nullptr;
            break;
        }
    }
#else
    ::clearenv();
#endif
    envLock.Unlock();
}

slice<string> Environ() {
    envLock.RLock();
    std::size_t n = 0;
    for (char** e = environment(); e && *e; e++) n++;
    slice<string> a = slice<string>::make(0, n);
    for (char** e = environment(); e && *e; e++) a = append(a, string(*e));
    envLock.RUnlock();
    return a;
}

std::pair<string, error> UserHomeDir() {
    if (string v = Getenv("HOME"); !v.empty()) return {v, nullptr};
    return {string(), errors::New("$HOME is not defined")};
}

#if defined(__APPLE__)

std::pair<string, error> UserCacheDir() {
    string dir = Getenv("HOME");
    if (dir.empty()) return {string(), errors::New("$HOME is not defined")};
    return {dir + "/Library/Caches", nullptr};
}

std::pair<string, error> UserConfigDir() {
    string dir = Getenv("HOME");
    if (dir.empty()) return {string(), errors::New("$HOME is not defined")};
    return {dir + "/Library/Application Support", nullptr};
}

#else

std::pair<string, error> UserCacheDir() {
    string dir = Getenv("XDG_CACHE_HOME");
    if (dir.empty()) {
        dir = Getenv("HOME");
        if (dir.empty()) return {string(), errors::New("neither $XDG_CACHE_HOME nor $HOME are defined")};
        return {dir + "/.cache", nullptr};
    }
    if (dir[0] != '/') return {string(), errors::New("path in $XDG_CACHE_HOME is relative")};
    return {dir, nullptr};
}

std::pair<string, error> UserConfigDir() {
    string dir = Getenv("XDG_CONFIG_HOME");
    if (dir.empty()) {
        dir = Getenv("HOME");
        if (dir.empty()) return {string(), errors::New("neither $XDG_CONFIG_HOME nor $HOME are defined")};
        return {dir + "/.config", nullptr};
    }
    if (dir[0] != '/') return {string(), errors::New("path in $XDG_CONFIG_HOME is relative")};
    return {dir, nullptr};
}

#endif

}  // namespace gopp::os
