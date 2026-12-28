# go++ on macOS (arm64 and x86-64)

Status: all five milestones are done on Apple silicon: the standard library, `x/` and the
drivers. The port is for Jolt's macOS client and
workers (Jolt's ADR-0003: the macOS and Windows backends live in go++),
which need all five.

## Goals and constraints

- The same API as on Linux, with Go's semantics where Go's Darwin port
  differs from its Linux one (errors, signals, processes).
- **libSystem, not system calls.** macOS' system call numbers are private
  and change; the backends call libSystem, as Go's Darwin port does.
- **Linux and Windows unchanged.** The platform split adds no call or
  indirection on their hot paths.
- **One toolchain: GCC 16.** go++ needs static reflection (`-freflection`,
  P2996), which Apple's clang doesn't have. GCC uses Apple's assembler,
  linker and SDK.
- **Apple silicon and Intel**, as Jolt's requirements have both. macOS 26
  is the last release for Intel Macs. Intel is on hold: its code is written,
  but has never been built or run on a Mac.
- **macOS 14.4 or later**, for `os_sync_wait_on_address`.

## Building and testing

CMake is the macOS build: Jolt itself runs on macOS only once go++ does.

On Apple silicon GCC 16 is Homebrew's `gcc`. Homebrew has no GCC 16 for
Intel Macs: go++'s own is the release `macos-gcc-16.2.0` of its GitHub
repository, which `.github/workflows/macos-gcc.yml` builds once from GNU's
source with the Darwin patch that Homebrew applies. Unpack it in `/opt` and
put `/opt/gcc-16.2.0/bin` on `PATH`. It needs the Command Line Tools.

```sh
brew install gcc ninja openssl@3 zstd lz4 xz libpq pkgconf    # on an Intel Mac: without gcc
CC=gcc-16 CXX=g++-16 OPENSSL_ROOT_DIR=$(brew --prefix openssl@3) \
  cmake -S . -B build/cmake -G Ninja -DCMAKE_PREFIX_PATH=$(brew --prefix libpq)
cmake --build build/cmake
ulimit -n 4096    # x/fsnotify opens every file it watches
ctest --test-dir build/cmake --output-on-failure
```

zlib, bzip2 and SQLite are the SDK's. A library whose codec or database
isn't there isn't built.

The workflow runs the tests with `tests/run.py build/cmake/gopp_tests`: each
suite in a process of its own with a time limit. A test that hangs is named,
with the stacks of its fibers, and the others still run. It then runs them
all in one process (`--whole`), as `ctest` does.

The tests need googletest compiled with GCC: Homebrew's is compiled for
Apple's libc++, whose `std::string` isn't libstdc++'s. Name its prefix in
`CMAKE_PREFIX_PATH`; `.github/workflows/macos.yml` shows how to build it.

That workflow builds go++ and runs its tests on GitHub's `macos-15` (Apple
silicon) runners for every pull request and push to master. It is the port's reference: nobody has run
the port on another Mac.

## Source layout

As for Windows: `*_darwin.cpp`, or the mechanism's name
(`netpoll_kqueue.cpp`), with the contents inside `#if defined(__APPLE__)`,
so that the builds that glob `src/**/*.cpp` compile them to nothing. Small
differences inside a portable file use `#if defined(__APPLE__)`. The CMake
build drops Linux's files.

## std::source_location

GCC 16 misplaces what `std::source_location::current()` refers to on macOS:
its label is local to the assembler (`Lsrc_loc0`; GCC's `config/darwin.h`
makes an exception for `Lsrc_loc_impl`, a name it doesn't use), so the
linker takes the object for a part of the data before it. When that data is
an inline variable or a vtable that another file has too, the linker drops
it, and the location then names whatever comes after the copy it kept. go++
uses `gopp::detail::here()` (`base.hpp`), which copies the location to an
object with a symbol. A program that calls `current()` itself can still get
a wrong file name.

## Runtime

### Threads and futexes (`os_darwin.cpp`)

Threads are pthreads. Go's Darwin port sleeps on a mutex and condition of
each M; go++ keeps its futex design, on `os_sync_wait_on_address` and
`os_sync_wake_by_address_any`, macOS' public futex. The pseudo-Gs of
foreign threads wait on it too, as on Windows, not on
`std::atomic::wait`.

`gettid` is the thread's Mach port, and `signalThread` sends a signal to it
with `__pthread_kill`, the system call under `pthread_kill`: tracebacks
need to signal threads whose `pthread_t` they don't have. Preemption uses
SIGURG, as on Linux. `NumCPU` is `hw.ncpu`, as Go's: macOS has no affinity
masks. `nanotime` is `CLOCK_UPTIME_RAW` (`mach_absolute_time`), as Go's: it
stands still while the machine sleeps.

### Fibers and stacks

The context switches are Linux's for x86-64 and AArch64, with Mach-O's
directives. x18 belongs to the system on macOS; the switch leaves it alone.

Pages are 16 KiB on arm64, and so is a stack's guard. `ShrinkStack` and idle stacks
give their memory back by mapping new pages in place: macOS'
`MADV_DONTNEED` keeps the contents, and `MADV_FREE` takes the pages only
when memory runs short.

### Poller (`netpoll_kqueue.cpp`)

After Go's `netpoll_kqueue.go`: a descriptor has `EVFILT_READ` and
`EVFILT_WRITE`, edge-triggered (`EV_CLEAR`), for as long as it is open, and
an `EVFILT_USER` event wakes the poller. Unlike Go's, `pollClose` removes
the descriptor's events rather than leave it to `close(2)`, as go++'s
pollDescs have no sequence tag in the event.

There is no io_uring on macOS: file system calls run as blocking calls that
hand off their processor when they last, as in Go. `runtime/fileio.hpp` has
the calls that differ: through io_uring on Linux, blocking elsewhere.

### Signals

The signal handler wakes `signalRecv` through a non-blocking pipe, for
Linux's eventfd. SIGEMT can't be notified; SIGIO and SIGINFO are ignored by
default.

### Tracebacks and crashes

As on Linux, but GCC has no libbacktrace on macOS (nor `std::stacktrace`,
which uses it). The CMake build takes
[libbacktrace](https://github.com/ianlancetaylor/libbacktrace) itself if it
finds it (Homebrew doesn't have it; see the workflow for how to build it);
without it tracebacks have functions, from `dladdr`, and no lines.

A Mach-O program's debug information stays in its object files: run `dsymutil <program>` after
linking, and keep the `.dSYM` bundle beside the program, for source lines
in tracebacks. Without it a frame has its function and an address for
`atos -o <program>`.

## Files

`poll/fd.cpp`, `os/*_unix.cpp` and `syscall/syscall_unix.cpp` are shared
with Linux; `syscall_linux.cpp` and `syscall_darwin.cpp` have what each
system does in its own way. What differs on macOS, all as in Go:

- **`syscall`** has macOS' constants and structures: `Stat_t` has
  `Mtimespec`, `Birthtimespec` and so on, not `Mtim`, and `Timeval`'s
  `Usec` is an `int32`. What only Linux has isn't declared: `Openat`,
  `Pipe2`, `Dup3`, `Fdatasync`, `Faccessat`, `Fchmodat`, `Mount`,
  `Unshare`, `PivotRoot`. Nor are `Syscall` and its kin, as go++ makes no
  system calls by number there (Go still declares them).
- **Directories** are read with `readdir(3)`, on a duplicate of the
  descriptor.
- **The poller** isn't given regular files, directories or FIFOs that
  `OpenFile` opened: kqueue takes them, but misses the close of a FIFO's
  last writer. Such a FIFO has no deadlines, and `Close` doesn't end a
  `Read` of it.
- **`File::Sync`** is `F_FULLFSYNC`, which flushes the disk's cache too;
  `syscall::Fsync` is `fsync(2)`, which doesn't.
- **The sticky bit** of `OpenFile` and `Mkdir` is set with a `Chmod`.
- **`Executable`** is the path the program was started with, with its
  symbolic links; `UserCacheDir` and `UserConfigDir` are in
  `~/Library`.
- **`WaitStatus`** calls a process that SIGSTOP stopped `Continued`, as
  Go's does.

## Processes (`exec_darwin.cpp`)

- **`ForkExec`** forks, as Go's does. macOS has no `clone(2)`, and
  deprecates `vfork(2)`: starting a program costs a copy of the parent's
  page tables, where Linux's child shares its parent's memory. The child
  makes only async-signal-safe calls of libSystem until it execs.
- **`SysProcAttr`** has Go's fields for Darwin: `Chroot`, `Credential`,
  `Ptrace`, `Setsid`, `Setpgid`, `Setctty`, `Noctty`, `Ctty`, `Foreground`
  and `Pgid`. Namespaces, `Pdeathsig` and `PidFD` are Linux's. Nothing
  tests `Ptrace`, `Noctty`, and `Credential` with another user (which
  needs root).
- **`Process::Wait`** blocks a thread in `wait4`, which hands its processor
  to another: macOS has no pidfds, and `WithHandle` is `ErrNoHandle`. A
  `Signal` that comes while `Wait` reaps the process can, very rarely,
  reach another process that got its pid, as in Go
  (https://go.dev/issue/13987).
- **Descriptors** that need two calls to be close-on-exec, those of pipes
  and sockets, are made with `syscall::ForkLock` held for reading, which
  `ForkExec` holds for writing. The runtime's own pipe for signals isn't, as
  in Go: a child that is started in between keeps it open, which nothing
  waits for.
  Once the program has looked up a name, children also inherit a control
  socket to the kernel (`com.apple.netsrc`) that `getaddrinfo` keeps, as in Go.

## Networking

`net/fd_unix.cpp`, `file_unix.cpp` and `sock_unix.cpp` are shared with
Linux; `sock_darwin.cpp`, `tcpsock_darwin.cpp`, `interface_darwin.cpp` and
`lookup_darwin.cpp` have the rest.

- **Sockets** are made non-blocking and close-on-exec in calls of their own:
  macOS has no `SOCK_CLOEXEC`, `accept4` or `MSG_CMSG_CLOEXEC`. `ForkLock`
  keeps a child from inheriting one in between.
- **Names are looked up by the system** (`getaddrinfo`), as in Go and as on
  Windows: `/etc/resolv.conf` doesn't have the servers that a VPN adds for
  its domains. `Resolver::PreferGo` and `GODEBUG=netdns=go` ask for go++'s
  own resolver, which `LookupCNAME`, `LookupAddr`, `LookupMX` and the like
  always use, where Go asks the system for these too.
- **Interfaces** and their addresses are read from the routing table's
  sysctls.
- **`sendfile`** sends a file to a TCP connection. There is no `splice`:
  from one connection to another, and from a connection to a file, the data
  goes through a buffer.
- **Unix sockets** have no abstract names (`@name` is a file of that name),
  no `unixpacket`, and an unbound socket's name is empty.
- **MPTCP** isn't used: `SetMultipathTCP` is accepted, and TCP it is, as in
  Go.

## Cryptography

Randomness is `arc4random_buf`. OpenSSL and zlib are the machine's, as on
Linux.

**The root certificates are those of `/etc/ssl/cert.pem`**, the bundle macOS
ships, for `crypto/tls` and `x509::SystemCertPool` alike; `SSL_CERT_FILE` and
`SSL_CERT_DIR` replace it. Go asks macOS' own verifier
(Security.framework), which also knows the certificates that the user or an
organization added to the keychain, and those that were distrusted there.
go++ doesn't see these: a program behind a proxy with its own authority needs
`SSL_CERT_FILE`.

## x/, archive and the drivers

- **`x/sys/unix`** has the calls of golang.org/x/sys that macOS has, with
  its constants and structures: `Fstatat`, `Openat`, `Poll`, the terminals'
  ioctls, `Lgetxattr`, `Kqueue`, `Kevent`, `Clonefile` and so on.
  `unix.cpp` is shared with Linux.
- **`x/term`** is Linux's code with macOS' termios.
- **`x/pty`** opens `/dev/ptmx` in blocking mode, as creack/pty does, since
  kqueue doesn't tell of all that happens to a pty
  (https://go.dev/issue/22099). A `Read` of the pty blocks a thread, which
  hands its processor to another; there are no deadlines, and `Close`
  doesn't end a `Read`.
- **`x/fsnotify`** is fsnotify's kqueue backend. kqueue watches open files,
  so a watched directory takes a descriptor for itself and one for each of
  its entries, and macOS allows 256 per process unless the limit is raised.
  Sockets and named pipes aren't watched. Unlike fsnotify's, one mutex
  guards the whole state, so that a descriptor is never closed twice and
  none is left open by a `Close` that meets an `Add`.
- **`archive/tar`** asks the system for the names of users and groups
  (`getpwuid_r`), as macOS has them in a directory service and not in
  `/etc/passwd`.

## Packages

| Package | State |
| --- | --- |
| runtime, chan, sync, context, time | done |
| strings, bytes, bufio, unicode, regexp, sort, slices, maps, cmp, errors, fmt, html, path | done |
| encoding/*, io, mime/quotedprintable, text/template/parse, testing/iotest | done |
| syscall, os, os/exec, os/signal, io/fs, path/filepath, flag, log, log/slog, testing/fstest | done |
| net, net/http, crypto, compress, math/big, mime, text/template, html/template | done |
| archive, database/sql, compress/bzip2, x/, drivers, protoc-gen-gopp | done |

What is Linux's or Windows' own (`x/sys/windows`, Linux's part of
`x/sys/unix`) isn't there.

## What is left

- `runtime_test.cpp` has parts for Linux alone (futexes, epoll); once those
  are apart it can replace most of `runtime_darwin_test.cpp`.
- **The keychain's certificates**, see [Cryptography](#cryptography).
- **Intel**: nobody has built or run the port there.
