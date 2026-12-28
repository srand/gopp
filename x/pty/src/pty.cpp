// github.com/creack/pty v1.1.24: doc.go, ioctl.go, run.go, start.go,
// winsize.go and winsize_unix.go. Open is pty_linux.cpp's or
// pty_darwin.cpp's.
#include "pty_internal.hpp"

#include <gopp/runtime.hpp>
#include <gopp/syscall.hpp>

#include <sys/ioctl.h>

#include <cerrno>

namespace gopp::pty {

const error ErrUnsupported = errors::detail::forever(errors::New("unsupported"));

error detail::ioctl(const ptr<os::File>& f, uintptr cmd, void* arg) {
    auto [sc, err] = f->SyscallConn();
    if (err) return err;
    int e = 0;
    error cerr = sc->Control([&](uintptr fd) {
        for (;;) {
            int r;
            {
                runtime::blockingCall b;
                r = ::ioctl(static_cast<int>(fd), static_cast<unsigned long>(cmd), arg);
                e = r < 0 ? errno : 0;
            }
            if (e != EINTR) break;
        }
    });
    if (cerr) return cerr;
    return e ? syscall::errnoError(e) : nullptr;
}

std::pair<ptr<os::File>, error> Start(const ptr<os::exec::Cmd>& cmd) { return StartWithSize(cmd, nullptr); }

std::pair<ptr<os::File>, error> StartWithSize(const ptr<os::exec::Cmd>& cmd, const Winsize* ws) {
    syscall::SysProcAttr attrs = cmd->SysProcAttr.value_or(syscall::SysProcAttr{});
    attrs.Setsid = true;
    attrs.Setctty = true;
    return StartWithAttrs(cmd, ws, &attrs);
}

std::pair<ptr<os::File>, error> StartWithAttrs(const ptr<os::exec::Cmd>& c, const Winsize* sz,
                                               const syscall::SysProcAttr* attrs) {
    auto [pty, tty, err] = Open();
    if (err) return {nullptr, err};

    if (sz) {
        if (error e = Setsize(pty, sz)) {
            pty->Close();
            tty->Close();
            return {nullptr, e};
        }
    }
    if (!c->Stdout) c->Stdout = tty;
    if (!c->Stderr) c->Stderr = tty;
    if (!c->Stdin) c->Stdin = tty;

    if (attrs) {
        c->SysProcAttr = *attrs;
    } else {
        c->SysProcAttr.reset();
    }

    if (error e = c->Start()) {
        pty->Close();
        tty->Close();
        return {nullptr, e};
    }
    tty->Close();
    return {pty, nullptr};
}

error Setsize(const ptr<os::File>& t, const Winsize* ws) {
    Winsize w = *ws;
    return detail::ioctl(t, syscall::TIOCSWINSZ_, &w);
}

std::pair<Winsize, error> GetsizeFull(const ptr<os::File>& t) {
    Winsize ws;
    if (error err = detail::ioctl(t, syscall::TIOCGWINSZ_, &ws)) return {Winsize{}, err};
    return {ws, nullptr};
}

std::tuple<int, int, error> Getsize(const ptr<os::File>& t) {
    auto [ws, err] = GetsizeFull(t);
    if (err) return {0, 0, err};
    return {int(ws.Rows), int(ws.Cols), nullptr};
}

error InheritSize(const ptr<os::File>& pty, const ptr<os::File>& tty) {
    auto [size, err] = GetsizeFull(pty);
    if (err) return err;
    return Setsize(tty, &size);
}

}  // namespace gopp::pty
