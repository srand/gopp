// Sockets, after Go's net/sock_posix.go, ipsock_posix.go,
// unixsock_posix.go (unixSocket) and rawconn.go. The calls they make on
// sockets are the platform's (sock.hpp): sock_linux.cpp and
// sock_windows.cpp.
#include "dial.hpp"
#include "ipsock.hpp"
#include "sock.hpp"

#if !defined(_WIN32)
#include <netinet/in.h>
#include <sys/socket.h>
#endif

namespace gopp::net {

namespace {

// The sockaddr interface of Go's IP addresses: family and isWildcard.
int addrFamily(const Addr* a) {
    ipPort ip = ipPortOf(a);
    if (!a || ip.ip.size() <= IPv4len) return AF_INET;
    if (!ip.ip.To4().empty()) return AF_INET;
    return AF_INET6;
}

bool isWildcard(const Addr* a) {
    if (!a) return true;
    if (auto* u = dynamic_cast<const UnixAddr*>(a)) return u->Name.empty();
    ipPort ip = ipPortOf(a);
    return ip.ip.empty() || ip.ip.IsUnspecified();
}

// Go's favoriteAddrFamily.
std::pair<int, bool> favoriteAddrFamily(std::string_view network, const Addr* laddr, const Addr* raddr,
                                        std::string_view mode) {
    switch (network.back()) {
    case '4': return {AF_INET, false};
    case '6': return {AF_INET6, true};
    }
    if (mode == "listen" && isWildcard(laddr)) {
        if (ipStack().ipv4MappedIPv6Enabled || !ipStack().ipv4Enabled) return {AF_INET6, false};
        if (!laddr) return {AF_INET, false};
        return {addrFamily(laddr), false};
    }
    if ((!laddr || addrFamily(laddr) == AF_INET) && (!raddr || addrFamily(raddr) == AF_INET)) return {AF_INET, false};
    return {AF_INET6, false};
}

// Go's netFD.ctrlNetwork: the network with its family, for Control.
string ctrlNetwork(const netfd& fd) {
    std::string_view net = fd.network().view();
    if (net == "unix" || net == "unixgram" || net == "unixpacket") return fd.network();
    if (net.back() == '4' || net.back() == '6') return fd.network();
    return fd.network() + (fd.family() == AF_INET ? "4" : "6");
}

// Go's netFD.dial.
error dial(netfd& fd, const ptr<context::Context>& ctx, const Addr* laddr, const Addr* raddr,
           const ControlContextFunc& ctrlCtxFn) {
    if (ctrlCtxFn) {
        auto c = newRawConn(ptr<netfd>(&fd));
        string ctrlAddr = raddr ? raddr->String() : laddr ? laddr->String() : string();
        if (error err = ctrlCtxFn(ctx, ctrlNetwork(fd).view(), ctrlAddr.view(), *c)) return err;
    }
    sockaddr_storage lsa, rsa;
    socklen_t llen = 0, rlen = 0;
    if (laddr) {
        if (error err = addrSockaddr(laddr, fd.family(), &lsa, &llen)) return err;
        if (llen != 0) {
            if (error err = bindAddr(fd, lsa, llen)) return err;
        }
    }
    if (error err = fd.init()) return err;
    if (raddr) {
        if (error err = addrSockaddr(raddr, fd.family(), &rsa, &rlen)) return err;
        sockaddr_storage crsa;
        bool connected;
        if (error err = fd.connect(ctx, &rsa, rlen, &crsa, &connected)) return err;
        // The address actually connected to, when the kernel says.
        fd.setAddrs(connected ? &crsa : nullptr);
        if (!fd.raddr) fd.raddr = ptr<Addr>(const_cast<Addr*>(raddr));
        return nullptr;
    }
    fd.setAddrs();
    return nullptr;
}

// Go's netFD.listenStream.
error listenStream(netfd& fd, const ptr<context::Context>& ctx, const Addr* laddr, int backlog,
                   const ControlContextFunc& ctrlCtxFn) {
    if (error err = setDefaultListenerSockopts(fd.sysfd())) return err;
    sockaddr_storage lsa;
    socklen_t llen;
    if (error err = addrSockaddr(laddr, fd.family(), &lsa, &llen)) return err;
    if (ctrlCtxFn) {
        auto c = newRawConn(ptr<netfd>(&fd));
        if (error err = ctrlCtxFn(ctx, ctrlNetwork(fd).view(), laddr->String().view(), *c)) return err;
    }
    if (error err = bindAddr(fd, lsa, llen)) return err;
    if (error err = listenFd(fd, backlog)) return err;
    if (error err = fd.init()) return err;
    fd.setAddrs();
    fd.raddr = nullptr;
    return nullptr;
}

// Go's netFD.listenDatagram.
error listenDatagram(netfd& fd, const ptr<context::Context>& ctx, const Addr* laddr,
                     const ControlContextFunc& ctrlCtxFn) {
    ptr<UDPAddr> wild;
    if (auto* u = dynamic_cast<const UDPAddr*>(laddr); u && !u->IP.empty() && u->IP.IsMulticast()) {
        // A multicast group: several sockets may listen on it, each bound
        // to the wildcard address with the group's port.
        if (error err = setDefaultMulticastSockopts(fd.sysfd())) return err;
        wild = make_ptr<UDPAddr>(fd.family() == AF_INET ? IPv4zero : IPv6unspecified, u->Port, u->Zone);
        laddr = wild.get();
    }
    sockaddr_storage lsa;
    socklen_t llen;
    if (error err = addrSockaddr(laddr, fd.family(), &lsa, &llen)) return err;
    if (ctrlCtxFn) {
        auto c = newRawConn(ptr<netfd>(&fd));
        if (error err = ctrlCtxFn(ctx, ctrlNetwork(fd).view(), laddr->String().view(), *c)) return err;
    }
    if (error err = bindAddr(fd, lsa, llen)) return err;
    if (error err = fd.init()) return err;
    fd.setAddrs();
    fd.raddr = nullptr;
    return nullptr;
}

// Go's rawConn and rawListener.
class rawConn final : public syscall::RawConn {
public:
    rawConn(ptr<netfd> fd, bool listener) : fd_(std::move(fd)), listener_(listener) {}

    error Control(std::function<void(uintptr)> f) override {
        if (error err = fd_->rawControl(f)) return opError("raw-control", fd_->network(), nullptr, fd_->laddr, err);
        return nullptr;
    }
    error Read(std::function<bool(uintptr)> f) override {
        if (listener_) return syscall::EINVAL_;
        if (error err = fd_->rawRead(f)) return opError("raw-read", fd_->network(), fd_->laddr, fd_->raddr, err);
        return nullptr;
    }
    error Write(std::function<bool(uintptr)> f) override {
        if (listener_) return syscall::EINVAL_;
        if (error err = fd_->rawWrite(f)) return opError("raw-write", fd_->network(), fd_->laddr, fd_->raddr, err);
        return nullptr;
    }

private:
    ptr<netfd> fd_;
    bool listener_;
};

}  // namespace

ptr<syscall::RawConn> newRawConn(ptr<netfd> fd, bool listener) { return make_ptr<rawConn>(std::move(fd), listener); }

std::pair<ptr<netfd>, error> socket(const ptr<context::Context>& ctx, std::string_view net, int family, int sotype,
                                    int proto, bool ipv6only, const Addr* laddr, const Addr* raddr,
                                    const ControlContextFunc& ctrlCtxFn) {
    auto [s, err] = sysSocket(family, sotype, proto);
    if (err) return {nullptr, err};
    if (error err = setDefaultSockopts(s, family, sotype, ipv6only)) {
        closeSocket(s);
        return {nullptr, err};
    }
    auto fd = make_ptr<netfd>(s, family, sotype, string(net));

    // A local address and no remote one: a listener, or a datagram socket
    // bound to the address, whose peer (if any) is set by its writes.
    if (laddr && !raddr) {
        if (sotype == SOCK_STREAM || sotype == SOCK_SEQPACKET) {
            if (error err = listenStream(*fd, ctx, laddr, listenerBacklog(), ctrlCtxFn)) {
                fd->Close();
                return {nullptr, err};
            }
            return {fd, nullptr};
        }
        if (sotype == SOCK_DGRAM) {
            if (error err = listenDatagram(*fd, ctx, laddr, ctrlCtxFn)) {
                fd->Close();
                return {nullptr, err};
            }
            return {fd, nullptr};
        }
    }
    if (error err = dial(*fd, ctx, laddr, raddr, ctrlCtxFn)) {
        fd->Close();
        return {nullptr, err};
    }
    return {fd, nullptr};
}

std::pair<ptr<netfd>, error> internetSocket(const ptr<context::Context>& ctx, std::string_view net, const Addr* laddr,
                                            const Addr* raddr, int sotype, int proto, std::string_view mode,
                                            const ControlContextFunc& ctrlCtxFn) {
    auto [family, ipv6only] = favoriteAddrFamily(net, laddr, raddr, mode);
    return socket(ctx, net, family, sotype, proto, ipv6only, laddr, raddr, ctrlCtxFn);
}

std::pair<ptr<netfd>, error> unixSocket(const ptr<context::Context>& ctx, std::string_view net, const UnixAddr* laddr,
                                        const UnixAddr* raddr, std::string_view mode,
                                        const ControlContextFunc& ctrlCtxFn) {
    int sotype;
    if (net == "unix") sotype = SOCK_STREAM;
    else if (net == "unixgram") sotype = SOCK_DGRAM;
    else if (net == "unixpacket") sotype = SOCK_SEQPACKET;
    else return {nullptr, make_ptr<UnknownNetworkError>(string(net))};
    if (mode == "dial") {
        if (laddr && isWildcard(laddr)) laddr = nullptr;
        if (raddr && isWildcard(raddr)) raddr = nullptr;
        if (!raddr && (sotype != SOCK_DGRAM || !laddr)) return {nullptr, errMissingAddress};
    } else if (mode != "listen") {
        return {nullptr, errors::New("unknown mode: " + std::string(mode))};
    }
    return socket(ctx, net, AF_UNIX, sotype, 0, false, laddr, raddr, ctrlCtxFn);
}

}  // namespace gopp::net
