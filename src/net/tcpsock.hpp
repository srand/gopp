// TCP's platform parts (tcpsock_linux.cpp, tcpsock_darwin.cpp,
// tcpsock_windows.cpp): the
// keep-alive options of Go's tcpsockopt_unix.go and tcpsockopt_windows.go,
// and the zero-copy paths of TCPConn's ReadFrom and WriteTo.
#pragma once

#include "fd.hpp"

#include <gopp/io.hpp>
#include <gopp/time.hpp>

#include <string_view>
#include <tuple>

namespace gopp::net {

inline constexpr time::Duration defaultTCPKeepAliveIdle = 15 * time::Second;
inline constexpr time::Duration defaultTCPKeepAliveInterval = 15 * time::Second;
inline constexpr int defaultTCPKeepAliveCount = 9;

inline int64 roundDurationUp(time::Duration d, time::Duration to) { return (d.ns + to.ns - 1) / to.ns; }

// Go's setKeepAliveIdle, setKeepAliveInterval and setKeepAliveCount: 0
// for the default, a negative value to leave the option alone.
error setKeepAliveIdle(netfd& fd, time::Duration d);
error setKeepAliveInterval(netfd& fd, time::Duration d);
error setKeepAliveCount(netfd& fd, int n);

// Go's wrapSyscallError: an Errno as an os.SyscallError of name.
error wrapSyscallError(std::string_view name, const error& err);

// TCPConn.ReadFrom's and WriteTo's fast paths: Go's spliceFrom (r a TCP
// or Unix stream connection), sendFile (r a regular os::File) and
// spliceTo (w a Unix stream connection), maybe in an io::LimitedReader.
// The bytes copied, the error, and whether the call handled the copy.
std::tuple<int64, error, bool> spliceFrom(netfd& c, io::Reader& r);
std::tuple<int64, error, bool> sendFile(netfd& c, io::Reader& r);
std::tuple<int64, error, bool> spliceTo(io::Writer& w, netfd& c);

}  // namespace gopp::net
