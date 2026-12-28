// The term package of golang.org/x/term (v0.41.0), for Linux, macOS and Windows:
// whether a descriptor is a terminal, raw mode, the window size, and
// reading a password without echo. On Windows, as in x/term, fd is a
// console handle (int(os::Stdin.Fd()) and the like), and the terminal's
// state is its console mode.
//
//     auto [old, err] = term::MakeRaw(0);
//     if (err) return err;
//     ...
//     term::Restore(0, old);
//
// Only term.go's functions are ported, not terminal.go's line editor
// (Terminal, NewTerminal).
#pragma once

#ifndef GOPP_MODULE
#include <gopp/base.hpp>
#include <gopp/errors.hpp>
#include <gopp/ptr.hpp>
#include <gopp/slice.hpp>
#if !defined(_WIN32)
#include <gopp/sys/unix.hpp>
#endif

#include <tuple>
#include <utility>
#endif

namespace gopp::term {

// term.State: the state of a terminal, from MakeRaw or GetState.
struct State : public object {
#if defined(_WIN32)
    uint32 mode = 0;  // the console mode (GetConsoleMode)
#else
    unix::Termios termios;
#endif
};

// term.IsTerminal: whether fd is a terminal.
bool IsTerminal(int fd);

// term.MakeRaw: puts the terminal fd in raw mode (as cfmakeraw(3); on
// Windows, a console input handle without echo, line input and processed
// input, with virtual terminal input) and returns its previous state, for
// Restore.
std::pair<ptr<State>, error> MakeRaw(int fd);

// term.GetState: the terminal's current state, which Restore can bring
// back, after a signal for example.
std::pair<ptr<State>, error> GetState(int fd);

// term.Restore: puts the terminal back in oldState.
error Restore(int fd, const ptr<State>& oldState);

// term.GetSize: the terminal's visible width and height, in characters.
std::tuple<int, int, error> GetSize(int fd);

// term.ReadPassword: reads a line from the terminal fd with echo turned
// off, and returns it without the newline. The terminal's state is
// restored afterwards. Waiting for input parks the fiber (on Linux the reads go
// through io_uring; on macOS they block a thread) unless fd is non-blocking. On Windows the reads go
// through a duplicate of the handle, as an os::File.
std::pair<slice<byte>, error> ReadPassword(int fd);

}  // namespace gopp::term
