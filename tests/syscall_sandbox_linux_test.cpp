// A sandbox as a go++ program builds one (docs/superpowers/specs/
// 2026-12-03-sandbox-design.md): the program starts itself again in new
// user, mount, PID, network, UTS and IPC namespaces (SysProcAttr's
// Cloneflags and ID mappings), and that child, a go++ program with its
// runtime running, sets up the file system with syscall's functions
// (Mount, PivotRoot, Unmount, Chdir), brings up its loopback (IoctlIfreq),
// restricts its CPUs (SchedSetaffinity), starts the job's command in a
// nested user namespace (ForkExec), and, as the namespace's PID 1, reaps
// what the command leaves behind (os/signal's SIGCHLD and Wait4) and kills
// it (Kill(-1, ...)). Not a port of Go's tests: Go has none of this shape.
#include "go_helper.hpp"

#include <gopp/errors.hpp>
#include <gopp/fmt.hpp>
#include <gopp/net.hpp>
#include <gopp/os.hpp>
#include <gopp/os/exec.hpp>
#include <gopp/os/signal.hpp>
#include <gopp/path/filepath.hpp>
#include <gopp/strings.hpp>
#include <gopp/sys/unix.hpp>
#include <gopp/syscall.hpp>
#include <gopp/time.hpp>

#include <gtest/gtest.h>

#include <string>
#include <vector>

using namespace gopp;

namespace {

// Whether err says that the machine doesn't let this user do it (Go's
// testenv.SyscallIsNotSupported).
bool notSupported(const error& err) {
    if (auto* e = errors::As<syscall::Errno>(err)) {
        switch (e->Code) {
        case EPERM: case EROFS: case EINVAL: case ENOSYS: case ENOTSUP: case EACCES: case ENOSPC: case EUSERS:
            return true;
        }
    }
    return errors::Is(err, fs::ErrPermission);
}

[[noreturn]] void fail(std::string_view what, const error& err) {
    fmt::Print("error: {}: {}\n", what, err);
    os::Exit(0);
}

void must(const error& err, std::string_view what) {
    if (err) fail(what, err);
}

// The helper itself, started with args.
std::pair<int, error> startSelf(const std::vector<std::string>& args, const syscall::SysProcAttr& sys,
                                std::vector<uintptr> files) {
    std::vector<string> argv = {string("/proc/self/exe")};
    for (const auto& a : args) argv.emplace_back(a);
    syscall::ProcAttr attr;
    attr.Env = os::Environ();
    attr.Files = std::move(files);
    attr.Sys = &sys;
    return syscall::ForkExec("/proc/self/exe", argv, &attr);
}

const bool helpersRegistered = [] {
    // The sandbox's PID 1, root of its user namespace: args are the root
    // directory to build and a host directory to show read-only at /ro.
    go_helper::registerHelper("sandboxinit", [](const std::vector<std::string>& args) {
        const std::string root = args.at(0), data = args.at(1);
        // The runtime runs other threads by now, as in any go++ program.
        auto ran = make_chan<int>(1);
        go([ran] { ran.send(1); });
        ran.recv();

        must(syscall::Mount("", "/", "", syscall::MS_REC_ | syscall::MS_PRIVATE_, ""), "private mounts");
        must(syscall::Mount("tmpfs", root, "tmpfs", syscall::MS_NOSUID_ | syscall::MS_NODEV_, ""), "tmpfs");
        must(os::MkdirAll(filepath::Join(root, "ro").str(), 0755), "mkdir ro");
        must(syscall::Mount(data, filepath::Join(root, "ro").str(), "", syscall::MS_BIND_, ""), "bind");
        must(syscall::Mount("", filepath::Join(root, "ro").str(), "",
                            syscall::MS_REMOUNT_ | syscall::MS_BIND_ | syscall::MS_RDONLY_ | syscall::MS_NOSUID_ | syscall::MS_NODEV_, ""),
             "read-only");
        must(os::MkdirAll(filepath::Join(root, "proc").str(), 0755), "mkdir proc");
        must(syscall::Mount("proc", filepath::Join(root, "proc").str(), "proc", syscall::MS_NOSUID_ | syscall::MS_NODEV_, ""), "proc");
        must(syscall::Chdir(root), "chdir root");
        must(syscall::PivotRoot(".", "."), "pivot_root");
        must(syscall::Unmount(".", syscall::MNT_DETACH_), "detach the old root");
        must(syscall::Chdir("/"), "chdir /");

        // The loopback, down in a new network namespace.
        auto [sock, err] = syscall::Socket(syscall::AF_INET_, syscall::SOCK_DGRAM_ | syscall::SOCK_CLOEXEC_, 0);
        must(err, "socket");
        auto [ifr, err2] = unix::NewIfreq("lo");
        must(err2, "ifreq");
        must(unix::IoctlIfreq(sock, unix::SIOCGIFFLAGS_, &ifr), "SIOCGIFFLAGS");
        ifr.SetUint16(static_cast<uint16>(ifr.Uint16() | unix::IFF_UP_ | unix::IFF_RUNNING_));
        must(unix::IoctlIfreq(sock, unix::SIOCSIFFLAGS_, &ifr), "SIOCSIFFLAGS");
        syscall::Close(sock);

        // One CPU, for this thread, which runs main and starts the command.
        unix::CPUSet all, one;
        must(unix::SchedGetaffinity(0, &all), "sched_getaffinity");
        for (int c = 0; c < 1024; c++) {
            if (all.IsSet(c)) {
                one.Set(c);
                break;
            }
        }
        must(unix::SchedSetaffinity(0, &one), "sched_setaffinity");

        auto sigs = make_chan<os::Signal>(1);
        os::signal::Notify(sigs, syscall::SIGCHLD_);
        syscall::SysProcAttr sys;
        // The child unshares its user namespace and writes its own maps.
        sys.Unshareflags = syscall::CLONE_NEWUSER_;
        sys.UidMappings = {{.ContainerID = 1000, .HostID = 0, .Size = 1}};
        sys.GidMappings = {{.ContainerID = 1000, .HostID = 0, .Size = 1}};
        auto [cmd, serr] = startSelf({"sandboxcmd"}, sys, {0, 1, 2});
        must(serr, "start the command");

        // PID 1 reaps the command and what it left behind: each exit wakes
        // it with SIGCHLD; once the command is gone, the rest is killed.
        int reaped = 0;
        bool cmdDone = false;
        int code = -1;
        auto deadline = time::After(time::Duration(std::chrono::seconds(20)));
        for (;;) {
            for (;;) {
                syscall::WaitStatus ws;
                auto [w, werr] = syscall::Wait4(-1, &ws, syscall::WNOHANG_, nullptr);
                if (werr || w == 0) break;
                if (w == cmd) {
                    cmdDone = true;
                    code = ws.ExitStatus();
                    must(syscall::Kill(-1, syscall::SIGKILL_), "kill(-1)");
                } else {
                    reaped++;
                }
            }
            if (cmdDone && reaped > 0) break;
            bool late = false;
            select(recv(sigs, [](os::Signal) {}), recv(deadline, [&](time::Time) { late = true; }));
            if (late) fail("wait", errors::New("timed out"));
        }
        fmt::Print("command exited {}; reaped {}\n", code, reaped);
    });
    // The command, as uid 1000 in the nested user namespace.
    go_helper::registerHelper("sandboxcmd", [](const std::vector<std::string>&) {
        fmt::Print("uid {} gid {}\n", os::Getuid(), os::Getgid());
        unix::CPUSet cpus;
        must(unix::SchedGetaffinity(0, &cpus), "sched_getaffinity");
        fmt::Print("cpus {}\n", cpus.Count());
        auto [b, err] = os::ReadFile("/ro/file");
        fmt::Print("read {}\n", err ? err.Error().str() : std::string(asStringView(b)));
        error werr = os::WriteFile("/ro/new", std::string_view("x"), 0644);
        fmt::Print("write {}\n", errors::Is(werr, syscall::EROFS_) ? "EROFS" : (werr ? werr.Error().str() : std::string("ok")));
        auto [hosts, herr] = os::Stat("/etc");
        fmt::Print("host /etc {}\n", herr ? "missing" : "visible");
        auto [ifs, ierr] = net::Interfaces();
        must(ierr, "interfaces");
        for (const auto& i : ifs) fmt::Print("if {} {}\n", i.Name, (i.Flags & net::FlagUp) ? "up" : "down");
        // A small pid of the new PID namespace, not the init's 1 (the
        // processes started before this one, the init's own, took 2, ...).
        fmt::Print("pid {}\n", os::Getpid() > 1 && os::Getpid() < 100 ? "in the namespace" : "of the host");
        // Left behind, for PID 1 to kill and reap.
        syscall::SysProcAttr none;
        auto [pid, serr] = startSelf({"sandboxsleep"}, none, {});
        must(serr, "start sleep");
    });
    go_helper::registerHelper("sandboxsleep", [](const std::vector<std::string>&) { time::Sleep(time::Hour); });
    return true;
}();

}  // namespace

// The steps of a sandbox, from a go++ program: what the sandbox of a build
// tool such as Jolt needs of go++.
TEST(SyscallSandbox, ReexecInitInNewNamespaces) {
    auto [dir, err] = os::MkdirTemp("", "sandbox");
    ASSERT_FALSE(err) << err;
    std::string root = filepath::Join(dir, "root").str(), data = filepath::Join(dir, "data").str();
    ASSERT_FALSE(os::MkdirAll(root, 0755));
    ASSERT_FALSE(os::MkdirAll(data, 0755));
    ASSERT_FALSE(os::WriteFile(filepath::Join(data, "file").str(), std::string_view("data"), 0644));

    auto cmd = go_helper::helperCommand("sandboxinit", {root, data});
    syscall::SysProcAttr sys;
    sys.Cloneflags = syscall::CLONE_NEWUSER_ | syscall::CLONE_NEWNS_ | syscall::CLONE_NEWPID_ | syscall::CLONE_NEWNET_ |
                     syscall::CLONE_NEWUTS_ | syscall::CLONE_NEWIPC_;
    sys.UidMappings = {{.ContainerID = 0, .HostID = os::Getuid(), .Size = 1}};
    sys.GidMappings = {{.ContainerID = 0, .HostID = os::Getgid(), .Size = 1}};
    sys.Pdeathsig = syscall::SIGKILL_;
    cmd->SysProcAttr = sys;
    auto [out, rerr] = cmd->CombinedOutput();
    os::RemoveAll(dir);
    std::string got(asStringView(out));
    if (rerr && !cmd->ProcessState && notSupported(rerr)) GTEST_SKIP() << "user namespaces: " << rerr;
    if (got.starts_with("error: private mounts")) GTEST_SKIP() << got;
    ASSERT_FALSE(rerr) << rerr << ": " << got;
    EXPECT_EQ(got,
              "uid 1000 gid 1000\n"
              "cpus 1\n"
              "read data\n"
              "write EROFS\n"
              "host /etc missing\n"
              "if lo up\n"
              "pid in the namespace\n"
              "command exited 0; reaped 1\n");
}
