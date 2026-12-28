// The platform's calls on sockets that Go's sock_posix.go and
// ipsock_posix.go make through syscall, after sock_linux.go,
// sockopt_linux.go and sock_cloexec.go on Linux (sock_linux.cpp),
// sock_bsd.go and sockopt_bsd.go on macOS (sock_darwin.cpp), and
// sock_windows.go and sockopt_windows.go on Windows (sock_windows.cpp).
#pragma once

#include "fd.hpp"

namespace gopp::net {

// Go's sysSocket: a socket for the netpoller (non-blocking and
// close-on-exec on Linux and macOS; overlapped and not inheritable on Windows).
std::pair<sysSock, error> sysSocket(int family, int sotype, int proto);
// Closes a socket that isn't in a netfd yet.
void closeSocket(sysSock s);
// Go's listenerBacklog.
int listenerBacklog();

// Go's ipStackCapabilities.
struct ipStackCapabilities {
    bool ipv4Enabled = false;
    bool ipv6Enabled = false;
    bool ipv4MappedIPv6Enabled = false;
};
const ipStackCapabilities& ipStack();

// Go's setDefaultSockopts, setDefaultListenerSockopts and
// setDefaultMulticastSockopts.
error setDefaultSockopts(sysSock s, int family, int sotype, bool ipv6only);
error setDefaultListenerSockopts(sysSock s);
error setDefaultMulticastSockopts(sysSock s);

// bind and listen on fd's socket, as os.SyscallErrors.
error bindAddr(netfd& fd, const sockaddr_storage& sa, socklen_t len);
error listenFd(netfd& fd, int backlog);

}  // namespace gopp::net
