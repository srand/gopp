// What os's processes share on all systems, after Go's os/exec.go: the
// errors, and os.Signal's String. The rest is in exec_unix.cpp and
// exec_windows.cpp.
#include <gopp/errors.hpp>
#include <gopp/os.hpp>
#include <gopp/syscall.hpp>

namespace gopp::os {

const error ErrProcessDone = errors::detail::forever(errors::New("os: process already finished"));
const error ErrNoHandle = errors::detail::forever(errors::New("os: process handle unavailable"));

string Signal::String() const {
    if (sys_) return syscall::Signal(num_).String();
    if (p_) return p_->String();
    return string::fromStatic("<nil>");
}

}  // namespace gopp::os
