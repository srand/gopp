// Sockets on Windows, after Go 1.27.3's net/fd_windows.go and
// fd_posix.go: an overlapped Winsock socket in an internal/poll FD on the
// runtime's completion port. Reads and writes are WSARecv and WSASend,
// accepts AcceptEx, connects ConnectEx, as in Go.
#if defined(_WIN32)

#include "dial.hpp"
#include "sock.hpp"

#include "../runtime/runtime.hpp"

#include <gopp/chan.hpp>
#include <gopp/runtime.hpp>

#include <mstcpip.h>
#include <mswsock.h>

#include <atomic>
#include <cstring>
#include <memory>

namespace gopp::net {

namespace {

// The errors of poll's FD as net reports them: Go's net.ErrClosed is
// poll.ErrNetClosing.
error mapPoll(error err) {
    if (err == poll::ErrNetClosing) return ErrClosed;
    return err;
}

SOCKET sock(sysSock s) noexcept { return static_cast<SOCKET>(s); }

error wsaError() { return errnoError(::WSAGetLastError()); }

// Go's canUseConnectEx: ConnectEx can't connect connectionless sockets.
bool canUseConnectEx(std::string_view net) { return net == "tcp" || net == "tcp4" || net == "tcp6"; }

// The syscall Sockaddr of a sockaddr.
ptr<syscall::Sockaddr> toSockaddr(const void* sa, unsigned salen) {
    syscall::RawSockaddrAny rsa;
    std::memcpy(rsa.Raw.data(), sa, std::min<std::size_t>(salen, rsa.Raw.size()));
    return rsa.Sockaddr(static_cast<int>(salen)).first;
}

// The sockaddr of a syscall Sockaddr, zeroed past its length.
void fromSockaddr(const syscall::Sockaddr* sa, sockaddr_storage* out) {
    std::memset(out, 0, sizeof(*out));
    if (sa) sa->raw(std::span<byte>(reinterpret_cast<byte*>(out), sizeof(*out)));
}

}  // namespace

// Go's zoneCache, from the interfaces' table (GetAdaptersAddresses).
string zoneName(uint32_t index) {
    if (index == 0) return {};
    if (auto [ifi, err] = InterfaceByIndex(static_cast<int>(index)); !err) return ifi->Name;
    return string(std::to_string(index));
}

uint32_t zoneIndex(std::string_view zone) {
    if (zone.empty()) return 0;
    if (auto [ifi, err] = InterfaceByName(zone); !err) return static_cast<uint32_t>(ifi->Index);
    uint32_t n = 0;
    for (char c : zone) {
        if (c < '0' || c > '9') return 0;
        n = n * 10 + uint32_t(c - '0');
    }
    return n;
}

netfd::netfd(sysSock sysfd, int family, int sotype, string net)
    : pfd_(sysfd, poll::fileKind::net), family_(family), sotype_(sotype), net_(std::move(net)) {
    pfd_.IsStream = sotype == SOCK_STREAM;
    pfd_.ZeroReadIsEOF = sotype != SOCK_DGRAM && sotype != SOCK_RAW;
}

// poll::FD's destructor closes a socket that Close wasn't called for.
netfd::~netfd() = default;

error netfd::init() {
    if (error err = pfd_.Init(poll::fileKind::net, true)) return err;
    if (net_ == "udp" || net_ == "udp4" || net_ == "udp6") {
        // As Go: no PORT_UNREACHABLE (go.dev/issue/5834) or
        // NET_UNREACHABLE (go.dev/issue/68614) errors on later reads.
        DWORD flag = 0;
        std::span<const byte> in(reinterpret_cast<const byte*>(&flag), sizeof flag);
        if (auto [n, err] = pfd_.WSAIoctl(SIO_UDP_CONNRESET, in, {}); err) {
            return os::NewSyscallError("wsaioctl", err);
        }
        // Deviation: Windows before 10 1709, and wine, lack
        // SIO_UDP_NETRESET (WSAEOPNOTSUPP); go++ goes on without it.
        constexpr uint32 sioUdpNetreset = _WSAIOW(IOC_VENDOR, 15);
        if (auto [n, err] = pfd_.WSAIoctl(sioUdpNetreset, in, {}); err) {
            auto* e = dynamic_cast<const syscall::Errno*>(err.get());
            if (!e || e->Code != WSAEOPNOTSUPP) return os::NewSyscallError("wsaioctl", err);
        }
    }
    return nullptr;
}

void netfd::setAddrs(const sockaddr_storage* raddrSa) {
    sockaddr_storage sa{};
    socklen_t len = sizeof(sa);
    if (::getsockname(sock(sysfd()), reinterpret_cast<sockaddr*>(&sa), &len) == 0) laddr = sockaddrToAddr(sa, sotype_);
    if (raddrSa) {
        raddr = sockaddrToAddr(*raddrSa, sotype_);
        return;
    }
    sockaddr_storage pa{};
    len = sizeof(pa);
    if (::getpeername(sock(sysfd()), reinterpret_cast<sockaddr*>(&pa), &len) == 0) raddr = sockaddrToAddr(pa, sotype_);
}

std::pair<ptr<os::File>, error> netfd::dup() {
    // Go's netFD.dup duplicates the socket into an os.File that closes it
    // with closesocket; go++'s os::File has no such kind yet.
    return {nullptr, syscall::EWINDOWS_};
}

error netfd::Close() { return mapPoll(pfd_.Close()); }

std::pair<isize, error> netfd::Read(std::span<byte> p) {
    if (p.empty()) {
        // As on Linux: a zero-byte read returns at once.
        if (error err = pfd_.RawControl([](uintptr) {})) return {0, mapPoll(err)};
        return {0, nullptr};
    }
    auto [n, err] = pfd_.Read(p);
    return {n, mapPoll(err)};
}

std::pair<isize, error> netfd::Write(std::span<const byte> p) {
    if (sotype_ != SOCK_STREAM) {
        // One packet, even an empty one.
        auto [n, err] = pfd_.WriteTo(p, nullptr, 0);
        return {n, mapPoll(err)};
    }
    auto [n, err] = pfd_.Write(p);
    return {n, mapPoll(err)};
}

std::tuple<isize, isize, int, error> netfd::readMsg(std::span<byte> p, std::span<byte> oob, int flags,
                                                    sockaddr_storage* from) {
    int fromlen = 0;
    auto [n, oobn, rflags, err] = pfd_.ReadMsg(p, oob, flags, from, &fromlen);
    if (!err && fromlen == 0) from->ss_family = AF_UNSPEC;
    return {n, oobn, rflags, mapPoll(err)};
}

std::tuple<isize, isize, error> netfd::writeMsg(std::span<const byte> p, std::span<const byte> oob, const void* sa,
                                                unsigned salen) {
    auto [n, oobn, err] = pfd_.WriteMsg(p, oob, sa, static_cast<int>(salen));
    return {n, oobn, mapPoll(err)};
}

std::pair<ptr<netfd>, error> netfd::accept() {
    alignas(8) std::array<byte, 2 * poll::FD::acceptAddrLen> addrs{};
    auto [s, call, err] = pfd_.Accept([&] { return sysSocket(family_, sotype_, 0); }, std::span(addrs));
    if (err) {
        if (!call.empty()) err = os::NewSyscallError(string(call), err);
        return {nullptr, mapPoll(err)};
    }
    auto nfd = make_ptr<netfd>(s, family_, sotype_, net_);
    if (error ierr = nfd->init()) {
        nfd->Close();
        return {nullptr, ierr};
    }
    // The local and peer addresses, from AcceptEx's buffer.
    auto [la, ra] = syscall::GetAcceptExSockaddrs(addrs, poll::FD::acceptAddrLen);
    sockaddr_storage lsa, rsa;
    fromSockaddr(la.get(), &lsa);
    fromSockaddr(ra.get(), &rsa);
    nfd->laddr = sockaddrToAddr(lsa, sotype_);
    nfd->raddr = sockaddrToAddr(rsa, sotype_);
    if (!nfd->laddr || !nfd->raddr) nfd->setAddrs(ra ? &rsa : nullptr);
    return {nfd, nullptr};
}

error netfd::connect(const ptr<context::Context>& ctx, const void* sa, unsigned salen, sockaddr_storage* peer,
                     bool* havePeer) {
    *havePeer = false;
    std::memset(peer, 0, sizeof(*peer));

    // Go's netFD.connect: the context's deadline and cancellation become
    // a write deadline, which cancels ConnectEx. 0: waiting, 1: fired,
    // 2: stopped.
    auto done = ctx->Done();
    auto state = std::make_shared<std::atomic<int>>(0);
    chan<empty> stop;
    chan<empty> fired;
    if (done) {
        if (ctx->Err()) {
            pfd_.SetDeadline(time::Unix(1, 0), 'w');  // aLongTimeAgo
        } else {
            if (auto d = ctx->Deadline()) pfd_.SetDeadline(*d, 'w');
            stop = make_chan<empty>();
            fired = make_chan<empty>();
            ptr<netfd> self(this);
            go([done, stop, fired, state, self] {
                select(recv(done, [&](empty) {
                           int want = 0;
                           if (state->compare_exchange_strong(want, 1)) {
                               self->pfd_.SetDeadline(time::Unix(1, 0), 'w');
                               fired.close();
                           }
                       }),
                       recv(stop, [](empty) {}));
            });
        }
    }
    auto finish = [&](error ret) -> error {
        if (done) {
            if (stop) {
                int want = 0;
                if (!state->compare_exchange_strong(want, 2)) fired.recv();  // wait for its SetDeadline
                stop.close();
            }
            pfd_.SetDeadline(time::Time{}, 'w');
        }
        return ret;
    };

    auto ra = toSockaddr(sa, salen);
    if (!ra) return finish(os::NewSyscallError("connect", syscall::EAFNOSUPPORT_));
    if (!canUseConnectEx(net_.view())) {
        // A blocking connect, as Go's connectFunc.
        error err = syscall::Connect(sysfd(), *ra);
        if (!err && done && ctx->Err()) err = mapErr(ctx->Err());
        return finish(err ? os::NewSyscallError("connect", err) : error());
    }
    // ConnectEx needs a bound socket.
    if (!bound) {
        sockaddr_storage la{};
        la.ss_family = static_cast<ADDRESS_FAMILY>(family_);
        int lalen = family_ == AF_INET6 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in);
        if (::bind(sock(sysfd()), reinterpret_cast<const sockaddr*>(&la), lalen) != 0) {
            return finish(os::NewSyscallError("bind", wsaError()));
        }
        bound = true;
    }
    // On loopback, make ConnectEx fail at once if nothing listens, rather
    // than after 2s of SYN retransmissions (Go's TCP_INITIAL_RTO_PARAMETERS).
    bool loopback = false;
    if (family_ == AF_INET) {
        loopback = reinterpret_cast<const sockaddr_in*>(sa)->sin_addr.s_net == 127;
    } else if (family_ == AF_INET6) {
        loopback = IN6_IS_ADDR_LOOPBACK(&reinterpret_cast<const sockaddr_in6*>(sa)->sin6_addr);
    }
    if (loopback) {
        TCP_INITIAL_RTO_PARAMETERS params{};
        params.Rtt = TCP_INITIAL_RTO_UNSPECIFIED_RTT;
        params.MaxSynRetransmissions = TCP_INITIAL_RTO_NO_SYN_RETRANSMISSIONS;
        // Only an optimization: its failure doesn't matter.
        pfd_.WSAIoctl(SIO_TCP_INITIAL_RTO, std::span(reinterpret_cast<const byte*>(&params), sizeof params), {});
    }
    if (error err = pfd_.ConnectEx(*ra)) {
        if (done && ctx->Err()) return finish(mapErr(ctx->Err()));
        if (errors::As<Errno>(err)) err = os::NewSyscallError("connectex", err);
        return finish(mapPoll(err));
    }
    // Refresh the socket's properties.
    SOCKET s = sock(sysfd());
    if (::setsockopt(s, SOL_SOCKET, SO_UPDATE_CONNECT_CONTEXT, nullptr, 0) != 0) {
        return finish(os::NewSyscallError("setsockopt", wsaError()));
    }
    error ret = finish(nullptr);
    if (!ret && done && state->load() == 1) ret = mapErr(ctx->Err());
    return ret;
}

std::pair<int64, error> netfd::writeBuffers(std::vector<slice<byte>>& v) {
    auto [n, err] = pfd_.Writev(v);
    return {n, mapPoll(err)};
}

error netfd::rawControl(const std::function<void(uintptr)>& f) { return mapPoll(pfd_.RawControl(f)); }
error netfd::rawRead(const std::function<bool(uintptr)>& f) { return mapPoll(pfd_.RawRead(f)); }
error netfd::rawWrite(const std::function<bool(uintptr)>& f) { return mapPoll(pfd_.RawWrite(f)); }

error netfd::getsockoptInt(int level, int name, int* value) {
    error serr;
    error err = pfd_.RawControl([&](uintptr s) {
        auto [v, e] = syscall::GetsockoptInt(s, level, name);
        *value = v;
        serr = e;
    });
    return err ? mapPoll(err) : serr;
}

error netfd::setsockoptInt(int level, int name, int value) {
    error serr;
    error err = pfd_.RawControl([&](uintptr s) { serr = syscall::SetsockoptInt(s, level, name, value); });
    if (err) return mapPoll(err);
    return serr ? os::NewSyscallError("setsockopt", serr) : nullptr;
}

error netfd::setsockoptLinger(int sec) {
    LINGER l{};
    if (sec >= 0) {
        l.l_onoff = 1;
        l.l_linger = static_cast<u_short>(sec);
    }
    error serr;
    error err = pfd_.RawControl([&](uintptr s) {
        serr = syscall::Setsockopt(s, SOL_SOCKET, SO_LINGER, std::span(reinterpret_cast<const byte*>(&l), sizeof l));
    });
    if (err) return mapPoll(err);
    return serr ? os::NewSyscallError("setsockopt", serr) : nullptr;
}

error netfd::shutdown(int how) {
    error serr;
    error err = pfd_.RawControl([&](uintptr s) { serr = syscall::Shutdown(s, how); });
    if (err) return mapPoll(err);
    return serr ? os::NewSyscallError("shutdown", serr) : nullptr;
}

error netfd::SetDeadline(time::Time t, int mode) { return mapPoll(pfd_.SetDeadline(t, mode)); }

std::pair<uint32, error> netfd::wsaIoctl(uint32 code, std::span<const byte> in, std::span<byte> out) {
    auto [n, err] = pfd_.WSAIoctl(code, in, out);
    return {n, mapPoll(err)};
}

}  // namespace gopp::net

#endif  // _WIN32
