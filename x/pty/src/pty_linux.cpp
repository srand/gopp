// github.com/creack/pty v1.1.24: doc.go, pty_linux.go, run.go, start.go,
// winsize.go and winsize_unix.go, for Linux.
#include <gopp/pty.hpp>

#include <gopp/runtime.hpp>
#include <gopp/syscall.hpp>

#include <sys/ioctl.h>

#include <cerrno>
#include <string>

namespace gopp::pty {

const error ErrUnsupported = errors::detail::forever(errors::New("unsupported"));

namespace {

// An ioctl on the File's descriptor, through its SyscallConn, which keeps
// the File on the poller (creack's ioctlNonblock).
error ioctl(const ptr<os::File>& f, uintptr cmd, void* arg) {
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

std::pair<string, error> ptsname(const ptr<os::File>& f) {
    unsigned n = 0;
    if (error err = ioctl(f, syscall::TIOCGPTN_, &n)) return {string(), err};
    return {string("/dev/pts/" + std::to_string(n)), nullptr};
}

error unlockpt(const ptr<os::File>& f) {
    int u = 0;
    // use TIOCSPTLCK with a pointer to zero to clear the lock.
    return ioctl(f, syscall::TIOCSPTLCK_, &u);
}

}  // namespace

std::tuple<ptr<os::File>, ptr<os::File>, error> Open() {
    auto [p, err] = os::OpenFile("/dev/ptmx", os::O_RDWR_, 0);
    if (err) return {nullptr, nullptr, err};

    auto [sname, nerr] = ptsname(p);
    if (nerr) {
        p->Close();
        return {nullptr, nullptr, nerr};
    }
    if (error uerr = unlockpt(p)) {
        p->Close();
        return {nullptr, nullptr, uerr};
    }

    auto [t, terr] = os::OpenFile(sname.view(), os::O_RDWR_ | syscall::O_NOCTTY_, 0);
    if (terr) {
        p->Close();
        return {nullptr, nullptr, terr};
    }
    return {p, t, nullptr};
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
    return ioctl(t, syscall::TIOCSWINSZ_, &w);
}

std::pair<Winsize, error> GetsizeFull(const ptr<os::File>& t) {
    Winsize ws;
    if (error err = ioctl(t, syscall::TIOCGWINSZ_, &ws)) return {Winsize{}, err};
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
