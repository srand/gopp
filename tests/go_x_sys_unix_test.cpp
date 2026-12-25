// Ported from golang.org/x/sys v0.49.0's unix tests, with their test
// names: syscall_unix_test.go (TestRlimit, TestDup, TestPoll, TestFstatat,
// TestFchmodat, TestMkdev, TestPipe, TestRenameat, TestUtimesNanoAt),
// syscall_linux_test.go (TestIoctlIfreq, TestPrctlRetInt,
// TestSchedSetaffinity, TestStatx, TestFaccessat, TestOpenat2), dup3_test.go,
// pipe2_test.go and ifreq_linux_test.go (the tests of the exported API;
// TestIfreqWithData and TestIfreqAlignment check unexported parts).
//
// Adapted: TestPrctlRetInt sets PR_SET_NO_NEW_PRIVS in a helper process,
// as go++ has no runtime.LockOSThread to give it a throwaway thread.
// Left out: the tests of calls go++'s unix doesn't have (Epoll, Timerfd,
// Pselect, ...), and those of other systems.
//
// Then go++'s own tests: Prctl, Setns, CloseRange, the pidfd calls,
// ProcessVMReadv, Fadvise, inotify, the terminal ioctls, seccomp filters
// and user notification (in helper processes, as they last for the life
// of a process), and syscall's Bind, Sendto and Recvfrom, which unix
// shares.
#include "go_helper.hpp"
#include "go_os_test_util.hpp"

#include <gopp/fmt.hpp>
#include <gopp/net.hpp>
#include <gopp/os/exec.hpp>
#include <gopp/pty.hpp>
#include <gopp/sys/unix.hpp>

#include <sys/syscall.h>

#include <array>
#include <cstddef>
#include <cstring>

using namespace os_test;
using go_helper::helperCommand;

namespace {

std::string out(const slice<byte>& b) { return std::string(asStringView(b)); }

}  // namespace

TEST(GoXSysUnix, Rlimit) {
    unix::Rlimit rlimit, zero;
    ASSERT_FALSE(unix::Getrlimit(unix::RLIMIT_NOFILE_, &rlimit)) << "Getrlimit: save failed";
    ASSERT_FALSE(zero == rlimit) << "Getrlimit: save failed: got zero value";
    unix::Rlimit set = rlimit;
    set.Cur = set.Max - 1;
    ASSERT_FALSE(unix::Setrlimit(unix::RLIMIT_NOFILE_, &set)) << "Setrlimit: set failed";
    unix::Rlimit get;
    ASSERT_FALSE(unix::Getrlimit(unix::RLIMIT_NOFILE_, &get)) << "Getrlimit: get failed";
    set = rlimit;
    set.Cur = set.Max - 1;
    EXPECT_TRUE(set == get) << "Rlimit: change failed: wanted " << set.Cur << " got " << get.Cur;
    ASSERT_FALSE(unix::Setrlimit(unix::RLIMIT_NOFILE_, &rlimit)) << "Setrlimit: restore failed";

    // make sure RLIM_INFINITY can be assigned to Rlimit members
    [[maybe_unused]] unix::Rlimit inf{unix::RLIM_INFINITY_, unix::RLIM_INFINITY_};
}

TEST(GoXSysUnix, Dup) {
    TempDir dir;
    auto [file, err] = os::Create(join(dir, testName()));
    ASSERT_FALSE(err) << err;
    int f = int(file->Fd());

    auto [newFd, derr] = unix::Dup(f);
    ASSERT_FALSE(derr) << "Dup: " << derr;

    // Create and reserve a file descriptor.
    // Dup2 automatically closes it before reusing it.
    auto [nullFile, nerr] = os::Open("/dev/null");
    ASSERT_FALSE(nerr) << nerr;
    int dupFd = int(nullFile->Fd());
    ASSERT_FALSE(unix::Dup2(newFd, dupFd)) << "Dup2";

    std::string b1 = "Test123";
    byte b2[7]{};
    auto [wn, werr] = unix::Write(dupFd, as_bytes(b1));
    ASSERT_FALSE(werr) << "Write to dup2 fd failed: " << werr;
    auto [off, serr] = unix::Seek(f, 0, 0);
    ASSERT_FALSE(serr) << "Seek failed: " << serr;
    auto [rn, rerr] = unix::Read(f, b2);
    ASSERT_FALSE(rerr) << "Read back failed: " << rerr;
    EXPECT_EQ(b1, std::string(reinterpret_cast<const char*>(b2), 7)) << "Dup: stdout write not in file";
    unix::Close(newFd);
    nullFile->Close();
    file->Close();
}

TEST(GoXSysUnix, Poll) {
    InTempDir tmp;
    ASSERT_FALSE(unix::Mkfifo("fifo", 0666)) << "mktmpfifo: failed to create FIFO";
    auto [f, err] = os::OpenFile("fifo", os::O_RDWR_, 0666);
    ASSERT_FALSE(err) << err;

    constexpr int timeout = 100;
    auto ok = make_chan<bool>(1);
    go([ok] {
        select(recv(time::After(10 * timeout * time::Millisecond),
                    [] { ADD_FAILURE() << "Poll: failed to timeout after " << 10 * timeout << " milliseconds"; }),
               recv(ok, [] {}));
    });

    for (;;) {
        unix::PollFd fds[] = {{.Fd = int32(f->Fd()), .Events = unix::POLLIN_}};
        auto [n, perr] = unix::Poll(fds, timeout);
        ok.send(true);
        if (perr == unix::EINTR_) continue;
        ASSERT_FALSE(perr) << "Poll: unexpected error: " << perr;
        EXPECT_EQ(n, 0) << "Poll: wrong number of events";
        break;
    }
    f->Close();
}

namespace {

void compareStat_t(std::string_view otherStat, const unix::Stat_t& st1, const unix::Stat_t& st2) {
    EXPECT_EQ(st2.Dev, st1.Dev) << otherStat << "/Fstatat: got dev";
    EXPECT_EQ(st2.Ino, st1.Ino) << otherStat << "/Fstatat: got ino";
    EXPECT_EQ(st2.Mode, st1.Mode) << otherStat << "/Fstatat: got mode";
    EXPECT_EQ(st2.Uid, st1.Uid) << otherStat << "/Fstatat: got uid";
    EXPECT_EQ(st2.Gid, st1.Gid) << otherStat << "/Fstatat: got gid";
    EXPECT_EQ(st2.Size, st1.Size) << otherStat << "/Fstatat: got size";
}

}  // namespace

TEST(GoXSysUnix, Fstatat) {
    InTempDir tmp;
    touch("file1");

    unix::Stat_t st1;
    ASSERT_FALSE(unix::Stat("file1", &st1)) << "Stat";

    unix::Stat_t st2;
    ASSERT_FALSE(unix::Fstatat(unix::AT_FDCWD_, "file1", &st2, 0)) << "Fstatat";
    compareStat_t("Stat", st1, st2);

    ASSERT_FALSE(os::Symlink("file1", "symlink1"));
    ASSERT_FALSE(unix::Lstat("symlink1", &st1)) << "Lstat";
    ASSERT_FALSE(unix::Fstatat(unix::AT_FDCWD_, "symlink1", &st2, unix::AT_SYMLINK_NOFOLLOW_)) << "Fstatat";
    compareStat_t("Lstat", st1, st2);

    // go++: Fstatat relative to a directory descriptor.
    auto [d, err] = os::Open(".");
    ASSERT_FALSE(err) << err;
    unix::Stat_t st3;
    ASSERT_FALSE(unix::Fstatat(int(d->Fd()), "symlink1", &st3, unix::AT_SYMLINK_NOFOLLOW_));
    compareStat_t("Lstat", st1, st3);
    d->Close();
}

TEST(GoXSysUnix, Fchmodat) {
    InTempDir tmp;
    touch("file1");
    ASSERT_FALSE(os::Symlink("file1", "symlink1"));

    os::FileMode mode = 0444;
    ASSERT_FALSE(unix::Fchmodat(unix::AT_FDCWD_, "symlink1", uint32(mode), 0)) << "Fchmodat: unexpected error";

    auto [fi, err] = os::Stat("file1");
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(fi->Mode(), mode) << "Fchmodat: failed to change file mode";

    mode = 0644;
    bool didChmodSymlink = true;
    if (error e = unix::Fchmodat(unix::AT_FDCWD_, "symlink1", uint32(mode), unix::AT_SYMLINK_NOFOLLOW_)) {
        // Linux doesn't support flags != 0
        ASSERT_EQ(e, unix::EOPNOTSUPP_) << "Fchmodat: unexpected error: " << e;
        didChmodSymlink = false;
    }
    if (!didChmodSymlink) {
        // Didn't change mode of the symlink. On Linux, the permissions
        // of a symbolic link are always 0777 according to symlink(7)
        mode = 0777;
    }

    unix::Stat_t st;
    ASSERT_FALSE(unix::Lstat("symlink1", &st));
    EXPECT_EQ(os::FileMode(st.Mode & 0777), mode) << "Fchmodat: failed to change symlink mode";
}

TEST(GoXSysUnix, Mkdev) {
    uint32 major = 42;
    uint32 minor = 7;
    uint64 dev = unix::Mkdev(major, minor);
    EXPECT_EQ(unix::Major(dev), major);
    EXPECT_EQ(unix::Minor(dev), minor);
}

namespace {

// TestPipe and TestPipe2.
void testPipe(bool two) {
    const std::string s = "hello";
    int pipes[2];
    error err = two ? unix::Pipe2(pipes, 0) : unix::Pipe(pipes);
    ASSERT_FALSE(err) << "pipe: " << err;
    int r = pipes[0];
    int w = pipes[1];
    go([w, s] {
        auto [n, err] = unix::Write(w, as_bytes(s));
        if (err) {
            ADD_FAILURE() << "bad write: " << err;
            return;
        }
        if (n != int(s.size())) {
            ADD_FAILURE() << "bad write count: " << n;
            return;
        }
        if (error e = unix::Close(w)) ADD_FAILURE() << "bad close: " << e;
    });
    byte buf[10 + 5];
    auto [n, rerr] = unix::Read(r, buf);
    ASSERT_FALSE(rerr) << "bad read: " << rerr;
    ASSERT_EQ(n, int(s.size())) << "bad read count";
    ASSERT_EQ(std::string(reinterpret_cast<const char*>(buf), std::size_t(n)), s) << "bad contents";
    ASSERT_FALSE(unix::Close(r)) << "bad close";
}

}  // namespace

TEST(GoXSysUnix, Pipe) { testPipe(false); }

TEST(GoXSysUnix, Pipe2) { testPipe(true); }

namespace {

void checkNonblocking(int fd, std::string_view name) {
    auto [flags, err] = unix::FcntlInt(uintptr(fd), unix::F_GETFL_, 0);
    if (err) {
        ADD_FAILURE() << "fcntl(" << name << ", F_GETFL) failed: " << err;
    } else if (!(flags & unix::O_NONBLOCK_)) {
        ADD_FAILURE() << "O_NONBLOCK not set in " << name << " flags " << flags;
    }
}

void checkCloseonexec(int fd, std::string_view name) {
    auto [flags, err] = unix::FcntlInt(uintptr(fd), unix::F_GETFD_, 0);
    if (err) {
        ADD_FAILURE() << "fcntl(" << name << ", F_GETFD) failed: " << err;
    } else if (!(flags & unix::FD_CLOEXEC_)) {
        ADD_FAILURE() << "FD_CLOEXEC not set in " << name << " flags " << flags;
    }
}

}  // namespace

TEST(GoXSysUnix, NonblockingPipe2) {
    int pipes[2];
    ASSERT_FALSE(unix::Pipe2(pipes, unix::O_NONBLOCK_ | unix::O_CLOEXEC_)) << "pipe2";
    int r = pipes[0];
    int w = pipes[1];
    checkNonblocking(r, "reader");
    checkCloseonexec(r, "reader");
    checkNonblocking(w, "writer");
    checkCloseonexec(w, "writer");
    unix::Close(r);
    unix::Close(w);
}

TEST(GoXSysUnix, Dup3) {
    TempDir dir;
    auto [tempFile, err] = os::Create(join(dir, "TestDup3"));
    ASSERT_FALSE(err) << err;
    int oldFd = int(tempFile->Fd());

    EXPECT_EQ(unix::Dup3(oldFd, oldFd, 0), unix::EINVAL_) << "Dup3: expected err EINVAL";

    // Create and reserve a file descriptor.
    // Dup3 automatically closes it before reusing it.
    auto [nullFile, nerr] = os::Open("/dev/null");
    ASSERT_FALSE(nerr) << "Open failed: " << nerr;
    int newFd = int(nullFile->Fd());

    ASSERT_FALSE(unix::Dup3(oldFd, newFd, 0)) << "Dup3";

    std::string b1 = "Test123";
    byte b2[7]{};
    auto [wn, werr] = unix::Write(newFd, as_bytes(b1));
    ASSERT_FALSE(werr) << "Write to Dup3 fd failed: " << werr;
    auto [off, serr] = unix::Seek(oldFd, 0, 0);
    ASSERT_FALSE(serr) << "Seek failed: " << serr;
    auto [rn, rerr] = unix::Read(oldFd, b2);
    ASSERT_FALSE(rerr) << "Read back failed: " << rerr;
    EXPECT_EQ(b1, std::string(reinterpret_cast<const char*>(b2), 7)) << "Dup3: read from file";
    nullFile->Close();
    tempFile->Close();
}

TEST(GoXSysUnix, Renameat) {
    InTempDir tmp;
    std::string from = "renamefrom", to = "renameto";
    touch(from);

    ASSERT_FALSE(unix::Renameat(unix::AT_FDCWD_, from, unix::AT_FDCWD_, to)) << "Renameat: unexpected error";

    auto [fi, err] = os::Stat(to);
    EXPECT_FALSE(err) << err;

    auto [fi2, err2] = os::Stat(from);
    EXPECT_TRUE(err2) << "Renameat: stat of renamed file " << from << " unexpectedly succeeded";
}

TEST(GoXSysUnix, UtimesNanoAt) {
    InTempDir tmp;
    std::string symlink = "symlink1";
    os::Remove(symlink);
    ASSERT_FALSE(os::Symlink("nonexisting", symlink));

    // Some filesystems only support microsecond resolution. Account for
    // that in Nsec.
    unix::Timespec ts[] = {
        {.Sec = 1111, .Nsec = 2000},
        {.Sec = 3333, .Nsec = 4000},
    };
    ASSERT_FALSE(unix::UtimesNanoAt(unix::AT_FDCWD_, symlink, ts, unix::AT_SYMLINK_NOFOLLOW_)) << "UtimesNanoAt";

    unix::Stat_t st;
    ASSERT_FALSE(unix::Lstat(symlink, &st)) << "Lstat";

    // Only check Mtim, Atim might not be supported by the underlying filesystem
    unix::Timespec expected = ts[1];
    if (st.Mtim.Nsec == 0) {
        // Some filesystems only support 1-second time stamp resolution
        // and will always set Nsec to 0.
        expected.Nsec = 0;
    }
    EXPECT_TRUE(st.Mtim == expected) << "UtimesNanoAt: wrong mtime: got " << st.Mtim.Sec << "." << st.Mtim.Nsec;
}

TEST(GoXSysUnix, IoctlIfreq) {
    auto [s, err] = unix::Socket(unix::AF_INET_, unix::SOCK_STREAM_, 0);
    ASSERT_FALSE(err) << "failed to open socket: " << err;

    auto [ifis, ierr] = net::Interfaces();
    ASSERT_FALSE(ierr) << "failed to get network interfaces: " << ierr;

    // Compare the network interface fetched from rtnetlink with the data from
    // the equivalent ioctl API.
    for (const auto& ifi : ifis) {
        auto [ifr, nerr] = unix::NewIfreq(ifi.Name.view());
        ASSERT_FALSE(nerr) << "failed to create ifreq for " << ifi.Name << ": " << nerr;

        ASSERT_FALSE(unix::IoctlIfreq(s, unix::SIOCGIFINDEX_, &ifr))
            << "failed to get interface index for " << ifi.Name;
        EXPECT_EQ(ifi.Index, int(ifr.Uint32())) << "unexpected interface index for " << ifi.Name;
        EXPECT_EQ(ifi.Name, ifr.Name()) << "unexpected interface name for index " << ifi.Index;

        // go++: SIOCGIFFLAGS's flags, as rtnetlink's.
        ASSERT_FALSE(unix::IoctlIfreq(s, unix::SIOCGIFFLAGS_, &ifr));
        EXPECT_EQ(bool(ifr.Uint16() & unix::IFF_UP_), bool(ifi.Flags & net::FlagUp)) << ifi.Name;
        EXPECT_EQ(bool(ifr.Uint16() & unix::IFF_LOOPBACK_), bool(ifi.Flags & net::FlagLoopback)) << ifi.Name;

        if (error e = unix::IoctlIfreq(s, unix::SIOCGIFADDR_, &ifr)) {
            // Interface may have no assigned IPv4 address.
            EXPECT_EQ(e, unix::EADDRNOTAVAIL_) << "failed to get IPv4 address for " << ifi.Name;
            continue;
        }
        auto [addr, aerr] = ifr.Inet4Addr();
        ASSERT_FALSE(aerr) << "failed to get ifreq IPv4 address: " << aerr;
        EXPECT_EQ(addr.size(), 4u);
    }
    unix::Close(s);
}

namespace {

// ifreqName is a hard-coded name for testIfreq.
constexpr std::string_view ifreqName = "eth0";

unix::Ifreq testIfreq() {
    auto [ifr, err] = unix::NewIfreq(ifreqName);
    EXPECT_FALSE(err) << "failed to create ifreq: " << err;
    return ifr;
}

using ifreqUnion = std::array<byte, 24>;

ifreqUnion raw(const unix::Ifreq& ifr) {
    ifreqUnion u;
    std::memcpy(u.data(), ifr.Ifru, u.size());
    return u;
}

}  // namespace

TEST(GoXSysUnix, NewIfreq) {
    // Interface name too long.
    auto [ifr, err] = unix::NewIfreq("abcdefghijklmnop");
    EXPECT_EQ(err, unix::EINVAL_) << "expected error EINVAL, but got: " << err;
}

TEST(GoXSysUnix, IfreqSize) {
    // Ensure Ifreq is the kernel's struct ifreq in size.
    EXPECT_EQ(sizeof(unix::Ifreq), 40u);
}

TEST(GoXSysUnix, IfreqName) {
    // Valid ifreq, expect the hard-coded testIfreq name.
    auto ifr = testIfreq();
    EXPECT_EQ(ifr.Name(), ifreqName);
}

TEST(GoXSysUnix, IfreqInet4Addr) {
    auto ifr = testIfreq();
    const byte in[] = {192, 0, 2, 1};
    ASSERT_FALSE(ifr.SetInet4Addr(in)) << "failed to set ifreq IPv4 address";

    // Store fixed offset data (AF_INET, IPv4 address) within underlying
    // sockaddr bytes. Everything else should be zeroed.
    ifreqUnion want{};
    want[4] = 192;
    want[5] = 0;
    want[6] = 2;
    want[7] = 1;
    want[0] = 0x02;
    want[1] = 0x00;
    EXPECT_EQ(raw(ifr), want) << "unexpected ifreq sockaddr bytes";

    auto [got, err] = ifr.Inet4Addr();
    ASSERT_FALSE(err) << "failed to get ifreq IPv4 address: " << err;
    EXPECT_TRUE(std::equal(got.begin(), got.end(), std::begin(in), std::end(in))) << "unexpected ifreq IPv4 address";

    // Invalid input, wrong length.
    const byte bad[] = {0xff};
    EXPECT_TRUE(ifr.SetInet4Addr(bad)) << "expected an error setting invalid IPv4 address, but none occurred";

    // Invalid output, AF_INET is only set by SetInet4Addr input.
    ifr.SetUint32(0xffffffff);
    EXPECT_TRUE(ifr.Inet4Addr().second) << "expected an error getting invalid IPv4 address, but none occurred";
}

TEST(GoXSysUnix, IfreqUint16) {
    auto ifr = testIfreq();
    constexpr uint16 in = 0x0102;
    ifr.SetUint16(in);

    // The layout of the bytes depends on the machine's endianness.
    ifreqUnion want{};
    want[0] = 0x02;
    want[1] = 0x01;
    EXPECT_EQ(raw(ifr), want) << "unexpected ifreq uint16 bytes";
    EXPECT_EQ(ifr.Uint16(), in) << "unexpected ifreq uint16";
}

TEST(GoXSysUnix, IfreqUint32) {
    auto ifr = testIfreq();
    constexpr uint32 in = 0x01020304;
    ifr.SetUint32(in);

    // The layout of the bytes depends on the machine's endianness.
    ifreqUnion want{};
    want[0] = 0x04;
    want[1] = 0x03;
    want[2] = 0x02;
    want[3] = 0x01;
    EXPECT_EQ(raw(ifr), want) << "unexpected ifreq uint32 bytes";
    EXPECT_EQ(ifr.Uint32(), in) << "unexpected ifreq uint32";
}

namespace {

constexpr const char* skipPrefix = "skip: ";

const bool helpersRegistered = [] {
    // TestPrctlRetInt's thread, a process here.
    go_helper::registerHelper("prctlretint", [](const std::vector<std::string>&) {
        if (error err = unix::Prctl(unix::PR_SET_NO_NEW_PRIVS_, 1, 0, 0, 0)) {
            fmt::Print("{}Prctl: {}", skipPrefix, err);
            os::Exit(0);
        }
        auto [v, err] = unix::PrctlRetInt(unix::PR_GET_NO_NEW_PRIVS_, 0, 0, 0, 0);
        if (err) {
            fmt::Print("failed to perform prctl: {}", err);
            os::Exit(1);
        }
        fmt::Print("{}", v);
        os::Exit(0);
    });

    // A seccomp filter that makes getppid fail with EPERM, on every thread.
    go_helper::registerHelper("seccomperrno", [](const std::vector<std::string>&) {
        if (error err = unix::Prctl(unix::PR_SET_NO_NEW_PRIVS_, 1, 0, 0, 0)) {
            fmt::Print("{}Prctl: {}", skipPrefix, err);
            os::Exit(0);
        }
        unix::SockFilter filter[] = {
            {unix::BPF_LD_ | unix::BPF_W_ | unix::BPF_ABS_, 0, 0, uint32(offsetof(unix::SeccompData, Nr))},
            {unix::BPF_JMP_ | unix::BPF_JEQ_ | unix::BPF_K_, 0, 1, uint32(SYS_getppid)},
            {unix::BPF_RET_ | unix::BPF_K_, 0, 0, unix::SECCOMP_RET_ERRNO_ | uint32(EPERM)},
            {unix::BPF_RET_ | unix::BPF_K_, 0, 0, unix::SECCOMP_RET_ALLOW_},
        };
        unix::SockFprog prog{.Len = uint16(std::size(filter)), .Filter = filter};
        auto [fd, err] = unix::SeccompSetModeFilter(unix::SECCOMP_FILTER_FLAG_TSYNC_, &prog);
        if (err) {
            fmt::Print("{}seccomp: {}", skipPrefix, err);
            os::Exit(0);
        }
        auto [r1, r2, serr] = unix::RawSyscall(SYS_getppid, 0, 0, 0);
        fmt::Print("{} {}", fd, serr == unix::EPERM_ ? "EPERM" : "not EPERM");
        os::Exit(0);
    });

    // A seccomp filter that sends getppid to a listener, which this
    // process answers on another thread.
    go_helper::registerHelper("seccompnotif", [](const std::vector<std::string>&) {
        if (error err = unix::Prctl(unix::PR_SET_NO_NEW_PRIVS_, 1, 0, 0, 0)) {
            fmt::Print("{}Prctl: {}", skipPrefix, err);
            os::Exit(0);
        }
        unix::SockFilter filter[] = {
            {unix::BPF_LD_ | unix::BPF_W_ | unix::BPF_ABS_, 0, 0, uint32(offsetof(unix::SeccompData, Nr))},
            {unix::BPF_JMP_ | unix::BPF_JEQ_ | unix::BPF_K_, 0, 1, uint32(SYS_getppid)},
            {unix::BPF_RET_ | unix::BPF_K_, 0, 0, unix::SECCOMP_RET_USER_NOTIF_},
            {unix::BPF_RET_ | unix::BPF_K_, 0, 0, unix::SECCOMP_RET_ALLOW_},
        };
        unix::SockFprog prog{.Len = uint16(std::size(filter)), .Filter = filter};
        auto [listener, err] = unix::SeccompSetModeFilter(
            unix::SECCOMP_FILTER_FLAG_NEW_LISTENER_ | unix::SECCOMP_FILTER_FLAG_TSYNC_ |
                unix::SECCOMP_FILTER_FLAG_TSYNC_ESRCH_,
            &prog);
        if (err) {
            fmt::Print("{}seccomp: {}", skipPrefix, err);
            os::Exit(0);
        }
        // The notification names the thread that made the call: the
        // fiber's thread, which it doesn't leave between Gettid and the call.
        auto result = make_chan<std::pair<int, uintptr>>(1);
        go([result] {
            int tid = unix::Gettid();
            auto [r1, r2, serr] = unix::Syscall(SYS_getppid, 0, 0, 0);
            result.send({tid, serr ? uintptr(0) : r1});
        });
        // The listener's flags: set where the kernel has them (Linux 6.6),
        // and a flag that no kernel has is refused.
        if (error ferr = unix::IoctlSeccompNotifSetFlags(listener, unix::SECCOMP_USER_NOTIF_FD_SYNC_WAKE_UP_); ferr && ferr != unix::EINVAL_) {
            fmt::Print("set flags: {}", ferr);
            os::Exit(1);
        }
        if (error ferr = unix::IoctlSeccompNotifSetFlags(listener, uintptr(1) << 40); ferr != unix::EINVAL_) {
            fmt::Print("set an unknown flag: {}", ferr);
            os::Exit(1);
        }
        unix::SeccompNotif req;
        if (error rerr = unix::IoctlSeccompNotifRecv(listener, &req)) {
            fmt::Print("recv: {}", rerr);
            os::Exit(1);
        }
        if (error verr = unix::IoctlSeccompNotifIDValid(listener, req.Id)) {
            fmt::Print("id valid: {}", verr);
            os::Exit(1);
        }
        unix::SeccompNotifResp resp{.Id = req.Id, .Val = 4242};
        if (error serr = unix::IoctlSeccompNotifSend(listener, &resp)) {
            fmt::Print("send: {}", serr);
            os::Exit(1);
        }
        auto [tid, r] = result.recv();
        fmt::Print("nr={} pid={} result={}", req.Data.Nr == SYS_getppid ? "getppid" : "other",
                   int(req.Pid) == tid ? "caller" : "other", r);
        os::Exit(0);
    });

    // Setns into this process's own UTS namespace, as root of a new user
    // namespace.
    go_helper::registerHelper("setns", [](const std::vector<std::string>&) {
        auto [f, err] = os::Open("/proc/self/ns/uts");
        if (err) {
            fmt::Print("{}{}", skipPrefix, err);
            os::Exit(0);
        }
        error serr = unix::Setns(int(f->Fd()), unix::CLONE_NEWUTS_);
        fmt::Print("{}", serr ? str(serr.Error()) : std::string("ok"));
        os::Exit(0);
    });
    return true;
}();

// Runs a helper, skipping the test if it said so.
std::string runHelper(const std::string& name, std::optional<syscall::SysProcAttr> sys = std::nullopt) {
    auto cmd = helperCommand(name);
    cmd->SysProcAttr = sys;
    auto [o, err] = cmd->CombinedOutput();
    std::string s = out(o);
    if (err) ADD_FAILURE() << name << ": " << err << ": " << s;
    return s;
}

}  // namespace

TEST(GoXSysUnix, PrctlRetInt) {
    std::string s = runHelper("prctlretint");
    if (s.starts_with(skipPrefix)) GTEST_SKIP() << s;
    EXPECT_EQ(s, "1") << "unexpected return from prctl";
}

TEST(GoXSysUnix, SchedSetaffinity) {
    constexpr int maxcpus = 1024;  // _CPU_SETSIZE
    unix::CPUSet newMask;
    newMask.Fill();
    EXPECT_EQ(newMask.Count(), maxcpus) << "Fill";
    newMask.Zero();
    EXPECT_EQ(newMask.Count(), 0) << "CpuZero: didn't zero CPU set";
    int cpu = 1;
    newMask.Set(cpu);
    EXPECT_TRUE(newMask.Count() == 1 && newMask.IsSet(cpu)) << "CpuSet: didn't set CPU " << cpu;
    cpu = 5;
    newMask.Set(cpu);
    EXPECT_TRUE(newMask.Count() == 2 && newMask.IsSet(cpu)) << "CpuSet: didn't set CPU " << cpu;
    newMask.Clear(cpu);
    EXPECT_TRUE(newMask.Count() == 1 && !newMask.IsSet(cpu)) << "CpuClr: didn't clear CPU " << cpu;

    // The calls below don't park, so the fiber stays on its thread (Go
    // locks it with runtime.LockOSThread).
    unix::CPUSet oldMask;
    ASSERT_FALSE(unix::SchedGetaffinity(0, &oldMask)) << "SchedGetaffinity";

    if (runtime::NumCPU() < 2) GTEST_SKIP() << "skipping setaffinity tests on single CPU system";

    // On a system like ppc64x where some cores can be disabled using ppc64_cpu,
    // setaffinity should only be called with enabled cores. The valid cores
    // are found from the oldMask, but if none are found then the setaffinity
    // tests are skipped. Issue #27875.
    cpu = 1;
    if (!oldMask.IsSet(cpu)) {
        newMask.Zero();
        for (int i = 0; i < maxcpus; ++i) {
            if (oldMask.IsSet(i)) {
                newMask.Set(i);
                break;
            }
        }
        if (newMask.Count() == 0) GTEST_SKIP() << "skipping setaffinity tests if CPU not available";
    }

    error serr = unix::SchedSetaffinity(0, &newMask);
    unix::CPUSet gotMask;
    error gerr = unix::SchedGetaffinity(0, &gotMask);
    // Restore old mask so it doesn't affect successive tests.
    ASSERT_FALSE(unix::SchedSetaffinity(0, &oldMask)) << "SchedSetaffinity";
    ASSERT_FALSE(serr) << "SchedSetaffinity: " << serr;
    ASSERT_FALSE(gerr) << "SchedGetaffinity: " << gerr;
    EXPECT_TRUE(gotMask == newMask) << "SchedSetaffinity: returned affinity mask does not match set affinity mask";
}

TEST(GoXSysUnix, Statx) {
    unix::Statx_t stx;
    if (error err = unix::Statx(unix::AT_FDCWD_, ".", 0, 0, &stx)) {
        if (err == unix::ENOSYS_ || err == unix::EPERM_) GTEST_SKIP() << "statx syscall is not available";
        FAIL() << "Statx: " << err;
    }

    InTempDir tmp;
    touch("file1");

    unix::Stat_t st;
    ASSERT_FALSE(unix::Stat("file1", &st)) << "Stat";

    int flags = unix::AT_STATX_SYNC_AS_STAT_;
    ASSERT_FALSE(unix::Statx(unix::AT_FDCWD_, "file1", flags, unix::STATX_ALL_, &stx)) << "Statx";
    EXPECT_EQ(uint32(stx.Mode), st.Mode) << "Statx: returned stat mode does not match Stat";

    unix::StatxTimestamp ctime{.Sec = st.Ctim.Sec, .Nsec = uint32(st.Ctim.Nsec)};
    unix::StatxTimestamp mtime{.Sec = st.Mtim.Sec, .Nsec = uint32(st.Mtim.Nsec)};
    EXPECT_TRUE(stx.Ctime == ctime) << "Statx: returned stat ctime does not match Stat";
    EXPECT_TRUE(stx.Mtime == mtime) << "Statx: returned stat mtime does not match Stat";

    ASSERT_FALSE(os::Symlink("file1", "symlink1"));
    ASSERT_FALSE(unix::Lstat("symlink1", &st)) << "Lstat";

    ASSERT_FALSE(unix::Statx(unix::AT_FDCWD_, "symlink1", flags, unix::STATX_BASIC_STATS_, &stx)) << "Statx";
    // follow symlink, expect a regulat file
    EXPECT_NE(stx.Mode & unix::S_IFREG_, 0u) << "Statx: didn't follow symlink";

    ASSERT_FALSE(unix::Statx(unix::AT_FDCWD_, "symlink1", flags | unix::AT_SYMLINK_NOFOLLOW_, unix::STATX_ALL_, &stx))
        << "Statx";
    // follow symlink, expect a symlink
    EXPECT_NE(stx.Mode & unix::S_IFLNK_, 0u) << "Statx: unexpectedly followed symlink";
    EXPECT_EQ(uint32(stx.Mode), st.Mode) << "Statx: returned stat mode does not match Lstat";

    ctime = {.Sec = st.Ctim.Sec, .Nsec = uint32(st.Ctim.Nsec)};
    mtime = {.Sec = st.Mtim.Sec, .Nsec = uint32(st.Mtim.Nsec)};
    EXPECT_TRUE(stx.Ctime == ctime) << "Statx: returned stat ctime does not match Lstat";
    EXPECT_TRUE(stx.Mtime == mtime) << "Statx: returned stat mtime does not match Lstat";

    // go++: the mount ID, which Jolt's sandbox reads.
    ASSERT_FALSE(unix::Statx(unix::AT_FDCWD_, "file1", 0, unix::STATX_MNT_ID_, &stx));
    if (stx.Mask & unix::STATX_MNT_ID_) {
        EXPECT_NE(stx.Mnt_id, 0u);
    }
}

TEST(GoXSysUnix, Faccessat) {
    InTempDir tmp;
    touch("file1");

    EXPECT_FALSE(unix::Faccessat(unix::AT_FDCWD_, "file1", unix::R_OK_, 0)) << "Faccessat: unexpected error";
    EXPECT_EQ(unix::Faccessat(unix::AT_FDCWD_, "file1", unix::R_OK_, 2), unix::EINVAL_)
        << "Faccessat: unexpected error, want EINVAL";
    EXPECT_FALSE(unix::Faccessat(unix::AT_FDCWD_, "file1", unix::R_OK_, unix::AT_EACCESS_))
        << "Faccessat: unexpected error";

    ASSERT_FALSE(os::Symlink("file1", "symlink1"));
    EXPECT_FALSE(unix::Faccessat(unix::AT_FDCWD_, "symlink1", unix::R_OK_, unix::AT_SYMLINK_NOFOLLOW_))
        << "Faccessat SYMLINK_NOFOLLOW: unexpected error";

    // We can't really test AT_SYMLINK_NOFOLLOW, because there
    // doesn't seem to be any way to change the mode of a symlink.
    // We don't test AT_EACCESS because such tests are only
    // meaningful if run as root.

    EXPECT_FALSE(unix::Fchmodat(unix::AT_FDCWD_, "file1", 0, 0)) << "Fchmodat: unexpected error";
    EXPECT_FALSE(unix::Faccessat(unix::AT_FDCWD_, "file1", unix::F_OK_, unix::AT_SYMLINK_NOFOLLOW_))
        << "Faccessat: unexpected error";

    error err = unix::Faccessat(unix::AT_FDCWD_, "file1", unix::R_OK_, unix::AT_SYMLINK_NOFOLLOW_);
    if (err != unix::EACCES_ && unix::Getuid() != 0) ADD_FAILURE() << "Faccessat: unexpected error: " << err << ", want EACCES";
}

// go++: Fadvise, Prlimit and FcntlInt.
TEST(XSysUnix, FadvisePrlimitFcntl) {
    NewFile f;
    ASSERT_FALSE(f->WriteString("hello").second);
    int fd = int(f->Fd());
    EXPECT_FALSE(unix::Fadvise(fd, 0, 0, unix::FADV_DONTNEED_));
    EXPECT_FALSE(unix::Fadvise(fd, 0, 0, unix::FADV_SEQUENTIAL_));
    EXPECT_EQ(unix::Fadvise(-1, 0, 0, unix::FADV_DONTNEED_), unix::EBADF_);

    unix::Rlimit lim, got;
    ASSERT_FALSE(unix::Prlimit(0, unix::RLIMIT_NOFILE_, nullptr, &lim));
    ASSERT_FALSE(unix::Getrlimit(unix::RLIMIT_NOFILE_, &got));
    EXPECT_TRUE(lim == got);

    auto [fl, err] = unix::FcntlInt(uintptr(fd), unix::F_GETFD_, 0);
    ASSERT_FALSE(err) << err;
    EXPECT_NE(fl & unix::FD_CLOEXEC_, 0) << "os makes its descriptors close-on-exec";
}

// go++: inotify reports reads, writes and a removed watch; reads through
// io_uring too, as os's are where its fiber has others to run.
TEST(XSysUnix, Inotify) {
    InTempDir tmp;
    touch("watched");
    auto [in, err] = unix::InotifyInit1(unix::IN_CLOEXEC_ | unix::IN_NONBLOCK_);
    ASSERT_FALSE(err) << err;
    // The events read so far, by mask, and the watch descriptors they name.
    auto events = [fd = in] {
        std::vector<unix::InotifyEvent> out;
        std::array<byte, 4096> buf;
        for (;;) {
            auto [n, rerr] = unix::Read(fd, buf);
            if (rerr == unix::EAGAIN_) return out;
            if (rerr) {
                ADD_FAILURE() << rerr;
                return out;
            }
            for (int k = 0; k + unix::SizeofInotifyEvent <= n;) {
                unix::InotifyEvent e;
                std::memcpy(&e, buf.data() + k, sizeof e);
                out.push_back(e);
                k += unix::SizeofInotifyEvent + int(e.Len);
            }
        }
    };
    auto [wd, werr] = unix::InotifyAddWatch(in, "watched", unix::IN_ACCESS_ | unix::IN_MODIFY_);
    ASSERT_FALSE(werr) << werr;
    auto [again, aerr] = unix::InotifyAddWatch(in, "watched", unix::IN_ACCESS_ | unix::IN_MODIFY_);
    ASSERT_FALSE(aerr) << aerr;
    EXPECT_EQ(again, wd) << "the same file has the same watch";
    EXPECT_TRUE(events().empty());

    ASSERT_FALSE(os::WriteFile("watched", std::string_view("hello"), 0644));
    auto written = events();
    ASSERT_FALSE(written.empty());
    EXPECT_EQ(written[0].Wd, wd);
    EXPECT_NE(written[0].Mask & unix::IN_MODIFY_, 0u);

    // Read by another fiber's os::ReadFile, while this one waits for it.
    auto done = make_chan<std::string>();
    go([done] {
        auto [data, rerr] = os::ReadFile("watched");
        done.send(rerr ? std::string() : std::string(asStringView(data)));
    });
    EXPECT_EQ(done.recv(), "hello");
    bool accessed = false;
    for (const auto& e : events()) accessed = accessed || (e.Wd == wd && (e.Mask & unix::IN_ACCESS_));
    EXPECT_TRUE(accessed) << "a read is an IN_ACCESS";

    auto [r, rmerr] = unix::InotifyRmWatch(in, uint32(wd));
    EXPECT_FALSE(rmerr) << rmerr;
    EXPECT_EQ(r, 0);
    auto removed = events();
    ASSERT_EQ(removed.size(), 1u);
    EXPECT_NE(removed[0].Mask & unix::IN_IGNORED_, 0u);
    EXPECT_EQ(unix::InotifyRmWatch(in, uint32(wd)).second, unix::EINVAL_);

    EXPECT_EQ(unix::InotifyAddWatch(in, "missing", unix::IN_ACCESS_).second, unix::ENOENT_);
    EXPECT_FALSE(unix::Close(in));

    auto [plain, perr] = unix::InotifyInit();
    ASSERT_FALSE(perr) << perr;
    EXPECT_GE(plain, 0);
    EXPECT_FALSE(unix::Close(plain));
}

// go++: CloseRange marks descriptors close-on-exec, or closes them, from
// first to last and no others. The range holds only the test's own
// descriptors: whatever lies between a pipe's two ends is anyone's, such
// as the runtime's io_uring rings, which a range over it closed under the
// runtime (io_uring_submit then failed with EBADF or EOPNOTSUPP in a
// later test).
TEST(XSysUnix, CloseRange) {
    int p[2];
    ASSERT_FALSE(unix::Pipe(p));
    // Copies of the pipe's ends at lo and lo + 1, and a third descriptor
    // just past them, which the range leaves alone; none close-on-exec.
    // F_DUPFD takes the lowest free descriptor from its argument up and
    // closes none; if another thread took one of these meanwhile, the
    // test tries higher up.
    int lo = -1, d[3] = {-1, -1, -1};
    for (int base = 256; base < 768; base += 32) {
        bool adjacent = true;
        for (int k = 0; k < 3 && adjacent; k++) {
            auto [fd, err] = unix::FcntlInt(uintptr(p[k % 2]), unix::F_DUPFD_, k == 0 ? base : d[0] + k);
            ASSERT_FALSE(err) << err;
            d[k] = fd;
            adjacent = fd == d[0] + k;
        }
        if (adjacent) {
            lo = d[0];
            break;
        }
        for (int& fd : d) {
            if (fd >= 0) unix::Close(fd);
            fd = -1;
        }
    }
    unix::Close(p[0]);
    unix::Close(p[1]);
    ASSERT_GE(lo, 0) << "no three adjacent free descriptors";
    int hi = lo + 1, past = d[2];

    if (error err = unix::CloseRange(uintptr(lo), uintptr(hi), unix::CLOSE_RANGE_CLOEXEC_)) {
        for (int fd : d) unix::Close(fd);
        if (err == unix::ENOSYS_ || err == unix::EINVAL_) GTEST_SKIP() << "close_range: " << err;
        FAIL() << err;
    }
    for (int fd : {lo, hi}) {
        auto [fl, err] = unix::FcntlInt(uintptr(fd), unix::F_GETFD_, 0);
        ASSERT_FALSE(err) << err;
        EXPECT_NE(fl & unix::FD_CLOEXEC_, 0);
    }
    auto [pastfl, perr] = unix::FcntlInt(uintptr(past), unix::F_GETFD_, 0);
    ASSERT_FALSE(perr) << perr;
    EXPECT_EQ(pastfl & unix::FD_CLOEXEC_, 0);
    ASSERT_FALSE(unix::CloseRange(uintptr(lo), uintptr(hi), 0));
    for (int fd : {lo, hi}) EXPECT_EQ(unix::FcntlInt(uintptr(fd), unix::F_GETFD_, 0).second, unix::EBADF_) << fd;
    // The descriptor past the range is still open.
    EXPECT_FALSE(unix::FcntlInt(uintptr(past), unix::F_GETFD_, 0).second);
    EXPECT_FALSE(unix::Close(past));
}

// go++: PidfdOpen and PidfdGetfd copy a descriptor of a process.
TEST(XSysUnix, Pidfd) {
    auto [pidfd, err] = unix::PidfdOpen(os::Getpid(), 0);
    if (err == unix::ENOSYS_) GTEST_SKIP() << "no pidfd_open";
    ASSERT_FALSE(err) << err;
    NewFile f;
    auto [fd, gerr] = unix::PidfdGetfd(pidfd, int(f->Fd()), 0);
    if (gerr == unix::ENOSYS_ || gerr == unix::EPERM_) {
        unix::Close(pidfd);
        GTEST_SKIP() << "pidfd_getfd: " << gerr;
    }
    ASSERT_FALSE(gerr) << gerr;
    unix::Stat_t a, b;
    ASSERT_FALSE(unix::Fstat(fd, &a));
    ASSERT_FALSE(unix::Fstat(int(f->Fd()), &b));
    EXPECT_EQ(a.Ino, b.Ino);
    EXPECT_GT(unix::Gettid(), 0);
    unix::Close(fd);
    unix::Close(pidfd);
}

// go++: the terminal ioctls, on a pseudo-terminal.
TEST(XSysUnix, IoctlTermiosWinsize) {
    auto [ptmx, tty, err] = pty::Open();
    ASSERT_FALSE(err) << err;
    int fd = int(tty->Fd());

    auto [t, terr] = unix::IoctlGetTermios(fd, unix::TCGETS_);
    ASSERT_FALSE(terr) << terr;
    EXPECT_NE(t.Lflag & unix::ICANON_, 0u);
    t.Lflag &= ~unix::ECHO_;
    ASSERT_FALSE(unix::IoctlSetTermios(fd, unix::TCSETS_, &t));
    auto [t2, t2err] = unix::IoctlGetTermios(fd, unix::TCGETS_);
    ASSERT_FALSE(t2err);
    EXPECT_EQ(t2.Lflag & unix::ECHO_, 0u);

    unix::Winsize ws{.Row = 40, .Col = 132};
    ASSERT_FALSE(unix::IoctlSetWinsize(fd, unix::TIOCSWINSZ_, &ws));
    auto [w, werr] = unix::IoctlGetWinsize(fd, unix::TIOCGWINSZ_);
    ASSERT_FALSE(werr) << werr;
    EXPECT_TRUE(w == ws);

    auto [n, ierr] = unix::IoctlGetInt(fd, unix::TIOCINQ_);
    ASSERT_FALSE(ierr) << ierr;
    EXPECT_EQ(n, 0);

    // Not a terminal.
    NewFile f;
    EXPECT_EQ(unix::IoctlGetTermios(int(f->Fd()), unix::TCGETS_).second, unix::ENOTTY_);
    tty->Close();
    ptmx->Close();
}

// go++: Poll sees a pipe become readable.
TEST(XSysUnix, PollReadable) {
    int p[2];
    ASSERT_FALSE(unix::Pipe2(p, unix::O_CLOEXEC_));
    go([w = p[1]] {
        time::Sleep(20 * time::Millisecond);
        unix::Write(w, as_bytes(std::string_view("x")));
    });
    unix::PollFd fds[] = {{.Fd = p[0], .Events = unix::POLLIN_}};
    auto [n, err] = unix::Poll(fds, -1);
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(n, 1);
    EXPECT_NE(fds[0].Revents & unix::POLLIN_, 0);
    unix::Close(p[0]);
    unix::Close(p[1]);
}

// go++: seccomp's sizes are the structs'.
TEST(XSysUnix, SeccompGetNotifSizes) {
    unix::SeccompNotifSizes sizes;
    if (error err = unix::SeccompGetNotifSizes(&sizes)) GTEST_SKIP() << "seccomp: " << err;
    EXPECT_EQ(sizes.Seccomp_notif, sizeof(unix::SeccompNotif));
    EXPECT_EQ(sizes.Seccomp_notif_resp, sizeof(unix::SeccompNotifResp));
    EXPECT_EQ(sizes.Seccomp_data, sizeof(unix::SeccompData));
}

// go++: a seccomp filter's SECCOMP_RET_ERRNO_.
TEST(XSysUnix, SeccompFilter) {
    std::string s = runHelper("seccomperrno");
    if (s.starts_with(skipPrefix)) GTEST_SKIP() << s;
    EXPECT_EQ(s, "0 EPERM");
}

// go++: seccomp user notification: the listener receives the call and
// answers it.
TEST(XSysUnix, SeccompUserNotif) {
    std::string s = runHelper("seccompnotif");
    if (s.starts_with(skipPrefix)) GTEST_SKIP() << s;
    EXPECT_EQ(s, "nr=getppid pid=caller result=4242");
}

// go++: Setns joins a namespace, here as root of a new user namespace.
TEST(XSysUnix, Setns) {
    syscall::SysProcAttr sys;
    sys.Cloneflags = syscall::CLONE_NEWUSER_ | syscall::CLONE_NEWUTS_;
    sys.UidMappings = {{0, os::Getuid(), 1}};
    sys.GidMappings = {{0, os::Getgid(), 1}};
    auto cmd = helperCommand("setns");
    cmd->SysProcAttr = sys;
    auto [o, err] = cmd->CombinedOutput();
    if (err) GTEST_SKIP() << "user namespaces: " << err << ": " << out(o);
    std::string s = out(o);
    if (s.starts_with(skipPrefix)) GTEST_SKIP() << s;
    EXPECT_EQ(s, "ok");
}

TEST(GoXSysUnix, Openat2) {
    unix::OpenHow how{.Flags = uint64(unix::O_RDONLY_)};
    auto [fd, err] = unix::Openat2(unix::AT_FDCWD_, ".", &how);
    if (err) {
        if (err == unix::ENOSYS_ || err == unix::EPERM_) GTEST_SKIP() << "openat2: " << err << " (old kernel? need Linux >= 5.6)";
        FAIL() << "openat2: " << err;
    }
    ASSERT_FALSE(unix::Close(fd)) << "close";

    // prepare
    TempDir tempDir;
    std::string subdir = join(tempDir, "dir");
    ASSERT_FALSE(os::Mkdir(subdir, 0755));
    std::string symlink = join(subdir, "symlink");
    ASSERT_FALSE(os::Symlink("../", symlink));

    auto [dirfd, oerr] = unix::Open(subdir, unix::O_RDONLY_, 0);
    ASSERT_FALSE(oerr) << "open(" << subdir << "): " << oerr;

    // openat2 with no extra flags -- should succeed
    std::tie(fd, err) = unix::Openat2(dirfd, "symlink", &how);
    EXPECT_FALSE(err) << "Openat2 should succeed, got " << err;
    ASSERT_FALSE(unix::Close(fd)) << "close";

    // open with RESOLVE_BENEATH, should result in EXDEV
    how.Resolve = unix::RESOLVE_BENEATH_;
    std::tie(fd, err) = unix::Openat2(dirfd, "symlink", &how);
    if (!err) unix::Close(fd);
    EXPECT_EQ(err, unix::EXDEV_) << "Openat2 should fail with EXDEV, got " << err;
    unix::Close(dirfd);
}

// go++: with RESOLVE_IN_ROOT_, an absolute symbolic link resolves in the
// directory given as the root.
TEST(XSysUnix, Openat2InRoot) {
    TempDir root;
    ASSERT_FALSE(os::MkdirAll(join(root, "etc"), 0755));
    ASSERT_FALSE(os::WriteFile(join(root, "etc/inside"), std::string_view("in"), 0644));
    ASSERT_FALSE(os::Symlink("/etc/inside", join(root, "link")));
    auto [rootfd, oerr] = unix::Open(std::string(root), unix::O_PATH_ | unix::O_CLOEXEC_, 0);
    ASSERT_FALSE(oerr) << oerr;
    unix::OpenHow how{.Flags = uint64(unix::O_RDONLY_ | unix::O_CLOEXEC_), .Resolve = unix::RESOLVE_IN_ROOT_};
    auto [fd, err] = unix::Openat2(rootfd, "/link", &how);
    if (err == unix::ENOSYS_ || err == unix::EPERM_) GTEST_SKIP() << "openat2: " << err;
    ASSERT_FALSE(err) << err;
    byte b[8]{};
    auto [n, rerr] = unix::Read(fd, b);
    EXPECT_EQ(std::string(reinterpret_cast<const char*>(b), std::size_t(n)), "in");
    unix::Close(fd);
    // And "..", however many, stays in it.
    std::tie(fd, err) = unix::Openat2(rootfd, "../../../../etc/inside", &how);
    EXPECT_FALSE(err) << err;
    if (!err) unix::Close(fd);
    unix::Close(rootfd);
}

// go++: ProcessVMReadv reads this process's own memory, and stops at an
// address that isn't mapped.
TEST(XSysUnix, ProcessVMReadv) {
    std::string src = "hello, process_vm_readv";
    std::array<byte, 64> dst{};
    unix::Iovec local[] = {{.Base = dst.data(), .Len = dst.size()}};
    unix::RemoteIovec remote[] = {{.Base = reinterpret_cast<uintptr>(src.data()), .Len = int(src.size())}};
    auto [n, err] = unix::ProcessVMReadv(unix::Getpid(), local, remote, 0);
    if (err == unix::ENOSYS_ || err == unix::EPERM_) GTEST_SKIP() << "process_vm_readv: " << err;
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(n, int(src.size()));
    EXPECT_EQ(std::string(reinterpret_cast<const char*>(dst.data()), std::size_t(n)), src);

    unix::RemoteIovec bad[] = {{.Base = 8, .Len = 8}};
    auto [n2, err2] = unix::ProcessVMReadv(unix::Getpid(), local, bad, 0);
    EXPECT_EQ(err2, syscall::errnoError(EFAULT)) << n2;
}

// go++: a datagram sent with Sendto to a socket bound with Bind comes in
// through Recvfrom, with the sender's address.
TEST(XSysUnix, BindSendtoRecvfrom) {
    auto [r, err] = unix::Socket(unix::AF_INET_, unix::SOCK_DGRAM_ | unix::SOCK_CLOEXEC_, 0);
    ASSERT_FALSE(err) << err;
    unix::SockaddrInet4 at;
    at.Addr = {127, 0, 0, 1};
    // A port of its own: go++'s syscall has no Getsockname to ask for the
    // one the kernel would choose.
    error berr;
    for (int i = 0; i < 100; i++) {
        at.Port = 20000 + (unix::Getpid() + i * 7919) % 30000;
        if (!(berr = unix::Bind(r, at))) break;
    }
    ASSERT_FALSE(berr) << berr;
    auto [w, werr] = unix::Socket(unix::AF_INET_, unix::SOCK_DGRAM_ | unix::SOCK_CLOEXEC_, 0);
    ASSERT_FALSE(werr) << werr;
    ASSERT_FALSE(unix::Sendto(w, as_bytes(std::string_view("ping")), 0, at));
    byte buf[16]{};
    auto [n, from, rerr] = unix::Recvfrom(r, buf, 0);
    ASSERT_FALSE(rerr) << rerr;
    EXPECT_EQ(std::string(reinterpret_cast<const char*>(buf), std::size_t(n)), "ping");
    auto* in4 = dynamic_cast<unix::SockaddrInet4*>(from.get());
    ASSERT_TRUE(in4);
    EXPECT_EQ(in4->Addr, (std::array<byte, 4>{127, 0, 0, 1}));
    EXPECT_NE(in4->Port, 0);
    // An address that isn't one: a port out of range.
    unix::SockaddrInet4 bad;
    bad.Port = 70000;
    EXPECT_EQ(unix::Sendto(w, as_bytes(std::string_view("x")), 0, bad), unix::EINVAL_);
    unix::Close(r);
    unix::Close(w);
}

namespace {

// Whether err is how FICLONE_ says the file system can't clone: tmpfs and
// ext4 can't, Btrfs and XFS can.
bool cloneUnsupported(const error& err) {
    return err == unix::EOPNOTSUPP_ || err == unix::EXDEV_ || err == unix::EINVAL_ || err == unix::ENOTTY_;
}

std::string readAll(const std::string& p) {
    auto [b, err] = os::ReadFile(p);
    return err ? std::string() : out(b);
}

}  // namespace

// go++: IoctlFileClone makes a file share another's blocks where the file
// system can (a reflink), and says it can't elsewhere, leaving the file as
// it was; the clone is a file of its own, which a write doesn't share.
TEST(XSysUnix, IoctlFileClone) {
    TempDir dir;
    const std::string src = join(dir, "src"), dst = join(dir, "dst");
    ASSERT_FALSE(os::WriteFile(src, as_bytes(std::string_view("cloned content\n")), 0644));
    auto [in, err] = os::Open(src);
    ASSERT_FALSE(err) << err;
    auto [outf, cerr] = os::Create(dst);
    ASSERT_FALSE(cerr) << cerr;
    error ferr = unix::IoctlFileClone(int(outf->Fd()), int(in->Fd()));
    ASSERT_FALSE(outf->Close());
    ASSERT_FALSE(in->Close());
    if (ferr) {
        EXPECT_TRUE(cloneUnsupported(ferr)) << ferr;
        EXPECT_EQ(readAll(dst), "");
        GTEST_SKIP() << dir.path() << "'s file system can't clone files: " << ferr;
    }
    EXPECT_EQ(readAll(dst), "cloned content\n");
    ASSERT_FALSE(os::WriteFile(dst, as_bytes(std::string_view("changed\n")), 0644));
    EXPECT_EQ(readAll(src), "cloned content\n");
}

// go++: IoctlFileClone and IoctlFileCloneRange on a descriptor that isn't
// open fail with EBADF, and a range of a file onto itself fails, as an
// overlap where the file system clones and as unsupported where it can't.
TEST(XSysUnix, IoctlFileCloneErrors) {
    EXPECT_EQ(unix::IoctlFileClone(-1, -1), unix::EBADF_);
    TempDir dir;
    const std::string p = join(dir, "f");
    ASSERT_FALSE(os::WriteFile(p, as_bytes(std::string_view("x")), 0644));
    auto [f, err] = os::OpenFile(p, os::O_RDWR_, 0);
    ASSERT_FALSE(err) << err;
    unix::FileCloneRange r;
    r.Src_fd = -1;
    EXPECT_EQ(unix::IoctlFileCloneRange(int(f->Fd()), &r), unix::EBADF_);
    r.Src_fd = int64(f->Fd());
    error same = unix::IoctlFileCloneRange(int(f->Fd()), &r);
    EXPECT_TRUE(same && cloneUnsupported(same)) << same;
    ASSERT_FALSE(f->Close());
}

TEST(XSysUnix, Xattrs) {
    TempDir tempDir;
    std::string f = join(tempDir, "f");
    ASSERT_FALSE(os::WriteFile(f, std::string_view("x"), 0644));
    if (error err = unix::Lsetxattr(f, "user.gopp.test", as_bytes(std::string_view("y")), 0)) {
        if (err == unix::ENOTSUP_ || err == unix::EOPNOTSUPP_) GTEST_SKIP() << "user xattrs aren't supported here: " << err;
        FAIL() << "lsetxattr: " << err;
    }
    auto [size, serr] = unix::Lgetxattr(f, "user.gopp.test", {});
    ASSERT_FALSE(serr) << serr;
    EXPECT_EQ(size, 1);
    std::array<byte, 16> buf{};
    auto [n, gerr] = unix::Lgetxattr(f, "user.gopp.test", buf);
    ASSERT_FALSE(gerr) << gerr;
    ASSERT_EQ(n, 1);
    EXPECT_EQ(static_cast<char>(buf[0]), 'y');
    auto [m, merr] = unix::Lgetxattr(f, "user.gopp.missing", buf);
    EXPECT_EQ(m, -1);
    const auto* e = errors::As<syscall::Errno>(merr);
    ASSERT_NE(e, nullptr);
    EXPECT_EQ(e->Code, 61);  // ENODATA
}
