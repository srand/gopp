// Ported from Go 1.27.3's syscall/syscall_linux_test.go (TestFaccessat,
// TestFchmodat) and syscall/syscall_test.go (TestGettimeofday), with Go's
// test names. The other tests of those files are of calls go++'s syscall
// doesn't have (AllThreadsSyscall, Setuid, ParseNetlinkMessage, ...) or
// use Go's internals (TestPrlimit*, which check the runtime's saved
// RLIMIT_NOFILE).
//
// Then go++'s own tests of the calls go++ added for Jolt (ADR-0021): Stat
// and os's FileInfo.Sys, Statfs, Flock, Mkfifo, the descriptor calls,
// Wait4, Getrusage, Exec, Syscall, and Unshare and PivotRoot in a child in
// new user and mount namespaces.
#include "go_helper.hpp"
#include "go_os_test_util.hpp"

#include <gopp/fmt.hpp>
#include <gopp/os/exec.hpp>
#include <gopp/sys/unix.hpp>

#include <sys/syscall.h>

using namespace os_test;
using go_helper::helperCommand;

namespace {

constexpr int AT_SYMLINK_NOFOLLOW_ = 0x100;
constexpr int AT_FDCWD_ = -0x64;
constexpr int AT_EACCESS_ = 0x200;
constexpr uint32 F_OK_ = 0;
constexpr uint32 R_OK_ = 4;

}  // namespace

TEST(GoSyscall, Faccessat) {
    InTempDir tmp;
    touch("file1");

    error err = syscall::Faccessat(AT_FDCWD_, "file1", R_OK_, 0);
    EXPECT_FALSE(err) << "Faccessat: unexpected error: " << err;

    err = syscall::Faccessat(AT_FDCWD_, "file1", R_OK_, 2);
    EXPECT_EQ(err, syscall::EINVAL_) << "Faccessat: unexpected error: " << err << ", want EINVAL";

    err = syscall::Faccessat(AT_FDCWD_, "file1", R_OK_, AT_EACCESS_);
    EXPECT_FALSE(err) << "Faccessat: unexpected error: " << err;

    ASSERT_FALSE(os::Symlink("file1", "symlink1"));

    err = syscall::Faccessat(AT_FDCWD_, "symlink1", R_OK_, AT_SYMLINK_NOFOLLOW_);
    EXPECT_FALSE(err) << "Faccessat SYMLINK_NOFOLLOW: unexpected error " << err;

    // We can't really test _AT_SYMLINK_NOFOLLOW, because there
    // doesn't seem to be any way to change the mode of a symlink.
    // We don't test _AT_EACCESS because such tests are only
    // meaningful if run as root.

    err = syscall::Fchmodat(AT_FDCWD_, "file1", 0, 0);
    EXPECT_FALSE(err) << "Fchmodat: unexpected error " << err;

    err = syscall::Faccessat(AT_FDCWD_, "file1", F_OK_, AT_SYMLINK_NOFOLLOW_);
    EXPECT_FALSE(err) << "Faccessat: unexpected error: " << err;

    err = syscall::Faccessat(AT_FDCWD_, "file1", R_OK_, AT_SYMLINK_NOFOLLOW_);
    if (err != syscall::EACCES_ && syscall::Getuid() != 0) {
        ADD_FAILURE() << "Faccessat: unexpected error: " << err << ", want EACCES";
    }
}

TEST(GoSyscall, Fchmodat) {
    InTempDir tmp;
    touch("file1");
    os::Symlink("file1", "symlink1");

    error err = syscall::Fchmodat(AT_FDCWD_, "symlink1", 0444, 0);
    ASSERT_FALSE(err) << "Fchmodat: unexpected error: " << err;

    auto [fi, serr] = os::Stat("file1");
    ASSERT_FALSE(serr) << serr;
    EXPECT_EQ(fi->Mode(), os::FileMode(0444)) << "Fchmodat: failed to change mode";

    err = syscall::Fchmodat(AT_FDCWD_, "symlink1", 0444, AT_SYMLINK_NOFOLLOW_);
    ASSERT_EQ(err, syscall::EOPNOTSUPP_) << "Fchmodat: unexpected error: " << err << ", expected EOPNOTSUPP";
}

TEST(GoSyscall, Gettimeofday) {
    syscall::Timeval tv;
    ASSERT_FALSE(syscall::Gettimeofday(&tv));
    ASSERT_FALSE(tv.Sec == 0 && tv.Usec == 0) << "Sec and Usec both zero";
}

// go++: Stat, Lstat and Fstat, and os's FileInfo.Sys(), which is a
// *syscall.Stat_t as in Go.
TEST(Syscall, StatAndFileInfoSys) {
    InTempDir tmp;
    ASSERT_FALSE(os::WriteFile("file1", "hello", 0640));
    ASSERT_FALSE(os::Symlink("file1", "symlink1"));

    syscall::Stat_t st;
    ASSERT_FALSE(syscall::Stat("file1", &st));
    EXPECT_EQ(st.Size, 5);
    EXPECT_EQ(st.Mode & syscall::S_IFMT_, syscall::S_IFREG_);
    EXPECT_EQ(st.Mode & 0777, 0640u);
    EXPECT_EQ(st.Nlink, 1u);
    EXPECT_EQ(int(st.Uid), os::Geteuid());
    EXPECT_GT(st.Ctim.Nano(), 0);

    auto [fi, err] = os::Stat("file1");
    ASSERT_FALSE(err) << err;
    auto* sys = static_cast<const syscall::Stat_t*>(fi->Sys());
    ASSERT_NE(sys, nullptr);
    EXPECT_EQ(sys->Ino, st.Ino);
    EXPECT_EQ(sys->Dev, st.Dev);
    EXPECT_EQ(sys->Size, st.Size);
    EXPECT_TRUE(sys->Mtim == st.Mtim);
    EXPECT_TRUE(sys->Ctim == st.Ctim);
    EXPECT_EQ(fi->ModTime().UnixNano(), st.Mtim.Nano());

    syscall::Stat_t lst;
    ASSERT_FALSE(syscall::Lstat("symlink1", &lst));
    EXPECT_EQ(lst.Mode & syscall::S_IFMT_, syscall::S_IFLNK_);
    auto [lfi, lerr] = os::Lstat("symlink1");
    ASSERT_FALSE(lerr) << lerr;
    EXPECT_EQ(static_cast<const syscall::Stat_t*>(lfi->Sys())->Ino, lst.Ino);

    auto [f, oerr] = os::Open("file1");
    ASSERT_FALSE(oerr) << oerr;
    syscall::Stat_t fst;
    ASSERT_FALSE(syscall::Fstat(int(f->Fd()), &fst));
    EXPECT_EQ(fst.Ino, st.Ino);
    auto [ffi, ferr] = f->Stat();
    ASSERT_FALSE(ferr) << ferr;
    EXPECT_EQ(static_cast<const syscall::Stat_t*>(ffi->Sys())->Ino, st.Ino);
    f->Close();

    // Entries of a directory.
    auto [ents, rerr] = os::ReadDir(".");
    ASSERT_FALSE(rerr) << rerr;
    for (const auto& e : ents) {
        auto [info, ierr] = e->Info();
        ASSERT_FALSE(ierr) << ierr;
        EXPECT_NE(static_cast<const syscall::Stat_t*>(info->Sys())->Ino, 0u) << e->Name();
    }

    EXPECT_EQ(syscall::Stat("nonexistent", &st), syscall::ENOENT_);
    EXPECT_EQ(syscall::Stat(std::string_view("a\0b", 3), &st), syscall::EINVAL_);
}

// go++: Statfs and Fstatfs.
TEST(Syscall, Statfs) {
    syscall::Statfs_t s;
    ASSERT_FALSE(syscall::Statfs(".", &s));
    EXPECT_GT(s.Bsize, 0);
    EXPECT_GT(s.Frsize, 0);
    EXPECT_GT(s.Blocks, 0u);
    EXPECT_LE(s.Bavail, s.Blocks);

    auto [f, err] = os::Open(".");
    ASSERT_FALSE(err) << err;
    syscall::Statfs_t fs;
    ASSERT_FALSE(syscall::Fstatfs(int(f->Fd()), &fs));
    EXPECT_EQ(fs.Type, s.Type);
    EXPECT_EQ(fs.Blocks, s.Blocks);
    f->Close();

    // /proc is mounted nosuid, nodev and noexec.
    syscall::Statfs_t p;
    if (!syscall::Statfs("/proc", &p)) {
        EXPECT_NE(p.Flags & unix::ST_NOSUID_, 0);
    }

    EXPECT_EQ(syscall::Statfs("/nonexistent", &s), syscall::ENOENT_);
}

// go++: Flock: a lock held through one open file description makes
// another's LOCK_NB_ fail, and a waiting lock waits, without holding up
// other fibers, until it's released.
TEST(Syscall, Flock) {
    NewFile f;
    auto [g, err] = os::OpenFile(f->Name().view(), os::O_RDWR_, 0);
    ASSERT_FALSE(err) << err;
    int a = int(f->Fd()), b = int(g->Fd());

    ASSERT_FALSE(syscall::Flock(a, syscall::LOCK_EX_));
    EXPECT_EQ(syscall::Flock(b, syscall::LOCK_EX_ | syscall::LOCK_NB_), syscall::EAGAIN_);
    EXPECT_EQ(syscall::Flock(b, syscall::LOCK_SH_ | syscall::LOCK_NB_), syscall::EAGAIN_);

    auto locked = make_chan<error>(1);
    go([b, locked] { locked.send(syscall::Flock(b, syscall::LOCK_EX_)); });
    // The waiting fiber doesn't stop this one.
    time::Sleep(20 * time::Millisecond);
    bool early = false;
    select(recv(locked, [&](error) { early = true; }), defaultCase([] {}));
    EXPECT_FALSE(early) << "Flock didn't wait";
    ASSERT_FALSE(syscall::Flock(a, syscall::LOCK_UN_));
    EXPECT_FALSE(locked.recv());
    EXPECT_EQ(syscall::Flock(a, syscall::LOCK_SH_ | syscall::LOCK_NB_), syscall::EAGAIN_);
    ASSERT_FALSE(syscall::Flock(b, syscall::LOCK_UN_));
    EXPECT_FALSE(syscall::Flock(a, syscall::LOCK_SH_ | syscall::LOCK_NB_));
    EXPECT_FALSE(syscall::Flock(b, syscall::LOCK_SH_ | syscall::LOCK_NB_));
    g->Close();
}

// go++: Mkfifo and Mknod.
TEST(Syscall, Mkfifo) {
    InTempDir tmp;
    ASSERT_FALSE(syscall::Mkfifo("fifo", 0600));
    auto [fi, err] = os::Lstat("fifo");
    ASSERT_FALSE(err) << err;
    EXPECT_TRUE(fi->Mode() & os::ModeNamedPipe);
    EXPECT_EQ(fi->Mode().Perm(), os::FileMode(0600));
    EXPECT_EQ(syscall::Mkfifo("fifo", 0600), syscall::EEXIST_);
    ASSERT_FALSE(syscall::Mknod("fifo2", syscall::S_IFIFO_ | 0600, 0));

    // A FIFO opened with os is on the poller: a read waits in it.
    auto [r, rerr] = os::OpenFile("fifo", os::O_RDWR_, 0);
    ASSERT_FALSE(rerr) << rerr;
    ASSERT_FALSE(r->SetReadDeadline(time::Now().Add(20 * time::Millisecond)));
    byte buf[1];
    auto [n, derr] = r->Read(buf);
    EXPECT_TRUE(errors::Is(derr, os::ErrDeadlineExceeded)) << derr;
    r->Close();
}

// go++: Open, Openat, Read, Write, Pread, Pwrite, Seek, Ftruncate,
// Truncate, Fsync, Fdatasync, Fchmod, UtimesNano and Close.
TEST(Syscall, Descriptors) {
    InTempDir tmp;
    auto [fd, err] = syscall::Open("file", syscall::O_RDWR_ | syscall::O_CREAT_ | syscall::O_CLOEXEC_, 0600);
    ASSERT_FALSE(err) << err;
    auto [n, werr] = syscall::Write(fd, as_bytes(std::string_view("hello, world")));
    ASSERT_FALSE(werr) << werr;
    EXPECT_EQ(n, 12);
    auto [pn, pwerr] = syscall::Pwrite(fd, as_bytes(std::string_view("W")), 7);
    ASSERT_FALSE(pwerr) << pwerr;
    EXPECT_EQ(pn, 1);

    byte buf[32];
    auto [rn, prerr] = syscall::Pread(fd, std::span(buf, 5), 7);
    ASSERT_FALSE(prerr) << prerr;
    EXPECT_EQ(std::string(reinterpret_cast<char*>(buf), std::size_t(rn)), "World");
    auto [off, serr] = syscall::Seek(fd, 0, 0);
    ASSERT_FALSE(serr) << serr;
    EXPECT_EQ(off, 0);
    auto [rn2, rerr] = syscall::Read(fd, buf);
    ASSERT_FALSE(rerr) << rerr;
    EXPECT_EQ(std::string(reinterpret_cast<char*>(buf), std::size_t(rn2)), "hello, World");
    auto [rn3, eerr] = syscall::Read(fd, buf);
    EXPECT_FALSE(eerr);
    EXPECT_EQ(rn3, 0) << "the end of the file";
    EXPECT_EQ(syscall::Pread(fd, buf, -1).second, syscall::EINVAL_);

    ASSERT_FALSE(syscall::Fsync(fd));
    ASSERT_FALSE(syscall::Fdatasync(fd));
    ASSERT_FALSE(syscall::Ftruncate(fd, 5));
    syscall::Stat_t st;
    ASSERT_FALSE(syscall::Fstat(fd, &st));
    EXPECT_EQ(st.Size, 5);
    ASSERT_FALSE(syscall::Truncate("file", 2));
    ASSERT_FALSE(syscall::Fstat(fd, &st));
    EXPECT_EQ(st.Size, 2);
    ASSERT_FALSE(syscall::Fchmod(fd, 0604));
    ASSERT_FALSE(syscall::Fstat(fd, &st));
    EXPECT_EQ(st.Mode & 0777, 0604u);
    ASSERT_FALSE(syscall::Chmod("file", 0600));
    ASSERT_FALSE(syscall::Fchown(fd, -1, -1));

    syscall::Timespec ts[] = {syscall::NsecToTimespec(1000000001), syscall::NsecToTimespec(2000000002000)};
    ASSERT_FALSE(syscall::UtimesNano("file", ts));
    ASSERT_FALSE(syscall::Stat("file", &st));
    EXPECT_EQ(st.Mtim.Sec, 2000);
    EXPECT_TRUE(st.Mtim.Nsec == 2000 || st.Mtim.Nsec == 0);
    EXPECT_EQ(syscall::UtimesNano("file", std::span(ts, 1)), syscall::EINVAL_);
    ASSERT_FALSE(syscall::Close(fd));
    EXPECT_EQ(syscall::Close(fd), syscall::EBADF_);

    // Openat, relative to a directory.
    ASSERT_FALSE(os::Mkdir("dir", 0755));
    auto [dfd, derr] = syscall::Open("dir", syscall::O_RDONLY_ | syscall::O_DIRECTORY_ | syscall::O_CLOEXEC_, 0);
    ASSERT_FALSE(derr) << derr;
    auto [ffd, ferr] = syscall::Openat(dfd, "inner", syscall::O_WRONLY_ | syscall::O_CREAT_ | syscall::O_EXCL_, 0644);
    ASSERT_FALSE(ferr) << ferr;
    syscall::Close(ffd);
    EXPECT_EQ(syscall::Openat(dfd, "inner", syscall::O_WRONLY_ | syscall::O_CREAT_ | syscall::O_EXCL_, 0644).second,
              syscall::EEXIST_);
    auto [fi, sterr] = os::Stat("dir/inner");
    EXPECT_FALSE(sterr) << sterr;
    syscall::Close(dfd);

    // Access.
    EXPECT_FALSE(syscall::Access("file", syscall::F_OK_));
    EXPECT_EQ(syscall::Access("nonexistent", syscall::F_OK_), syscall::ENOENT_);
}

// go++: NsecToTimespec and NsecToTimeval round toward minus infinity.
TEST(Syscall, NsecToTimespec) {
    EXPECT_TRUE(syscall::NsecToTimespec(1500000000) == (syscall::Timespec{1, 500000000}));
    EXPECT_TRUE(syscall::NsecToTimespec(-1) == (syscall::Timespec{-1, 999999999}));
    EXPECT_EQ(syscall::TimespecToNsec(syscall::Timespec{-1, 999999999}), -1);
    auto tv = syscall::NsecToTimeval(1500000999);
    EXPECT_EQ(tv.Sec, 1);
    EXPECT_EQ(tv.Usec, 500001);
}

// go++: Pipe2, Dup2, Dup3 and SetNonblock.
TEST(Syscall, PipeDupNonblock) {
    int p[2];
    ASSERT_FALSE(syscall::Pipe2(p, syscall::O_CLOEXEC_));
    EXPECT_EQ(syscall::Pipe2(std::span(p, 1), 0), syscall::EINVAL_);
    ASSERT_FALSE(syscall::SetNonblock(p[0], true));
    byte buf[4];
    EXPECT_EQ(syscall::Read(p[0], buf).second, syscall::EAGAIN_);
    ASSERT_FALSE(syscall::SetNonblock(p[0], false));

    auto [d, derr] = syscall::Dup(p[1]);
    ASSERT_FALSE(derr) << derr;
    ASSERT_FALSE(syscall::Dup3(p[1], d, syscall::O_CLOEXEC_));
    auto [n, werr] = syscall::Write(d, as_bytes(std::string_view("ab")));
    ASSERT_FALSE(werr) << werr;
    auto [rn, rerr] = syscall::Read(p[0], buf);
    ASSERT_FALSE(rerr) << rerr;
    EXPECT_EQ(rn, 2);

    // A read that waits for a writer parks its fiber; the writer runs.
    go([w = p[1]] {
        time::Sleep(10 * time::Millisecond);
        syscall::Write(w, as_bytes(std::string_view("c")));
    });
    auto [rn2, rerr2] = syscall::Read(p[0], buf);
    ASSERT_FALSE(rerr2) << rerr2;
    EXPECT_EQ(rn2, 1);
    for (int fd : {p[0], p[1], d}) syscall::Close(fd);
}

namespace {

std::string lookSh() {
    auto [sh, err] = os::exec::LookPath("sh");
    return err ? std::string() : str(sh);
}

}  // namespace

// go++: Wait4 waits for a child (as a blocking call), or with WNOHANG_
// doesn't.
TEST(Syscall, Wait4) {
    std::string sh = lookSh();
    if (sh.empty()) GTEST_SKIP() << "no sh";
    int p[2];
    ASSERT_FALSE(syscall::Pipe2(p, syscall::O_CLOEXEC_));
    std::vector<string> argv{"sh", "-c", "read x; exit 3"};
    syscall::ProcAttr attr;
    attr.Files = {uintptr(p[0]), 1, 2};
    auto [pid, err] = syscall::ForkExec(sh, argv, &attr);
    ASSERT_FALSE(err) << err;
    syscall::Close(p[0]);

    syscall::WaitStatus ws;
    auto [w, werr] = syscall::Wait4(pid, &ws, syscall::WNOHANG_, nullptr);
    ASSERT_FALSE(werr) << werr;
    EXPECT_EQ(w, 0) << "the child is waiting for its input";

    go([wfd = p[1]] {
        time::Sleep(10 * time::Millisecond);
        syscall::Write(wfd, as_bytes(std::string_view("\n")));
    });
    syscall::Rusage ru;
    auto [w2, werr2] = syscall::Wait4(pid, &ws, 0, &ru);
    ASSERT_FALSE(werr2) << werr2;
    EXPECT_EQ(w2, pid);
    EXPECT_TRUE(ws.Exited());
    EXPECT_EQ(ws.ExitStatus(), 3);
    EXPECT_GT(ru.Maxrss, 0);
    syscall::Close(p[1]);

    EXPECT_EQ(syscall::Wait4(pid, &ws, 0, nullptr).second, syscall::ECHILD_);
}

// go++: Getrusage, Getrlimit, Getpagesize, Umask, Getpgid.
TEST(Syscall, Resources) {
    syscall::Rusage ru;
    ASSERT_FALSE(syscall::Getrusage(syscall::RUSAGE_SELF_, &ru));
    EXPECT_GT(ru.Maxrss, 0);
    EXPECT_GE(ru.Utime.Nano() + ru.Stime.Nano(), 0);
    ASSERT_FALSE(syscall::Getrusage(syscall::RUSAGE_THREAD_, &ru));

    syscall::Rlimit lim;
    ASSERT_FALSE(syscall::Getrlimit(syscall::RLIMIT_NOFILE_, &lim));
    EXPECT_GT(lim.Cur, 0u);
    EXPECT_LE(lim.Cur, lim.Max);

    EXPECT_EQ(syscall::Getpagesize(), os::Getpagesize());
    int old = syscall::Umask(022);
    EXPECT_EQ(syscall::Umask(old), 022);
    auto [pg, err] = syscall::Getpgid(0);
    ASSERT_FALSE(err) << err;
    EXPECT_GT(pg, 0);
}

// go++: Syscall and RawSyscall.
TEST(Syscall, Syscall) {
    auto [r1, r2, err] = syscall::RawSyscall(SYS_getpid, 0, 0, 0);
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(int(r1), syscall::Getpid());
    auto [s1, s2, serr] = syscall::Syscall(SYS_close, uintptr(-1), 0, 0);
    EXPECT_EQ(serr, syscall::EBADF_);
    auto [u1, u2, uerr] = syscall::Syscall6(SYS_getppid, 0, 0, 0, 0, 0, 0);
    ASSERT_FALSE(uerr) << uerr;
    EXPECT_EQ(int(u1), syscall::Getppid());
}

// go++: Socket, and an ioctl on it: the loopback interface's flags.
TEST(Syscall, SocketLoopbackFlags) {
    auto [s, err] = syscall::Socket(syscall::AF_INET_, syscall::SOCK_DGRAM_ | syscall::SOCK_CLOEXEC_, 0);
    ASSERT_FALSE(err) << err;
    auto [ifr, ierr] = unix::NewIfreq("lo");
    ASSERT_FALSE(ierr) << ierr;
    if (error e = unix::IoctlIfreq(s, syscall::SIOCGIFFLAGS_, &ifr)) {
        syscall::Close(s);
        GTEST_SKIP() << "no lo: " << e;
    }
    EXPECT_NE(ifr.Uint16() & syscall::IFF_LOOPBACK_, 0);
    syscall::Close(s);
}

namespace {

constexpr const char* skipPrefix = "skip: ";

[[noreturn]] void say(std::string_view msg) {
    fmt::Print("{}", msg);
    os::Exit(0);
}

const bool helpersRegistered = [] {
    // Exec: replaces the helper with sh, which prints its argument.
    go_helper::registerHelper("exec", [](const std::vector<std::string>& args) {
        std::vector<string> argv{"sh", "-c", "echo \"$0\" \"$GOPP_EXEC\"", "exec"};
        std::vector<string> env{"GOPP_EXEC=env", "PATH=" + str(os::Getenv("PATH"))};
        error err = syscall::Exec(args.at(0), argv, env);
        say("Exec: " + str(err.Error()));
    });
    // Unshare and PivotRoot, as root of a new user namespace with a mount
    // namespace of its own: a tmpfs becomes the root, the old one goes.
    go_helper::registerHelper("pivotroot", [](const std::vector<std::string>& args) {
        const std::string& dir = args.at(0);
        if (error err = syscall::Unshare(int(syscall::CLONE_NEWNS_))) say(std::string(skipPrefix) + "unshare: " + str(err.Error()));
        if (error err = syscall::Mount("", "/", "", syscall::MS_REC_ | syscall::MS_PRIVATE_, "")) {
            say(std::string(skipPrefix) + "mount: " + str(err.Error()));
        }
        if (error err = syscall::Mount("tmpfs", dir, "tmpfs", 0, "")) say(std::string(skipPrefix) + "tmpfs: " + str(err.Error()));
        if (error err = os::WriteFile(dir + "/marker", "pivoted", 0644)) say("write: " + str(err.Error()));
        if (error err = os::Mkdir(dir + "/old", 0755)) say("mkdir: " + str(err.Error()));
        if (error err = syscall::PivotRoot(dir, dir + "/old")) say("PivotRoot: " + str(err.Error()));
        if (error err = syscall::Chdir("/")) say("Chdir: " + str(err.Error()));
        if (error err = syscall::Unmount("/old", syscall::MNT_DETACH_)) say("Unmount: " + str(err.Error()));
        auto [b, err] = os::ReadFile("/marker");
        if (err) say("read: " + str(err.Error()));
        auto [ents, derr] = os::ReadDir("/old");
        say(std::string(asStringView(b)) + " " + std::to_string(ents.size()));
    });
    return true;
}();

}  // namespace

// go++: Exec replaces the program.
TEST(Syscall, Exec) {
    std::string sh = lookSh();
    if (sh.empty()) GTEST_SKIP() << "no sh";
    auto [o, err] = helperCommand("exec", {sh})->CombinedOutput();
    ASSERT_FALSE(err) << err << ": " << std::string(asStringView(o));
    EXPECT_EQ(std::string(asStringView(o)), "exec env\n");
}

// go++: Unshare and PivotRoot.
TEST(Syscall, UnsharePivotRoot) {
    TempDir dir;
    syscall::SysProcAttr sys;
    sys.Cloneflags = syscall::CLONE_NEWUSER_;
    sys.UidMappings = {{0, os::Getuid(), 1}};
    sys.GidMappings = {{0, os::Getgid(), 1}};
    auto cmd = helperCommand("pivotroot", {dir.path()});
    cmd->SysProcAttr = sys;
    auto [o, err] = cmd->CombinedOutput();
    std::string s(asStringView(o));
    if (err) GTEST_SKIP() << "user namespaces: " << err << ": " << s;
    if (s.starts_with(skipPrefix)) GTEST_SKIP() << s;
    EXPECT_EQ(s, "pivoted 0");
}
