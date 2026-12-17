// A pollable socket, after Go's internal/poll.FD and net.netFD. On Linux
// it's a non-blocking descriptor on the epoll netpoller; on Windows an
// overlapped socket of Winsock in an internal/poll FD on the completion
// port (fd_windows.cpp).
#pragma once

#include "../runtime/netpoll.hpp"

#include <gopp/errors.hpp>
#include <gopp/net.hpp>
#include <gopp/os.hpp>
#include <gopp/sync.hpp>

#if defined(_WIN32)
#include "../internal/poll/fd_windows.hpp"
#include "../runtime/windows.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <afunix.h>
#else
#include <sys/socket.h>
#endif

#include <atomic>
#include <functional>
#include <span>
#include <tuple>
#include <vector>

namespace gopp::net {

#if defined(_WIN32)
// A socket: a SOCKET, as a Handle.
using sysSock = syscall::Handle;
inline constexpr int SHUT_RD = SD_RECEIVE;
inline constexpr int SHUT_WR = SD_SEND;
inline constexpr int SHUT_RDWR = SD_BOTH;
#else
// A socket: a descriptor.
using sysSock = int;
#endif

class netfd final : public object {
public:
#if defined(_WIN32)
    netfd(sysSock sysfd, int family, int sotype, string net);
#else
    netfd(int sysfd, int family, int sotype, string net)
        : sysfd_(sysfd), family_(family), sotype_(sotype), net_(std::move(net)) {}
#endif
    ~netfd() override;

    // Registers with the poller.
    error init();

    // read(2) and write(2). Write writes all of p on a stream socket, one
    // packet on another.
    std::pair<isize, error> Read(std::span<byte> p);
    std::pair<isize, error> Write(std::span<const byte> p);
    // recvmsg(2): from gets the sender (ss_family AF_UNSPEC if there's
    // none). Returns n, oobn, flags and an error.
    std::tuple<isize, isize, int, error> readMsg(std::span<byte> p, std::span<byte> oob, int flags,
                                                 sockaddr_storage* from);
    // sendmsg(2) to sa (nullptr: the peer). Returns n, oobn and an error.
    std::tuple<isize, isize, error> writeMsg(std::span<const byte> p, std::span<const byte> oob, const void* sa,
                                             unsigned salen);
    std::pair<ptr<netfd>, error> accept();
#if !defined(_WIN32)
    // Connects to the sockaddr; waits for completion or the deadline.
    error connect(const void* sa, unsigned salen, int64 deadline);
#endif
    // Go's netFD.connect: connects, giving up when ctx is done (with
    // errCanceled or errTimeout). Sets *peer to getpeername's address.
    error connect(const ptr<context::Context>& ctx, const void* sa, unsigned salen, sockaddr_storage* peer,
                  bool* havePeer);
    // writev(2) of the buffers, consuming what was written.
    std::pair<int64, error> writeBuffers(std::vector<slice<byte>>& v);
    // Go's RawControl, RawRead and RawWrite.
    error rawControl(const std::function<void(uintptr)>& f);
    error rawRead(const std::function<bool(uintptr)>& f);
    error rawWrite(const std::function<bool(uintptr)>& f);
#if !defined(_WIN32)
    // For callers doing their own non-blocking calls (splice, sendfile),
    // as Go's pollDesc's prepare and wait: prepare ('r' or 'w') before
    // the first call, and wait until the socket is readable or writable
    // after one fails with EAGAIN. Waiting doesn't reset the readiness, so
    // that an edge that came after the EAGAIN isn't lost. The locks of
    // Read or Write are taken by those callers through these.
    error prepare(int mode);
    error wait(int mode);
    sync::Mutex& readLock() noexcept { return rmu_; }
    sync::Mutex& writeLock() noexcept { return wmu_; }
#endif
    error getsockoptInt(int level, int name, int* value);
    error setsockoptLinger(int sec);
    error Close();
    error shutdown(int how);
    error SetDeadline(time::Time t, int mode);
    error setsockoptInt(int level, int name, int value);

#if defined(_WIN32)
    sysSock sysfd() const noexcept { return pfd_.Sysfd(); }
    // Go's FD.WSAIoctl, for keep-alives and UDP's connection resets.
    std::pair<uint32, error> wsaIoctl(uint32 code, std::span<const byte> in, std::span<byte> out);
    // Whether the socket was bound before connect (ConnectEx needs it).
    bool bound = false;
#else
    int sysfd() const noexcept { return sysfd_; }
#endif
    int family() const noexcept { return family_; }
    int sotype() const noexcept { return sotype_; }
    const string& network() const noexcept { return net_; }

    // Sets laddr from getsockname(2) and raddr from getpeername(2), or
    // from raddrSa when it's given.
    void setAddrs(const sockaddr_storage* raddrSa = nullptr);
    // A copy of the descriptor as an os::File (Go's netFD.dup).
    std::pair<ptr<os::File>, error> dup();
    ptr<Addr> laddr;
    ptr<Addr> raddr;

#if !defined(_WIN32)
    // Reference counting of in-flight operations against close (Go's
    // fdMutex, without its per-direction serialization queue).
    bool incref() noexcept;
    void decref() noexcept;
#endif

private:
#if defined(_WIN32)
    poll::FD pfd_;
    int family_;
    int sotype_;
    string net_;
#else
    error opError(int pollerr) const;

    int sysfd_;
    int family_;
    int sotype_;
    string net_;
    runtime::pollDesc* pd_ = nullptr;
    std::atomic<uint64_t> state_{1};  // bit 63: closed; low bits: references
    sync::Mutex rmu_;  // one reader at a time, as Go's readLock
    sync::Mutex wmu_;
#endif
};

// The Addr of a sockaddr for a socket of type sotype: a TCPAddr for
// streams and a UDPAddr for datagrams; a UnixAddr; nullptr for AF_UNSPEC.
// sa must have been zeroed before the kernel filled it in.
ptr<Addr> sockaddrToAddr(const sockaddr_storage& sa, int sotype);

// Go's zoneCache: the name of the interface of index (its number if it has
// none; "" for 0), and the index of an interface's name or number (0 if
// there's none).
string zoneName(uint32_t index);
uint32_t zoneIndex(std::string_view zone);

// Go's SockaddrUnix.sockaddr: name as a sockaddr_un. "@name" (or a name
// starting with NUL) is in the abstract namespace; "" is unnamed, which
// bind(2) gives an abstract name.
error unixSockaddr(std::string_view name, sockaddr_storage* sa, socklen_t* len);

// The network of a Unix socket of type sotype: "unix", "unixgram" or
// "unixpacket".
string unixNet(int sotype);

// net.OpError for a failed operation, unless err is nil or io::EOF_.
error opError(std::string_view op, const string& network, ptr<Addr> source, ptr<Addr> addr, error err);

extern const error errMissingAddress;
// Go's errCanceled ("operation was canceled", which is context::Canceled)
// and errTimeout ("i/o timeout", which is context::DeadlineExceeded).
extern const error errCanceled;
extern const error errTimeout;
// Go's mapErr: a context's error as the net package reports it.
error mapErr(const error& err);

// The sockaddr of a TCPAddr, UDPAddr, IPAddr or UnixAddr for family; len 0
// for nullptr.
error addrSockaddr(const Addr* a, int family, sockaddr_storage* sa, socklen_t* len);

// The descriptor of a Conn of this package, or nullptr.
netfd* netfdOf(const object* c);

// Go's ipToSockaddr: ip (nil for the wildcard), port and zone as a
// sockaddr of family.
error ipToSockaddr(int family, const IP& ip, int port, std::string_view zone, sockaddr_storage* sa,
                     socklen_t* len);

}  // namespace gopp::net
