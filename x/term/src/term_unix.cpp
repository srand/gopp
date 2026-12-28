// golang.org/x/term v0.41.0: term.go, term_unix.go and terminal.go's
// readPasswordLine, for Linux and macOS. Windows' is term_windows.cpp.
#if !defined(_WIN32)
#include <gopp/term.hpp>

#include <gopp/io.hpp>

#include <vector>

namespace gopp::term {

namespace {

#if defined(__APPLE__)
constexpr uintptr ioctlReadTermios = unix::TIOCGETA_;
constexpr uintptr ioctlWriteTermios = unix::TIOCSETA_;
#else
constexpr uintptr ioctlReadTermios = unix::TCGETS_;
constexpr uintptr ioctlWriteTermios = unix::TCSETS_;
#endif

// terminal.go's readPasswordLine: reads until a newline, dropping \r and
// applying backspaces.
std::pair<slice<byte>, error> readPasswordLine(int fd) {
    std::vector<byte> ret;
    byte buf[1];
    for (;;) {
        auto [n, err] = unix::Read(fd, buf);
        if (n > 0) {
            switch (buf[0]) {
            case '\b':
                if (!ret.empty()) ret.pop_back();
                break;
            case '\n':
                return {slice<byte>::of(std::span<const byte>(ret)), nullptr};
            case '\r':
                break;
            default:
                ret.push_back(buf[0]);
            }
            continue;
        }
        // read(2) returns 0 at the end of the input, which is Go's io.EOF.
        if (!err) err = io::EOF_;
        if (err == io::EOF_ && !ret.empty()) return {slice<byte>::of(std::span<const byte>(ret)), nullptr};
        return {slice<byte>::of(std::span<const byte>(ret)), err};
    }
}

}  // namespace

bool IsTerminal(int fd) {
    auto [t, err] = unix::IoctlGetTermios(fd, ioctlReadTermios);
    return !err;
}

std::pair<ptr<State>, error> MakeRaw(int fd) {
    auto [termios, err] = unix::IoctlGetTermios(fd, ioctlReadTermios);
    if (err) return {nullptr, err};

    auto oldState = make_ptr<State>();
    oldState->termios = termios;

    // This attempts to replicate the behaviour documented for cfmakeraw in
    // the termios(3) manpage.
    termios.Iflag &= ~(unix::IGNBRK_ | unix::BRKINT_ | unix::PARMRK_ | unix::ISTRIP_ | unix::INLCR_ | unix::IGNCR_ |
                       unix::ICRNL_ | unix::IXON_);
    termios.Oflag &= ~unix::OPOST_;
    termios.Lflag &= ~(unix::ECHO_ | unix::ECHONL_ | unix::ICANON_ | unix::ISIG_ | unix::IEXTEN_);
    termios.Cflag &= ~(unix::CSIZE_ | unix::PARENB_);
    termios.Cflag |= unix::CS8_;
    termios.Cc[unix::VMIN_] = 1;
    termios.Cc[unix::VTIME_] = 0;
    if (error e = unix::IoctlSetTermios(fd, ioctlWriteTermios, &termios)) return {nullptr, e};

    return {oldState, nullptr};
}

std::pair<ptr<State>, error> GetState(int fd) {
    auto [termios, err] = unix::IoctlGetTermios(fd, ioctlReadTermios);
    if (err) return {nullptr, err};
    auto s = make_ptr<State>();
    s->termios = termios;
    return {s, nullptr};
}

error Restore(int fd, const ptr<State>& oldState) {
    return unix::IoctlSetTermios(fd, ioctlWriteTermios, &oldState->termios);
}

std::tuple<int, int, error> GetSize(int fd) {
    auto [ws, err] = unix::IoctlGetWinsize(fd, unix::TIOCGWINSZ_);
    if (err) return {0, 0, err};
    return {int(ws.Col), int(ws.Row), nullptr};
}

std::pair<slice<byte>, error> ReadPassword(int fd) {
    auto [termios, err] = unix::IoctlGetTermios(fd, ioctlReadTermios);
    if (err) return {slice<byte>(), err};

    unix::Termios newState = termios;
    newState.Lflag &= ~unix::ECHO_;
    newState.Lflag |= unix::ICANON_ | unix::ISIG_;
    newState.Iflag |= unix::ICRNL_;
    if (error e = unix::IoctlSetTermios(fd, ioctlWriteTermios, &newState)) return {slice<byte>(), e};

    auto r = readPasswordLine(fd);
    unix::IoctlSetTermios(fd, ioctlWriteTermios, &termios);
    return r;
}

}  // namespace gopp::term

#endif  // !_WIN32
