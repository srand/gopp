// FileConn, FileListener and FilePacketConn on Linux and macOS, after Go's
// net/file_unix.go.
#include "dial.hpp"
#include "ipsock.hpp"

#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>

namespace gopp::net {

namespace {

// Go's fileAddr: the name of the File in errors.
struct fileAddr final : Addr {
    string name;
    explicit fileAddr(string n) : name(std::move(n)) {}
    string Network() const override { return string::fromStatic("file+net"); }
    string String() const override { return name; }
};

// Go's newFileFD: a non-blocking copy of f's socket.
std::pair<ptr<netfd>, error> newFileFd(const ptr<os::File>& f) {
    int s = ::fcntl(static_cast<int>(f->Fd()), F_DUPFD_CLOEXEC, 0);
    if (s < 0) return {nullptr, os::NewSyscallError("dup", errnoError(errno))};
    int fl = ::fcntl(s, F_GETFL);
    if (fl < 0 || ::fcntl(s, F_SETFL, fl | O_NONBLOCK) < 0) {
        int e = errno;
        ::close(s);
        return {nullptr, os::NewSyscallError("setnonblock", errnoError(e))};
    }
    int sotype = 0;
    socklen_t optlen = sizeof(sotype);
    sockaddr_storage lsa{};
    socklen_t llen = sizeof(lsa);
    if (::getsockopt(s, SOL_SOCKET, SO_TYPE, &sotype, &optlen) < 0 ||
        ::getsockname(s, reinterpret_cast<sockaddr*>(&lsa), &llen) < 0) {
        int e = errno;
        ::close(s);
        return {nullptr, os::NewSyscallError("getsockopt", errnoError(e))};
    }
    int family = lsa.ss_family;
    if (family != AF_INET && family != AF_INET6 && family != AF_UNIX) {
        ::close(s);
        return {nullptr, errnoError(EPROTONOSUPPORT)};
    }
    // The network is the local address's.
    ptr<Addr> la = sockaddrToAddr(lsa, sotype);
    auto fd = make_ptr<netfd>(s, family, sotype, la->Network());
    if (error err = fd->init()) return {nullptr, err};
    fd->setAddrs();
    return {fd, nullptr};
}

template <typename T>
std::pair<ptr<T>, error> fileError(const ptr<os::File>& f, error err) {
    return {nullptr, opError("file", string::fromStatic("file+net"), nullptr, make_ptr<fileAddr>(f->Name()), err)};
}

}  // namespace

std::pair<ptr<Conn>, error> FileConn(const ptr<os::File>& f) {
    auto [fd, err] = newFileFd(f);
    if (err) return fileError<Conn>(f, err);
    if (dynamic_cast<TCPAddr*>(fd->laddr.get())) return {newTCPConn(fd, 15 * time::Second, KeepAliveConfig{}), nullptr};
    if (dynamic_cast<UDPAddr*>(fd->laddr.get())) return {make_ptr<UDPConn>(fd), nullptr};
    if (dynamic_cast<IPAddr*>(fd->laddr.get())) return {make_ptr<IPConn>(fd), nullptr};
    if (dynamic_cast<UnixAddr*>(fd->laddr.get())) return {make_ptr<UnixConn>(fd), nullptr};
    fd->Close();
    return fileError<Conn>(f, errnoError(EINVAL));
}

std::pair<ptr<Listener>, error> FileListener(const ptr<os::File>& f) {
    auto [fd, err] = newFileFd(f);
    if (err) return fileError<Listener>(f, err);
    if (dynamic_cast<TCPAddr*>(fd->laddr.get())) return {make_ptr<TCPListener>(fd, KeepAliveConfig{}, time::Duration(0)), nullptr};
    // A listener from a File doesn't remove the socket file when closed.
    if (auto* ua = dynamic_cast<UnixAddr*>(fd->laddr.get())) return {make_ptr<UnixListener>(fd, ua->Name, false), nullptr};
    fd->Close();
    return fileError<Listener>(f, errnoError(EINVAL));
}

std::pair<ptr<PacketConn>, error> FilePacketConn(const ptr<os::File>& f) {
    auto [fd, err] = newFileFd(f);
    if (err) return fileError<PacketConn>(f, err);
    if (dynamic_cast<UDPAddr*>(fd->laddr.get())) return {make_ptr<UDPConn>(fd), nullptr};
    if (dynamic_cast<IPAddr*>(fd->laddr.get())) return {make_ptr<IPConn>(fd), nullptr};
    if (dynamic_cast<UnixAddr*>(fd->laddr.get())) return {make_ptr<UnixConn>(fd), nullptr};
    fd->Close();
    return fileError<PacketConn>(f, errnoError(EINVAL));
}

}  // namespace gopp::net
