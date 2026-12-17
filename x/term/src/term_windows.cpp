// golang.org/x/term v0.41.0: term.go, term_windows.go and terminal.go's
// readPasswordLine, for Windows: fd is a console handle, and a terminal's
// state is its console mode.
#if defined(_WIN32)
#include <gopp/term.hpp>

#include <gopp/io.hpp>
#include <gopp/os.hpp>
#include <gopp/syscall.hpp>

#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace gopp::term {

namespace {

// x/term's windows.Handle(fd).
HANDLE handle(int fd) { return reinterpret_cast<HANDLE>(intptr_t(fd)); }

// The calling thread's last error, as x/sys/windows returns it.
error lastError() {
    if (error err = syscall::GetLastError()) return err;
    return syscall::errnoError(int(ERROR_INVALID_HANDLE));
}

std::pair<uint32, error> getConsoleMode(int fd) {
    DWORD st = 0;
    if (!::GetConsoleMode(handle(fd), &st)) return {0, lastError()};
    return {uint32(st), nullptr};
}

error setConsoleMode(int fd, uint32 mode) {
    if (!::SetConsoleMode(handle(fd), DWORD(mode))) return lastError();
    return nullptr;
}

// terminal.go's readPasswordLine: reads until a newline, dropping \r and
// applying backspaces.
std::pair<slice<byte>, error> readPasswordLine(io::Reader& reader) {
    std::vector<byte> ret;
    byte buf[1];
    for (;;) {
        auto [n, err] = reader.Read(std::span<byte>(buf));
        if (n > 0) {
            switch (buf[0]) {
            case '\b':
                if (!ret.empty()) ret.pop_back();
                break;
            case '\n':
                return {slice<byte>::of(std::span<const byte>(ret)), nullptr};
            case '\r':
                // remove \r from passwords on Windows
                break;
            default:
                ret.push_back(buf[0]);
            }
            continue;
        }
        if (err) {
            if (err == io::EOF_ && !ret.empty()) return {slice<byte>::of(std::span<const byte>(ret)), nullptr};
            return {slice<byte>::of(std::span<const byte>(ret)), err};
        }
    }
}

}  // namespace

bool IsTerminal(int fd) {
    auto [st, err] = getConsoleMode(fd);
    return !err;
}

// This is intended to be used on a console input handle.
// See https://learn.microsoft.com/en-us/windows/console/setconsolemode
std::pair<ptr<State>, error> MakeRaw(int fd) {
    auto [st, err] = getConsoleMode(fd);
    if (err) return {nullptr, err};
    uint32 raw = st & ~uint32(ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT | ENABLE_LINE_INPUT);
    raw |= ENABLE_VIRTUAL_TERMINAL_INPUT;
    if (error e = setConsoleMode(fd, raw)) return {nullptr, e};
    auto s = make_ptr<State>();
    s->mode = st;
    return {s, nullptr};
}

std::pair<ptr<State>, error> GetState(int fd) {
    auto [st, err] = getConsoleMode(fd);
    if (err) return {nullptr, err};
    auto s = make_ptr<State>();
    s->mode = st;
    return {s, nullptr};
}

error Restore(int fd, const ptr<State>& oldState) { return setConsoleMode(fd, oldState->mode); }

std::tuple<int, int, error> GetSize(int fd) {
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (!::GetConsoleScreenBufferInfo(handle(fd), &info)) return {0, 0, lastError()};
    return {int(info.srWindow.Right - info.srWindow.Left + 1), int(info.srWindow.Bottom - info.srWindow.Top + 1), nullptr};
}

std::pair<slice<byte>, error> ReadPassword(int fd) {
    auto [st, err] = getConsoleMode(fd);
    if (err) return {slice<byte>(), err};
    uint32 old = st;

    st &= ~uint32(ENABLE_ECHO_INPUT | ENABLE_LINE_INPUT);
    st |= uint32(ENABLE_PROCESSED_OUTPUT | ENABLE_PROCESSED_INPUT);
    if (error e = setConsoleMode(fd, st)) return {slice<byte>(), e};

    HANDLE h = nullptr;
    HANDLE p = ::GetCurrentProcess();
    if (!::DuplicateHandle(p, handle(fd), p, &h, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        error e = lastError();
        setConsoleMode(fd, old);
        return {slice<byte>(), e};
    }

    auto f = os::NewFile(uintptr(h), "stdin");
    auto r = readPasswordLine(*f);
    f->Close();
    setConsoleMode(fd, old);
    return r;
}

}  // namespace gopp::term

#endif  // _WIN32
