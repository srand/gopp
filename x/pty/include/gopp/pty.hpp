// The pty package of github.com/creack/pty (v1.1.24), for Linux and
// macOS: pseudo-terminals, and commands started on one.
//
//     auto [ptmx, tty, err] = pty::Open();
//     // what is written to tty is read from ptmx, and the other way round
//
//     auto cmd = exec::Command("sh");
//     auto [ptmx, err] = pty::Start(cmd);   // sh runs on the pty's terminal
//
// The pty (the master) is an os::File on the network poller: its reads
// park the fiber, and deadlines work. Unlike creack/pty, go++ makes its
// ioctls through the File's SyscallConn, which leaves the File so (Go's
// Fd() would put it in blocking mode).
//
// On macOS, as in creack/pty, the pty is in blocking mode: a Read of it
// blocks a thread, which hands its processor to another, SetDeadline fails
// with os::ErrNoDeadline, and Close doesn't end a Read.
#pragma once

#ifndef GOPP_MODULE
#include <gopp/base.hpp>
#include <gopp/errors.hpp>
#include <gopp/os.hpp>
#include <gopp/os/exec.hpp>
#include <gopp/ptr.hpp>
#include <gopp/syscall.hpp>

#include <tuple>
#include <utility>
#endif

namespace gopp::pty {

// pty.ErrUnsupported: "unsupported" (on systems without ptys; not Linux or macOS).
extern const error ErrUnsupported;

// pty.Winsize: the size of a terminal.
struct Winsize {
    uint16 Rows = 0;  // ws_row: number of rows (in cells)
    uint16 Cols = 0;  // ws_col: number of columns (in cells)
    uint16 X = 0;     // ws_xpixel: width in pixels
    uint16 Y = 0;     // ws_ypixel: height in pixels
    friend constexpr bool operator==(const Winsize&, const Winsize&) = default;
};

// pty.Open: a new pseudo-terminal: the pty (/dev/ptmx) and its terminal,
// the tty (/dev/pts/N, on macOS /dev/ttysNNN, opened without becoming the controlling terminal).
std::tuple<ptr<os::File>, ptr<os::File>, error> Open();

// pty.Start: StartWithSize with no size.
std::pair<ptr<os::File>, error> Start(const ptr<os::exec::Cmd>& cmd);
// pty.StartWithSize: starts cmd in a new session whose controlling
// terminal is a new pty's tty, which is also its standard input, output
// and error where those are nil; sizes the terminal first if ws isn't
// null. Returns the pty.
std::pair<ptr<os::File>, error> StartWithSize(const ptr<os::exec::Cmd>& cmd, const Winsize* ws);
// pty.StartWithAttrs: as StartWithSize, but with attrs as the command's
// SysProcAttr (none if null), for the rare command that must not have the
// pty as its controlling terminal.
std::pair<ptr<os::File>, error> StartWithAttrs(const ptr<os::exec::Cmd>& c, const Winsize* sz,
                                               const syscall::SysProcAttr* attrs);

// pty.Setsize: resizes the terminal t.
error Setsize(const ptr<os::File>& t, const Winsize* ws);
// pty.GetsizeFull: the size of the terminal t. Go returns a pointer.
std::pair<Winsize, error> GetsizeFull(const ptr<os::File>& t);
// pty.Getsize: the rows and columns of the terminal t.
std::tuple<int, int, error> Getsize(const ptr<os::File>& t);
// pty.InheritSize: gives tty the size of pty (on SIGWINCH, typically).
error InheritSize(const ptr<os::File>& pty, const ptr<os::File>& tty);

}  // namespace gopp::pty
