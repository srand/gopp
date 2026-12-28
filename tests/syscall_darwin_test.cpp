// go++'s own tests of the syscall package on macOS, and of what os does
// there in its own way: go_syscall_linux_test.cpp's, on macOS' calls and
// structures.
#if defined(__APPLE__)

#include "go_os_test_util.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstring>

using namespace os_test;

TEST(Syscall, Gettimeofday) {
    syscall::Timeval tv;
    ASSERT_FALSE(syscall::Gettimeofday(&tv));
    ASSERT_FALSE(tv.Sec == 0 && tv.Usec == 0) << "Sec and Usec both zero";
}

// Stat, Lstat and Fstat, and os's FileInfo.Sys(), which is a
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
    EXPECT_GT(st.Ctimespec.Nano(), 0);
    EXPECT_GT(st.Birthtimespec.Nano(), 0);
    EXPECT_GT(st.Blksize, 0);

    auto [fi, err] = os::Stat("file1");
    ASSERT_FALSE(err) << err;
    auto* sys = static_cast<const syscall::Stat_t*>(fi->Sys());
    ASSERT_NE(sys, nullptr);
    EXPECT_EQ(sys->Ino, st.Ino);
    EXPECT_EQ(sys->Dev, st.Dev);
    EXPECT_EQ(sys->Size, st.Size);
    EXPECT_TRUE(sys->Mtimespec == st.Mtimespec);
    EXPECT_TRUE(sys->Ctimespec == st.Ctimespec);
    EXPECT_EQ(fi->ModTime().UnixNano(), st.Mtimespec.Nano());

    syscall::Stat_t lst;
    ASSERT_FALSE(syscall::Lstat("symlink1", &lst));
    EXPECT_EQ(lst.Mode & syscall::S_IFMT_, syscall::S_IFLNK_);

    auto [f, oerr] = os::Open("file1");
    ASSERT_FALSE(oerr) << oerr;
    syscall::Stat_t fst;
    ASSERT_FALSE(syscall::Fstat(int(f->Fd()), &fst));
    EXPECT_EQ(fst.Ino, st.Ino);
    f->Close();

    EXPECT_EQ(syscall::Stat("nonexistent", &st), syscall::ENOENT_);
    EXPECT_EQ(syscall::Stat(std::string_view("a\0b", 3), &st), syscall::EINVAL_);
}

TEST(Syscall, Statfs) {
    syscall::Statfs_t s;
    ASSERT_FALSE(syscall::Statfs("/", &s));
    EXPECT_GT(s.Bsize, 0u);
    EXPECT_GT(s.Blocks, 0u);
    EXPECT_LE(s.Bavail, s.Blocks);
    EXPECT_STREQ(reinterpret_cast<const char*>(s.Mntonname), "/");
    EXPECT_STRNE(reinterpret_cast<const char*>(s.Fstypename), "");
    EXPECT_NE(s.Flags & MNT_ROOTFS, 0u);

    auto [f, err] = os::Open("/");
    ASSERT_FALSE(err) << err;
    syscall::Statfs_t fs;
    ASSERT_FALSE(syscall::Fstatfs(int(f->Fd()), &fs));
    EXPECT_EQ(fs.Type, s.Type);
    EXPECT_EQ(fs.Blocks, s.Blocks);
    f->Close();
    EXPECT_EQ(syscall::Statfs("/nonexistent", &s), syscall::ENOENT_);
}

// A lock held through one open file description makes another's LOCK_NB_
// fail, and a waiting lock waits, without holding up other fibers.
TEST(Syscall, Flock) {
    NewFile f;
    auto [g, err] = os::OpenFile(f->Name().view(), os::O_RDWR_, 0);
    ASSERT_FALSE(err) << err;
    int a = int(f->Fd()), b = int(g->Fd());

    ASSERT_FALSE(syscall::Flock(a, syscall::LOCK_EX_));
    EXPECT_EQ(syscall::Flock(b, syscall::LOCK_EX_ | syscall::LOCK_NB_), syscall::EAGAIN_);

    auto locked = make_chan<error>(1);
    go([b, locked] { locked.send(syscall::Flock(b, syscall::LOCK_EX_)); });
    time::Sleep(20 * time::Millisecond);
    bool early = false;
    select(recv(locked, [&](error) { early = true; }), defaultCase([] {}));
    EXPECT_FALSE(early) << "Flock didn't wait";
    ASSERT_FALSE(syscall::Flock(a, syscall::LOCK_UN_));
    EXPECT_FALSE(locked.recv());
    ASSERT_FALSE(syscall::Flock(b, syscall::LOCK_UN_));
    g->Close();
}

// A FIFO opened with os isn't on the poller, as kqueue misses its last
// writer's close (Go's newFile, issue 24164): it has no deadlines, and
// reading it blocks its thread, until the writer closes.
TEST(Syscall, Mkfifo) {
    InTempDir tmp;
    ASSERT_FALSE(syscall::Mkfifo("fifo", 0600));
    auto [fi, err] = os::Lstat("fifo");
    ASSERT_FALSE(err) << err;
    EXPECT_TRUE(fi->Mode() & os::ModeNamedPipe);
    EXPECT_EQ(fi->Mode().Perm(), os::FileMode(0600));
    EXPECT_EQ(syscall::Mkfifo("fifo", 0600), syscall::EEXIST_);

    sync::WaitGroup wg;
    wg.Go([] {
        auto [w, werr] = os::OpenFile("fifo", os::O_WRONLY_, 0);
        ASSERT_FALSE(werr) << werr;
        time::Sleep(10 * time::Millisecond);
        EXPECT_FALSE(w->Write(b("through")).second);
        time::Sleep(10 * time::Millisecond);
        EXPECT_FALSE(w->Close());
    });
    auto [r, rerr] = os::Open("fifo");
    ASSERT_FALSE(rerr) << rerr;
    EXPECT_TRUE(errors::Is(r->SetReadDeadline(time::Now().Add(time::Second)), os::ErrNoDeadline));
    EXPECT_EQ(readAll(*r), "through");
    r->Close();
    wg.Wait();
}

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
    EXPECT_FALSE(syscall::Seek(fd, 0, 0).second);
    auto [rn2, rerr] = syscall::Read(fd, buf);
    ASSERT_FALSE(rerr) << rerr;
    EXPECT_EQ(std::string(reinterpret_cast<char*>(buf), std::size_t(rn2)), "hello, World");
    EXPECT_EQ(syscall::Pread(fd, buf, -1).second, syscall::EINVAL_);

    ASSERT_FALSE(syscall::Fsync(fd));
    ASSERT_FALSE(syscall::Ftruncate(fd, 5));
    syscall::Stat_t st;
    ASSERT_FALSE(syscall::Fstat(fd, &st));
    EXPECT_EQ(st.Size, 5);
    ASSERT_FALSE(syscall::Truncate("file", 2));
    ASSERT_FALSE(syscall::Fchmod(fd, 0604));
    ASSERT_FALSE(syscall::Fstat(fd, &st));
    EXPECT_EQ(st.Size, 2);
    EXPECT_EQ(st.Mode & 0777, 0604u);
    ASSERT_FALSE(syscall::Chmod("file", 0600));
    ASSERT_FALSE(syscall::Fchown(fd, -1, -1));

    syscall::Timespec ts[] = {syscall::NsecToTimespec(1000000001), syscall::NsecToTimespec(2000000002000)};
    ASSERT_FALSE(syscall::UtimesNano("file", ts));
    ASSERT_FALSE(syscall::Stat("file", &st));
    EXPECT_EQ(st.Mtimespec.Sec, 2000);
    ASSERT_FALSE(syscall::Close(fd));
    EXPECT_EQ(syscall::Close(fd), syscall::EBADF_);

    EXPECT_FALSE(syscall::Access("file", syscall::F_OK_));
    EXPECT_EQ(syscall::Access("nonexistent", syscall::F_OK_), syscall::ENOENT_);
}

TEST(Syscall, NsecToTimespec) {
    EXPECT_TRUE(syscall::NsecToTimespec(-1) == (syscall::Timespec{-1, 999999999}));
    auto tv = syscall::NsecToTimeval(1500000999);
    EXPECT_EQ(tv.Sec, 1);
    EXPECT_EQ(tv.Usec, 500001);
    EXPECT_EQ(tv.Nano(), 1500001000);
}

TEST(Syscall, PipeDupNonblock) {
    int p[2];
    ASSERT_FALSE(syscall::Pipe(p));
    EXPECT_EQ(syscall::Pipe(std::span(p, 1)), syscall::EINVAL_);
    ASSERT_FALSE(syscall::SetNonblock(p[0], true));
    byte buf[4];
    EXPECT_EQ(syscall::Read(p[0], buf).second, syscall::EAGAIN_);
    ASSERT_FALSE(syscall::SetNonblock(p[0], false));

    auto [d, derr] = syscall::Dup(p[1]);
    ASSERT_FALSE(derr) << derr;
    ASSERT_FALSE(syscall::Dup2(p[1], d));
    EXPECT_FALSE(syscall::Write(d, as_bytes(std::string_view("ab"))).second);
    EXPECT_EQ(syscall::Read(p[0], buf).first, 2);

    // A read that waits for a writer doesn't hold up the writer.
    go([w = p[1]] {
        time::Sleep(10 * time::Millisecond);
        syscall::Write(w, as_bytes(std::string_view("c")));
    });
    EXPECT_EQ(syscall::Read(p[0], buf).first, 1);
    for (int fd : {p[0], p[1], d}) syscall::Close(fd);
}

TEST(Syscall, Wait4) {
    auto start = [](int code) {
        pid_t pid = ::fork();
        if (pid == 0) {
            ::usleep(20000);
            if (code < 0) ::raise(SIGKILL);
            ::_exit(code);
        }
        return int(pid);
    };
    int pid = start(3);
    ASSERT_GT(pid, 0);
    syscall::WaitStatus ws;
    syscall::Rusage ru;
    auto [p0, err0] = syscall::Wait4(pid, &ws, syscall::WNOHANG_, nullptr);
    EXPECT_FALSE(err0) << err0;
    EXPECT_EQ(p0, 0);
    auto [p1, err1] = syscall::Wait4(pid, &ws, 0, &ru);
    ASSERT_FALSE(err1) << err1;
    EXPECT_EQ(p1, pid);
    EXPECT_TRUE(ws.Exited() && ws.ExitStatus() == 3);
    EXPECT_EQ(syscall::Wait4(pid, &ws, 0, nullptr).second, syscall::ECHILD_);

    pid = start(-1);
    ASSERT_FALSE(syscall::Wait4(pid, &ws, 0, nullptr).second);
    EXPECT_TRUE(ws.Signaled() && ws.Signal() == syscall::SIGKILL_ && !ws.Exited() && !ws.Stopped());
}

TEST(Syscall, Resources) {
    syscall::Rusage ru;
    ASSERT_FALSE(syscall::Getrusage(syscall::RUSAGE_SELF_, &ru));
    EXPECT_GT(ru.Maxrss, 0);
    EXPECT_GT(ru.Utime.Nano() + ru.Stime.Nano(), 0);
    syscall::Rlimit lim;
    ASSERT_FALSE(syscall::Getrlimit(syscall::RLIMIT_NOFILE_, &lim));
    EXPECT_GT(lim.Cur, 0u);
    EXPECT_LE(lim.Cur, lim.Max);
    ASSERT_FALSE(syscall::Setrlimit(syscall::RLIMIT_NOFILE_, &lim));
    EXPECT_EQ(syscall::Getpagesize(), os::Getpagesize());
    int old = syscall::Umask(022);
    EXPECT_EQ(syscall::Umask(old), 022);
    EXPECT_GT(syscall::Getpgid(0).first, 0);
}

// The addresses have macOS' length byte, and Recvfrom reads them back.
TEST(Syscall, SocketAddresses) {
    auto [s, err] = syscall::Socket(syscall::AF_INET_, syscall::SOCK_DGRAM_, 0);
    ASSERT_FALSE(err) << err;
    syscall::SockaddrInet4 any;
    any.Addr = {byte(127), byte(0), byte(0), byte(1)};
    ASSERT_FALSE(syscall::Bind(s, any));
    sockaddr_in in{};
    socklen_t len = sizeof in;
    ASSERT_EQ(::getsockname(s, reinterpret_cast<sockaddr*>(&in), &len), 0);
    syscall::SockaddrInet4 self = any;
    self.Port = ntohs(in.sin_port);
    ASSERT_FALSE(syscall::Sendto(s, as_bytes(std::string_view("hi")), 0, self));
    byte buf[8];
    auto [n, from, rerr] = syscall::Recvfrom(s, buf, 0);
    ASSERT_FALSE(rerr) << rerr;
    EXPECT_EQ(n, 2);
    auto* f4 = dynamic_cast<syscall::SockaddrInet4*>(from.get());
    ASSERT_NE(f4, nullptr);
    EXPECT_EQ(f4->Port, self.Port);
    EXPECT_EQ(f4->Addr, self.Addr);
    syscall::Close(s);

    // A Unix domain address must have a name, NUL-terminated.
    syscall::SockaddrUnix un;
    byte raw[128];
    EXPECT_EQ(un.raw(raw), 0u);
    un.Name = "/a";
    EXPECT_EQ(un.raw(raw), 5u);
    un.Name = string(std::string(104, 'x'));
    EXPECT_EQ(un.raw(raw), 0u);
}

// Descriptors passed over a socket pair, in macOS' control messages.
TEST(Syscall, UnixRights) {
    auto [sp, err] = syscall::Socketpair(syscall::AF_UNIX_, syscall::SOCK_STREAM_, 0);
    ASSERT_FALSE(err) << err;
    NewFile file;
    ASSERT_FALSE(file->WriteString("passed").second);
    auto oob = syscall::UnixRights({int(file->Fd())});
    EXPECT_EQ(int(oob.size()), syscall::CmsgSpace(4));
    char c = 'x';
    iovec iov{&c, 1};
    msghdr m{};
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    m.msg_control = oob.data();
    m.msg_controllen = static_cast<socklen_t>(oob.size());
    ASSERT_EQ(::sendmsg(sp[0], &m, 0), 1);
    alignas(8) byte in[64];
    m.msg_control = in;
    m.msg_controllen = sizeof in;
    ASSERT_EQ(::recvmsg(sp[1], &m, 0), 1);
    auto [msgs, perr] = syscall::ParseSocketControlMessage(std::span<const byte>(in, m.msg_controllen));
    ASSERT_FALSE(perr) << perr;
    ASSERT_EQ(msgs.size(), 1u);
    auto [fds, ferr] = syscall::ParseUnixRights(msgs[0]);
    ASSERT_FALSE(ferr) << ferr;
    ASSERT_EQ(fds.size(), 1u);
    byte buf[8];
    auto [n, rerr] = syscall::Pread(fds[0], buf, 0);
    EXPECT_FALSE(rerr) << rerr;
    EXPECT_EQ(n, 6);
    for (int fd : {sp[0], sp[1], fds[0]}) syscall::Close(fd);
}

// os on macOS.

TEST(OsDarwin, ArgsHostnameExecutable) {
    ASSERT_FALSE(os::Args().empty());
    EXPECT_FALSE(os::Args()[0].empty());
    auto [host, herr] = os::Hostname();
    EXPECT_FALSE(herr) << herr;
    EXPECT_FALSE(host.empty());
    char want[256] = {};
    ::gethostname(want, sizeof want - 1);
    EXPECT_EQ(host, want);
    auto [exe, eerr] = os::Executable();
    ASSERT_FALSE(eerr) << eerr;
    EXPECT_TRUE(exe.view().starts_with("/")) << exe;
    auto [fi, serr] = os::Stat(exe.view());
    ASSERT_FALSE(serr) << serr;
    EXPECT_NE(fi->Mode() & 0111, 0u);
}

TEST(OsDarwin, UserDirs) {
    Setenv home("HOME", "/Users/gopher");
    EXPECT_EQ(os::UserHomeDir().first, "/Users/gopher");
    EXPECT_EQ(os::UserCacheDir().first, "/Users/gopher/Library/Caches");
    EXPECT_EQ(os::UserConfigDir().first, "/Users/gopher/Library/Application Support");
}

// Sync flushes the disk's cache; reading a directory after closing it, and
// from its start again after Seek.
TEST(OsDarwin, SyncAndDirectories) {
    InTempDir tmp;
    auto [f, err] = os::Create("file");
    ASSERT_FALSE(err) << err;
    EXPECT_FALSE(f->WriteString("data").second);
    EXPECT_FALSE(f->Sync());
    f->Close();
    for (int i = 0; i < 300; i++) touch("entry" + std::to_string(i));

    auto [d, derr] = os::Open(".");
    ASSERT_FALSE(derr) << derr;
    auto [some, serr] = d->Readdirnames(100);
    ASSERT_FALSE(serr) << serr;
    EXPECT_EQ(some.size(), 100u);
    auto [rest, rerr] = d->Readdirnames(-1);
    ASSERT_FALSE(rerr) << rerr;
    EXPECT_EQ(rest.size(), 201u);
    EXPECT_EQ(d->Readdirnames(1).second, io::EOF_);
    ASSERT_FALSE(d->Seek(0, 0).second);
    EXPECT_EQ(d->Readdirnames(-1).first.size(), 301u);
    d->Close();
    EXPECT_TRUE(errors::Is(d->Readdirnames(-1).second, os::ErrClosed));
}

// os::Pipe's descriptors aren't inherited, and a file created with the
// sticky bit gets it.
TEST(OsDarwin, PipeCloseOnExecAndSticky) {
    auto [r, w, err] = os::Pipe();
    ASSERT_FALSE(err) << err;
    EXPECT_NE(::fcntl(int(r->Fd()), F_GETFD) & FD_CLOEXEC, 0);
    EXPECT_NE(::fcntl(int(w->Fd()), F_GETFD) & FD_CLOEXEC, 0);
    r->Close();
    w->Close();
    InTempDir tmp;
    ASSERT_FALSE(os::Mkdir("dir", os::ModeSticky | 0755));
    EXPECT_NE(os::Stat("dir").first->Mode() & os::ModeSticky, 0u);
}

#endif  // __APPLE__
