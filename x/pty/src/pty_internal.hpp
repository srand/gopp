// What the sources of x/pty share.
#pragma once

#include <gopp/pty.hpp>

namespace gopp::pty::detail {

// An ioctl on the File's descriptor, through its SyscallConn, which keeps
// the File on the poller (creack's ioctlNonblock).
error ioctl(const ptr<os::File>& f, uintptr cmd, void* arg);

}  // namespace gopp::pty::detail
