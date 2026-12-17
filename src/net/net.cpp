// Connections and errors, after Go's net/net.go and the address
// conversions of ipsock_posix.go and unixsock_posix.go.
#include "dial.hpp"
#include "ipsock.hpp"

#include <gopp/runtime.hpp>
#include <gopp/strings.hpp>

#if !defined(_WIN32)
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#include <string>

namespace gopp::net {

const error ErrClosed = errors::detail::forever(errors::New("use of closed network connection"));
const error ErrWriteToConnected = errors::detail::forever(errors::New("use of WriteTo with pre-connected connection"));
const error errMissingAddress = errors::detail::forever(errors::New("missing address"));

namespace {

// Go's canceledError and timeoutError.
struct canceledError final : errorInterface {
    string Error() const override { return string::fromStatic("operation was canceled"); }
    bool Is(const errorInterface* target) const noexcept override { return target == context::Canceled.get(); }
};

struct timeoutError final : errorInterface {
    string Error() const override { return string::fromStatic("i/o timeout"); }
    bool Timeout() const noexcept override { return true; }
    bool Is(const errorInterface* target) const noexcept override {
        return target == context::DeadlineExceeded.get();
    }
};

}  // namespace

const error errCanceled = errors::detail::forever(make_ptr<canceledError>());
const error errTimeout = errors::detail::forever(make_ptr<timeoutError>());

error mapErr(const error& err) {
    if (err == context::Canceled) return errCanceled;
    if (err == context::DeadlineExceeded) return errTimeout;
    return err;
}

error addrSockaddr(const Addr* a, int family, sockaddr_storage* sa, socklen_t* len) {
    *len = 0;
    if (!a) return nullptr;
    if (auto* u = dynamic_cast<const UnixAddr*>(a)) return unixSockaddr(u->Name.view(), sa, len);
    ipPort ip = ipPortOf(a);
    if (!ip.ok) return make_ptr<AddrError>(string::fromStatic("unexpected address type"), a->String());
    return ipToSockaddr(family, ip.ip, ip.port, ip.zone.view(), sa, len);
}

netfd* netfdOf(const object* c) {
    if (auto* cb = dynamic_cast<const connBase*>(c)) return cb->internalFd().get();
    return nullptr;
}

string OpError::Error() const {
    string s = Op;
    if (!Net.empty()) s = s + " " + Net;
    if (Source) s = s + " " + Source->String();
    if (Addr) {
        s = s + (Source ? "->" : " ");
        s = s + Addr->String();
    }
    return s + ": " + Err.Error();
}

gopp::error opError(std::string_view op, const string& network, ptr<Addr> source, ptr<Addr> addr, gopp::error err) {
    if (!err || err == io::EOF_) return err;
    auto e = make_ptr<OpError>();
    e->Op = string(op);
    e->Net = network;
    e->Source = std::move(source);
    e->Addr = std::move(addr);
    e->Err = std::move(err);
    return e;
}

// ---------------------------------------------------------------------------
// Connections

connBase::connBase(ptr<netfd> fd) : fd_(std::move(fd)) {}

connBase::~connBase() { fd_->Close(); }

std::pair<isize, error> connBase::Read(std::span<byte> p) {
    auto [n, err] = fd_->Read(p);
    return {n, opError("read", fd_->network(), fd_->laddr, fd_->raddr, err)};
}

std::pair<isize, error> connBase::Write(std::span<const byte> p) {
    auto [n, err] = fd_->Write(p);
    return {n, opError("write", fd_->network(), fd_->laddr, fd_->raddr, err)};
}

error connBase::Close() { return opError("close", fd_->network(), fd_->laddr, fd_->raddr, fd_->Close()); }

ptr<net::Addr> connBase::LocalAddr() const { return fd_->laddr; }
ptr<net::Addr> connBase::RemoteAddr() const { return fd_->raddr; }

error connBase::SetDeadline(time::Time t) {
    return opError("set", fd_->network(), fd_->laddr, fd_->raddr, fd_->SetDeadline(t, 'r' + 'w'));
}
error connBase::SetReadDeadline(time::Time t) {
    return opError("set", fd_->network(), fd_->laddr, fd_->raddr, fd_->SetDeadline(t, 'r'));
}
error connBase::SetWriteDeadline(time::Time t) {
    return opError("set", fd_->network(), fd_->laddr, fd_->raddr, fd_->SetDeadline(t, 'w'));
}

error connBase::SetReadBuffer(int bytes) {
    return opError("set", fd_->network(), fd_->laddr, fd_->raddr, fd_->setsockoptInt(SOL_SOCKET, SO_RCVBUF, bytes));
}
error connBase::SetWriteBuffer(int bytes) {
    return opError("set", fd_->network(), fd_->laddr, fd_->raddr, fd_->setsockoptInt(SOL_SOCKET, SO_SNDBUF, bytes));
}

std::pair<ptr<syscall::RawConn>, error> connBase::SyscallConn() { return {newRawConn(fd_), nullptr}; }

std::pair<int64, error> connBase::writeBuffers(Buffers& v) {
    auto [n, err] = fd_->writeBuffers(v);
    return {n, opError("writev", fd_->network(), fd_->laddr, fd_->raddr, err)};
}

std::pair<ptr<os::File>, error> connBase::File() {
    auto [f, err] = fd_->dup();
    if (err) return {nullptr, opError("file", fd_->network(), fd_->laddr, fd_->raddr, err)};
    return {f, nullptr};
}

// ---------------------------------------------------------------------------
// Buffers (net.go)

std::pair<int64, error> Buffers::WriteTo(io::Writer& w) {
    if (auto* c = dynamic_cast<connBase*>(&w)) return c->writeBuffers(*this);
    int64 n = 0;
    for (auto& b : *this) {
        auto [nb, err] = w.Write(b);
        n += nb;
        if (err) {
            consume(n);
            return {n, err};
        }
    }
    consume(n);
    return {n, nullptr};
}

std::pair<isize, error> Buffers::Read(std::span<byte> p) {
    isize n = 0;
    while (!p.empty() && !empty()) {
        std::size_t n0 = Copy(p, std::span<const byte>(front()));
        consume(int64(n0));
        p = p.subspan(n0);
        n += isize(n0);
    }
    if (empty()) return {n, io::EOF_};
    return {n, nullptr};
}

void Buffers::consume(int64 n) {
    std::size_t i = 0;
    while (i < size()) {
        int64 ln0 = int64((*this)[i].size());
        if (ln0 > n) {
            (*this)[i] = (*this)[i].Sub(std::size_t(n));
            break;
        }
        n -= ln0;
        (*this)[i] = slice<byte>();
        i++;
    }
    erase(begin(), begin() + std::ptrdiff_t(i));
}

}  // namespace gopp::net
