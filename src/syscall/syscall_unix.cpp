// The calls that Linux and macOS share: files, descriptors, processes,
// resources and sockets, after Go's syscall_unix.go, syscall_linux.go,
// syscall_bsd.go and sockcmsg_unix.go.
#include "internal.hpp"

#include <gopp/runtime.hpp>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

namespace gopp::syscall {

using detail::blockingSys;
using detail::countOf;
using detail::cstr;
using detail::errOf;
using detail::intOf;
using detail::rawSys;
using runtime::fileSys;

namespace {

// A read or write of fd at off (-1: the descriptor's offset); the count or
// -errno.
long rw(bool write, int fd, void* p, std::size_t n, int64 off) {
    n = std::min<std::size_t>(n, std::size_t(1) << 30);
    return write ? runtime::fileWrite(fd, p, n, off) : runtime::fileRead(fd, p, n, off);
}

}  // namespace

// ---------------------------------------------------------------------------
// Files

gopp::error Stat(std::string_view path, Stat_t* stat) {
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    int e = detail::statat(AT_FDCWD, p.c_str(), stat, 0);
    return e ? errnoError(e) : nullptr;
}

gopp::error Lstat(std::string_view path, Stat_t* stat) {
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    int e = detail::statat(AT_FDCWD, p.c_str(), stat, AT_SYMLINK_NOFOLLOW);
    return e ? errnoError(e) : nullptr;
}

gopp::error Fstat(int fd, Stat_t* stat) {
    int e = detail::statfd(fd, stat);
    return e ? errnoError(e) : nullptr;
}

gopp::error Flock(int fd, int how) {
    // A lock that may wait is a blocking call; one that can't is not.
    if (how & LOCK_NB_) return errOf(rawSys([&] { return ::flock(fd, how); }));
    return errOf(blockingSys([&] { return ::flock(fd, how); }));
}

gopp::error Close(int fd) {
    // A system call the scheduler knows of, as Go's is a Syscall: closing
    // a file may wait for the disk (see poll::FD's close), and sysmon then
    // hands the P off. close(2) mustn't be retried after
    // EINTR: the descriptor is gone.
    int e;
    {
        runtime::inSyscall b;
        e = ::close(fd) < 0 ? errno : 0;
    }
    if (e != 0 && e != EINTR) return errnoError(e);
    return nullptr;
}

std::pair<int, gopp::error> Read(int fd, std::span<byte> p) { return countOf(rw(false, fd, p.data(), p.size(), -1)); }

std::pair<int, gopp::error> Write(int fd, std::span<const byte> p) {
    return countOf(rw(true, fd, const_cast<byte*>(p.data()), p.size(), -1));
}

std::pair<int, gopp::error> Pread(int fd, std::span<byte> p, int64 offset) {
    if (offset < 0) return {0, EINVAL_};
    return countOf(rw(false, fd, p.data(), p.size(), offset));
}

std::pair<int, gopp::error> Pwrite(int fd, std::span<const byte> p, int64 offset) {
    if (offset < 0) return {0, EINVAL_};
    return countOf(rw(true, fd, const_cast<byte*>(p.data()), p.size(), offset));
}

std::pair<int64, gopp::error> Seek(int fd, int64 offset, int whence) {
    off_t r = ::lseek(fd, offset, whence);
    if (r < 0) return {0, errnoError(errno)};
    return {static_cast<int64>(r), nullptr};
}

std::pair<int, gopp::error> Dup(int oldfd) { return intOf(rawSys([&] { return ::dup(oldfd); })); }

gopp::error Dup2(int oldfd, int newfd) { return errOf(rawSys([&] { return ::dup2(oldfd, newfd); })); }

gopp::error SetNonblock(int fd, bool nonblocking) {
    int flag = ::fcntl(fd, F_GETFL);
    if (flag < 0) return errnoError(errno);
    if (((flag & O_NONBLOCK) != 0) == nonblocking) return nullptr;
    flag = nonblocking ? flag | O_NONBLOCK : flag & ~O_NONBLOCK;
    if (::fcntl(fd, F_SETFL, flag) < 0) return errnoError(errno);
    return nullptr;
}

gopp::error Ftruncate(int fd, int64 length) { return errOf(runtime::fileFtruncate(fd, length)); }

gopp::error Truncate(std::string_view path, int64 length) {
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    return errOf(fileSys([&] { return ::truncate(p.c_str(), length); }));
}

gopp::error UtimesNano(std::string_view path, std::span<const Timespec> ts) {
    if (ts.size() != 2) return EINVAL_;
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    struct timespec t[2] = {{ts[0].Sec, ts[0].Nsec}, {ts[1].Sec, ts[1].Nsec}};
    return errOf(fileSys([&] { return ::utimensat(AT_FDCWD, p.c_str(), t, 0); }));
}

gopp::error Fchmod(int fd, uint32 mode) { return errOf(fileSys([&] { return ::fchmod(fd, mode); })); }

gopp::error Fchown(int fd, int uid, int gid) {
    return errOf(fileSys([&] { return ::fchown(fd, static_cast<uid_t>(uid), static_cast<gid_t>(gid)); }));
}

gopp::error Chdir(std::string_view path) {
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    return errOf(fileSys([&] { return ::chdir(p.c_str()); }));
}

gopp::error Fchdir(int fd) { return errOf(fileSys([&] { return ::fchdir(fd); })); }

int Umask(int mask) noexcept { return static_cast<int>(::umask(static_cast<mode_t>(mask))); }

gopp::error Chroot(std::string_view path) {
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    return errOf(blockingSys([&] { return ::chroot(p.c_str()); }));
}

// ---------------------------------------------------------------------------
// Resources and processes

sync::RWMutex ForkLock;

int Getpid() noexcept { return static_cast<int>(::getpid()); }
int Getppid() noexcept { return static_cast<int>(::getppid()); }
int Getuid() noexcept { return static_cast<int>(::getuid()); }
int Geteuid() noexcept { return static_cast<int>(::geteuid()); }
int Getgid() noexcept { return static_cast<int>(::getgid()); }
int Getegid() noexcept { return static_cast<int>(::getegid()); }

gopp::error Kill(int pid, Signal sig) {
    if (::kill(static_cast<pid_t>(pid), sig.value) < 0) return errnoError(errno);
    return nullptr;
}

gopp::error Getrusage(int who, Rusage* rusage) {
    struct rusage ru;
    if (::getrusage(who, &ru) < 0) return errnoError(errno);
    *rusage = Rusage{
        .Utime = {ru.ru_utime.tv_sec, ru.ru_utime.tv_usec},
        .Stime = {ru.ru_stime.tv_sec, ru.ru_stime.tv_usec},
        .Maxrss = ru.ru_maxrss,
        .Ixrss = ru.ru_ixrss,
        .Idrss = ru.ru_idrss,
        .Isrss = ru.ru_isrss,
        .Minflt = ru.ru_minflt,
        .Majflt = ru.ru_majflt,
        .Nswap = ru.ru_nswap,
        .Inblock = ru.ru_inblock,
        .Oublock = ru.ru_oublock,
        .Msgsnd = ru.ru_msgsnd,
        .Msgrcv = ru.ru_msgrcv,
        .Nsignals = ru.ru_nsignals,
        .Nvcsw = ru.ru_nvcsw,
        .Nivcsw = ru.ru_nivcsw,
    };
    return nullptr;
}

gopp::error Getrlimit(int resource, Rlimit* rlim) {
    struct rlimit r;
    if (::getrlimit(resource, &r) < 0) return errnoError(errno);
    *rlim = {r.rlim_cur, r.rlim_max};
    return nullptr;
}

gopp::error Setrlimit(int resource, const Rlimit* rlim) {
    struct rlimit r{rlim->Cur, rlim->Max};
    if (::setrlimit(resource, &r) < 0) return errnoError(errno);
    return nullptr;
}

gopp::error Gettimeofday(Timeval* tv) {
    struct timeval t;
    if (::gettimeofday(&t, nullptr) < 0) return errnoError(errno);
    *tv = {t.tv_sec, t.tv_usec};
    return nullptr;
}

int Getpagesize() noexcept { return static_cast<int>(::sysconf(_SC_PAGESIZE)); }

std::pair<int, gopp::error> Wait4(int pid, WaitStatus* wstatus, int options, Rusage* rusage) {
    int status = 0;
    struct rusage ru;
    auto call = [&] { return ::wait4(pid, &status, options, rusage ? &ru : nullptr); };
    long r = (options & WNOHANG_) ? rawSys(call) : blockingSys(call);
    if (r < 0) return {-1, errnoError(static_cast<int>(-r))};
    if (wstatus) *wstatus = WaitStatus(static_cast<uint32>(status));
    if (rusage && r > 0) {
        *rusage = Rusage{
            .Utime = {ru.ru_utime.tv_sec, ru.ru_utime.tv_usec},
            .Stime = {ru.ru_stime.tv_sec, ru.ru_stime.tv_usec},
            .Maxrss = ru.ru_maxrss,
            .Ixrss = ru.ru_ixrss,
            .Idrss = ru.ru_idrss,
            .Isrss = ru.ru_isrss,
            .Minflt = ru.ru_minflt,
            .Majflt = ru.ru_majflt,
            .Nswap = ru.ru_nswap,
            .Inblock = ru.ru_inblock,
            .Oublock = ru.ru_oublock,
            .Msgsnd = ru.ru_msgsnd,
            .Msgrcv = ru.ru_msgrcv,
            .Nsignals = ru.ru_nsignals,
            .Nvcsw = ru.ru_nvcsw,
            .Nivcsw = ru.ru_nivcsw,
        };
    }
    return {static_cast<int>(r), nullptr};
}

std::pair<int, gopp::error> Setsid() { return intOf(rawSys([] { return ::setsid(); })); }

gopp::error Setpgid(int pid, int pgid) { return errOf(rawSys([&] { return ::setpgid(pid, pgid); })); }

std::pair<int, gopp::error> Getpgid(int pid) { return intOf(rawSys([&] { return ::getpgid(pid); })); }

// ---------------------------------------------------------------------------
// Sockets

std::pair<int, gopp::error> Socket(int domain, int typ, int proto) {
    return intOf(rawSys([&] { return ::socket(domain, typ, proto); }));
}

uint32 SockaddrInet4::raw(std::span<byte> buf) const {
    if (Port < 0 || Port > 0xffff || buf.size() < sizeof(sockaddr_in)) return 0;
    sockaddr_in sa{};
#if defined(__APPLE__)
    sa.sin_len = sizeof sa;
#endif
    sa.sin_family = AF_INET;
    sa.sin_port = htons(static_cast<uint16_t>(Port));
    std::memcpy(&sa.sin_addr, Addr.data(), Addr.size());
    std::memcpy(buf.data(), &sa, sizeof sa);
    return sizeof sa;
}

uint32 SockaddrInet6::raw(std::span<byte> buf) const {
    if (Port < 0 || Port > 0xffff || buf.size() < sizeof(sockaddr_in6)) return 0;
    sockaddr_in6 sa{};
#if defined(__APPLE__)
    sa.sin6_len = sizeof sa;
#endif
    sa.sin6_family = AF_INET6;
    sa.sin6_port = htons(static_cast<uint16_t>(Port));
    sa.sin6_scope_id = ZoneId;
    std::memcpy(&sa.sin6_addr, Addr.data(), Addr.size());
    std::memcpy(buf.data(), &sa, sizeof sa);
    return sizeof sa;
}

uint32 SockaddrUnix::raw(std::span<byte> buf) const {
    sockaddr_un sa{};
    std::string_view name = Name.view();
#if defined(__APPLE__)
    // As Go's: a name that isn't empty, NUL-terminated.
    if (name.empty() || name.size() >= sizeof sa.sun_path || buf.size() < sizeof sa) return 0;
    sa.sun_family = AF_UNIX;
    std::memcpy(sa.sun_path, name.data(), name.size());
    uint32 n = static_cast<uint32>(offsetof(sockaddr_un, sun_path) + name.size() + 1);
    sa.sun_len = static_cast<unsigned char>(n);
#else
    // As Go's: the name, NUL-terminated unless it fills sun_path; an
    // abstract name's '@' is a NUL byte.
    if (name.size() > sizeof sa.sun_path || buf.size() < sizeof sa) return 0;
    sa.sun_family = AF_UNIX;
    std::memcpy(sa.sun_path, name.data(), name.size());
    if (!name.empty() && name[0] == '@') sa.sun_path[0] = 0;
    uint32 n = static_cast<uint32>(offsetof(sockaddr_un, sun_path) + name.size());
    if (!name.empty() && name[0] != '@' && name.size() < sizeof sa.sun_path) n++;  // the NUL
#endif
    std::memcpy(buf.data(), &sa, sizeof sa);
    return n;
}

namespace {

// The Sockaddr of a struct sockaddr the kernel filled in; nil for another
// family.
ptr<Sockaddr> anyToSockaddr(const sockaddr_storage& ss, socklen_t len) {
    switch (ss.ss_family) {
    case AF_INET: {
        if (len < sizeof(sockaddr_in)) return nullptr;
        const auto* in = reinterpret_cast<const sockaddr_in*>(&ss);
        auto sa = make_ptr<SockaddrInet4>();
        sa->Port = ntohs(in->sin_port);
        std::memcpy(sa->Addr.data(), &in->sin_addr, sa->Addr.size());
        return sa;
    }
    case AF_INET6: {
        if (len < sizeof(sockaddr_in6)) return nullptr;
        const auto* in = reinterpret_cast<const sockaddr_in6*>(&ss);
        auto sa = make_ptr<SockaddrInet6>();
        sa->Port = ntohs(in->sin6_port);
        sa->ZoneId = in->sin6_scope_id;
        std::memcpy(sa->Addr.data(), &in->sin6_addr, sa->Addr.size());
        return sa;
    }
    case AF_UNIX: {
        const auto* un = reinterpret_cast<const sockaddr_un*>(&ss);
        auto sa = make_ptr<SockaddrUnix>();
        std::size_t n = len > offsetof(sockaddr_un, sun_path) ? len - offsetof(sockaddr_un, sun_path) : 0;
        std::string name(un->sun_path, std::min(n, sizeof un->sun_path));
#if !defined(__APPLE__)
        if (!name.empty() && name[0] == 0) name[0] = '@';  // an abstract name
        else
#endif
        if (auto nul = name.find('\0'); nul != std::string::npos) {
            name.resize(nul);
        }
        sa->Name = string(name);
        return sa;
    }
    }
    return nullptr;
}

}  // namespace

gopp::error Bind(int fd, const Sockaddr& sa) {
    sockaddr_storage ss{};
    std::span<byte> buf(reinterpret_cast<byte*>(&ss), sizeof ss);
    uint32 n = sa.raw(buf);
    if (n == 0) return EINVAL_;
    return errOf(rawSys([&] { return ::bind(fd, reinterpret_cast<const sockaddr*>(&ss), n); }));
}

std::tuple<int, ptr<Sockaddr>, gopp::error> Recvfrom(int fd, std::span<byte> p, int flags) {
    sockaddr_storage ss{};
    socklen_t len = sizeof ss;
    long r = blockingSys([&] { return ::recvfrom(fd, p.data(), p.size(), flags, reinterpret_cast<sockaddr*>(&ss), &len); });
    if (r < 0) return {0, nullptr, errnoError(static_cast<int>(-r))};
    return {static_cast<int>(r), anyToSockaddr(ss, len), nullptr};
}

gopp::error Sendto(int fd, std::span<const byte> p, int flags, const Sockaddr& to) {
    sockaddr_storage ss{};
    std::span<byte> buf(reinterpret_cast<byte*>(&ss), sizeof ss);
    uint32 n = to.raw(buf);
    if (n == 0) return EINVAL_;
    long r = blockingSys([&] { return ::sendto(fd, p.data(), p.size(), flags, reinterpret_cast<const sockaddr*>(&ss), n); });
    return errOf(r);
}

int CmsgLen(int datalen) { return static_cast<int>(CMSG_LEN(static_cast<unsigned>(datalen))); }
int CmsgSpace(int datalen) { return static_cast<int>(CMSG_SPACE(static_cast<unsigned>(datalen))); }

namespace {

// Go's cmsgAlignOf: 64-bit macOS aligns to 32 bits.
#if defined(__APPLE__)
constexpr std::size_t cmsgAlignment = 4;
#else
constexpr std::size_t cmsgAlignment = sizeof(std::size_t);
#endif
constexpr std::size_t cmsgAlign(std::size_t n) { return (n + cmsgAlignment - 1) & ~(cmsgAlignment - 1); }

}  // namespace

std::pair<std::vector<SocketControlMessage>, gopp::error> ParseSocketControlMessage(std::span<const byte> b) {
    std::vector<SocketControlMessage> msgs;
    std::size_t i = 0;
    while (i + CMSG_LEN(0) <= b.size()) {
        cmsghdr h;
        std::memcpy(&h, b.data() + i, sizeof(h));
        if (h.cmsg_len < sizeof(cmsghdr) || h.cmsg_len > b.size() - i) return {{}, errnoError(EINVAL)};
        SocketControlMessage m;
        m.Header = {h.cmsg_len, h.cmsg_level, h.cmsg_type};
        m.Data = slice<byte>::of(b.subspan(i + cmsgAlign(sizeof(cmsghdr)), h.cmsg_len - cmsgAlign(sizeof(cmsghdr))));
        msgs.push_back(std::move(m));
        i += cmsgAlign(h.cmsg_len);
    }
    return {msgs, nullptr};
}

slice<byte> UnixRights(std::initializer_list<int> fds) {
    std::size_t datalen = fds.size() * sizeof(int);
    auto b = slice<byte>::make(CMSG_SPACE(datalen));
    cmsghdr h{};
    h.cmsg_level = SOL_SOCKET;
    h.cmsg_type = SCM_RIGHTS;
    h.cmsg_len = CMSG_LEN(datalen);
    std::memcpy(b.data(), &h, sizeof(h));
    std::memcpy(b.data() + cmsgAlign(sizeof(cmsghdr)), fds.begin(), datalen);
    return b;
}

std::pair<std::vector<int>, gopp::error> ParseUnixRights(const SocketControlMessage& m) {
    if (m.Header.Level != SOL_SOCKET || m.Header.Type != SCM_RIGHTS) return {{}, errnoError(EINVAL)};
    std::vector<int> fds(m.Data.size() / sizeof(int));
    std::memcpy(fds.data(), m.Data.data(), fds.size() * sizeof(int));
    return {fds, nullptr};
}

std::pair<std::array<int, 2>, gopp::error> Socketpair(int domain, int typ, int proto) {
    std::array<int, 2> fd{-1, -1};
    if (::socketpair(domain, typ, proto, fd.data()) < 0) return {{-1, -1}, errnoError(errno)};
    return {fd, nullptr};
}

// ---------------------------------------------------------------------------
// Exec

gopp::error Exec(std::string_view argv0, std::span<const string> argv, std::span<const string> envv) {
    std::string a0;
    if (!cstr(argv0, a0)) return EINVAL_;
    std::vector<std::string> args, env;
    for (const auto& a : argv) {
        if (!cstr(a.view(), args.emplace_back())) return EINVAL_;
    }
    for (const auto& e : envv) {
        if (!cstr(e.view(), env.emplace_back())) return EINVAL_;
    }
    std::vector<char*> argp, envp;
    for (auto& a : args) argp.push_back(a.data());
    argp.push_back(nullptr);
    for (auto& e : env) envp.push_back(e.data());
    envp.push_back(nullptr);
    ::execve(a0.c_str(), argp.data(), envp.data());
    return errnoError(errno);
}

}  // namespace gopp::syscall
