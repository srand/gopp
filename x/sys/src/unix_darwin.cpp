// x/sys/unix for macOS, after golang.org/x/sys v0.49.0's unix package
// (syscall_darwin.go, syscall_bsd.go), through libSystem. What it shares
// with Linux is in unix.cpp.
#if defined(__APPLE__)

#include "unix_internal.hpp"

#include <gopp/errors.hpp>

#include <fcntl.h>
#include <sys/clonefile.h>
#include <sys/event.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/ttycom.h>
#include <sys/xattr.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <string>

// libSystem's; <sandbox.h> declares it, deprecated and for the named
// profiles alone. With flags 0 it takes the text of a profile.
extern "C" int sandbox_init(const char* profile, uint64_t flags, char** errorbuf);
extern "C" void sandbox_free_error(char* errorbuf);

namespace gopp::unix {

using namespace detail;

// The constants are macOS'.
static_assert(AT_FDCWD_ == AT_FDCWD && AT_EACCESS_ == AT_EACCESS && AT_SYMLINK_NOFOLLOW_ == AT_SYMLINK_NOFOLLOW &&
              AT_SYMLINK_FOLLOW_ == AT_SYMLINK_FOLLOW && AT_REMOVEDIR_ == AT_REMOVEDIR);
static_assert(TIOCSETAW_ == TIOCSETAW && TIOCSETAF_ == TIOCSETAF);
static_assert(XATTR_NOFOLLOW_ == XATTR_NOFOLLOW && XATTR_CREATE_ == XATTR_CREATE && XATTR_REPLACE_ == XATTR_REPLACE);
static_assert(CLONE_NOFOLLOW_ == CLONE_NOFOLLOW && CLONE_NOOWNERCOPY_ == CLONE_NOOWNERCOPY);
static_assert(EVFILT_READ_ == EVFILT_READ && EVFILT_WRITE_ == EVFILT_WRITE && EVFILT_VNODE_ == EVFILT_VNODE &&
              EVFILT_PROC_ == EVFILT_PROC && EVFILT_SIGNAL_ == EVFILT_SIGNAL && EVFILT_TIMER_ == EVFILT_TIMER &&
              EVFILT_USER_ == EVFILT_USER);
static_assert(EV_ADD_ == EV_ADD && EV_DELETE_ == EV_DELETE && EV_ENABLE_ == EV_ENABLE && EV_DISABLE_ == EV_DISABLE &&
              EV_ONESHOT_ == EV_ONESHOT && EV_CLEAR_ == EV_CLEAR && EV_RECEIPT_ == EV_RECEIPT &&
              EV_DISPATCH_ == EV_DISPATCH && EV_ERROR_ == EV_ERROR && EV_EOF_ == EV_EOF);
static_assert(NOTE_DELETE_ == NOTE_DELETE && NOTE_WRITE_ == NOTE_WRITE && NOTE_EXTEND_ == NOTE_EXTEND &&
              NOTE_ATTRIB_ == NOTE_ATTRIB && NOTE_LINK_ == NOTE_LINK && NOTE_RENAME_ == NOTE_RENAME &&
              NOTE_REVOKE_ == NOTE_REVOKE && NOTE_TRIGGER_ == NOTE_TRIGGER && NOTE_FORK_ == NOTE_FORK &&
              NOTE_EXEC_ == NOTE_EXEC && NOTE_EXIT_ == NOTE_EXIT);

// The structs are macOS'.
static_assert(sizeof(Stat_t) == sizeof(struct stat) && offsetof(Stat_t, Size) == offsetof(struct stat, st_size) &&
              offsetof(Stat_t, Mtimespec) == offsetof(struct stat, st_mtimespec));
static_assert(sizeof(Kevent_t) == sizeof(struct kevent) && offsetof(Kevent_t, Fflags) == offsetof(struct kevent, fflags) &&
              offsetof(Kevent_t, Udata) == offsetof(struct kevent, udata));
static_assert(sizeof(Termios) == sizeof(struct termios) && offsetof(Termios, Cc) == offsetof(struct termios, c_cc) &&
              offsetof(Termios, Ospeed) == offsetof(struct termios, c_ospeed));

// ---------------------------------------------------------------------------
// Files

error Fstatat(int dirfd, std::string_view path, Stat_t* stat, int flags) {
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    return errOf(blocking([&] { return ::fstatat(dirfd, p.c_str(), reinterpret_cast<struct stat*>(stat), flags); }));
}

std::pair<int, error> Openat(int dirfd, std::string_view path, int flags, uint32 mode) {
    std::string p;
    if (!cstr(path, p)) return {-1, EINVAL_};
    return intOf(blocking([&] { return ::openat(dirfd, p.c_str(), flags, static_cast<mode_t>(mode)); }));
}

error Faccessat(int dirfd, std::string_view path, uint32 mode, int flags) {
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    return errOf(blocking([&] { return ::faccessat(dirfd, p.c_str(), static_cast<int>(mode), flags); }));
}

error Fchmodat(int dirfd, std::string_view path, uint32 mode, int flags) {
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    return errOf(blocking([&] { return ::fchmodat(dirfd, p.c_str(), static_cast<mode_t>(mode), flags); }));
}

std::pair<int, error> Lgetxattr(std::string_view path, std::string_view attr, std::span<byte> dest) {
    std::string p, a;
    if (!cstr(path, p) || !cstr(attr, a)) return {-1, EINVAL_};
    return intOf(blocking([&] {
        return ::getxattr(p.c_str(), a.c_str(), dest.empty() ? nullptr : dest.data(), dest.size(), 0, XATTR_NOFOLLOW);
    }));
}

error Lsetxattr(std::string_view path, std::string_view attr, std::span<const byte> data, int flags) {
    std::string p, a;
    if (!cstr(path, p) || !cstr(attr, a)) return EINVAL_;
    return errOf(blocking([&] {
        return ::setxattr(p.c_str(), a.c_str(), data.empty() ? nullptr : data.data(), data.size(), 0,
                          flags | XATTR_NOFOLLOW);
    }));
}

error Clonefile(std::string_view src, std::string_view dst, int flags) {
    std::string s, d;
    if (!cstr(src, s) || !cstr(dst, d)) return EINVAL_;
    return errOf(blocking([&] { return ::clonefile(s.c_str(), d.c_str(), static_cast<uint32_t>(flags)); }));
}

error Fclonefileat(int srcDirfd, int dstDirfd, std::string_view dst, int flags) {
    std::string d;
    if (!cstr(dst, d)) return EINVAL_;
    return errOf(blocking([&] { return ::fclonefileat(srcDirfd, dstDirfd, d.c_str(), static_cast<uint32_t>(flags)); }));
}

void CloseOnExec(int fd) { ::fcntl(fd, F_SETFD, FD_CLOEXEC); }

// ---------------------------------------------------------------------------
// sysctl

namespace {

// Go's sysctlmib: the MIB of name, with args after it.
std::pair<std::vector<int>, error> sysctlmib(std::string_view name, std::initializer_list<int> args) {
    std::string n;
    if (!cstr(name, n)) return {{}, EINVAL_};
    std::vector<int> mib(CTL_MAXNAME);
    std::size_t len = mib.size();
    if (error err = errOf(raw([&] { return ::sysctlnametomib(n.c_str(), mib.data(), &len); }))) return {{}, err};
    mib.resize(len);
    mib.insert(mib.end(), args);
    return {std::move(mib), nullptr};
}

error sysctl(std::vector<int>& mib, void* old, std::size_t* len) {
    return errOf(raw([&] { return ::sysctl(mib.data(), static_cast<u_int>(mib.size()), old, len, nullptr, 0); }));
}

template <typename T>
std::pair<T, error> sysctlNumber(std::string_view name, std::initializer_list<int> args) {
    auto [mib, err] = sysctlmib(name, args);
    if (err) return {0, err};
    T v = 0;
    std::size_t n = sizeof v;
    if (error serr = sysctl(mib, &v, &n)) return {0, serr};
    if (n != sizeof v) return {0, errnoErr(EIO)};
    return {v, nullptr};
}

}  // namespace

std::pair<string, error> Sysctl(std::string_view name, std::initializer_list<int> args) {
    auto [buf, err] = SysctlRaw(name, args);
    if (err) return {string(), err};
    auto s = asStringView(std::span<const byte>(buf));
    // Throw away terminating NUL.
    if (s.ends_with('\0')) s.remove_suffix(1);
    return {string(s), nullptr};
}

std::pair<uint32, error> SysctlUint32(std::string_view name, std::initializer_list<int> args) {
    return sysctlNumber<uint32>(name, args);
}

std::pair<uint64, error> SysctlUint64(std::string_view name, std::initializer_list<int> args) {
    return sysctlNumber<uint64>(name, args);
}

std::pair<std::vector<byte>, error> SysctlRaw(std::string_view name, std::initializer_list<int> args) {
    auto [mib, err] = sysctlmib(name, args);
    if (err) return {{}, err};
    std::size_t n = 0;
    if (error serr = sysctl(mib, nullptr, &n)) return {{}, serr};
    if (n == 0) return {};
    std::vector<byte> buf(n);
    if (error serr = sysctl(mib, buf.data(), &n)) return {{}, serr};
    // The actual call may return less than the size first reported.
    buf.resize(n);
    return {std::move(buf), nullptr};
}

namespace {

KinfoProc kinfoProc(const struct kinfo_proc& k) {
    KinfoProc p;
    p.Proc.P_pid = k.kp_proc.p_pid;
    p.Proc.P_stat = k.kp_proc.p_stat;
    p.Proc.P_comm = string(std::string_view(k.kp_proc.p_comm, ::strnlen(k.kp_proc.p_comm, sizeof k.kp_proc.p_comm)));
    p.Eproc.Ppid = k.kp_eproc.e_ppid;
    p.Eproc.Pgid = k.kp_eproc.e_pgid;
    p.Eproc.Uid = k.kp_eproc.e_ucred.cr_uid;
    return p;
}

}  // namespace

std::pair<KinfoProc, error> SysctlKinfoProc(std::string_view name, std::initializer_list<int> args) {
    auto [mib, err] = sysctlmib(name, args);
    if (err) return {{}, err};
    struct kinfo_proc k;
    std::size_t n = sizeof k;
    if (error serr = sysctl(mib, &k, &n)) return {{}, serr};
    if (n != sizeof k) return {{}, errnoErr(EIO)};
    return {kinfoProc(k), nullptr};
}

std::pair<std::vector<KinfoProc>, error> SysctlKinfoProcSlice(std::string_view name, std::initializer_list<int> args) {
    auto [mib, err] = sysctlmib(name, args);
    if (err) return {{}, err};
    for (;;) {
        // The size, as Go's, with room for the processes started meanwhile.
        std::size_t n = 0;
        if (error serr = sysctl(mib, nullptr, &n)) return {{}, serr};
        if (n == 0) return {};
        std::vector<struct kinfo_proc> buf(n / sizeof(struct kinfo_proc) + 16);
        n = buf.size() * sizeof(struct kinfo_proc);
        if (error serr = sysctl(mib, buf.data(), &n)) {
            if (serr == syscall::ENOMEM_) continue;  // it has grown
            return {{}, serr};
        }
        if (n % sizeof(struct kinfo_proc) != 0) return {{}, errnoErr(EIO)};
        buf.resize(n / sizeof(struct kinfo_proc));
        std::vector<KinfoProc> out;
        out.reserve(buf.size());
        for (const auto& k : buf) out.push_back(kinfoProc(k));
        return {std::move(out), nullptr};
    }
}

error SandboxInit(std::string_view profile) {
    const std::string text(profile);  // with a terminating NUL
    char* why = nullptr;
    if (::sandbox_init(text.c_str(), 0, &why) == 0) return nullptr;
    std::string msg = why ? why : "unknown error";
    if (why) ::sandbox_free_error(why);
    return errors::New("sandbox_init: " + msg);
}

// ---------------------------------------------------------------------------
// kqueue

void SetKevent(Kevent_t* k, int fd, int mode, int flags) noexcept {
    k->Ident = static_cast<uint64>(fd);
    k->Filter = static_cast<int16>(mode);
    k->Flags = static_cast<uint16>(flags);
}

std::pair<int, error> Kqueue() {
    return intOf(raw([] { return ::kqueue(); }));
}

std::pair<int, error> Kevent(int kq, std::span<const Kevent_t> changes, std::span<Kevent_t> events,
                             const Timespec* timeout) {
    auto* c = reinterpret_cast<const struct kevent*>(changes.data());
    auto* e = reinterpret_cast<struct kevent*>(events.data());
    int nc = static_cast<int>(changes.size()), ne = static_cast<int>(events.size());
    if (events.empty() || (timeout && timeout->Nano() <= 0)) {
        struct timespec zero{};
        return intOf(raw([&] { return ::kevent(kq, c, nc, e, ne, &zero); }));
    }
    if (!timeout) return intOf(blocking([&] { return ::kevent(kq, c, nc, e, ne, nullptr); }));
    // As Poll does, a call that EINTR interrupted is made again, for what's
    // left of the timeout.
    int64 deadline = runtime::nanotime() + timeout->Nano();
    return intOf(blocking([&] {
        Timespec left = NsecToTimespec(std::max<int64>(deadline - runtime::nanotime(), 0));
        struct timespec ts{left.Sec, left.Nsec};
        return ::kevent(kq, c, nc, e, ne, &ts);
    }));
}

}  // namespace gopp::unix

#endif  // __APPLE__
