// fork and exec on macOS, after Go's syscall/exec_unix.go and exec_libc2.go.
//
// The child is made with fork(2), as macOS has no clone(2), and a vfork(2)
// that it advises against. It has the calling thread alone, so until exec it
// makes only async-signal-safe calls of libSystem: no locks, no allocation,
// as other threads may have held them. The calling thread blocks all signals
// around the fork, and the child resets the handlers to the default before
// it unblocks them, so that no handler of this process runs in the child.
#if defined(__APPLE__)

#include "internal.hpp"

#include <gopp/errors.hpp>
#include <gopp/runtime.hpp>
#include <gopp/syscall.hpp>

#include <sys/types.h>

#include <fcntl.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/ptrace.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <string>
#include <vector>

namespace gopp::syscall {

namespace {

const SysProcAttr zeroSysProcAttr{};

// What the child needs, made by the parent before the fork.
struct childArgs {
    const char* argv0;
    char* const* argv;
    char* const* envv;
    const char* chroot;
    const char* dir;
    int* fd;  // the descriptors to give the child, -1 for closed
    int nfd;
    int nextfd;  // above any descriptor of fd
    int pipe;    // the error pipe's write end
    const SysProcAttr* sys;
    const gid_t* groups;
    int ngroups;
    sigset_t oldmask;  // the mask to restore
};

// dup2(from, to), with to close-on-exec.
int dupCloexec(int from, int to) noexcept {
    if (::dup2(from, to) < 0) return -1;
    return ::fcntl(to, F_SETFD, FD_CLOEXEC);
}

// The child (Go's forkAndExecInChild after the fork). On failure, writes the
// errno to the pipe and exits.
[[noreturn, gnu::noinline]] void childMain(childArgs& a) noexcept {
    const SysProcAttr* sys = a.sys;
    int err1 = 0;
    int pipe = a.pipe;
    int nextfd = a.nextfd;

#define CHILD_CALL(call)                  \
    do {                                  \
        if ((call) < 0) goto childerror; \
    } while (0)

    if (sys->Ptrace) CHILD_CALL(::ptrace(PT_TRACE_ME, 0, nullptr, 0));

    // Session and process group.
    if (sys->Setsid) CHILD_CALL(::setsid());
    if (sys->Setpgid || sys->Foreground) CHILD_CALL(::setpgid(0, sys->Pgid));
    if (sys->Foreground) {
        int pgrp = sys->Pgid;
        if (pgrp == 0) pgrp = ::getpid();
        // Before the signal mask is restored, so that SIGTTOU doesn't
        // stop the child.
        CHILD_CALL(::ioctl(sys->Ctty, TIOCSPGRP, &pgrp));
    }

    // Go's runtime_AfterForkInChild: the handlers of this process back to
    // the default, ignored signals kept ignored; then the signal mask.
    for (int s = 1; s < NSIG; s++) {
        struct sigaction old;
        if (::sigaction(s, nullptr, &old) < 0) continue;
        if (old.sa_handler != SIG_DFL && old.sa_handler != SIG_IGN) {
            struct sigaction dfl;
            dfl.sa_handler = SIG_DFL;
            dfl.sa_flags = 0;
            sigemptyset(&dfl.sa_mask);
            ::sigaction(s, &dfl, nullptr);
        }
    }
    ::sigprocmask(SIG_SETMASK, &a.oldmask, nullptr);

    if (a.chroot) CHILD_CALL(::chroot(a.chroot));

    // User and groups.
    if (sys->Credential) {
        if (!sys->Credential->NoSetGroups) CHILD_CALL(::setgroups(a.ngroups, a.groups));
        CHILD_CALL(::setgid(sys->Credential->Gid));
        CHILD_CALL(::setuid(sys->Credential->Uid));
    }

    if (a.dir) CHILD_CALL(::chdir(a.dir));

    // Pass 1: move the descriptors fd[i] < i, and the pipe, above all of
    // them, so that pass 2 doesn't overwrite one it needs later.
    if (pipe < nextfd) {
        CHILD_CALL(dupCloexec(pipe, nextfd));
        pipe = nextfd;
        nextfd++;
    }
    for (int i = 0; i < a.nfd; i++) {
        if (a.fd[i] >= 0 && a.fd[i] < i) {
            if (nextfd == pipe) nextfd++;  // don't overwrite the pipe
            CHILD_CALL(dupCloexec(a.fd[i], nextfd));
            a.fd[i] = nextfd;
            nextfd++;
        }
    }
    // Pass 2: dup fd[i] onto i, without close-on-exec.
    for (int i = 0; i < a.nfd; i++) {
        if (a.fd[i] == -1) {
            ::close(i);
            continue;
        }
        if (a.fd[i] == i) {
            // dup2(i, i) leaves close-on-exec as it is.
            CHILD_CALL(::fcntl(i, F_SETFD, 0));
            continue;
        }
        CHILD_CALL(::dup2(a.fd[i], i));
    }
    // By convention, 0, 1 and 2 aren't left to the child unless given.
    for (int i = a.nfd; i < 3; i++) ::close(i);

    if (sys->Noctty) CHILD_CALL(::ioctl(0, TIOCNOTTY, nullptr));
    if (sys->Setctty) CHILD_CALL(::ioctl(sys->Ctty, TIOCSCTTY, nullptr));

    ::execve(a.argv0, a.argv, a.envv);

childerror:
#undef CHILD_CALL
    err1 = errno;
    while (::write(pipe, &err1, sizeof(err1)) < 0 && errno == EINTR) {
    }
    for (;;) ::_exit(253);
}

}  // namespace

std::pair<int, gopp::error> ForkExec(std::string_view argv0, std::span<const string> argv, const ProcAttr* attr) {
    static const ProcAttr zeroAttr{};
    if (!attr) attr = &zeroAttr;
    const SysProcAttr* sys = attr->Sys ? attr->Sys : &zeroSysProcAttr;

    // The C forms of the arguments.
    std::string argv0s, chroot, dir;
    detail::cstrings argvp, envvp;
    if (!detail::cstr(argv0, argv0s) || !argvp.assign(argv) ||
        !envvp.assign(std::span<const string>(attr->Env.begin(), attr->Env.size())) ||
        !detail::cstr(sys->Chroot.view(), chroot) || !detail::cstr(attr->Dir.view(), dir)) {
        return {0, EINVAL_};
    }

    // Setctty and Foreground both use Ctty, with different meanings.
    if (sys->Setctty && sys->Foreground) return {0, errors::New("both Setctty and Foreground set in SysProcAttr")};
    if (sys->Setctty && sys->Ctty >= static_cast<int>(attr->Files.size())) {
        return {0, errors::New("Setctty set but Ctty not valid in child")};
    }

    // The descriptors, and the first descriptor above them.
    std::vector<int> fd(attr->Files.size());
    int nextfd = static_cast<int>(attr->Files.size());
    for (std::size_t i = 0; i < attr->Files.size(); i++) {
        fd[i] = static_cast<int>(static_cast<intptr_t>(attr->Files[i]));
        if (nextfd < fd[i]) nextfd = fd[i];
    }
    nextfd++;

    std::vector<gid_t> groups;
    if (sys->Credential) groups.assign(sys->Credential->Groups.begin(), sys->Credential->Groups.end());

    childArgs args{};
    args.argv0 = argv0s.c_str();
    args.argv = argvp.p.data();
    args.envv = envvp.p.data();
    args.chroot = chroot.empty() ? nullptr : chroot.c_str();
    args.dir = dir.empty() ? nullptr : dir.c_str();
    args.fd = fd.data();
    args.nfd = static_cast<int>(fd.size());
    args.nextfd = nextfd;
    args.sys = sys;
    args.groups = groups.data();
    args.ngroups = static_cast<int>(groups.size());

    // The lock keeps other children from inheriting a descriptor between
    // its pipe or socket call and the fcntl that marks it close-on-exec:
    // macOS has no pipe2.
    ForkLock.Lock();
    // The pipe the child reports an error on; exec closes it.
    int p[2];
    if (::pipe(p) < 0) {
        int e = errno;
        ForkLock.Unlock();
        return {0, errnoError(e)};
    }
    ::fcntl(p[0], F_SETFD, FD_CLOEXEC);
    ::fcntl(p[1], F_SETFD, FD_CLOEXEC);
    args.pipe = p[1];

    sigset_t all;
    sigfillset(&all);
    pid_t pid;
    int ferr = 0;
    {
        // fork copies the process's page tables: a call that may last.
        runtime::blockingCall b;
        // Go's runtime_BeforeFork blocks the signals.
        ::pthread_sigmask(SIG_SETMASK, &all, &args.oldmask);
        pid = ::fork();
        if (pid == 0) childMain(args);
        if (pid < 0) ferr = errno;
        ::pthread_sigmask(SIG_SETMASK, &args.oldmask, nullptr);
    }
    ForkLock.Unlock();
    ::close(p[1]);
    if (pid < 0) {
        ::close(p[0]);
        return {0, errnoError(ferr)};
    }

    // The child's error, or the end of the file once exec closed the pipe.
    // A write this short comes whole.
    int err1 = 0;
    long n = detail::blockingSys([&] { return ::read(p[0], &err1, sizeof(err1)); });
    ::close(p[0]);
    if (n == 0) return {static_cast<int>(pid), nullptr};

    gopp::error err;
    if (n == static_cast<long>(sizeof(err1))) err = errnoError(err1);
    else if (n < 0) err = errnoError(static_cast<int>(-n));
    else err = EPIPE_;
    // The child failed: reap it, so that zombies don't pile up.
    detail::blockingSys([&] { return ::waitpid(pid, nullptr, 0); });
    return {0, err};
}

}  // namespace gopp::syscall

#endif  // __APPLE__
