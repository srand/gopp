// Arguments, exit and the process's ids, after Go's os/proc.go,
// sys_linux.go, sys_bsd.go, executable_procfs.go and executable_darwin.go.
#include <gopp/errors.hpp>
#include <gopp/os.hpp>
#include <gopp/strings.hpp>
#include <gopp/syscall.hpp>

#include <unistd.h>

#if defined(__APPLE__)
#include <crt_externs.h>
#include <mach-o/dyld.h>
#include <sys/sysctl.h>
#else
#include <sys/utsname.h>
#endif

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace gopp::os {

namespace {

std::vector<string>& argvStorage() {
#if defined(__APPLE__)
    // libSystem keeps the arguments, so os.Args is set before main, as in Go.
    static std::vector<string>* v = [] {
        auto* args = new std::vector<string>();
        for (int i = 0; i < *_NSGetArgc(); i++) args->emplace_back((*_NSGetArgv())[i]);
        return args;
    }();
#else
    static std::vector<string>* v = new std::vector<string>();
#endif
    return *v;
}

#if !defined(__APPLE__)
// glibc passes the program's arguments to the functions in .init_array,
// so os.Args is set before main, as in Go.
void initArgs(int argc, char** argv, char**) {
    auto& v = argvStorage();
    if (v.empty()) {
        for (int i = 0; i < argc; i++) v.emplace_back(argv[i]);
    }
}
[[gnu::section(".init_array"), gnu::used]] void (*initArgsEntry)(int, char**, char**) = &initArgs;
#endif

}  // namespace

const std::vector<string>& Args() { return argvStorage(); }

void SetArgs(int argc, char** argv) {
    auto& v = argvStorage();
    v.clear();
    for (int i = 0; i < argc; i++) v.emplace_back(argv[i]);
}

void Exit(int code) {
    std::fflush(nullptr);
    std::_Exit(code);
}

int Getpid() noexcept { return syscall::Getpid(); }
int Getppid() noexcept { return syscall::Getppid(); }
int Getuid() noexcept { return syscall::Getuid(); }
int Geteuid() noexcept { return syscall::Geteuid(); }
int Getgid() noexcept { return syscall::Getgid(); }
int Getegid() noexcept { return syscall::Getegid(); }

std::pair<std::vector<int>, error> Getgroups() {
    for (;;) {
        int n = ::getgroups(0, nullptr);
        if (n < 0) return {{}, NewSyscallError("getgroups", syscall::errnoError(errno))};
        std::vector<gid_t> g(static_cast<std::size_t>(n));
        int m = ::getgroups(n, g.data());
        if (m < 0) {
            if (errno == EINVAL) continue;  // the groups changed meanwhile
            return {{}, NewSyscallError("getgroups", syscall::errnoError(errno))};
        }
        return {std::vector<int>(g.begin(), g.begin() + m), nullptr};
    }
}

#if defined(__APPLE__)

std::pair<string, error> Hostname() {
    std::string name(256, '\0');
    std::size_t n = name.size();
    if (::sysctlbyname("kern.hostname", name.data(), &n, nullptr, 0) < 0) {
        return {string(), NewSyscallError("sysctl kern.hostname", syscall::errnoError(errno))};
    }
    name.resize(name.find('\0') == std::string::npos ? n : name.find('\0'));
    return {string(name), nullptr};
}

namespace {

// Go's initCwd: the working directory when the program started, which a
// relative path of the program is relative to.
const std::string& initCwd() {
    static const std::string* dir = [] {
        char* d = ::getcwd(nullptr, 0);
        auto* s = new std::string(d ? d : "");
        std::free(d);
        return s;
    }();
    return *dir;
}
[[maybe_unused]] const bool cwdInit = (initCwd(), true);

}  // namespace

std::pair<string, error> Executable() {
    // The path the program was started with, as Go's: a symbolic link to it
    // stays one.
    uint32_t n = 0;
    ::_NSGetExecutablePath(nullptr, &n);  // the size it needs
    std::string ep(n, '\0');
    if (n == 0 || ::_NSGetExecutablePath(ep.data(), &n) != 0) {
        return {string(), errors::New("cannot find executable path")};
    }
    ep.resize(ep.find('\0') == std::string::npos ? ep.size() : ep.find('\0'));
    if (ep.empty()) return {string(), errors::New("cannot find executable path")};
    if (ep[0] != '/') {
        if (initCwd().empty()) return {string(ep), errors::New("cannot find the working directory the program started in")};
        if (ep.size() > 2 && ep.starts_with("./")) ep.erase(0, 2);
        ep = initCwd() + "/" + ep;
    }
    return {string(ep), nullptr};
}

#else

std::pair<string, error> Hostname() {
    // uname first: one system call. A name of 64 bytes may be cut short.
    struct utsname un;
    if (::uname(&un) == 0) {
        std::string_view name(un.nodename);
        if (!name.empty() && name.size() < 64) return {string(name), nullptr};
    }
    auto [b, err] = ReadFile("/proc/sys/kernel/hostname");
    if (err) return {string(), err};
    std::string_view s = asStringView(b);
    if (!s.empty() && s.back() == '\n') s.remove_suffix(1);
    return {string(s), nullptr};
}

std::pair<string, error> Executable() {
    auto [p, err] = Readlink("/proc/self/exe");
    // The path of an executable that has been deleted ends in " (deleted)".
    return {strings::TrimSuffix(p, " (deleted)"), err};
}

#endif

}  // namespace gopp::os
