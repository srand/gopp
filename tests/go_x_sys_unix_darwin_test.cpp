// x/sys/unix on macOS: golang.org/x/sys v0.49.0's syscall_unix_test.go and
// syscall_darwin_test.go (TestFstatat, TestPoll, TestRenameat,
// TestUtimesNanoAt, TestClonefile, TestFclonefileat, TestMkdev), with their
// test names, and go++ tests of kqueue, the *at calls, extended attributes
// and the terminal ioctls. Linux's tests are go_x_sys_unix_test.cpp.
#if defined(__APPLE__)

#include "go_helper.hpp"
#include "go_os_test_util.hpp"

#include <gopp/path/filepath.hpp>
#include <gopp/pty.hpp>
#include <gopp/sys/unix.hpp>

#include <array>
#include <cerrno>
#include <cstring>

using namespace os_test;

namespace {

struct tempDir {
    std::string path;
    tempDir() {
        auto [d, err] = os::MkdirTemp("", "gopp_unix");
        if (err) ADD_FAILURE() << err;
        path = std::string(d.view());
    }
    ~tempDir() { os::RemoveAll(path); }
    std::string operator/(std::string_view name) const { return path + "/" + std::string(name); }
};

std::string readFile(const std::string& name) {
    auto [b, err] = os::ReadFile(name);
    EXPECT_FALSE(err) << err;
    return std::string(asStringView(b));
}

error writeFile(const std::string& name, std::string_view data) {
    return os::WriteFile(name, std::span(reinterpret_cast<const byte*>(data.data()), data.size()), 0644);
}

}  // namespace

TEST(GoXSysUnixDarwin, Poll) {
    std::array<int, 2> p{};
    ASSERT_FALSE(unix::Pipe(p));
    unix::PollFd fds[] = {{.Fd = p[0], .Events = unix::POLLIN_}};
    auto [n, err] = unix::Poll(fds, 20);
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(n, 0) << "nothing to read yet";

    byte b = 'x';
    ASSERT_FALSE(unix::Write(p[1], {&b, 1}).second);
    std::tie(n, err) = unix::Poll(fds, -1);
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(n, 1);
    EXPECT_TRUE(fds[0].Revents & unix::POLLIN_);
    unix::Close(p[0]);
    unix::Close(p[1]);
}

TEST(GoXSysUnixDarwin, Fstatat) {
    tempDir dir;
    std::string file = dir / "file", link = dir / "link";
    ASSERT_FALSE(writeFile(file, "0123"));
    ASSERT_FALSE(os::Symlink("file", link));

    unix::Stat_t st1, st2;
    ASSERT_FALSE(unix::Stat(file, &st1));
    ASSERT_FALSE(unix::Fstatat(unix::AT_FDCWD_, file, &st2, 0));
    EXPECT_EQ(st1.Ino, st2.Ino);
    EXPECT_EQ(st2.Size, 4);
    EXPECT_TRUE(st1.Mtimespec == st2.Mtimespec);

    auto [fd, err] = unix::Open(dir.path, unix::O_RDONLY_, 0);
    ASSERT_FALSE(err) << err;
    ASSERT_FALSE(unix::Fstatat(fd, "link", &st2, unix::AT_SYMLINK_NOFOLLOW_));
    EXPECT_EQ(st2.Mode & unix::S_IFMT_, unix::S_IFLNK_);
    EXPECT_EQ(unix::Fstatat(fd, "missing", &st2, 0), unix::ENOENT_);
    unix::Close(fd);
}

// go++: the calls relative to a directory's descriptor.
TEST(XSysUnixDarwin, At) {
    tempDir dir;
    auto [fd, err] = unix::Open(dir.path, unix::O_RDONLY_, 0);
    ASSERT_FALSE(err) << err;

    auto [f, oerr] = unix::Openat(fd, "file", unix::O_CREAT_ | unix::O_WRONLY_ | unix::O_CLOEXEC_, 0644);
    ASSERT_FALSE(oerr) << oerr;
    auto [flags, ferr] = unix::FcntlInt(uintptr(f), unix::F_GETFD_, 0);
    ASSERT_FALSE(ferr) << ferr;
    EXPECT_TRUE(flags & unix::FD_CLOEXEC_);
    unix::Close(f);

    ASSERT_FALSE(unix::Fchmodat(fd, "file", 0600, 0));
    unix::Stat_t st;
    ASSERT_FALSE(unix::Fstatat(fd, "file", &st, 0));
    EXPECT_EQ(st.Mode & 0777, 0600);
    EXPECT_FALSE(unix::Faccessat(fd, "file", unix::R_OK_, unix::AT_EACCESS_));
    EXPECT_EQ(unix::Faccessat(fd, "missing", unix::F_OK_, 0), unix::ENOENT_);

    ASSERT_FALSE(unix::Renameat(fd, "file", fd, "renamed"));
    EXPECT_EQ(unix::Fstatat(fd, "file", &st, 0), unix::ENOENT_);
    EXPECT_FALSE(unix::Fstatat(fd, "renamed", &st, 0));
    unix::Close(fd);
}

TEST(GoXSysUnixDarwin, UtimesNanoAt) {
    tempDir dir;
    std::string file = dir / "file", link = dir / "link";
    ASSERT_FALSE(writeFile(file, ""));
    ASSERT_FALSE(os::Symlink(file, link));
    unix::Stat_t before, st;
    ASSERT_FALSE(unix::Lstat(link, &before));

    unix::Timespec ts[] = {{.Sec = 1111, .Nsec = 2222}, {.Sec = 3333, .Nsec = 4444}};
    ASSERT_FALSE(unix::UtimesNanoAt(unix::AT_FDCWD_, link, ts, unix::AT_SYMLINK_NOFOLLOW_));
    ASSERT_FALSE(unix::Lstat(link, &st));
    EXPECT_TRUE(st.Mtimespec == ts[1]) << st.Mtimespec.Sec << "." << st.Mtimespec.Nsec;

    ts[1].Nsec = unix::UTIME_OMIT_;
    ASSERT_FALSE(unix::UtimesNanoAt(unix::AT_FDCWD_, link, ts, unix::AT_SYMLINK_NOFOLLOW_));
    ASSERT_FALSE(unix::Lstat(link, &st));
    EXPECT_EQ(st.Mtimespec.Sec, 3333) << "UTIME_OMIT_ keeps the time";
}

TEST(GoXSysUnixDarwin, Mkdev) {
    uint64 dev = unix::Mkdev(16, 3);
    EXPECT_EQ(dev, 0x10000003u);
    EXPECT_EQ(unix::Major(dev), 16u);
    EXPECT_EQ(unix::Minor(dev), 3u);
}

TEST(GoXSysUnixDarwin, Clonefile) {
    tempDir dir;
    std::string file = dir / "file", clone = dir / "clone", clone2 = dir / "clone2";
    ASSERT_FALSE(writeFile(file, "Clonefile testing"));

    error err = unix::Clonefile(file, clone, 0);
    if (err == unix::ENOTSUP_ || err == unix::ENOSYS_) GTEST_SKIP() << "clonefile is not available or supported";
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(readFile(clone), "Clonefile testing");
    EXPECT_EQ(unix::Clonefile(file, clone, 0), unix::EEXIST_);

    auto [fd, oerr] = unix::Open(file, unix::O_RDONLY_, 0);
    ASSERT_FALSE(oerr) << oerr;
    ASSERT_FALSE(unix::Fclonefileat(fd, unix::AT_FDCWD_, clone2, 0));
    unix::Close(fd);
    EXPECT_EQ(readFile(clone2), "Clonefile testing");
}

// go++: an extended attribute, of a symbolic link itself.
TEST(XSysUnixDarwin, Xattrs) {
    tempDir dir;
    std::string file = dir / "file", link = dir / "link";
    ASSERT_FALSE(writeFile(file, ""));
    ASSERT_FALSE(os::Symlink(file, link));

    std::string_view v = "value";
    std::span data(reinterpret_cast<const byte*>(v.data()), v.size());
    ASSERT_FALSE(unix::Lsetxattr(link, "org.gopp.test", data, 0));
    EXPECT_EQ(unix::Lsetxattr(link, "org.gopp.test", data, unix::XATTR_CREATE_), unix::EEXIST_);

    EXPECT_EQ(unix::Lgetxattr(link, "org.gopp.test", {}).first, 5);
    byte buf[16];
    auto [n, err] = unix::Lgetxattr(link, "org.gopp.test", buf);
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(std::string_view(reinterpret_cast<const char*>(buf), std::size_t(n)), "value");
    EXPECT_TRUE(unix::Lgetxattr(file, "org.gopp.test", {}).second) << "the link's target has none";
}

// go++: Kevent's timeout, a file's events and a user event.
TEST(XSysUnixDarwin, Kqueue) {
    tempDir dir;
    std::string file = dir / "file";
    ASSERT_FALSE(writeFile(file, ""));
    auto [kq, err] = unix::Kqueue();
    ASSERT_FALSE(err) << err;
    auto [fd, oerr] = unix::Open(file, unix::O_EVTONLY_ | unix::O_CLOEXEC_, 0);
    ASSERT_FALSE(oerr) << oerr;

    unix::Kevent_t change;
    unix::SetKevent(&change, fd, unix::EVFILT_VNODE_, unix::EV_ADD_ | unix::EV_CLEAR_);
    change.Fflags = unix::NOTE_WRITE_ | unix::NOTE_DELETE_;
    ASSERT_FALSE(unix::Kevent(kq, {&change, 1}, {}, nullptr).second);

    unix::Kevent_t got[4];
    unix::Timespec ts = unix::NsecToTimespec(20'000'000);
    auto [n, kerr] = unix::Kevent(kq, {}, got, &ts);
    ASSERT_FALSE(kerr) << kerr;
    EXPECT_EQ(n, 0) << "nothing happened yet";

    ASSERT_FALSE(writeFile(file, "data"));
    std::tie(n, kerr) = unix::Kevent(kq, {}, got, nullptr);
    ASSERT_FALSE(kerr) << kerr;
    ASSERT_EQ(n, 1);
    EXPECT_EQ(got[0].Ident, uint64(fd));
    EXPECT_TRUE(got[0].Fflags & unix::NOTE_WRITE_);

    unix::SetKevent(&change, -1, unix::EVFILT_VNODE_, unix::EV_ADD_);
    EXPECT_EQ(unix::Kevent(kq, {&change, 1}, {}, nullptr).second, unix::EBADF_);
    unix::Close(fd);
    unix::Close(kq);
}

// go++: numbers, text and a value of a process.
TEST(XSysUnixDarwin, Sysctl) {
    auto [mem, merr] = unix::SysctlUint64("hw.memsize");
    ASSERT_FALSE(merr) << merr;
    EXPECT_GE(mem, uint64(1) << 30);
    auto [ncpu, nerr] = unix::SysctlUint32("hw.ncpu");
    ASSERT_FALSE(nerr) << nerr;
    EXPECT_EQ(int(ncpu), runtime::NumCPU());
    auto [ostype, oerr] = unix::Sysctl("kern.ostype");
    ASSERT_FALSE(oerr) << oerr;
    EXPECT_EQ(ostype, "Darwin");
    auto [args, aerr] = unix::SysctlRaw("kern.procargs2", {os::Getpid()});
    ASSERT_FALSE(aerr) << aerr;
    EXPECT_GT(args.size(), sizeof(int));
    // The free memory's level, a percentage, that Jolt reads.
    auto [level, lerr] = unix::SysctlUint32("kern.memorystatus_level");
    ASSERT_FALSE(lerr) << lerr;
    EXPECT_LE(level, 100u);
    EXPECT_EQ(unix::Sysctl("no.such.name").second, unix::ENOENT_);
}

// syscall_darwin_test.go: TestSysctlKinfoProc and TestSysctlKinfoProcSlice.
TEST(GoXSysUnixDarwin, SysctlKinfoProc) {
    int pid = os::Getpid();
    auto [kp, err] = unix::SysctlKinfoProc("kern.proc.pid", {pid});
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(kp.Proc.P_pid, pid);
    EXPECT_EQ(kp.Eproc.Ppid, os::Getppid());
    EXPECT_EQ(kp.Eproc.Pgid, syscall::Getpgid(0).first);
    EXPECT_EQ(int(kp.Eproc.Uid), os::Geteuid());
    EXPECT_FALSE(kp.Proc.P_comm.empty());
    EXPECT_EQ(unix::SysctlKinfoProc("kern.proc.pid", {0x7ffffffe}).second, syscall::errnoError(EIO));
}

TEST(GoXSysUnixDarwin, SysctlKinfoProcSlice) {
    auto [kps, err] = unix::SysctlKinfoProcSlice("kern.proc.all");
    ASSERT_FALSE(err) << err;
    int me = 0, launchd = 0;
    for (const auto& kp : kps) {
        if (kp.Proc.P_pid == os::Getpid()) me++;
        if (kp.Proc.P_pid == 1) launchd++;
    }
    EXPECT_EQ(me, 1);
    EXPECT_EQ(launchd, 1);
    auto [group, gerr] = unix::SysctlKinfoProcSlice("kern.proc.pgrp", {syscall::Getpgid(0).first});
    ASSERT_FALSE(gerr) << gerr;
    EXPECT_GE(group.size(), 1u);
    EXPECT_LT(group.size(), kps.size());
}

namespace {

// Confines itself with args[0], then tries to read args[1].
void cmdSandboxed(const std::vector<std::string>& args) {
    if (error err = unix::SandboxInit(args[0])) {
        os::Stdout.WriteString(err.Error());
        os::Exit(0);
    }
    auto [b, err] = os::ReadFile(args[1]);
    if (err) {
        os::Stdout.WriteString(errors::Is(err, os::ErrPermission) ? string("denied") : err.Error());
    } else {
        os::Stdout.Write(b);
    }
    os::Exit(0);
}

const bool sandboxedRegistered = go_helper::registerHelper("sandboxed", cmdSandboxed);

std::string sandboxed(const std::string& profile, const std::string& file) {
    auto [out, err] = go_helper::helperCommand("sandboxed", {profile, file})->Output();
    EXPECT_FALSE(err) << err;
    return std::string(asStringView(out));
}

}  // namespace

// go++: a process's own sandbox.
TEST(XSysUnixDarwin, SandboxInit) {
    ASSERT_TRUE(sandboxedRegistered);
    tempDir dir;
    ASSERT_FALSE(writeFile(dir / "f", "hello"));
    auto [real, rerr] = filepath::EvalSymlinks(dir / "f");
    ASSERT_FALSE(rerr) << rerr;
    std::string file(real.view());
    EXPECT_EQ(sandboxed("(version 1)(allow default)", file), "hello");
    EXPECT_EQ(sandboxed("(version 1)(allow default)(deny file-read* (literal \"" + file + "\"))", file), "denied");
    EXPECT_TRUE(sandboxed("(version 1)(no-such-rule)", file).starts_with("sandbox_init: "));
}

// go++: a terminal's modes and window size.
TEST(XSysUnixDarwin, IoctlTermiosWinsize) {
    auto [pty, tty, err] = pty::Open();
    ASSERT_FALSE(err) << err;
    int fd = int(tty->Fd());
    auto [t, terr] = unix::IoctlGetTermios(fd, unix::TIOCGETA_);
    ASSERT_FALSE(terr) << terr;
    EXPECT_TRUE(t.Lflag & unix::ICANON_);
    t.Lflag &= ~unix::ECHO_;
    ASSERT_FALSE(unix::IoctlSetTermios(fd, unix::TIOCSETA_, &t));
    auto [now, nerr] = unix::IoctlGetTermios(fd, unix::TIOCGETA_);
    ASSERT_FALSE(nerr) << nerr;
    EXPECT_FALSE(now.Lflag & unix::ECHO_);

    unix::Winsize ws{.Row = 30, .Col = 100};
    ASSERT_FALSE(unix::IoctlSetWinsize(fd, unix::TIOCSWINSZ_, &ws));
    auto [got, werr] = unix::IoctlGetWinsize(fd, unix::TIOCGWINSZ_);
    ASSERT_FALSE(werr) << werr;
    EXPECT_TRUE(got == ws);
    tty->Close();
    pty->Close();
}

#endif  // __APPLE__
