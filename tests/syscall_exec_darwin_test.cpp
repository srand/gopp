// go++'s own tests of ForkExec on macOS: the child's descriptors, session,
// process group and terminal, and the errors that come back from it. After
// Go's syscall/exec_unix_test.go.
#if defined(__APPLE__)

#include "go_helper.hpp"
#include "go_os_test_util.hpp"

#include <gopp/fmt.hpp>
#include <gopp/os/signal.hpp>

#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <tuple>

using namespace os_test;
using go_helper::helperCommand;

namespace {

// Runs sh -c script with attr's Sys and Dir; its standard output, and how
// it ended.
struct shResult {
    std::string out;
    syscall::WaitStatus status;
    error err;
    int pid = 0;
};

shResult sh(const std::string& script, syscall::ProcAttr attr = {}, std::vector<uintptr> more = {}) {
    shResult r;
    auto [pr, pw, perr] = os::Pipe();
    if (perr) {
        r.err = perr;
        return r;
    }
    attr.Files = {0, pw->Fd(), 2};
    for (uintptr f : more) attr.Files.push_back(f);
    std::vector<string> argv{"sh", "-c", string(script)};
    std::tie(r.pid, r.err) = syscall::ForkExec("/bin/sh", argv, &attr);
    pw->Close();
    if (r.err) return r;
    r.out = readAll(*pr);
    pr->Close();
    r.err = syscall::Wait4(r.pid, &r.status, 0, nullptr).second;
    return r;
}

// A pseudo-terminal.
struct pty {
    int master = -1, slave = -1;
    pty() {
        master = ::posix_openpt(O_RDWR | O_NOCTTY);
        if (master < 0 || ::grantpt(master) != 0 || ::unlockpt(master) != 0) return;
        ::fcntl(master, F_SETFD, FD_CLOEXEC);
        const char* name = ::ptsname(master);
        slave = name ? ::open(name, O_RDWR | O_NOCTTY | O_CLOEXEC) : -1;
    }
    ~pty() {
        if (slave >= 0) ::close(slave);
        if (master >= 0) ::close(master);
    }
};

// In a session whose controlling terminal is descriptor 0: starts a child in
// the terminal's foreground, and tells whether it is there.
const bool foregroundHelper = go_helper::registerHelper("foreground", [](const std::vector<std::string>&) {
    int in[2];
    if (syscall::Pipe(in)) os::Exit(1);
    ::fcntl(in[1], F_SETFD, FD_CLOEXEC);
    syscall::SysProcAttr sys;
    sys.Foreground = true;
    sys.Ctty = 0;
    syscall::ProcAttr attr;
    attr.Files = {uintptr(in[0]), 1, 2};
    attr.Sys = &sys;
    std::vector<string> argv{"cat"};
    auto [pid, err] = syscall::ForkExec("/bin/cat", argv, &attr);
    if (err) {
        fmt::Print("ForkExec: {}", err);
        os::Exit(1);
    }
    pid_t fg = ::tcgetpgrp(0);
    fmt::Print("{} {}", fg == pid, ::getpgid(pid) == pid);
    ::close(in[0]);
    ::close(in[1]);
    syscall::Wait4(pid, nullptr, 0, nullptr);
    os::Exit(0);
});

}  // namespace

TEST(SyscallExec, ErrorsOfTheChild) {
    std::vector<string> argv{"x"};
    EXPECT_EQ(syscall::ForkExec("/nonexistent", argv, nullptr).second, syscall::ENOENT_);
    EXPECT_EQ(syscall::ForkExec("/etc", argv, nullptr).second, syscall::EACCES_);
    EXPECT_EQ(syscall::ForkExec(std::string_view("a\0b", 3), argv, nullptr).second, syscall::EINVAL_);
    syscall::ProcAttr attr;
    attr.Dir = "/nonexistent";
    EXPECT_EQ(syscall::ForkExec("/bin/sh", argv, &attr).second, syscall::ENOENT_);

    syscall::SysProcAttr sys;
    attr.Dir = "";
    attr.Sys = &sys;
    if (os::Getuid() != 0) {
        sys.Chroot = "/tmp";
        EXPECT_EQ(syscall::ForkExec("/bin/sh", argv, &attr).second, syscall::EPERM_);
        sys.Chroot = "";
        sys.Credential = syscall::Credential{.Uid = 0, .Gid = 0};
        EXPECT_EQ(syscall::ForkExec("/bin/sh", argv, &attr).second, syscall::EPERM_);
        sys.Credential.reset();
    }
    sys.Setctty = true;
    EXPECT_TRUE(syscall::ForkExec("/bin/sh", argv, &attr).second) << "Ctty isn't one of the child's descriptors";
    sys.Foreground = true;
    EXPECT_TRUE(syscall::ForkExec("/bin/sh", argv, &attr).second) << "both Setctty and Foreground";
    // No child is left behind, dead or alive.
    EXPECT_EQ(syscall::Wait4(-1, nullptr, syscall::WNOHANG_, nullptr).second, syscall::ECHILD_);
}

TEST(SyscallExec, StatusDirEnvironment) {
    syscall::ProcAttr attr;
    attr.Dir = "/usr";
    attr.Env = slice<string>{"GREETING=hello"};
    auto r = sh("echo $GREETING; pwd; exit 3", attr);
    ASSERT_FALSE(r.err) << r.err;
    EXPECT_EQ(r.out, "hello\n/usr\n");
    EXPECT_TRUE(r.status.Exited());
    EXPECT_EQ(r.status.ExitStatus(), 3);

    r = sh("kill -TERM $$");
    ASSERT_FALSE(r.err) << r.err;
    EXPECT_TRUE(r.status.Signaled());
    EXPECT_EQ(r.status.Signal(), syscall::SIGTERM_);
}

// Descriptors that must trade places (3 and 4 swapped), one closed, and none
// but those given.
TEST(SyscallExec, Descriptors) {
    NewFile a, b_;
    ASSERT_FALSE(a->WriteString("a").second);
    ASSERT_FALSE(b_->WriteString("b").second);
    a->Seek(0, 0);
    b_->Seek(0, 0);
    // Low descriptors of the parent, whatever it has open: the child moves
    // each to the other's number.
    uintptr x = std::min(a->Fd(), b_->Fd()), y = std::max(a->Fd(), b_->Fd());
    std::vector<uintptr> files(y + 1 - 3, ~uintptr(0));
    ASSERT_GE(x, 3u);
    files[x - 3] = y;
    files[y - 3] = x;
    auto r = sh("cat <&" + std::to_string(a->Fd()) + "; cat <&" + std::to_string(b_->Fd()), {}, files);
    ASSERT_FALSE(r.err) << r.err;
    EXPECT_EQ(r.out, "ba") << "status " << r.status.ExitStatus();

    r = sh("if (: <&3) 2>/dev/null; then echo open; else echo closed; fi", {}, {~uintptr(0)});
    ASSERT_FALSE(r.err) << r.err;
    EXPECT_EQ(r.out, "closed\n");
}

TEST(SyscallExec, SessionAndProcessGroup) {
    const std::string script = "ps -o pgid= -p $$";
    auto pgidOf = [](const shResult& r) { return std::atoi(r.out.c_str()); };
    auto r = sh(script);
    ASSERT_FALSE(r.err) << r.err;
    EXPECT_EQ(pgidOf(r), ::getpgrp());

    syscall::SysProcAttr sys;
    syscall::ProcAttr attr;
    attr.Sys = &sys;
    sys.Setpgid = true;
    r = sh(script, attr);
    ASSERT_FALSE(r.err) << r.err;
    EXPECT_EQ(pgidOf(r), r.pid);

    sys.Pgid = ::getpgrp();
    r = sh(script, attr);
    ASSERT_FALSE(r.err) << r.err;
    EXPECT_EQ(pgidOf(r), ::getpgrp());

    sys = {};
    sys.Setsid = true;
    r = sh(script, attr);
    ASSERT_FALSE(r.err) << r.err;
    EXPECT_EQ(pgidOf(r), r.pid);
}

// Only a process with a controlling terminal can open /dev/tty.
TEST(SyscallExec, ControllingTerminal) {
    pty t;
    ASSERT_GE(t.slave, 0) << "no pseudo-terminal";
    const std::string script = "if (: </dev/tty) 2>/dev/null; then echo tty; else echo none; fi";
    syscall::SysProcAttr sys;
    syscall::ProcAttr attr;
    attr.Sys = &sys;
    sys.Setsid = true;
    auto r = sh(script, attr, {uintptr(t.slave)});
    ASSERT_FALSE(r.err) << r.err;
    EXPECT_EQ(r.out, "none\n");
    sys.Setctty = true;
    sys.Ctty = 3;
    r = sh(script, attr, {uintptr(t.slave)});
    ASSERT_FALSE(r.err) << r.err;
    EXPECT_EQ(r.out, "tty\n");
}

TEST(SyscallExec, Foreground) {
    pty t;
    ASSERT_GE(t.slave, 0) << "no pseudo-terminal";
    auto cmd = helperCommand("foreground");
    cmd->Stdin = os::NewFile(uintptr(::fcntl(t.slave, F_DUPFD_CLOEXEC, 0)), "tty");
    syscall::SysProcAttr sys;
    sys.Setsid = true;
    sys.Setctty = true;
    sys.Ctty = 0;
    cmd->SysProcAttr = sys;
    auto [out, err] = cmd->Output();
    EXPECT_FALSE(err) << err;
    EXPECT_EQ(asStringView(out), "true true");
}

// The handlers of this process are the child's defaults, what it ignores
// stays ignored, and signals the runtime blocks around the fork aren't
// blocked in the child.
TEST(SyscallExec, Signals) {
    auto c = make_chan<os::Signal>(1);
    os::signal::Notify(c, syscall::SIGUSR1_);
    auto r = sh("kill -USR1 $$; echo survived");
    os::signal::Stop(c);
    ASSERT_FALSE(r.err) << r.err;
    EXPECT_EQ(r.out, "");
    EXPECT_TRUE(r.status.Signaled() && r.status.Signal() == syscall::SIGUSR1_);

    os::signal::Ignore(syscall::SIGUSR2_);
    r = sh("kill -USR2 $$; echo survived");
    os::signal::Reset(syscall::SIGUSR2_);
    ASSERT_FALSE(r.err) << r.err;
    EXPECT_EQ(r.out, "survived\n");
}

// Many at once, while other fibers make pipes: no child keeps another's
// pipe open, or a reader would wait for the slowest.
TEST(SyscallExec, ManyAtOnce) {
    auto start = time::Now();
    auto slow = go_helper::helperCommand("sleepminute");
    std::atomic<int> ok{0};
    sync::WaitGroup wg;
    for (int i = 0; i < 40; i++) {
        wg.Go([&, i] {
            if (i == 20) {
                EXPECT_FALSE(slow->Start());
                return;
            }
            auto r = sh("echo " + std::to_string(i));
            if (!r.err && r.out == std::to_string(i) + "\n") ok++;
        });
    }
    wg.Wait();
    EXPECT_EQ(ok.load(), 39);
    EXPECT_LT(time::Since(start).ns, (30 * time::Second).ns);
    slow->Process->Kill();
    slow->Wait();
}

#endif  // __APPLE__
