// Arguments, exit, the process's ids, Getwd, Hostname and Executable on
// Windows, after Go 1.27.3's os/exec_windows.go (commandLineToArgv),
// proc.go, getwd.go, sys_windows.go and executable_windows.go.
#if defined(_WIN32)

#include <gopp/os.hpp>
#include <gopp/syscall.hpp>

#include "../runtime/windows.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace gopp::os {

namespace {

void appendBSBytes(std::string& b, int n) { b.append(static_cast<std::size_t>(n), '\\'); }

// Go's readNextArg: the next argument of the command line cmd, and the
// rest.
std::pair<std::string, std::string_view> readNextArg(std::string_view cmd) {
    std::string b;
    bool inquote = false;
    int nslash = 0;
    for (; !cmd.empty(); cmd.remove_prefix(1)) {
        char c = cmd[0];
        switch (c) {
        case ' ':
        case '\t':
            if (!inquote) {
                appendBSBytes(b, nslash);
                return {b, cmd.substr(1)};
            }
            break;
        case '"':
            appendBSBytes(b, nslash / 2);
            if (nslash % 2 == 0) {
                // The "Prior to 2008" rule of
                // http://daviddeley.com/autohotkey/parameters/parameters.htm
                // section 5.2 for double double quotes.
                if (inquote && cmd.size() > 1 && cmd[1] == '"') {
                    b += c;
                    cmd.remove_prefix(1);
                }
                inquote = !inquote;
            } else {
                b += c;
            }
            nslash = 0;
            continue;
        case '\\':
            nslash++;
            continue;
        }
        appendBSBytes(b, nslash);
        nslash = 0;
        b += c;
    }
    appendBSBytes(b, nslash);
    return {b, {}};
}

// Go's commandLineToArgv: the arguments of a command line, by Windows'
// conventions
// (http://daviddeley.com/autohotkey/parameters/parameters.htm#WINARGV).
std::vector<string> commandLineToArgv(std::string_view cmd) {
    std::vector<string> args;
    while (!cmd.empty()) {
        if (cmd[0] == ' ' || cmd[0] == '\t') {
            cmd.remove_prefix(1);
            continue;
        }
        auto [arg, rest] = readNextArg(cmd);
        args.emplace_back(arg);
        cmd = rest;
    }
    return args;
}

std::vector<string> commandLineArgs() {
    const wchar_t* cl = ::GetCommandLineW();
    std::size_t n = cl ? std::wcslen(cl) : 0;
    std::string cmd(syscall::UTF16ToString(std::span<const uint16>(reinterpret_cast<const uint16*>(cl), n)).view());
    if (cmd.empty()) {
        auto [arg0, err] = Executable();
        return {arg0};
    }
    return commandLineToArgv(cmd);
}

std::vector<string>& argvStorage() {
    // Parsed from GetCommandLineW, in UTF-8, as Go's os package does.
    static std::vector<string>* v = new std::vector<string>(commandLineArgs());
    return *v;
}

}  // namespace

const std::vector<string>& Args() { return argvStorage(); }

void SetArgs(int argc, char** argv) {
    // main's argv is in the ANSI code page: when it's the command line's,
    // keep the UTF-8 arguments of GetCommandLineW (flag::Parse calls this
    // with main's arguments).
    auto& v = argvStorage();
    std::vector<string> cl = commandLineArgs();
    if (static_cast<std::size_t>(argc) == cl.size()) {
        v = std::move(cl);
        return;
    }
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

std::pair<std::vector<int>, error> Getgroups() { return {{}, NewSyscallError("getgroups", syscall::EWINDOWS_)}; }

std::pair<string, error> Getwd() {
    auto [dir, err] = syscall::Getwd();
    return {dir, NewSyscallError("getwd", err)};
}

std::pair<string, error> Hostname() {
    // The physical DNS host name identifies the host in a cluster, as in
    // Go.
    std::vector<wchar_t> b(64);
    for (;;) {
        DWORD n = static_cast<DWORD>(b.size());
        if (::GetComputerNameExW(ComputerNamePhysicalDnsHostname, b.data(), &n)) {
            return {syscall::UTF16ToString(std::span<const uint16>(reinterpret_cast<const uint16*>(b.data()), n)), nullptr};
        }
        DWORD e = ::GetLastError();
        if (e != ERROR_MORE_DATA || n <= b.size()) {
            return {{}, NewSyscallError("ComputerNameEx", syscall::errnoError(static_cast<int>(e)))};
        }
        b.resize(n);
    }
}

std::pair<string, error> Executable() {
    std::vector<wchar_t> b(MAX_PATH);
    for (;;) {
        DWORD n = ::GetModuleFileNameW(nullptr, b.data(), static_cast<DWORD>(b.size()));
        if (n == 0) return {{}, syscall::errnoError(static_cast<int>(::GetLastError()))};
        if (n < b.size()) {
            return {syscall::UTF16ToString(std::span<const uint16>(reinterpret_cast<const uint16*>(b.data()), n)), nullptr};
        }
        b.resize(b.size() * 2);
    }
}

}  // namespace gopp::os

#endif  // _WIN32
