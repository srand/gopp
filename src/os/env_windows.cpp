// The environment on Windows, after Go 1.27.3's syscall/env_windows.go and
// os/env.go, and the user's directories, after os/file.go. The
// environment is the process's (GetEnvironmentVariableW and friends), which
// processes started with CreateProcessW inherit.
#if defined(_WIN32)

#include <gopp/errors.hpp>
#include <gopp/os.hpp>
#include <gopp/syscall.hpp>

#include <string>

namespace gopp::os {

std::pair<string, bool> LookupEnv(std::string_view key) { return syscall::Getenv(key); }

error Setenv(std::string_view key, std::string_view value) {
    if (error e = syscall::Setenv(key, value)) return NewSyscallError("setenv", e);
    return nullptr;
}

error Unsetenv(std::string_view key) { return syscall::Unsetenv(key); }

void Clearenv() { syscall::Clearenv(); }

slice<string> Environ() {
    std::vector<string> env = syscall::Environ();
    slice<string> r = slice<string>::make(0, env.size());
    for (auto& s : env) r = append(r, std::move(s));
    return r;
}

std::pair<string, error> UserHomeDir() {
    if (string v = Getenv("USERPROFILE"); !v.empty()) return {v, nullptr};
    return {string(), errors::New("%userprofile% is not defined")};
}

std::pair<string, error> UserCacheDir() {
    if (string v = Getenv("LocalAppData"); !v.empty()) return {v, nullptr};
    return {string(), errors::New("%LocalAppData% is not defined")};
}

std::pair<string, error> UserConfigDir() {
    if (string v = Getenv("AppData"); !v.empty()) return {v, nullptr};
    return {string(), errors::New("%AppData% is not defined")};
}

}  // namespace gopp::os

#endif  // _WIN32
