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
#include "syscall/exec_linux.hpp"

#include <gopp/errors.hpp>
#include <gopp/fmt.hpp>
#include <gopp/net.hpp>
#include <gopp/os.hpp>
#include <gopp/os/exec.hpp>
#include <gopp/os/signal.hpp>
#include <gopp/path/filepath.hpp>
#include <gopp/strings.hpp>
#include <gopp/sys/unix.hpp>
#include <gopp/sync.hpp>
#include <gopp/syscall.hpp>
#include <gopp/time.hpp>

#include <gtest/gtest.h>
#include <sched.h>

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
    // Its uid and gid, for the clone tests below.
    go_helper::registerHelper("sandboxids", [](const std::vector<std::string>&) {
        fmt::Print("uid {} gid {}\n", os::Getuid(), os::Getgid());
    });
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

// A child that clones into a new user namespace waits for its parent to
// write its ID maps, so it can't be a vfork child; go++ makes it with
// CLONE_VM alone, so that a large process isn't copied for it (unlike Go,
// which forks), and keeps its stack until it has exec'd or exited.
namespace {

// The sandboxids helper, started with sys: its output, the error, whether
// it started, and the clone flags ForkExec used.
struct idsRun {
    std::string out;
    error err;
    unsigned long flags = 0;
    bool started = false;
};
idsRun runIds(const syscall::SysProcAttr& sys) {
    auto cmd = go_helper::helperCommand("sandboxids", {});
    cmd->SysProcAttr = sys;
    auto [out, err] = cmd->CombinedOutput();
    return {std::string(asStringView(out)), err, syscall::detail::lastCloneFlags.load(), cmd->ProcessState != nullptr};
}

syscall::SysProcAttr mappedRoot(uintptr cloneflags) {
    syscall::SysProcAttr sys;
    sys.Cloneflags = cloneflags;
    sys.UidMappings = {{.ContainerID = 0, .HostID = os::Getuid(), .Size = 1}};
    sys.GidMappings = {{.ContainerID = 0, .HostID = os::Getgid(), .Size = 1}};
    return sys;
}

}  // namespace

TEST(SyscallSandbox, ANewUserNamespaceSharesTheParentsMemory) {
    idsRun r = runIds(mappedRoot(syscall::CLONE_NEWUSER_ | syscall::CLONE_NEWPID_ | syscall::CLONE_NEWNS_));
    if (r.err && !r.started && notSupported(r.err)) GTEST_SKIP() << "user namespaces: " << r.err;
    ASSERT_FALSE(r.err) << r.err << ": " << r.out;
    EXPECT_EQ(r.out, "uid 0 gid 0\n");
    EXPECT_NE(r.flags & CLONE_VM, 0u) << "not a copy of this process";
    EXPECT_EQ(r.flags & CLONE_VFORK, 0u) << "the parent writes the maps while the child waits";
}

TEST(SyscallSandbox, AChildThatUnsharesItsUserNamespaceIsAVforkChild) {
    syscall::SysProcAttr sys = mappedRoot(0);
    sys.Unshareflags = syscall::CLONE_NEWUSER_;
    idsRun r = runIds(sys);
    if (r.err && !r.started && notSupported(r.err)) GTEST_SKIP() << "user namespaces: " << r.err;
    ASSERT_FALSE(r.err) << r.err << ": " << r.out;
    EXPECT_EQ(r.out, "uid 0 gid 0\n");
    EXPECT_EQ(r.flags & (CLONE_VM | CLONE_VFORK), static_cast<unsigned long>(CLONE_VM | CLONE_VFORK))
        << "it writes its own maps: the parent needn't run meanwhile";
}

TEST(SyscallSandbox, AChildInANewUserNamespaceThatCantExecReportsWhy) {
    syscall::SysProcAttr sys = mappedRoot(syscall::CLONE_NEWUSER_);
    syscall::ProcAttr attr;
    attr.Sys = &sys;
    std::vector<string> argv = {string("/nonexistent/program")};
    // Many times: the child's stack must outlive it each time.
    for (int k = 0; k < 50; k++) {
        auto [pid, err] = syscall::ForkExec("/nonexistent/program", argv, &attr);
        if (k == 0 && err && !errors::Is(err, syscall::ENOENT_) && notSupported(err)) GTEST_SKIP() << "user namespaces: " << err;
        ASSERT_TRUE(errors::Is(err, syscall::ENOENT_)) << err;
        EXPECT_EQ(pid, 0);
    }
    // No child of the failed starts left unreaped.
    syscall::WaitStatus ws;
    auto [w, werr] = syscall::Wait4(-1, &ws, syscall::WNOHANG_, nullptr);
    EXPECT_TRUE(werr || w == 0) << "a child was left: " << w;
}

TEST(SyscallSandbox, MapsTheParentCantWriteFailTheStart) {
    if (os::Getuid() == 0) GTEST_SKIP() << "root may map any user";
    syscall::SysProcAttr sys;
    sys.Cloneflags = syscall::CLONE_NEWUSER_;
    // Another user than this one: an unprivileged parent can't map it.
    sys.UidMappings = {{.ContainerID = 0, .HostID = os::Getuid() + 1, .Size = 1}};
    idsRun r = runIds(sys);
    ASSERT_TRUE(r.err) << r.out;
    EXPECT_FALSE(r.started);
    EXPECT_NE(r.flags & CLONE_VM, 0u);
}

// The child's signal mask is the parent's, as for any other child: the
// child, which runs beside the parent, restores it after the parent has
// written its maps, from memory that is still the child's to read.
TEST(SyscallSandbox, AChildInANewUserNamespaceGetsTheParentsSignalMask) {
    auto [grep, lerr] = os::exec::LookPath("grep");
    if (lerr) GTEST_SKIP() << "no grep: " << lerr;
    auto blocked = [&](const syscall::SysProcAttr& sys) -> std::pair<std::string, error> {
        auto cmd = os::exec::Command(grep.str(), "SigBlk", "/proc/self/status");
        cmd->SysProcAttr = sys;
        auto [out, err] = cmd->CombinedOutput();
        return {std::string(asStringView(out)), err};
    };
    auto [want, werr] = blocked(syscall::SysProcAttr{});
    ASSERT_FALSE(werr) << werr << ": " << want;
    ASSERT_TRUE(want.starts_with("SigBlk:")) << want;
    syscall::SysProcAttr sys = mappedRoot(syscall::CLONE_NEWUSER_ | syscall::CLONE_NEWNS_);
    if (auto [out, err] = blocked(sys); err && notSupported(err)) GTEST_SKIP() << "user namespaces: " << err;
    for (int k = 0; k < 20; k++) {
        auto [got, err] = blocked(sys);
        ASSERT_FALSE(err) << err << ": " << got;
        EXPECT_EQ(got, want) << k;
    }
}

TEST(SyscallSandbox, ManyChildrenInNewUserNamespacesAtOnce) {
    syscall::SysProcAttr sys = mappedRoot(syscall::CLONE_NEWUSER_ | syscall::CLONE_NEWNS_);
    if (idsRun r = runIds(sys); r.err && !r.started && notSupported(r.err)) GTEST_SKIP() << "user namespaces: " << r.err;
    constexpr int n = 32;
    std::vector<std::string> outs(n);
    std::vector<error> errs(n);
    sync::WaitGroup wg;
    for (int k = 0; k < n; k++) {
        wg.Go([&, k] {
            auto cmd = go_helper::helperCommand("sandboxids", {});
            cmd->SysProcAttr = sys;
            auto [out, err] = cmd->CombinedOutput();
            outs[k] = std::string(asStringView(out));
            errs[k] = err;
        });
    }
    wg.Wait();
    for (int k = 0; k < n; k++) {
        EXPECT_FALSE(errs[k]) << k << ": " << errs[k];
        EXPECT_EQ(outs[k], "uid 0 gid 0\n") << k;
    }
}
