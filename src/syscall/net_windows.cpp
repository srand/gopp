// The socket calls of the syscall package on Windows, after Go 1.27.3's
// syscall_windows.go (Socket, Bind, Connect, Getsockname, Getpeername,
// Listen, Shutdown, Closesocket, Setsockopt, WSAIoctl, LoadConnectEx,
// ConnectEx, the Sockaddr types and RawSockaddrAny.Sockaddr),
// internal/syscall/windows's WSASocket and internal/poll's InitWSA.
#if defined(_WIN32)

#include <gopp/errors.hpp>
#include <gopp/runtime.hpp>
#include <gopp/syscall.hpp>

#include "../runtime/runtime.hpp"
#include "../runtime/windows.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <afunix.h>

#include <algorithm>
#include <cstddef>
#include <cstring>

namespace gopp::syscall {

const error WSAEINVAL_ = errnoError(10022);
const error WSAEMSGSIZE_ = errnoError(10040);
const error WSAEAFNOSUPPORT_ = errnoError(10047);
const error WSAEADDRINUSE_ = errnoError(10048);
const error WSAEADDRNOTAVAIL_ = errnoError(10049);
const error WSAENETUNREACH_ = errnoError(10051);
const error WSAENOTCONN_ = errnoError(10057);
const error WSAETIMEDOUT_ = errnoError(10060);
const error WSAECONNREFUSED_ = errnoError(10061);
const error WSAEHOSTUNREACH_ = errnoError(10065);

static_assert(sizeof(RawSockaddrAny) == sizeof(SOCKADDR_STORAGE));
static_assert(AF_INET6_ == AF_INET6 && SOL_SOCKET_ == SOL_SOCKET && SO_UPDATE_ACCEPT_CONTEXT_ == SO_UPDATE_ACCEPT_CONTEXT &&
              SO_UPDATE_CONNECT_CONTEXT_ == SO_UPDATE_CONNECT_CONTEXT && SOMAXCONN_ == SOMAXCONN &&
              IPV6_V6ONLY_ == IPV6_V6ONLY && SO_RCVBUF_ == SO_RCVBUF && SO_TYPE_ == SO_TYPE);

namespace {

error wsaErr() { return errnoError(::WSAGetLastError()); }

SOCKET sock(Handle s) noexcept { return static_cast<SOCKET>(s); }

// Go's internal/poll.InitWSA: Winsock 2.2, once. WSAStartup neither
// blocks nor parks, so a function-local static is safe.
error initWSA() {
    static const error err = [] {
        WSADATA d;
        int e = ::WSAStartup(MAKEWORD(2, 2), &d);
        return e ? errors::detail::forever(errnoError(e)) : error();
    }();
    return err;
}

}  // namespace

error WSAStartup(uint32 verreq) {
    WSADATA d;
    int e = ::WSAStartup(static_cast<WORD>(verreq), &d);
    return e ? errnoError(e) : nullptr;
}

uint32 SockaddrInet4::raw(std::span<byte> buf) const {
    if (Port < 0 || Port > 0xffff || buf.size() < sizeof(sockaddr_in)) return 0;
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(static_cast<u_short>(Port));
    std::memcpy(&sa.sin_addr, Addr.data(), Addr.size());
    std::memcpy(buf.data(), &sa, sizeof sa);
    return sizeof sa;
}

uint32 SockaddrInet6::raw(std::span<byte> buf) const {
    if (Port < 0 || Port > 0xffff || buf.size() < sizeof(sockaddr_in6)) return 0;
    sockaddr_in6 sa{};
    sa.sin6_family = AF_INET6;
    sa.sin6_port = htons(static_cast<u_short>(Port));
    sa.sin6_scope_id = ZoneId;
    std::memcpy(&sa.sin6_addr, Addr.data(), Addr.size());
    std::memcpy(buf.data(), &sa, sizeof sa);
    return sizeof sa;
}

uint32 SockaddrUnix::raw(std::span<byte> buf) const {
    // Go's SockaddrUnix.sockaddr: the name and its NUL, unless it fills
    // the path; '@' (or a NUL) starts an abstract name, which has no NUL.
    sockaddr_un sa{};
    std::string_view name = Name.view();
    std::size_t n = name.size();
    if (n > sizeof sa.sun_path || buf.size() < sizeof sa) return 0;
    if (n == sizeof sa.sun_path && name[0] != '@') return 0;
    sa.sun_family = AF_UNIX;
    std::memcpy(sa.sun_path, name.data(), n);
    uint32 sl = sizeof(sa.sun_family);
    if (n > 0) sl += static_cast<uint32>(n) + 1;
    if (sa.sun_path[0] == '@' || (sa.sun_path[0] == 0 && sl > 3)) {
        sa.sun_path[0] = 0;
        sl--;
    }
    std::memcpy(buf.data(), &sa, sizeof sa);
    return sl;
}

std::pair<ptr<syscall::Sockaddr>, error> RawSockaddrAny::Sockaddr(int len) const {
    const auto* ss = reinterpret_cast<const SOCKADDR_STORAGE*>(Raw.data());
    switch (ss->ss_family) {
    case AF_INET: {
        const auto* in = reinterpret_cast<const sockaddr_in*>(ss);
        auto sa = make_ptr<SockaddrInet4>();
        sa->Port = ntohs(in->sin_port);
        std::memcpy(sa->Addr.data(), &in->sin_addr, sa->Addr.size());
        return {sa, nullptr};
    }
    case AF_INET6: {
        const auto* in = reinterpret_cast<const sockaddr_in6*>(ss);
        auto sa = make_ptr<SockaddrInet6>();
        sa->Port = ntohs(in->sin6_port);
        sa->ZoneId = in->sin6_scope_id;
        std::memcpy(sa->Addr.data(), &in->sin6_addr, sa->Addr.size());
        return {sa, nullptr};
    }
    case AF_UNIX: {
        // As Go's: an abstract name's leading NUL shows as '@'; the name
        // ends at the first NUL, or at len.
        const auto* un = reinterpret_cast<const sockaddr_un*>(ss);
        std::size_t max = sizeof un->sun_path;
        if (len > 0 && static_cast<std::size_t>(len) < offsetof(sockaddr_un, sun_path) + max) {
            max = static_cast<std::size_t>(len) > offsetof(sockaddr_un, sun_path)
                      ? static_cast<std::size_t>(len) - offsetof(sockaddr_un, sun_path)
                      : 0;
        }
        std::string name(un->sun_path, max);
        if (!name.empty() && name[0] == 0) name[0] = '@';
        if (auto nul = name.find('\0'); nul != std::string::npos) name.resize(nul);
        auto sa = make_ptr<SockaddrUnix>();
        sa->Name = string(name);
        return {sa, nullptr};
    }
    }
    return {nullptr, EAFNOSUPPORT_};
}

std::pair<Handle, error> Socket(int domain, int typ, int proto) {
    if (error err = initWSA()) return {InvalidHandle, err};
    SOCKET s = ::socket(domain, typ, proto);
    if (s == INVALID_SOCKET) return {InvalidHandle, wsaErr()};
    return {static_cast<Handle>(s), nullptr};
}

std::pair<Handle, error> WSASocket_(int domain, int typ, int proto, uint32 flags) {
    if (error err = initWSA()) return {InvalidHandle, err};
    SOCKET s = ::WSASocketW(domain, typ, proto, nullptr, 0, flags);
    if (s == INVALID_SOCKET && (flags & WSA_FLAG_NO_HANDLE_INHERIT_) && ::WSAGetLastError() == WSAEINVAL) {
        // Windows without WSA_FLAG_NO_HANDLE_INHERIT.
        s = ::WSASocketW(domain, typ, proto, nullptr, 0, flags & ~WSA_FLAG_NO_HANDLE_INHERIT_);
        if (s != INVALID_SOCKET) ::SetHandleInformation(reinterpret_cast<HANDLE>(s), HANDLE_FLAG_INHERIT, 0);
    }
    if (s == INVALID_SOCKET) return {InvalidHandle, wsaErr()};
    return {static_cast<Handle>(s), nullptr};
}

error Closesocket(Handle s) { return ::closesocket(sock(s)) == 0 ? nullptr : wsaErr(); }

namespace {

template <typename F>
error withSockaddr(const Sockaddr& sa, F f) {
    SOCKADDR_STORAGE ss{};
    uint32 n = sa.raw(std::span<byte>(reinterpret_cast<byte*>(&ss), sizeof ss));
    if (n == 0) return EINVAL_;
    return f(reinterpret_cast<const sockaddr*>(&ss), static_cast<int>(n)) == 0 ? nullptr : wsaErr();
}

std::pair<ptr<Sockaddr>, error> nameOf(Handle s, int (WSAAPI* call)(SOCKET, sockaddr*, int*)) {
    RawSockaddrAny rsa;
    int len = sizeof rsa.Raw;
    if (call(sock(s), reinterpret_cast<sockaddr*>(rsa.Raw.data()), &len) != 0) return {nullptr, wsaErr()};
    return rsa.Sockaddr(len);
}

}  // namespace

error Bind(Handle s, const Sockaddr& sa) {
    return withSockaddr(sa, [&](const sockaddr* p, int n) { return ::bind(sock(s), p, n); });
}

error Connect(Handle s, const Sockaddr& sa) {
    return withSockaddr(sa, [&](const sockaddr* p, int n) {
        runtime::blockingCall b;
        return ::connect(sock(s), p, n);
    });
}

error Listen(Handle s, int backlog) { return ::listen(sock(s), backlog) == 0 ? nullptr : wsaErr(); }

error Shutdown(Handle s, int how) { return ::shutdown(sock(s), how) == 0 ? nullptr : wsaErr(); }

std::pair<ptr<Sockaddr>, error> Getsockname(Handle s) { return nameOf(s, ::getsockname); }
std::pair<ptr<Sockaddr>, error> Getpeername(Handle s) { return nameOf(s, ::getpeername); }

error Setsockopt(Handle s, int level, int opt, std::span<const byte> value) {
    int r = ::setsockopt(sock(s), level, opt, reinterpret_cast<const char*>(value.data()), static_cast<int>(value.size()));
    return r == 0 ? nullptr : wsaErr();
}

std::pair<int, error> Getsockopt(Handle s, int level, int opt, std::span<byte> value) {
    int len = static_cast<int>(value.size());
    if (::getsockopt(sock(s), level, opt, reinterpret_cast<char*>(value.data()), &len) != 0) return {0, wsaErr()};
    return {len, nullptr};
}

error SetsockoptInt(Handle s, int level, int opt, int value) {
    return Setsockopt(s, level, opt, std::span<const byte>(reinterpret_cast<const byte*>(&value), sizeof value));
}

std::pair<int, error> GetsockoptInt(Handle s, int level, int opt) {
    int v = 0;
    auto [n, err] = Getsockopt(s, level, opt, std::span<byte>(reinterpret_cast<byte*>(&v), sizeof v));
    return {v, err};
}

std::pair<uint32, error> WSAIoctl(Handle s, uint32 code, std::span<const byte> in, std::span<byte> out) {
    DWORD ret = 0;
    int r = ::WSAIoctl(sock(s), code, const_cast<byte*>(in.data()), static_cast<DWORD>(in.size()), out.data(),
                       static_cast<DWORD>(out.size()), &ret, nullptr, nullptr);
    return {ret, r == 0 ? nullptr : wsaErr()};
}

// ---------------------------------------------------------------------------
// The extension functions (Go's loadConnectEx and mswsock's AcceptEx)

namespace {

struct extensionFns {
    LPFN_CONNECTEX connectEx = nullptr;
    LPFN_ACCEPTEX acceptEx = nullptr;
    LPFN_GETACCEPTEXSOCKADDRS getAcceptExSockaddrs = nullptr;
    error err;
};

// Loaded once, from a socket made for the purpose, as Go's
// loadConnectEx does; none of it parks.
const extensionFns& extensions() {
    static const extensionFns fns = [] {
        extensionFns f;
        if (error err = initWSA()) {
            f.err = err;
            return f;
        }
        SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET) {
            f.err = errors::detail::forever(wsaErr());
            return f;
        }
        auto load = [&](GUID guid, void* fn, std::size_t size) {
            DWORD n = 0;
            if (::WSAIoctl(s, SIO_GET_EXTENSION_FUNCTION_POINTER, &guid, sizeof guid, fn, static_cast<DWORD>(size), &n,
                           nullptr, nullptr) != 0 &&
                !f.err) {
                f.err = errors::detail::forever(wsaErr());
            }
        };
        load(WSAID_CONNECTEX, &f.connectEx, sizeof f.connectEx);
        load(WSAID_ACCEPTEX, &f.acceptEx, sizeof f.acceptEx);
        load(WSAID_GETACCEPTEXSOCKADDRS, &f.getAcceptExSockaddrs, sizeof f.getAcceptExSockaddrs);
        ::closesocket(s);
        return f;
    }();
    return fns;
}

}  // namespace

error LoadConnectEx() { return extensions().err; }

error ConnectEx(Handle s, const Sockaddr& sa, void* overlapped) {
    const auto& f = extensions();
    if (f.err) return f.err;
    SOCKADDR_STORAGE ss{};
    uint32 n = sa.raw(std::span<byte>(reinterpret_cast<byte*>(&ss), sizeof ss));
    if (n == 0) return EINVAL_;
    if (f.connectEx(sock(s), reinterpret_cast<const sockaddr*>(&ss), static_cast<int>(n), nullptr, 0, nullptr,
                    static_cast<OVERLAPPED*>(overlapped))) {
        return nullptr;
    }
    return wsaErr();
}

error AcceptEx(Handle ls, Handle as, std::span<byte> buf, uint32 addrlen, uint32* recvd, void* overlapped) {
    const auto& f = extensions();
    if (f.err) return f.err;
    DWORD n = 0;
    BOOL ok = f.acceptEx(sock(ls), sock(as), buf.data(), 0, addrlen, addrlen, &n, static_cast<OVERLAPPED*>(overlapped));
    *recvd = n;
    return ok ? nullptr : wsaErr();
}

std::pair<ptr<Sockaddr>, ptr<Sockaddr>> GetAcceptExSockaddrs(std::span<const byte> buf, uint32 addrlen) {
    const auto& f = extensions();
    if (f.err) return {nullptr, nullptr};
    sockaddr *l = nullptr, *r = nullptr;
    int llen = 0, rlen = 0;
    f.getAcceptExSockaddrs(const_cast<byte*>(buf.data()), 0, addrlen, addrlen, &l, &llen, &r, &rlen);
    auto conv = [](const sockaddr* p, int len) -> ptr<Sockaddr> {
        if (!p || len <= 0) return nullptr;
        RawSockaddrAny rsa;
        std::memcpy(rsa.Raw.data(), p, std::min<std::size_t>(static_cast<std::size_t>(len), rsa.Raw.size()));
        return rsa.Sockaddr(len).first;
    };
    return {conv(l, llen), conv(r, rlen)};
}

}  // namespace gopp::syscall

#endif  // _WIN32
