// Sockets on Linux and macOS, after Go's internal/poll fd_unix.go and
// net's fd_unix.go: non-blocking descriptors on the netpoller.
#include "fd.hpp"

#include "../runtime/runtime.hpp"

#include <gopp/chan.hpp>
#include <gopp/runtime.hpp>
#include <gopp/syscall.hpp>

#include <arpa/inet.h>
#include <net/if.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>

namespace gopp::net {

// Go's zoneCache: interface names and indexes, from if_indextoname and
// if_nametoindex.
string zoneName(uint32_t index) {
    if (index == 0) return {};
    char name[IF_NAMESIZE];
    if (if_indextoname(index, name)) return string(name);
    return string(std::to_string(index));
}

uint32_t zoneIndex(std::string_view zone) {
    if (zone.empty()) return 0;
    std::string z(zone);
    if (unsigned idx = if_nametoindex(z.c_str())) return idx;
    uint32_t n = 0;
    for (char c : zone) {
        if (c < '0' || c > '9') return 0;
        n = n * 10 + uint32_t(c - '0');
    }
    return n;
}

namespace {

constexpr uint64_t closedBit = uint64_t(1) << 63;
// Reads and writes of streams are capped like Go's maxRW.
constexpr std::size_t maxRw = std::size_t(1) << 30;

#if defined(__APPLE__)
// macOS' sendmsg has no MSG_NOSIGNAL: the runtime handles the SIGPIPE of a
// broken connection, as Go's does.
constexpr int sendFlags = 0;

// recvmsg without MSG_CMSG_CLOEXEC, which macOS doesn't have: the
// descriptors that came with the message are made close-on-exec after it
// (Go's setReadMsgCloseOnExec), under ForkLock.
ssize_t recvMsg(int fd, msghdr* msg, int flags) {
    if (msg->msg_controllen == 0) return ::recvmsg(fd, msg, flags);
    syscall::ForkLock.RLock();
    ssize_t n = ::recvmsg(fd, msg, flags);
    int e = errno;
    if (n >= 0) {
        for (cmsghdr* c = CMSG_FIRSTHDR(msg); c; c = CMSG_NXTHDR(msg, c)) {
            if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS || c->cmsg_len < CMSG_LEN(0)) continue;
            for (std::size_t i = 0; i + sizeof(int) <= c->cmsg_len - CMSG_LEN(0); i += sizeof(int)) {
                int got;
                std::memcpy(&got, CMSG_DATA(c) + i, sizeof(got));
                ::fcntl(got, F_SETFD, FD_CLOEXEC);
            }
        }
    }
    syscall::ForkLock.RUnlock();
    errno = e;
    return n;
}

// accept for the netpoller: macOS has no accept4.
int acceptSocket(int fd, sockaddr* sa, socklen_t* len) {
    syscall::ForkLock.RLock();
    int s = ::accept(fd, sa, len);
    int e = s < 0 ? errno : 0;
    if (s >= 0) ::fcntl(s, F_SETFD, FD_CLOEXEC);
    syscall::ForkLock.RUnlock();
    if (s >= 0 && *len == 0) {
        // xnu accepts a connection that was aborted meanwhile, without an
        // address, where it should fail with ECONNABORTED.
        ::close(s);
        s = -1;
        e = ECONNABORTED;
    }
    if (s >= 0 && ::fcntl(s, F_SETFL, O_NONBLOCK) < 0) {
        e = errno;
        ::close(s);
        s = -1;
    }
    errno = e;
    return s;
}
#else
constexpr int sendFlags = MSG_NOSIGNAL;

ssize_t recvMsg(int fd, msghdr* msg, int flags) { return ::recvmsg(fd, msg, flags | MSG_CMSG_CLOEXEC); }

int acceptSocket(int fd, sockaddr* sa, socklen_t* len) {
    return ::accept4(fd, sa, len, SOCK_NONBLOCK | SOCK_CLOEXEC);
}
#endif

}  // namespace

netfd::~netfd() {
    // Normally closed through Close(); this handles an fd that never was.
    if (sysfd_ >= 0) {
        if (pd_) {
            runtime::pollUnblock(pd_);
            runtime::pollClose(pd_);
        }
        ::close(sysfd_);
    }
}

error netfd::init() {
    int err = 0;
    pd_ = runtime::pollOpen(sysfd_, &err);
    if (!pd_) return errnoError(err);
    return nullptr;
}

void netfd::setAddrs(const sockaddr_storage* raddrSa) {
    sockaddr_storage sa{};
    socklen_t len = sizeof(sa);
    if (getsockname(sysfd_, reinterpret_cast<sockaddr*>(&sa), &len) == 0) laddr = sockaddrToAddr(sa, sotype_);
    if (raddrSa) {
        raddr = sockaddrToAddr(*raddrSa, sotype_);
        return;
    }
    sockaddr_storage pa{};
    len = sizeof(pa);
    if (getpeername(sysfd_, reinterpret_cast<sockaddr*>(&pa), &len) == 0) raddr = sockaddrToAddr(pa, sotype_);
}

std::pair<ptr<os::File>, error> netfd::dup() {
    if (!incref()) return {nullptr, ErrClosed};
    int ns = ::fcntl(sysfd_, F_DUPFD_CLOEXEC, 0);
    int e = errno;
    decref();
    if (ns < 0) return {nullptr, os::NewSyscallError("dup", errnoError(e))};
    string name = net_ + ":" + (laddr ? laddr->String() : string()) + "->" + (raddr ? raddr->String() : string());
    return {os::NewFile(static_cast<uintptr>(ns), name), nullptr};
}

bool netfd::incref() noexcept {
    uint64_t s = state_.load(std::memory_order_relaxed);
    for (;;) {
        if (s & closedBit) return false;
        if (state_.compare_exchange_weak(s, s + 1, std::memory_order_acquire)) return true;
    }
}

void netfd::decref() noexcept {
    uint64_t s = state_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (s == closedBit) {
        // Closed and the last operation finished: release the descriptor.
        if (pd_) runtime::pollClose(pd_);
        pd_ = nullptr;
        ::close(sysfd_);
        sysfd_ = -1;
    }
}

error netfd::Close() {
    uint64_t s = state_.load(std::memory_order_relaxed);
    for (;;) {
        if (s & closedBit) return ErrClosed;
        if (state_.compare_exchange_weak(s, s | closedBit, std::memory_order_acq_rel)) break;
    }
    // Wake fibers blocked on the descriptor; they fail with ErrClosed.
    if (pd_) runtime::pollUnblock(pd_);
    decref();  // the reference held while open
    return nullptr;
}

error netfd::opError(int pollerr) const {
    switch (pollerr) {
    case runtime::pollErrClosing: return ErrClosed;
    case runtime::pollErrTimeout: return ErrDeadlineExceeded;
    default: return errors::New("not pollable");
    }
}

std::pair<isize, error> netfd::Read(std::span<byte> p) {
    std::lock_guard l(rmu_);
    if (!incref()) return {0, ErrClosed};
    if (p.empty()) {
        // As Go: a zero-byte read returns at once; read(2) would return 0,
        // which looks like EOF.
        decref();
        return {0, nullptr};
    }
    if (int pe = runtime::pollReset(pd_, 'r')) {
        decref();
        return {0, opError(pe)};
    }
    if (sotype_ == SOCK_STREAM && p.size() > maxRw) p = p.first(maxRw);
    for (;;) {
        ssize_t n = ::read(sysfd_, p.data(), p.size());
        GOPP_STAT(read);
        if (n >= 0) {
            decref();
            // A zero-byte datagram or raw packet isn't EOF.
            if (n == 0 && sotype_ != SOCK_DGRAM && sotype_ != SOCK_RAW) return {0, io::EOF_};
            return {static_cast<isize>(n), nullptr};
        }
        int e = errno;
        if (e == EINTR) continue;
        if (e == EAGAIN) {
            GOPP_STAT(readEagain);
            if (int pe = runtime::pollWait(pd_, 'r')) {
                decref();
                return {0, opError(pe)};
            }
            continue;
        }
        decref();
        return {0, errnoError(e)};
    }
}

std::pair<isize, error> netfd::Write(std::span<const byte> p) {
    std::lock_guard l(wmu_);
    if (!incref()) return {0, ErrClosed};
    if (int pe = runtime::pollReset(pd_, 'w')) {
        decref();
        return {0, opError(pe)};
    }
    bool stream = sotype_ == SOCK_STREAM;
    isize nn = 0;
    // A packet is sent whole, even an empty one; a stream in pieces.
    do {
        std::size_t max = stream ? std::min(p.size(), maxRw) : p.size();
        ssize_t n = ::send(sysfd_, p.data(), max, sendFlags);
        GOPP_STAT(write);
        if (n >= 0 && (n > 0 || !stream)) {
            nn += n;
            p = p.subspan(static_cast<std::size_t>(n));
            if (!stream) break;
            continue;
        }
        int e = errno;
        if (n < 0 && e == EINTR) continue;
        if (n < 0 && e == EAGAIN) {
            GOPP_STAT(writeEagain);
            if (int pe = runtime::pollWait(pd_, 'w')) {
                decref();
                return {nn, opError(pe)};
            }
            continue;
        }
        decref();
        return {nn, n == 0 ? io::ErrUnexpectedEOF : errnoError(e)};
    } while (!p.empty());
    decref();
    return {nn, nullptr};
}

std::tuple<isize, isize, int, error> netfd::readMsg(std::span<byte> p, std::span<byte> oob, int flags,
                                                    sockaddr_storage* from) {
    std::lock_guard l(rmu_);
    std::memset(from, 0, sizeof(*from));
    if (!incref()) return {0, 0, 0, ErrClosed};
    if (int pe = runtime::pollReset(pd_, 'r')) {
        decref();
        return {0, 0, 0, opError(pe)};
    }
    // As Go's Recvmsg: with no buffer for data but some for control
    // messages, a stream socket reads one byte, which carries them.
    byte dummy;
    bool useDummy = p.empty() && !oob.empty() && sotype_ != SOCK_DGRAM && sotype_ != SOCK_RAW;
    for (;;) {
        iovec iov{useDummy ? &dummy : p.data(), useDummy ? 1 : p.size()};
        msghdr msg{};
        msg.msg_name = from;
        msg.msg_namelen = sizeof(*from);
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        if (!oob.empty()) {
            msg.msg_control = oob.data();
            msg.msg_controllen = decltype(msg.msg_controllen)(oob.size());
        }
        ssize_t n = recvMsg(sysfd_, &msg, flags);
        if (n >= 0) {
            decref();
            if (msg.msg_namelen == 0) from->ss_family = AF_UNSPEC;
            // Go's eofError: no bytes from a connection-oriented socket.
            error err = n == 0 && sotype_ != SOCK_DGRAM && sotype_ != SOCK_RAW ? io::EOF_ : nullptr;
            return {static_cast<isize>(n), static_cast<isize>(msg.msg_controllen), msg.msg_flags, err};
        }
        int e = errno;
        if (e == EINTR) continue;
        if (e == EAGAIN) {
            if (int pe = runtime::pollWait(pd_, 'r')) {
                decref();
                return {0, 0, 0, opError(pe)};
            }
            continue;
        }
        decref();
        return {0, 0, 0, errnoError(e)};
    }
}

std::tuple<isize, isize, error> netfd::writeMsg(std::span<const byte> p, std::span<const byte> oob, const void* sa,
                                                unsigned salen) {
    std::lock_guard l(wmu_);
    if (!incref()) return {0, 0, ErrClosed};
    if (int pe = runtime::pollReset(pd_, 'w')) {
        decref();
        return {0, 0, opError(pe)};
    }
    // As Go's Sendmsg: control messages without data go with one byte on a
    // stream socket, which doesn't count.
    byte dummy = 0;
    bool useDummy = p.empty() && !oob.empty() && sotype_ != SOCK_DGRAM && sotype_ != SOCK_RAW;
    for (;;) {
        iovec iov{useDummy ? &dummy : const_cast<byte*>(p.data()), useDummy ? 1 : p.size()};
        msghdr msg{};
        msg.msg_name = const_cast<void*>(sa);
        msg.msg_namelen = sa ? salen : 0;
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        if (!oob.empty()) {
            msg.msg_control = const_cast<byte*>(oob.data());
            msg.msg_controllen = decltype(msg.msg_controllen)(oob.size());
        }
        ssize_t n = ::sendmsg(sysfd_, &msg, sendFlags);
        if (n >= 0) {
            decref();
            if (useDummy) n = 0;
            return {static_cast<isize>(n), static_cast<isize>(oob.size()), nullptr};
        }
        int e = errno;
        if (e == EINTR) continue;
        if (e == EAGAIN) {
            if (int pe = runtime::pollWait(pd_, 'w')) {
                decref();
                return {0, 0, opError(pe)};
            }
            continue;
        }
        decref();
        return {0, 0, errnoError(e)};
    }
}

std::pair<ptr<netfd>, error> netfd::accept() {
    std::lock_guard l(rmu_);
    if (!incref()) return {nullptr, ErrClosed};
    if (int pe = runtime::pollReset(pd_, 'r')) {
        decref();
        return {nullptr, opError(pe)};
    }
    for (;;) {
        sockaddr_storage sa{};
        socklen_t salen = sizeof(sa);
        int s = acceptSocket(sysfd_, reinterpret_cast<sockaddr*>(&sa), &salen);
        if (s >= 0) {
            decref();
            auto nfd = make_ptr<netfd>(s, family_, sotype_, net_);
            if (error err = nfd->init()) return {nullptr, err};
            nfd->setAddrs(&sa);
            return {nfd, nullptr};
        }
        int e = errno;
        if (e == EINTR || e == ECONNABORTED) continue;
        if (e == EAGAIN) {
            if (int pe = runtime::pollWait(pd_, 'r')) {
                decref();
                return {nullptr, opError(pe)};
            }
            continue;
        }
        decref();
        return {nullptr, errnoError(e)};
    }
}

error netfd::connect(const void* sa, unsigned salen, int64 deadline) {
    if (!incref()) return ErrClosed;
    struct guard {
        netfd* fd;
        ~guard() { fd->decref(); }
    } g{this};

    for (;;) {
        int r = ::connect(sysfd_, static_cast<const sockaddr*>(sa), salen);
        if (r == 0) return nullptr;
        int e = errno;
        if (e == EINTR) continue;
        if (e == EINPROGRESS || e == EALREADY) break;
        if (e == EISCONN) return nullptr;
        return errnoError(e);
    }
    if (deadline != 0) runtime::pollSetDeadline(pd_, deadline, 'w');
    for (;;) {
        if (int pe = runtime::pollWait(pd_, 'w')) {
            if (deadline != 0) runtime::pollSetDeadline(pd_, 0, 'w');
            return opError(pe);
        }
        int soerr = 0;
        socklen_t len = sizeof(soerr);
        if (getsockopt(sysfd_, SOL_SOCKET, SO_ERROR, &soerr, &len) < 0) return errnoError(errno);
        if (soerr == EINPROGRESS || soerr == EALREADY || soerr == EINTR) continue;
        if (deadline != 0) runtime::pollSetDeadline(pd_, 0, 'w');
        if (soerr != 0 && soerr != EISCONN) return errnoError(soerr);
        return nullptr;
    }
}

error netfd::shutdown(int how) {
    if (!incref()) return ErrClosed;
    int r = ::shutdown(sysfd_, how);
    int e = errno;
    decref();
    return r < 0 ? errnoError(e) : nullptr;
}

error netfd::setsockoptInt(int level, int name, int value) {
    if (!incref()) return ErrClosed;
    int r = ::setsockopt(sysfd_, level, name, &value, sizeof(value));
    int e = errno;
    decref();
    return r < 0 ? os::NewSyscallError("setsockopt", errnoError(e)) : nullptr;
}

error netfd::SetDeadline(time::Time t, int mode) {
    if (!incref()) return ErrClosed;
    int64 d = 0;
    if (!t.IsZero()) {
        int64 dur = time::Until(t).ns;
        d = dur <= 0 ? -1 : runtime::nanotime() + dur;
    }
    runtime::pollSetDeadline(pd_, d, mode);
    decref();
    return nullptr;
}

error netfd::connect(const ptr<context::Context>& ctx, const void* sa, unsigned salen, sockaddr_storage* peer,
                     bool* havePeer) {
    *havePeer = false;
    if (!incref()) return ErrClosed;
    struct guard {
        netfd* fd;
        ~guard() { fd->decref(); }
    } g{this};

    int e = 0;
    for (;;) {
        e = ::connect(sysfd_, static_cast<const sockaddr*>(sa), salen) == 0 ? 0 : errno;
        if (e != EINTR) break;
    }
    switch (e) {
    case EINPROGRESS:
    case EALREADY:
        break;
    case 0:
    case EISCONN:
        if (ctx->Err()) return mapErr(ctx->Err());
        return nullptr;
    default:
        return os::NewSyscallError("connect", errnoError(e));
    }

    // Done when ctx is: a write deadline in the past wakes the wait (Go's
    // context.AfterFunc). 0: waiting, 1: fired, 2: stopped.
    auto done = ctx->Done();
    auto state = std::make_shared<std::atomic<int>>(0);
    chan<empty> stop;
    if (done) {
        if (auto d = ctx->Deadline()) SetDeadline(*d, 'w');
        stop = make_chan<empty>();
        ptr<netfd> self(this);
        go([done, stop, state, self] {
            select(recv(done, [&](empty) {
                       int want = 0;
                       if (state->compare_exchange_strong(want, 1)) runtime::pollSetDeadline(self->pd_, -1, 'w');
                   }),
                   recv(stop, [](empty) {}));
        });
    }
    auto finish = [&](error ret) -> error {
        if (done) {
            int want = 0;
            bool stopped = state->compare_exchange_strong(want, 2);
            stop.close();
            runtime::pollSetDeadline(pd_, 0, 'w');
            if (!stopped && !ret) ret = mapErr(ctx->Err());
        }
        return ret;
    };

    for (;;) {
        if (int pe = runtime::pollWait(pd_, 'w')) {
            if (done && ctx->Err()) return finish(mapErr(ctx->Err()));
            return finish(opError(pe));
        }
        int soerr = 0;
        socklen_t len = sizeof(soerr);
        if (getsockopt(sysfd_, SOL_SOCKET, SO_ERROR, &soerr, &len) < 0) {
            return finish(os::NewSyscallError("getsockopt", errnoError(errno)));
        }
        switch (soerr) {
        case EINPROGRESS:
        case EALREADY:
        case EINTR:
            continue;
        case EISCONN:
            return finish(nullptr);
        case 0: {
            // The connection may have been refused yet look connected;
            // getpeername tells.
            socklen_t plen = sizeof(*peer);
            std::memset(peer, 0, sizeof(*peer));
            if (getpeername(sysfd_, reinterpret_cast<sockaddr*>(peer), &plen) == 0) {
                *havePeer = true;
                return finish(nullptr);
            }
            continue;
        }
        default:
            return finish(os::NewSyscallError("connect", errnoError(soerr)));
        }
    }
}

std::pair<int64, error> netfd::writeBuffers(std::vector<slice<byte>>& v) {
    std::lock_guard l(wmu_);
    if (!incref()) return {0, ErrClosed};
    if (int pe = runtime::pollReset(pd_, 'w')) {
        decref();
        return {0, opError(pe)};
    }
    // Go's maxVec: the iovecs of one writev(2).
    constexpr std::size_t maxVec = 1024;
    int64 total = 0;
    error err;
    std::vector<iovec> iovs;
    std::size_t first = 0;  // the first buffer not yet written in full
    std::size_t off = 0;    // bytes of it written
    for (;;) {
        while (first < v.size() && v[first].size() == off) {
            first++;
            off = 0;
        }
        if (first == v.size()) break;
        iovs.clear();
        for (std::size_t i = first; i < v.size() && iovs.size() < maxVec; i++) {
            std::size_t skip = i == first ? off : 0;
            if (v[i].size() == skip) continue;
            iovs.push_back({v[i].data() + skip, v[i].size() - skip});
        }
        ssize_t n = ::writev(sysfd_, iovs.data(), static_cast<int>(iovs.size()));
        if (n < 0) {
            int e = errno;
            if (e == EINTR) continue;
            if (e == EAGAIN) {
                if (int pe = runtime::pollWait(pd_, 'w')) {
                    err = opError(pe);
                    break;
                }
                continue;
            }
            err = os::NewSyscallError("writev", errnoError(e));
            break;
        }
        total += n;
        // Consume n bytes.
        std::size_t left = static_cast<std::size_t>(n);
        while (left > 0) {
            std::size_t room = v[first].size() - off;
            if (left < room) {
                off += left;
                left = 0;
            } else {
                left -= room;
                first++;
                off = 0;
            }
        }
    }
    decref();
    // Drop what was written.
    std::vector<slice<byte>> rest;
    for (std::size_t i = first; i < v.size(); i++) rest.push_back(i == first ? v[i].Sub(off) : v[i]);
    v = std::move(rest);
    return {total, err};
}

error netfd::rawControl(const std::function<void(uintptr)>& f) {
    if (!incref()) return ErrClosed;
    f(static_cast<uintptr>(sysfd_));
    decref();
    return nullptr;
}

error netfd::rawRead(const std::function<bool(uintptr)>& f) {
    std::lock_guard l(rmu_);
    if (!incref()) return ErrClosed;
    if (int pe = runtime::pollReset(pd_, 'r')) {
        decref();
        return opError(pe);
    }
    for (;;) {
        if (f(static_cast<uintptr>(sysfd_))) break;
        if (int pe = runtime::pollWait(pd_, 'r')) {
            decref();
            return opError(pe);
        }
    }
    decref();
    return nullptr;
}

error netfd::rawWrite(const std::function<bool(uintptr)>& f) {
    std::lock_guard l(wmu_);
    if (!incref()) return ErrClosed;
    if (int pe = runtime::pollReset(pd_, 'w')) {
        decref();
        return opError(pe);
    }
    for (;;) {
        if (f(static_cast<uintptr>(sysfd_))) break;
        if (int pe = runtime::pollWait(pd_, 'w')) {
            decref();
            return opError(pe);
        }
    }
    decref();
    return nullptr;
}

error netfd::prepare(int mode) {
    if (!incref()) return ErrClosed;
    int pe = runtime::pollReset(pd_, mode);
    decref();
    return pe ? opError(pe) : nullptr;
}

error netfd::wait(int mode) {
    if (!incref()) return ErrClosed;
    int pe = runtime::pollWait(pd_, mode);
    decref();
    return pe ? opError(pe) : nullptr;
}

error netfd::getsockoptInt(int level, int name, int* value) {
    if (!incref()) return ErrClosed;
    socklen_t len = sizeof(*value);
    int r = ::getsockopt(sysfd_, level, name, value, &len);
    int e = errno;
    decref();
    return r < 0 ? errnoError(e) : nullptr;
}

error netfd::setsockoptLinger(int sec) {
    if (!incref()) return ErrClosed;
    linger l{};
    if (sec >= 0) {
        l.l_onoff = 1;
        l.l_linger = sec;
    }
    int r = ::setsockopt(sysfd_, SOL_SOCKET, SO_LINGER, &l, sizeof(l));
    int e = errno;
    decref();
    return r < 0 ? os::NewSyscallError("setsockopt", errnoError(e)) : nullptr;
}

}  // namespace gopp::net
