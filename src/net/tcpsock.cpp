// TCP, after Go's net/tcpsock.go, tcpsock_posix.go and sockopt_posix.go.
// The keep-alive options, splice and sendfile are the platform's
// (tcpsock.hpp): tcpsock_linux.cpp and tcpsock_windows.cpp.
#include "dial.hpp"
#include "ipsock.hpp"
#include "tcpsock.hpp"

#if !defined(_WIN32)
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#endif

#include <limits>
#include <string>

namespace gopp::net {

error wrapSyscallError(std::string_view name, const error& err) {
    if (errors::As<Errno>(err) && !errors::As<os::SyscallError>(err)) return os::NewSyscallError(string(name), err);
    return err;
}

namespace {

// Go's selfConnect: a socket that connected to itself, which happens
// when the kernel picks the dialed port as the local one.
bool selfConnect(const ptr<netfd>& fd, const error& err) {
    if (err) return false;
    if (!fd->laddr || !fd->raddr) return true;
    ipPort l = ipPortOf(fd->laddr.get()), r = ipPortOf(fd->raddr.get());
    return l.port == r.port && l.ip.Equal(r.ip);
}

bool spuriousENOTAVAIL(const error& err) {
    auto* e = errors::As<Errno>(err);
    auto* want = errors::As<Errno>(syscall::EADDRNOTAVAIL_);
    return e && e->Code == want->Code;
}

// io::Copy's loop, without the ReaderFrom and WriterTo calls that would
// lead back here (Go's genericReadFrom and genericWriteTo).
struct writerOnly final : io::Writer {
    io::Writer& w;
    explicit writerOnly(io::Writer& w_) : w(w_) {}
    std::pair<isize, error> Write(std::span<const byte> p) override { return w.Write(p); }
};

struct readerOnly final : io::Reader {
    io::Reader& r;
    explicit readerOnly(io::Reader& r_) : r(r_) {}
    std::pair<isize, error> Read(std::span<byte> p) override { return r.Read(p); }
};

}  // namespace

netip::AddrPort TCPAddr::AddrPort() const {
    auto [na, ok] = netip::AddrFromSlice(IP);
    na = na.WithZone(Zone.view());
    return netip::AddrPortFrom(na, uint16(Port));
}

ptr<TCPAddr> TCPAddrFromAddrPort(netip::AddrPort addr) {
    return make_ptr<TCPAddr>(net::IP(addr.Addr().AsSlice()), int(addr.Port()), addr.Addr().Zone());
}

ptr<TCPConn> newTCPConn(ptr<netfd> fd, time::Duration keepAliveIdle, KeepAliveConfig keepAliveCfg) {
    fd->setsockoptInt(IPPROTO_TCP, TCP_NODELAY, 1);
    if (!keepAliveCfg.Enable && keepAliveIdle.ns >= 0) keepAliveCfg = KeepAliveConfig{.Enable = true, .Idle = keepAliveIdle};
    auto c = make_ptr<TCPConn>(std::move(fd));
    if (keepAliveCfg.Enable) c->SetKeepAliveConfig(keepAliveCfg);
    return c;
}

std::pair<int64, error> TCPConn::ReadFrom(io::Reader& r) {
    auto [n, err, handled] = spliceFrom(*fd_, r);
    if (!handled) std::tie(n, err, handled) = sendFile(*fd_, r);
    if (!handled) {
        writerOnly w(*this);
        std::tie(n, err) = io::Copy(w, r);
    }
    if (err && err != io::EOF_) err = opError("readfrom", fd_->network(), fd_->laddr, fd_->raddr, err);
    return {n, err};
}

std::pair<int64, error> TCPConn::WriteTo(io::Writer& w) {
    int64 n = 0;
    error err;
    bool handled = false;
    std::tie(n, err, handled) = spliceTo(w, *fd_);
    if (!handled) {
        readerOnly r(*this);
        writerOnly wo(w);
        std::tie(n, err) = io::Copy(wo, r);
    }
    if (err && err != io::EOF_) err = opError("writeto", fd_->network(), fd_->laddr, fd_->raddr, err);
    return {n, err};
}

error TCPConn::CloseRead() {
    return opError("close", fd_->network(), fd_->laddr, fd_->raddr, fd_->shutdown(SHUT_RD));
}

error TCPConn::CloseWrite() {
    return opError("close", fd_->network(), fd_->laddr, fd_->raddr, fd_->shutdown(SHUT_WR));
}

error TCPConn::SetLinger(int sec) {
    return opError("set", fd_->network(), fd_->laddr, fd_->raddr, fd_->setsockoptLinger(sec));
}

error TCPConn::SetKeepAlive(bool keepalive) {
    return opError("set", fd_->network(), fd_->laddr, fd_->raddr,
                    fd_->setsockoptInt(SOL_SOCKET, SO_KEEPALIVE, keepalive));
}

error TCPConn::SetKeepAlivePeriod(time::Duration d) {
    return opError("set", fd_->network(), fd_->laddr, fd_->raddr, setKeepAliveIdle(*fd_, d));
}

error TCPConn::SetNoDelay(bool noDelay) {
    return opError("set", fd_->network(), fd_->laddr, fd_->raddr,
                    fd_->setsockoptInt(IPPROTO_TCP, TCP_NODELAY, noDelay));
}

std::pair<bool, error> TCPConn::MultipathTCP() { return {isUsingMultipathTCP(*fd_), nullptr}; }

// ---------------------------------------------------------------------------
// TCPListener

TCPListener::TCPListener(ptr<netfd> fd, KeepAliveConfig keepalive, time::Duration keepAliveIdle)
    : fd_(std::move(fd)), keepalive_(keepalive), keepAliveIdle_(keepAliveIdle) {}

TCPListener::~TCPListener() { fd_->Close(); }

std::pair<ptr<TCPConn>, error> TCPListener::AcceptTCP() {
    auto [nfd, err] = fd_->accept();
    if (err) return {nullptr, opError("accept", fd_->network(), nullptr, fd_->laddr, err)};
    return {newTCPConn(nfd, keepAliveIdle_, keepalive_), nullptr};
}

std::pair<ptr<Conn>, error> TCPListener::Accept() {
    auto [c, err] = AcceptTCP();
    return {c, err};
}

error TCPListener::Close() {
    if (error err = fd_->Close()) return opError("close", fd_->network(), nullptr, fd_->laddr, err);
    return nullptr;
}

ptr<net::Addr> TCPListener::Addr() const { return fd_->laddr; }

error TCPListener::SetDeadline(time::Time t) { return fd_->SetDeadline(t, 'r' + 'w'); }

std::pair<ptr<os::File>, error> TCPListener::File() {
    auto [f, err] = fd_->dup();
    if (err) return {nullptr, opError("file", fd_->network(), nullptr, fd_->laddr, err)};
    return {f, nullptr};
}

std::pair<ptr<syscall::RawConn>, error> TCPListener::SyscallConn() { return {newRawConn(fd_, true), nullptr}; }

// ---------------------------------------------------------------------------
// Dialing and listening

std::pair<ptr<TCPConn>, error> sysDialer::dialTCP(const ptr<context::Context>& ctx, const TCPAddr* laddr,
                                                  const TCPAddr* raddr, int proto) {
    auto ctrl = ctrlCtxFn();
    auto [fd, err] = internetSocket(ctx, network.view(), laddr, raddr, SOCK_STREAM, proto, "dial", ctrl);

    // TCP has a rarely used mechanism called a 'simultaneous connection'
    // in which a socket connects to itself when it picks the dialed port
    // as its local one. Dial again a couple of times if that happens, and
    // also on a spurious EADDRNOTAVAIL.
    for (int i = 0; i < 2 && (!laddr || laddr->Port == 0) && (selfConnect(fd, err) || spuriousENOTAVAIL(err)); i++) {
        if (!err) fd->Close();
        std::tie(fd, err) = internetSocket(ctx, network.view(), laddr, raddr, SOCK_STREAM, proto, "dial", ctrl);
    }
    if (err) return {nullptr, err};
    return {newTCPConn(fd, d.KeepAlive, d.KeepAliveConfig), nullptr};
}

std::pair<ptr<TCPListener>, error> sysListener::listenTCP(const ptr<context::Context>& ctx, const TCPAddr* laddr,
                                                          int proto) {
    auto [fd, err] = internetSocket(ctx, network.view(), laddr, nullptr, SOCK_STREAM, proto, "listen", ctrlCtxFn());
    if (err) return {nullptr, err};
    return {make_ptr<TCPListener>(fd, lc.KeepAliveConfig, lc.KeepAlive), nullptr};
}

std::pair<ptr<TCPConn>, error> DialTCP(std::string_view network, const ptr<TCPAddr>& laddr, const ptr<TCPAddr>& raddr) {
    string net(network);
    if (network != "tcp" && network != "tcp4" && network != "tcp6") {
        return {nullptr, opError("dial", net, laddr, raddr, make_ptr<UnknownNetworkError>(net))};
    }
    if (!raddr) return {nullptr, opError("dial", net, laddr, nullptr, errMissingAddress)};
    sysDialer sd{.d = {}, .network = net, .address = raddr->String()};
    auto ctx = context::Background();
    auto [c, err] = sd.d.MultipathTCP() ? sd.dialMPTCP(ctx, laddr.get(), raddr.get())
                                        : sd.dialTCP(ctx, laddr.get(), raddr.get());
    if (err) return {nullptr, opError("dial", net, laddr, raddr, err)};
    return {c, nullptr};
}

std::pair<ptr<TCPListener>, error> ListenTCP(std::string_view network, const ptr<TCPAddr>& laddr0) {
    string net(network);
    if (network != "tcp" && network != "tcp4" && network != "tcp6") {
        return {nullptr, opError("listen", net, nullptr, laddr0, make_ptr<UnknownNetworkError>(net))};
    }
    ptr<TCPAddr> laddr = laddr0 ? laddr0 : make_ptr<TCPAddr>();
    sysListener sl{.lc = {}, .network = net, .address = laddr->String()};
    auto ctx = context::Background();
    auto [ln, err] = sl.lc.MultipathTCP() ? sl.listenMPTCP(ctx, laddr.get()) : sl.listenTCP(ctx, laddr.get());
    if (err) return {nullptr, opError("listen", net, nullptr, laddr0, err)};
    return {ln, nullptr};
}

}  // namespace gopp::net
