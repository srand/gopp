# go++ on Windows x86-64

Status: milestones 1 (runtime core and the pure packages), 2 (syscall,
os, io/fs, path/filepath), 3 (processes: os/exec, os/signal), 4
(networking: net, net/netip, net/textproto, net/http; crypto/*,
compress/*, math/big, mime with zlib and OpenSSL for MinGW) and 5 (the
rest: x/protobuf, x/grpc, the codecs, archive/*, x/term, x/pflag, x/cmd,
database/sql, the SQLite driver, x/jose, x/oauth2, x/oidc, x/vfs and
os.Root) on the `windows-port` branch; then, on `windows-sandbox-apis`,
x/sys/windows's job objects, SIDs, tokens, ACLs, AppContainers and
registry for Jolt's Windows sandbox (see "x/sys/windows for Jolt's
sandbox"). Left out: the PostgreSQL driver (libpq), x/sys/unix and
x/pty, which are Linux's. Asked for on
2026-12-11, for Jolt's Windows client and workers (Jolt's ADR-0001: Windows builds need GCC 16 targeting
Windows; ADR-0003: the macOS and Windows backends live in go++).

## Goals and constraints

- The same API on Windows as on Linux, with Go's Windows semantics where
  Go's Windows port differs (paths, errors, processes, signals).
- **No POSIX emulation.** The backends call the Win32 API (and a few
  `ntdll` functions) directly, as Go's own Windows port does
  (`runtime/os_windows.go`, `netpoll_windows.go`,
  `internal/syscall/windows`, `syscall/zsyscall_windows.go`,
  `os/exec_windows.go`). Neither winpthreads nor a POSIX layer sits under
  go++'s runtime. (libstdc++ itself is built for mcfgthread, the cross
  GCC's thread model, which `std::thread` and the like use; the runtime
  doesn't.)
- **Linux unchanged.** Linux code keeps its behaviour and performance:
  the platform split moves code between files, it doesn't add calls or
  indirections on hot paths.
- **One toolchain:** GCC 16.2.0 for `x86_64-w64-mingw32` with the UCRT
  (MinGW-w64 14), which has static reflection (`-freflection`, P2996),
  linking fully statically: a program depends only on system DLLs
  (`KERNEL32`, `ntdll`, the UCRT's `api-ms-win-crt-*`). MSVC and
  clang-cl can't compile go++ (no P2996).

## Toolchain and build

`nix/windows.nix` pins the nixpkgs of Jolt's `shell.nix` and provides:

- `toolchain`: the cross GCC's tools (`x86_64-w64-mingw32-gcc`, `-g++`,
  `-ar`, ...). The cross GCC's thread model is mcfgthread, whose static
  library nixpkgs's cc-wrapper leaves off the library path, so `-static`
  can't find `-lmcfgthread`; the toolchain wraps `gcc`/`g++` to add it,
  together with the include and library directories of a static
  googletest built for MinGW (for the test program). The library
  directories are `-B` prefixes, so that `-print-search-dirs` lists them
  and Jolt finds the system libraries `syslib.gtest` and `syslib.win32`
  name there (DSL-018).
- `wine` (wineWow64Packages.stable), which runs the cross-built programs
  on Linux.

```sh
nix-shell nix/windows.nix          # the cross GCC and wine on PATH
jolt build gopp.tests.windows@windows-amd64-gcc
ZONEINFO='Z:\usr\share\zoneinfo' \
  wine .jolt/out/windows-amd64-gcc/gopp.tests.windows/bin/gopp_tests.exe
```

The shell sets `WINEDEBUG=-all` and a wine prefix of its own
(`~/.cache/gopp-wine`). `ZONEINFO` gives the time tests the IANA zones
(wine's `Z:` drive is the Linux root), which Go's tests read from
`$GOROOT/lib/time/zoneinfo.zip`.

The Windows build uses the new Jolt (go++'s `jolt.workspace` and
`jolt.build`), not legacy Jolt's `build.jolt`: a configuration
`windows-amd64-gcc` (`os = "windows"`, `exec { os = "linux" }`) names the
toolchain `mingw` of `rules/windows.rules`, a gcc toolchain whose drivers
are the cross GCC's (DSL-023), and the tasks choose their sources with
`switch config.os` (DSL-013). This needs no change to the legacy build,
which stays Linux's reference, and dogfoods Jolt's cross configurations.
(Legacy Jolt would need a second toolchain class and per-OS source lists
in Python.) The test program links with an 8 MiB main-thread stack
(`-Wl,--stack`), Linux's default, where the tests run: MinGW's 2 MiB is
too little for io/fs's deep `Glob` test.

## Source layout

As in Go, platform code lives in files named for the platform, beside the
portable code of the package: `os_linux.cpp` / `os_windows.cpp`,
`netpoll_epoll.cpp` / `netpoll_windows.cpp`, `zoneinfo_unix.cpp` /
`zoneinfo_windows.cpp`, and so on. A `*_windows.cpp` file's contents are
inside `#if defined(_WIN32)`, so that Linux's builds, which glob
`src/**/*.cpp`, compile it to nothing and stay as they were. Linux-only
files that a Windows build leaves out are named `*_linux.cpp`,
`*_unix.cpp` or after their mechanism (`uring.cpp`, `netpoll_epoll.cpp`);
the Windows build lists the packages it compiles and drops those files.
Small differences inside a portable file use `#if defined(_WIN32)`.

## Runtime

### Threads (Ms, sysmon)

`CreateThread` with a 256 KiB stack reservation
(`STACK_SIZE_PARAM_IS_A_RESERVATION`), detached (the handle is kept for
preemption and tracebacks). `GetCurrentThreadId` stands for `gettid`.
`NumCPU` counts the process's affinity mask (`GetProcessAffinityMask`),
as Go's `getproccount` does.

### Futexes, notes and runtime locks

Go's Windows port sleeps on per-M events; go++ keeps its futex design and
uses `WaitOnAddress` / `WakeByAddressSingle` (Windows 8+,
`api-ms-win-core-synch-l1-2-0`), the Windows futex. `note`, `lockT`'s slow
path and the pseudo-Gs of foreign threads wait on them. On Linux these
stay `futex(2)` and `std::atomic::wait`.

### Fibers

The context switch (`context.cpp`) has a Win64 variant. Besides the
System V callee-saved registers it saves `rdi`, `rsi` and `xmm6`-`xmm15`,
which Win64 makes callee-saved, and three fields of the thread's TIB that
describe its stack: `StackBase` (`gs:0x08`), `StackLimit` (`gs:0x10`) and
`DeallocationStack` (`gs:0x1478`), as Windows' own fibers
(`SwitchToFiber`) and Boost.Context do. With them pointing at the running
fiber's stack:

- structured exception handling, which C++ exceptions use on x64 MinGW,
  accepts the fiber's frames (`RtlDispatchException` rejects frames outside
  the TIB's stack range);
- a stack overflow hits the stack's `PAGE_GUARD` page and raises
  `STATUS_STACK_OVERFLOW`, as for a thread's stack, and stack probes
  (`___chkstk_ms`) work.

A new fiber's first frame calls its function with the 32 bytes of shadow
space Win64 requires.

### Stacks

`VirtualAlloc` reserves `GOPP_STACK_SIZE` plus 64 KiB below it, commits
the stack read-write, and a `PAGE_GUARD` page below it: past it the
kernel grows the stack into the 64 KiB as it grows a thread's, and raises
`STATUS_STACK_OVERFLOW` near their end, with room left for the exception's
dispatch (`SetThreadStackGuarantee` reserves the same on
each thread's own stack). The TIB's `DeallocationStack` is the start of
the reservation, `StackLimit` the start of the stack. Unlike
`CreateFiberEx`, which commits a fiber's stack as it grows, the whole
stack is committed: Windows charges committed memory to the commit limit,
not to the working set, so untouched pages still use no physical memory,
and the stack never meets a guard page in the middle of an exception's
dispatch. (Committing on demand would need the TIB's guaranteed-stack
bookkeeping the kernel does for threads; a later change can add it.)
Stacks are cached and reused as on Linux.

### Time

`nanotime` is `QueryPerformanceCounter` scaled to nanoseconds (Go reads
the interrupt time of `KUSER_SHARED_DATA`, whose resolution is the
timer tick; QPC's is under a microsecond). Wall time is
`GetSystemTimePreciseAsFileTime`.

### Network poller and timers

`netpoll_windows.cpp` is Go's `netpoll_windows.go`: one I/O completion
port. `netpoll(delay)` waits in `GetQueuedCompletionStatusEx`;
`netpollBreak` posts a completion packet. For delays that aren't whole
milliseconds, each M has a high-resolution waitable timer
(`CREATE_WAITABLE_TIMER_HIGH_RESOLUTION`) associated with the port through
a wait completion packet (`NtCreateWaitCompletionPacket`,
`NtAssociateWaitCompletionPacket`), as Go 1.23+ does, so timers fire with
sub-millisecond precision without `timeBeginPeriod`. Where those calls
don't exist (wine, older Windows) the poller falls back to millisecond
waits and the process asks for a 1 ms timer resolution
(`timeBeginPeriod(1)`), as Go's fallback does.

Milestone 2 adds the pollDesc side. The pollDesc state machine
(`pollReset`, `pollWait`, deadlines, `pollUnblock`) is shared with Linux in
`netpoll_pd.hpp`; `netpoll_windows.cpp` adds `pollOpen` (associate a
handle with the port, the pollDesc as completion key), `pollClose` and
`pollWaitCanceled`. A completion key is the pollDesc's address with a
source in its low bits (I/O, `netpollBreak`, timer), and each operation's
`OVERLAPPED` sits in a `pollOperation` that names its pollDesc and mode,
as Go's `pollOperation` does. Handles opened with `FILE_FLAG_OVERLAPPED`
are associated with the port, with `FILE_SKIP_COMPLETION_PORT_ON_SUCCESS`;
an operation parks its fiber until its packet arrives; a deadline or Close
cancels it with `CancelIoEx` and waits for the packet of the cancelled
call (Go's `execIO`). File I/O on synchronous handles, which Go 1.27's
`os.OpenFile` opens by default, runs as blocking calls
(`runtime::blockingCall`), which hand the P to another thread. io_uring
has no Windows counterpart in this design; IOCP is it.

### Preemption

Linux's sysmon sends SIGURG to the M's thread, whose handler gives the P
up. Windows has no signals: sysmon suspends the thread (`SuspendThread`,
then `GetThreadContext` to wait until it is suspended, as Go's
`preemptM` does), runs the same hand-off on the M's behalf (atomics
only, no locks, no allocation), and resumes it. The fiber is still never
switched out mid-code, so the Linux semantics (errno, `thread_local`,
held locks) carry over.

### Signals and crashes

- Crashes: an unhandled-exception filter and a vectored handler report
  access violations, divisions by zero, illegal instructions and stack
  overflows as Go does (`panic: runtime error: invalid memory address or
  nil pointer dereference`, `fatal error: stack overflow`, ...) with the
  fibers' stacks, and exit with status 2.
- `os/signal` (milestone 3): a console control handler
  (`SetConsoleCtrlHandler`) turns `CTRL_C_EVENT` and `CTRL_BREAK_EVENT`
  into `os::Interrupt` (SIGINT) and `CTRL_CLOSE_EVENT`,
  `CTRL_LOGOFF_EVENT` and `CTRL_SHUTDOWN_EVENT` into SIGTERM, as Go's
  `ctrlHandler` does, and, for SIGTERM, blocks the handler thread for
  good, as Go does, since Windows ends the process when the handler
  returns. See milestone 3.
- SIGPIPE has no Windows counterpart: writes to a closed pipe fail with
  `ERROR_BROKEN_PIPE` / `ERROR_NO_DATA`, which os reports as `EPIPE`, as
  Go does.

### Tracebacks

The fiber tracebacks of Linux use frame pointers and DWARF CFI; on x64
MinGW, GCC's frame pointer doesn't always point at the saved one, so
Windows walks stacks with `RtlLookupFunctionEntry`/`RtlVirtualUnwind`
over the `.pdata` unwind tables, and symbolizes with libbacktrace (PE/COFF
and DWARF), as Linux does. An exception that escapes a fiber is caught at
the fiber's bottom frame and reported there (Linux reports it from the
throw, with a personality routine of its own, before unwinding; SEH has no
equivalent hook a frame can install without replacing GCC's).

## syscall, internal/poll, os, io/fs, path/filepath (milestone 2)

- `syscall` (`syscall_windows.cpp`, the Windows section of
  `<gopp/syscall.hpp>`): `Errno` carries Windows error codes, with Go's
  invented codes above `APPLICATION_ERROR` (`EINVAL`, `EWINDOWS`, ...),
  Go's messages (`FormatMessageW`, else `winapi error #N`) and Go's `Is`
  mapping to `fs.ErrNotExist`, `ErrExist`, `ErrPermission` and
  `ErrUnsupported`. `UTF16FromString`/`UTF16ToString` (WTF-8 for unpaired
  surrogates, as Go), and the calls os needs: `Open` with Go's flag
  mapping, `Read`, `Write`, `Seek`, `Pipe`, `Getwd`, `Chdir`, `Mkdir`,
  `Rename`, `Chmod`, `UtimesNano`, `GetFileAttributesEx`,
  `GetFileInformationByHandle`, `FullPath`, `ComputerName`, the
  environment, `EscapeArg`. The Linux calls (sockets, `ForkExec`,
  namespaces, ...) stay Linux-only, as in Go.
- `internal/poll` (`fd_windows.cpp`): Go's `FD` for Windows: file, pipe,
  console and socket kinds; `execIO` on the port for overlapped handles,
  blocking calls otherwise; offsets tracked for overlapped files; `Pread`
  and `Pwrite` restore a synchronous handle's file pointer; deadlines;
  `DisassociateIOCP`; the console read and written in UTF-16
  (`ReadConsoleW`/`WriteConsoleW`, Ctrl-Z as end of file), as Go does.
- `os`: the Linux code moved to `*_unix.cpp` / `*_linux.cpp` and
  `internal_unix.hpp`; the portable code (`file.cpp`, `env.cpp`,
  `path.cpp`, `tempfile.cpp`, `dirfs.cpp`, `error.cpp`) builds for both.
  The Windows files follow Go's `file_windows.go`, `stat_windows.go`,
  `types_windows.go`, `dir_windows.go` (`GetFileInformationByHandleEx`
  with `FileFullDirectoryInfo` / `FileIdBothDirectoryInfo`),
  `removeall_noat.go`, `env_windows.go` and `exec_windows.go`'s
  `commandLineToArgv`: `\\?\` long paths (`fixLongPath`), `Lstat` and
  reparse points, symlinks (with the unprivileged-create flag), `Readlink`
  through `FSCTL_GET_REPARSE_POINT`, `Remove` of read-only files,
  `TempDir` from `GetTempPath2W`, `Pipe` with `CreatePipe`, `Args` from
  `GetCommandLineW` in UTF-8, `DevNull` `NUL`.
- `path/filepath` (`filepath_windows.cpp`): Go's `filepathlite` and
  `path_windows.go`: volume names (drive letters, UNC, `\\?\` and
  `\\.\` device paths), `\` and `/` as separators, reserved names
  (`RtlIsDosDeviceName_U`), `Clean`, `Join`, `IsAbs`, `IsLocal`,
  `Localize`, `SplitList` with quotes, `Rel` case-insensitively, `Abs`
  through `GetFullPathNameW`, `EvalSymlinks` with Go's normalisation of
  names' case, `Match`/`Glob` without `\` escapes. `Walk`, `WalkDir` and
  `Glob`'s directory walk are portable.
- `io/fs`, `testing/fstest`: portable; `os.DirFS` rejects `\`, `:` and
  reserved names on Windows, as Go's `filepathlite.Localize` does.

Deviations from Go:

- `os.Args` comes from `GetCommandLineW` when its count matches the
  `argc` given to `os::SetArgs` (always, for a program started normally),
  so that arguments are UTF-8 whatever the console's code page; otherwise
  the `argv` given.
- `fixLongPath` always prefixes `\\?\` for long paths: go++ doesn't
  check whether the process opted into long paths (Go's
  `canUseLongPaths`), which only saves the prefix.
- `os.Root` came in milestone 5 (see there); until then `os.Root`,
  `os.OpenInRoot` and `os.DirFS`'s `Root` variant weren't ported.
- The godebugs `winsymlink` and `winreadlinkvolume` keep Go 1.23+'s
  default; they can't be changed.
- `File.ReadFrom`/`WriteTo` copy through `io.Copy` (Go's Windows port has
  no `sendfile` for files either).
- `Close` waits for operations still in flight only on overlapped
  handles; a synchronous call in another thread holds the handle open
  until it returns (Go's Windows `FD.Close` behaves the same for
  non-pollable handles).

## Processes: syscall, os, os/exec, os/signal (milestone 3)

- `syscall` (`exec_windows.cpp`): Go's `exec_windows.go`. `StartProcess`
  runs `CreateProcessW` (`CreateProcessAsUserW` with a `Token`) with
  `makeCmdLine`'s quoting or `SysProcAttr.CmdLine`, an environment block
  sorted by name, `argv0` relative to `Dir`, and the three standard
  handles duplicated as inheritable and passed, with
  `AdditionalInheritedHandles`, through `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`
  (`PROC_THREAD_ATTRIBUTE_PARENT_PROCESS` for `ParentProcess`);
  `HideWindow`, `CreationFlags` and `NoInheritHandles` as in Go. Also
  `OpenProcess`, `TerminateProcess`, `GetExitCodeProcess`,
  `GetProcessTimes`, `DuplicateHandle`, `WaitForSingleObject`,
  `GenerateConsoleCtrlEvent` and the handle-inheritance calls.
- `os` (`exec_windows.cpp`): Go's `exec_windows.go`. A `Process` holds its
  process handle, reference-counted so that `Release`, `Kill` and `Wait`
  in other fibers don't close it under each other. `Wait` parks the fiber
  until the handle is signaled (below), then reads the exit code and
  `GetProcessTimes` into the `ProcessState` (`UserTime`, `SystemTime`,
  `SysUsage`), and releases the handle; `Signal` supports only `Kill`
  (`TerminateProcess`, exit code 1), other signals are `EWINDOWS`, which
  `errors.Is` takes for `ErrUnsupported`; a second `Release` is `EINVAL`,
  and `Pid` stays; `FindProcess` opens the process and fails if it can't;
  exit codes of 1<<16 and above print in hexadecimal. `Getpid` and
  `Getppid` were ported in milestone 2.
- `os/exec`: Go's `lp_windows.go` (`LookPath` with `%PATHEXT%`, the
  working directory searched first, unless
  `NoDefaultCurrentDirectoryInExePath` is set, and reported with
  `ErrDot`, Go's rule for issue 53536) and `exec.go`'s Windows paths:
  `Command` resolves extensions of absolute names at once and `Start`
  those of relative ones against `Dir`; environments are deduplicated
  case-insensitively, get `SYSTEMROOT` if they lack it, and no `PWD`;
  `ERROR_BROKEN_PIPE` and `ERROR_NO_DATA` on stdin copies are ignored.
  Pipes, `CombinedOutput`, `Output`, `CommandContext`, `Cancel` and
  `WaitDelay` are portable.
- `os/signal` (`signal.cpp`, portable, with `runtime/signal_windows.cpp`):
  Go's `sigqueue.go` on the console control handler of the runtime:
  `Notify`, `Stop`, `Reset`, `Ignore`, `Ignored` and `NotifyContext`. The
  handler runs on a thread Windows starts; it sets the signal's bit and
  wakes os/signal's loop through a completion packet (an event pollDesc,
  below). Without `Notify` for the signal it returns FALSE, so Windows'
  default handler ends the process.
- `runtime` (`netpoll_windows.cpp`): `pollOpenEvent` makes a pollDesc
  with no handle, which `pollReady`, callable from any thread, readies by
  posting a packet keyed by it; `pollWaitHandle` parks a fiber until a
  handle is signaled through a wait of the thread pool
  (`RegisterWaitForSingleObject`) whose callback calls `pollReady`.
- `text/template`, `html/template`: `ParseFiles` and `ParseGlob` read
  with `os.ReadFile` and `filepath.Glob`, as Go's do (they used C++
  streams and POSIX `glob`, on Linux too); with log, log/slog, flag and
  net/url they build and pass their tests on Windows.
- `fmt`: `Print` and `Println` write through `os::Stdout`, as Go's do,
  not C stdio, whose text mode turned `\n` into `\r\n` in pipes.
- `errors.ErrUnsupported` (Go 1.21): `syscall.Errno`'s `Is` maps
  `ERROR_NOT_SUPPORTED`, `ERROR_CALL_NOT_IMPLEMENTED` and `EWINDOWS` to it
  on Windows, and `ENOSYS`, `ENOTSUP` and `EOPNOTSUPP` on Linux, as Go.

Deviations from Go:

- `Wait` waits through a wait of the thread pool and the completion port;
  Go's blocks a thread in `WaitForSingleObject`. Behaviour is the same.
- `SysProcAttr.ProcessAttributes` and `ThreadAttributes` (security
  descriptors) aren't ported; with a `Token` and no `Env`, the child gets
  this process's environment, not the token's
  (`CreateEnvironmentBlock`).
- A nil entry of `ProcAttr.Files` gives the child no handle for it; Go
  duplicates `InvalidHandle`, which fails.
- `os/signal.Ignore` doesn't keep a console event from ending the
  process, as in Go: Windows has no way to ignore one but handling it.
- The tests: helper commands of the test program stand in for cmd.exe and
  the go tool, and the `LookPath` cases aren't checked against cmd.exe
  (Go does that only without `-short`). Under wine 11 the tests that send
  console events (`TestCtrlBreak` and three of go++'s) skip: wine delivers
  the event, but the process that got it from `GenerateConsoleCtrlEvent`
  never ends (its handle stays unsignaled). A ^C typed in wine's terminal
  reaches the same helper, which gets `os.Interrupt` and exits 0.

## Networking: syscall, internal/poll, net, crypto/rand (milestone 4)

After Go's Windows sources:

- `syscall` (`src/syscall/net_windows.cpp`): Winsock's constants and
  calls (`WSAStartup` once, `Socket`, `WSASocket_`, `Bind`, `Connect`,
  `Listen`, `Getsockname`, `Setsockopt`, `WSAIoctl`, ...), the
  `Sockaddr` types with their raw conversions (shared with Linux, as Go's
  are), `RawSockaddrAny`, and `ConnectEx`, `AcceptEx` and
  `GetAcceptExSockaddrs`, loaded through
  `SIO_GET_EXTENSION_FUNCTION_POINTER`. `WSASocket` carries a trailing
  `_`, as winsock2.h defines it as a macro.
- `internal/poll`: the socket kind of `FD`. `Read`, `Write`, `ReadFrom`,
  `WriteTo`, `ReadMsg`, `WriteMsg` (`WSARecvMsg`/`WSASendMsg`),
  `Writev`, `Accept` (`AcceptEx`, retrying `ERROR_NETNAME_DELETED` and
  `WSAECONNRESET`, then `SO_UPDATE_ACCEPT_CONTEXT`) and `ConnectEx` go
  through `execIO` on the completion port, with `WSAGetOverlappedResult`;
  deadlines and `Close` cancel with `CancelIoEx`. Sockets get
  `FILE_SKIP_COMPLETION_PORT_ON_SUCCESS` where every installed protocol
  is an IFS one (Go's check; wine's are). `RawRead` waits with a
  zero-byte `WSARecv`, as Go does.
- `net`: `netfd` over `poll::FD` (`fd_windows.cpp`): overlapped,
  non-inheritable sockets; `ConnectEx` after binding the wildcard, with
  `SIO_TCP_INITIAL_RTO` on loopback and `SO_UPDATE_CONNECT_CONTEXT`; a
  blocking `connect` for non-TCP; UDP sockets without
  `PORT_UNREACHABLE` and `NET_UNREACHABLE` reports; Go's
  `sockopt_windows.go` defaults (no `SO_REUSEADDR` on listeners);
  keep-alives through `TCP_KEEPIDLE`/`TCP_KEEPINTVL`/`TCP_KEEPCNT`, or
  `SIO_KEEPALIVE_VALS` where Windows lacks them; `Interfaces`,
  `InterfaceAddrs` and `MulticastAddrs` through `GetAdaptersAddresses`;
  multicast joins through `IP_ADD_MEMBERSHIP` and `IPV6_JOIN_GROUP`.
  TCP, UDP, IP and AF_UNIX stream sockets; `unixgram` and `unixpacket`
  are refused, as on Windows.
- The resolver, as Go's Windows default: lookups of hosts and addresses go
  to `GetAddrInfoW` (hostLookupCgo), unless `Resolver.PreferGo` or
  `GODEBUG=netdns=go` asks for the Go resolver, which then reads the
  hosts file (`%SystemRoot%\System32/Drivers/etc/hosts`, Go's path) and
  the DNS servers of the adapters that are up and have a gateway (Go's
  `dnsconfig_windows.go`). `WSAHOST_NOT_FOUND`, `DNS_ERROR_RCODE_NAME_ERROR`
  and `DNS_INFO_NO_RECORDS` are "no such host".
- The Linux-only code moved out of the shared files unchanged:
  `fd_unix.cpp`, `file_unix.cpp`, `sock_linux.cpp`, `tcpsock_linux.cpp`
  (splice, sendfile, the keep-alive options), `interface_linux.cpp`
  (netlink, `/proc/net`), `crypto/rand_linux.cpp` (getrandom).
- `crypto/rand`: `ProcessPrng` from `bcryptprimitives.dll`, as Go 1.22+.
- `net/textproto` needs only net and moves onto Windows.
- zlib and OpenSSL for MinGW: nixpkgs's `pkgsCross.mingw-ucrt-x86_64`
  builds of zlib 1.3.2 and OpenSSL 3.5.9, from the binary cache
  (`nix/windows.nix` puts their headers and static libraries on the
  cross GCC's paths; `-static` links `libz.a`, `libssl.a` and
  `libcrypto.a`, which need crypt32 and gdi32). With them `compress/*`,
  `hash/*`, `crypto/*` (and crypto/tls), `math/big`, `mime`,
  `mime/multipart`, `net/http`, `net/http/httptest`,
  `net/http/httputil` and `net/http/cgi` build for Windows. Linux uses
  OpenSSL 4.1.0; the tests pass with 3.5.9 on Windows.
- crypto/tls verifies against Windows' root store
  (`org.openssl.winstore:`, OpenSSL 3.2+), as Go's uses the system's;
  Linux keeps `SSL_CTX_set_default_verify_paths`.
- `mime`: the system's types come from the registry's extensions under
  `HKEY_CLASSES_ROOT` (Go's `type_windows.go`).
- `net/http`: `Dir.Open` localizes names with `filepath.Localize`, which
  refuses reserved names (`/NUL`), and joins with `filepath.Join`, as
  Go's; the errors that make a connection stale or an `Accept` error
  temporary are Winsock's.

Deviations from Go:

- `LookupCNAME`, `LookupMX`, `LookupNS`, `LookupSRV`, `LookupTXT` and
  `LookupAddr` use the Go resolver with the adapters' servers; Go asks
  `DnsQuery_W`. `LookupPort` uses Go's built-in services table (Windows
  has no `/etc/services`); Go asks `GetAddrInfoW`. `LookupProtocol` uses
  the built-in protocols, without `getprotobyname`.
- `FileConn`, `FileListener` and `FilePacketConn` fail with `EWINDOWS`, as
  Go's did before 1.25: go++'s `os::File` can't hold a socket yet
  (Go 1.25 duplicates it with `WSADuplicateSocket`). `TCPConn.File` and
  the others fail the same way.
- `TCPConn.ReadFrom` and `WriteTo` copy through the generic loop; Go uses
  `TransmitFile` for files.
- `SIO_UDP_NETRESET` failing with `WSAEOPNOTSUPP` (Windows before 10 1709,
  wine) is ignored; Go fails the socket.
- `Writev` sends at most 1024 buffers a `WSASend` (Go's `maxVec` on
  Unix), as wine fails larger ones with `WSAEMSGSIZE`.
- A truncated datagram's read reports the buffer's length with
  `WSAEMSGSIZE` when Windows reports no count (wine).

The tests: Go's net tests that apply, on loopback. Wine 11 has no AF_UNIX
sockets, so the Unix-socket tests skip there (`go_helper::whyNoUnixSockets`,
Go's `testableNetwork`); `go_net_unix_test.cpp` (mostly `unixgram`) isn't
built for Windows. Wine's `GetAdaptersAddresses` reports no multicast
addresses, so the multicast listeners' check of the interfaces' addresses
is skipped there. As in Go, `TestWritevError` and the `RawConn` deadline
test skip on Windows, and `TestUDPReadSizeError` accepts `WSAEMSGSIZE`.
The Go-resolver tests that are Unix-only in Go (`dnsclient_unix_test.go`'s
`TestLookupOrderFilesNoSuchHost`) don't run on Windows; go++'s
`go_net_windows_test.cpp` checks `GetAddrInfoW` on `localhost`, the
adapters' configuration and the lookup order.

## x/protobuf, x/grpc, the codecs, archive, x/term, x/pflag, x/cmd (milestone 5)

What Jolt's Windows client and workers need first, in two parts. The
first: protocol buffers and
gRPC for the scheduler's and the cache's protocols, and the codecs of
artifacts. None of them has code of its own for Windows. x/protobuf and
x/grpc are portable over net/http's HTTP/2 and crypto/tls, and the codecs
are portable over their C libraries.

- `nix/windows.nix` builds static MinGW libzstd 1.5.7, liblz4 1.10.0,
  liblzma (xz 5.8.4) and libbz2 1.0.8. nixpkgs's MinGW builds of them are
  DLLs only, and their static variants (`static`, `enableStatic`, and
  lz4's CMake `BUILD_STATIC_LIBS`) aren't in the binary cache, so they
  build on the machine (a minute or two). The drivers add their
  directories, and define `LZMA_API_STATIC`, without which `lzma.h`
  declares liblzma's functions `dllimport`.
- `jolt.build`: the tasks `gopp.protobuf`, `gopp.grpc`, `gopp.zstd`,
  `gopp.lz4`, `gopp.xz` and `gopp.bzip2` build for `windows-amd64-gcc`
  unchanged, and `gopp.tests.windows` links them, with the generated
  messages of `x/protobuf/testdata` and `x/grpc/testdata` and the codecs'
  embedded test data.
- `protoc-gen-gopp` isn't built for Windows: it is a host program, which
  a cross build runs on its `exec` platform (Linux).

The tests: Go's, klauspost's, pierrec's and ulikunitz's, as on Linux. The
bounded-memory tests of x/zstd and x/lz4 sample the process's working set
(`K32GetProcessMemoryInfo`) where Linux reads `/proc/self/statm`. The
interop tests with the `zstd`, `lz4`, `xz` and `bzip2` tools skip where
they aren't on PATH (under wine they aren't), as on Linux, and grpc-go's
interop test skips unless `GOPP_GRPC_INTEROP` names its Go program.

The second, the rest of what Jolt uses: archive/tar, archive/zip, x/term,
and x/cmd with x/pflag.

- `archive/tar`: as in Go, `FileInfoHeader` takes nothing more from a
  Windows `FileInfo` (Go's `stat_unix.go`, the uid, gid, user and group
  names, access and change times and device numbers, is Unix's), so the
  `/etc/passwd` and `/etc/group` lookups are Linux's alone. archive/zip
  has nothing of the operating system's.
- `x/term` (`x/term/src/term_windows.cpp`), after x/term's
  `term_windows.go`: `fd` is a console handle, as x/term's
  `windows.Handle(fd)` (`int(os::Stdin.Fd())` and the like, not Unix's 0,
  1 and 2), and `State` holds the console mode. `MakeRaw` clears echo,
  line input and processed input and sets virtual terminal input;
  `GetSize` is the console window's size (`GetConsoleScreenBufferInfo`);
  `ReadPassword` reads a duplicate of the handle as an `os::File`, with
  echo and line input off. `gopp.term` doesn't need x/sys on Windows.
- `x/pflag` and `x/cmd` build unchanged. (cobra's mousetrap, the message
  for a program started from Explorer, isn't ported on any platform.)
- `x/fsnotify` (`x/fsnotify/src/backend_windows.cpp`), after fsnotify's
  `backend_windows.go`: ReadDirectoryChangesW on a completion port of
  the Watcher's own, which its reader fiber waits on in
  `GetQueuedCompletionStatus`, a blocking call (fsnotify locks its
  goroutine to its thread). Reads are cancelled with `CancelIoEx`, as the
  fiber may change threads, and a watch lives until its pending read
  completes. x/sys/windows gained the calls it needs: `CreateFile`,
  `GetFileAttributes`, `CreateIoCompletionPort`,
  `GetQueuedCompletionStatus`, `PostQueuedCompletionStatus`,
  `ReadDirectoryChanges` and `CancelIo`, with `FileNotifyInformation`.

The tests: Go's archive/tar and archive/zip tests, spf13's pflag and
cobra tests, and x/term's `TestIsTerminalTempFile` and
`TestMakeRawState`, with go++'s Windows tests of a pipe and of the
console's input and screen buffer (`CONIN$`, `CONOUT$`), which skip where
the process has no console: under wine, unless it runs on a terminal
(`script -qec "wine gopp_tests.exe --gtest_filter='*XTerm*'" /dev/null`
runs them, and they pass). `ReadPassword` isn't tested on Windows, as on
Linux it reads a pseudo-terminal that the test writes to.

A third part finishes the packages Jolt doesn't use: database/sql, the
SQLite driver, x/jose, x/oauth2, x/oidc and x/vfs. The PostgreSQL driver
(libpq) is left out of the Windows port for now.

- `nix/windows.nix` builds static SQLite 3.54.0. SQLite's configure turns
  on thread safety only where it finds pthreads, on Windows too, where
  SQLite then uses Win32's mutexes (`MUTEX_W32`): winpthreads, in its
  build only, lets the check pass. (The library has no pthread
  references, and programs don't link winpthreads.)
- `jolt.build` gets tasks for x/jose, x/oauth2, x/oidc, x/vfs and the
  SQLite driver (`gopp.sqlite3`), which only the legacy build had.
  `syslib.sqlite3` is Windows' (`rules/windows.rules`): Linux builds the
  drivers with the legacy build.
- `database/sql` formats times with `time.Time.String` (the same text)
  instead of `gmtime_r`, which MinGW lacks.
- x/vfs, after afero's Windows behaviour: `FilePathSeparator` is
  `filepath::Separator`, and MemoryFs's root, its renames and RemoveAll,
  BasePathFs's containment check (any root: `\`, `C:\`), Glob and
  GetTempDir use it, where the port had `/`. afero's
  `validateBasePathName` (an absolute Windows path doesn't exist in a
  BasePathFs) and HttpFs's check for a `\` in a name are back.
  `x/vfs`'s `BADFD` is Go's invented `syscall.EBADFD` on Windows, as in
  afero's `const_win_unix.go`.

The tests: Go's database/sql tests, mattn's go-sqlite3 tests (`TestOpenWithVFS`
uses the `win32-none` VFS on Windows, as mattn's does), go-jose's,
x/oauth2's, go-oidc's and afero's, with afero's Windows branches.
afero's `TestIOFS` skips on Windows, as afero's does (`fstest.TestFS`'s
bad-path cases expect `dir1\dir2` to fail to open, and `filepath::Clean`
makes `\` a separator).

`os.Root` (`root.cpp`, `root_openat.hpp`, `root_windows.cpp`,
`syscall/at_windows.cpp`), after Go's `root.go`, `root_openat.go`,
`root_windows.go` and `internal/syscall/windows/at_windows.go`. As in Go,
the portable part (`doInRoot`'s walk of the path, its symlink and `..`
handling, and the Root methods) works on a `sysfdType`, an `int` on Linux
and a `syscall.Handle` on Windows, and `root_unix.cpp` keeps Linux's
calls, unchanged. On Windows the Root holds a directory handle, paths are
cleaned with `GetFullPathNameW` under a `\\?\?` prefix (a `?` in a name is
`ERROR_INVALID_NAME`), and each step opens names relative to a directory
handle with `NtCreateFile` and `OBJ_DONT_REPARSE` (`O_NOFOLLOW_ANY`), or,
where Windows lacks it (`STATUS_INVALID_PARAMETER`, Windows 10 build
10240), Go's fallback with `FILE_OPEN_REPARSE_POINT` on single path
components. Remove, rename and link go through `NtSetInformationFile`
(POSIX delete and rename, with Go's fallbacks), symlinks through
`FSCTL_SET_REPARSE_POINT` (with `SeCreateSymbolicLinkPrivilege` enabled
for the call), and `Root.RemoveAll` is Go's `removeall_at.go`. The link
reading of `os.Readlink` is shared (`readReparseLinkHandle`). Go's
`O_NOFOLLOW_ANY`, `O_DIRECTORY`, `O_WRITE_ATTRS`, the `O_FILE_FLAG_`
values and `ERROR_INVALID_NAME` are in `syscall/internal_windows.hpp`
(Go's `internal/syscall/windows`, namespace `syscall::windows`).
Differences from Go: go++ has no `LockOSThread`, so enabling the symlink
privilege and creating the link run in one blocking call on one thread;
`os.RemoveAll` itself stays Go's `removeall_noat.go` port (Go 1.27 uses
`removeall_at.go` on Windows too).

The tests: Go's `root_test.go`, with its Windows branches (and directory
junctions in the `rootMultiTest` matrix), and `root_windows_test.go`
(`go_os_root_windows_test.cpp`; `TestRootOpenatFallback` without os's
`TestRemoveAll`, which the fallback doesn't touch in go++).
`TestRootRenameAfterOpen` skips, as in Go. Under wine: wine's
`NtCreateFile` follows links whatever `OBJ_DONT_REPARSE` says, so the
tests run os.Root through the fallback (what
`TestRootOpenatFallback` tests on Windows); `TestRootChmod` and
`TestRootConsistencyChmod` skip, as wine opens a read-only file with
`FILE_WRITE_ATTRIBUTES` only where its Unix file is writable; the 17
`TestRootMulti*` tests skip, as wine's directory entries carry no reparse
tags and wine opens `link/` for a link to a file; and the cases with a
link of `TestRootRenameTo`, `TestRootLinkTo` (a rename onto a link
doesn't replace it under wine) and `TestRootLinkFrom` (wine doesn't
resolve a relative link to `..`) and the root-relative case of
`TestRootSymlinkRelativity` (wine's `CreateSymbolicLinkW` makes `\foo`
absolute) return early.

## x/sys/windows for Jolt's sandbox

Jolt's Windows sandbox (its milestone 2; Jolt's ADR-0008, "Windows
(partial)") runs each job's command with an AppContainer token in a job
object. `<gopp/sys/windows.hpp>` (`gopp.sys`) has what it calls, after
golang.org/x/sys v0.49.0's windows package (`security_windows.go`,
`syscall_windows.go`, `types_windows.go`), in `x/sys/src/windows_windows.cpp`
and `security_windows.cpp`:

- Job objects: `CreateJobObject`, `AssignProcessToJobObject`,
  `TerminateJobObject`, `QueryInformationJobObject`,
  `SetInformationJobObject` with x/sys's `JOBOBJECT_BASIC_LIMIT_INFORMATION`,
  `JOBOBJECT_EXTENDED_LIMIT_INFORMATION` (KILL_ON_JOB_CLOSE, process and
  job memory, the active process limit, the affinity) and
  `JOBOBJECT_BASIC_UI_RESTRICTIONS`; go++'s additions:
  `JOBOBJECT_BASIC_ACCOUNTING_INFORMATION`,
  `JOBOBJECT_CPU_RATE_CONTROL_INFORMATION`, `GROUP_AFFINITY` (for
  `JobObjectGroupInformationEx`) and `IsProcessInJob`.
- Processes and threads: `ResumeThread`, `SuspendThread`, `CloseHandle`,
  `CurrentProcess`, `GetCurrentProcessId`, and syscall's process calls
  under x/sys's names; the `PROC_THREAD_ATTRIBUTE_` values.
- SIDs (`SID`, an object that owns its bytes, `ptr<SID>`): `StringToSid`,
  `ConvertStringSidToSid`, `ConvertSidToStringSid`, `CreateWellKnownSid`
  with the well-known types (ALL APPLICATION PACKAGES is
  `WinBuiltinAnyPackageSid`, the integrity labels, the capabilities),
  and `SID::LookupAccount` (LookupAccountSidW: `BUILTIN\Users` for
  S-1-5-32-545), which names the user or group an ACL entry grants.
- Access tokens (`Token`): `OpenProcessToken`, `GetCurrentProcessToken`,
  `GetTokenInformation`, `SetTokenInformation`, `DuplicateTokenEx`, and the
  methods `GetTokenUser`, `GetTokenGroups`, `IsElevated`, `IsMember`,
  `IsRestricted`; go++'s additions: `CreateRestrictedToken`,
  `Token::GetIntegrityLevel` / `SetIntegrityLevel`, `IsAppContainer` and
  `GetAppContainerSid`.
- ACLs and security descriptors (`ACL`, `SECURITY_DESCRIPTOR`, objects
  that own their bytes): `ACLFromEntries` (SetEntriesInAcl) with
  `EXPLICIT_ACCESS_` and `TRUSTEE_` (windows.h's macros `EXPLICIT_ACCESS`
  and `TRUSTEE` give them the `_`) and the inheritance flags, `GetAce`,
  `GetNamedSecurityInfo`, `SetNamedSecurityInfo` (protected and
  unprotected DACLs), `GetSecurityInfo`, `SetSecurityInfo`,
  `SecurityDescriptorFromString`, and the descriptor's `DACL`, `SACL`,
  `Owner`, `Group`, `Control` and `String`.
- AppContainers (go++'s: x/sys has none): `CreateAppContainerProfile`,
  `DeleteAppContainerProfile`, `DeriveAppContainerSidFromAppContainerName`
  (userenv.dll, loaded on first use; an HRESULT that wraps a Windows error
  is that error, so an existing profile is `ERROR_ALREADY_EXISTS_`, which
  `errors::Is` takes for `fs::ErrExist`), and `SECURITY_CAPABILITIES`,
  whose `ProcThreadAttribute()` is the process attribute that starts a
  process in the AppContainer.
- Logon sessions and device names (go++'s: x/sys has none):
  `CreateProcessWithLogon` (CreateProcessWithLogonW, which needs no
  privilege) and `LogonUser` (for a service), and
  `NtOpenDirectoryObject`, which opens a session's own directory of device
  names, `\??`, where `NtCreateSymbolicLinkObject` adds a drive's letter,
  `NUL` or `pipe` for that session's processes alone.
- Named pipes on a completion port: `CreateNamedPipe`, `ConnectNamedPipe`,
  and `ReadFile` and `WriteFile` with an `Overlapped`.
- Semaphores (go++'s: x/sys has none), GNU make's jobserver on Windows:
  `CreateSemaphore`, `OpenSemaphore` (`CreateSemaphoreW`,
  `OpenSemaphoreW`; `SEMAPHORE_MODIFY_STATE_`, `SEMAPHORE_ALL_ACCESS_`)
  and `ReleaseSemaphore` (more than the maximum is
  `ERROR_TOO_MANY_POSTS_`); a count is taken with `WaitForSingleObject`.
- Console events: `GenerateConsoleCtrlEvent` and the `CTRL_` events
  (`CTRL_BREAK_EVENT_` to a process group started with
  `CREATE_NEW_PROCESS_GROUP_`).
- Console modes: `GetConsoleMode` and `SetConsoleMode`, with the input
  modes (`ENABLE_ECHO_INPUT_`, `ENABLE_LINE_INPUT_`, ...) and the output
  modes (`ENABLE_VIRTUAL_TERMINAL_PROCESSING_`, ...), for a console's VT
  sequences and reading without echo while keeping line input, which
  x/term changes only together (`MakeRaw`, `ReadPassword`).
- Services, `<gopp/sys/windows/svc.hpp>` (namespace `gopp::svc`,
  `svc_windows.cpp`), after x/sys's windows/svc: `IsWindowsService` (the
  parent is `services.exe`, session 0, as Go checks), and in place of Go's
  `Run` and its `Handler`, `Start`, which runs the SCM's dispatcher
  (`StartServiceCtrlDispatcherW`) on a thread of its own and reports the
  own-process service running, and `Stopped`, which reports it stopped
  with the program's exit code. A stop or shutdown request is reported as
  stop pending and reaches the program as SIGTERM through os/signal, as a
  console's `CTRL_CLOSE_EVENT` does: `runtime::QueueSignal`, which queues
  a signal from a thread of the OS's (`signal_windows.cpp`).
- File identities: `GetFileInformationByHandle` (volume serial number and
  file index, which `os::SameFile` compares; it already worked for
  `Stat`, `Lstat` and `File.Stat` results, loading the index lazily as Go
  does) and `GetFileInformationByHandleEx` with `FILE_ID_INFO`, the 128-bit
  id that is unique on ReFS too.
- The registry, `<gopp/sys/windows/registry.hpp>` (namespace
  `gopp::registry`, `registry_windows.cpp`), after x/sys's
  windows/registry: `OpenKey`, `CreateKey`, `DeleteKey`, `ExpandString`,
  and `Key`'s `Close`, `ReadSubKeyNames`, `ReadValueNames`, `Stat`,
  `GetValue`, `GetStringValue`, `GetStringsValue`, `GetIntegerValue`,
  `GetBinaryValue`, the `Set*Value` calls and `DeleteValue`; constants with
  a trailing `_` (`READ`, `DWORD`, ... are windows.h's names).
  `OpenRemoteKey` and `GetMUIStringValue` aren't ported.

`syscall::SysProcAttr` has two go++ fields that Go's lacks, which
os/exec passes on:

- `ProcThreadAttributes`: more attributes for the new process's attribute
  list (UpdateProcThreadAttribute), after the handle list and the parent
  process `StartProcess` sets itself, such as an AppContainer's
  `SECURITY_CAPABILITIES`. (x/sys's `ProcThreadAttributeListContainer`
  serves its own `CreateProcess`; go++ keeps one way to start processes.)
- `JobObject`: a job the process joins before it runs any code:
  `StartProcess` creates it suspended (`CREATE_SUSPENDED`), assigns it to
  the job, then resumes its first thread, unless the caller asked for
  `CREATE_SUSPENDED_`; if it can't join, the process is terminated and
  the error returned. A Go program assigns the process after it started,
  which races with the process's own children, or uses
  `PROC_THREAD_ATTRIBUTE_JOB_LIST` (Windows 10 and later).

Where the header's names collide with windows.h's macros
(`CreateJobObject`, `GetNamedSecurityInfo`, `SetNamedSecurityInfo`,
`ConvertStringSidToSid`, `ConvertSidToStringSid`, `GetDiskFreeSpaceEx`),
it declares them under its own names whatever was included before
(`push_macro`); a file that includes windows.h `#undef`s them to call
them.

The tests (`go_x_sys_windows_test.cpp`, `go_x_sys_windows_registry_test.cpp`,
x/sys's `TestJobObjectInfo` and registry tests ported, with go++'s own):
under wine 11, 18 of the 31 `GoXSysWindows*` tests (the four of
milestone 1 among them) pass and 13 skip, each with what wine lacks; on
Windows none should skip but `CtrlBreakThenTerminateJob` without a
console. Wine:

- checks no access against ACLs, restricted tokens, integrity levels or
  AppContainers (`RestrictedTokenDeniesWrites` skips; the checks that the
  AppContainer's process writes where its SID is granted and not elsewhere
  are in `AppContainerProcess`);
- keeps no file DACL but what its Unix mode bits say:
  `SetNamedSecurityInfo` succeeds and `GetNamedSecurityInfo` reads back
  SYSTEM, the user and Everyone (`NamedSecurityInfo` skips after the call);
- has no AppContainers: `DeriveAppContainerSidFromAppContainerName`
  isn't exported, `CreateAppContainerProfile` returns `E_NOTIMPL`
  (`DeriveAppContainerSid`, `AppContainerProfile`, `AppContainerProcess`
  skip);
- has no capability SIDs in `CreateWellKnownSid`, doesn't change a token's
  integrity level (SetTokenInformation succeeds, the level stays), and
  doesn't implement `TokenRestrictedSids` (`IsRestricted` fails with
  "Invalid function"; the tests don't check it under wine);
- doesn't deliver `CTRL_BREAK_EVENT` to a process group, even on a
  terminal (`GenerateConsoleCtrlEvent` succeeds; `CtrlBreakThenTerminateJob`
  then checks that the job ends the process, and skips; without a console
  it skips at once);
- keeps no process memory and no active process limit of a job, doesn't
  apply a job's affinity to its processes, and has no CPU rate control or
  processor groups of jobs (`JobObjectInfo`, `JobObjectActiveProcessLimit`,
  `JobObjectAffinity`, `JobObjectCpuRate`, `JobObjectGroupAffinity` skip);
- passes the rest: SIDs, tokens and restricted tokens (a child started
  with one), SDDL, KILL_ON_JOB_CLOSE (the job's process and its child
  end), `TerminateJobObject`'s exit code, the process in its job from its
  start, file identities and the registry.

What only Windows can verify, then: AppContainers and their processes,
the denials of ACLs and restricted tokens, file DACLs and their
inheritance, integrity levels, and the job limits wine doesn't keep.

## Packages beyond the runtime (later milestones)

- The PostgreSQL driver (drivers/postgres, over libpq): left out for now.
- Jolt's x/sys/unix and x/pty uses (Linux's): on Windows they would be
  x/sys/windows and ConPTY.

`time` is ported already: the local zone from `GetTimeZoneInformation`
(Go's `zoneinfo_windows.go`; abbreviations are the capitals of Windows'
zone names, Go's fallback, as Go's table of Windows zone names isn't
ported), `LoadLocation` from `$ZONEINFO`.

## Package status

Done: builds for Windows and passes its ported tests under wine. As of
milestone 1, `gopp_tests.exe` runs 585 tests from 46 suites (channels,
select, sync, timers, contexts, sync/atomic, time and its Windows zones,
strings, bytes, unicode, sort, slices, maps, cmp, containers, regexp,
encoding/*, errors, fmt, path, html, quotedprintable, text/template/parse,
testing/iotest, and the death tests of slices, bytes, base64 and binary),
all passing under wine 11.0. Milestone 2 adds syscall, internal/poll,
os, io/fs, path/filepath and testing/fstest: 741 tests from 52 suites,
736 passing and 5 skipped under wine (Go's own skip of
`TestReadDirPipe` where `\\.\pipe\` isn't a directory, and four that
need what wine lacks: names with unpaired surrogates, object ids in
directory entries, reparse tags in directory entries). Milestone 3 adds
processes, os/exec and os/signal, and moves log, log/slog, flag,
net/url, text/template and html/template, which need only os, onto
Windows: 1020 tests from 66 suites, 1010 passing and 10 skipped under wine (the five above; `TestString`, which needs an
`echo` program on PATH; and the four that send console control events,
which wine doesn't end the receiving process of). Milestone 4 adds
net, net/netip, net/textproto, crypto/rand, and with zlib and OpenSSL
for MinGW compress, hash, crypto (crypto/tls too), math/big, mime and
net/http: 1839 tests from 117 suites, 1823 passing and 16 skipped under
wine (the ten above; `Net.UnixEchoServer`, as wine has no AF_UNIX
sockets; and five that Go skips on Windows or that are Linux-only:
`TestWritevError`, `TestDirJoin`, the splice test's Unix part,
`TestLinuxSendfile` and MPTCP). Milestone 5 adds x/protobuf, x/grpc,
x/zstd, x/lz4, x/xz and compress/bzip2: 1977 tests from 127 suites, 1956
passing and 21 skipped under wine (the sixteen above; the four codecs'
interop tests with their command-line tools, which aren't on wine's
PATH; and the interop test with grpc-go, without `GOPP_GRPC_INTEROP`). Its second part adds archive/tar, archive/zip, x/term, x/pflag and
x/cmd: 2271 tests from 133 suites, 2247 passing and 24 skipped under
wine (the twenty-one above, and x/term's three console tests, which wine
runs only on a terminal). Its third part, with os.Root, adds database/sql,
the SQLite driver, x/jose, x/oauth2, x/oidc and x/vfs: 2747 tests from
150 suites, 2702 passing and 45 skipped under wine (the twenty-four
above; afero's `TestIOFS`, which afero skips on Windows; and os.Root's
twenty under wine, see milestone 5). With x/sys/windows's sandbox APIs
and the registry (see "x/sys/windows for Jolt's sandbox"): 2778 tests from
152 suites, 2720 passing and 58 skipped under wine (the forty-five above
and x/sys/windows's thirteen). The test program, 550 MB with its
debug information, needs more than 6 GB under wine for
`GoOsExec.ConcurrentExec`, which runs two copies per CPU of it at once. go++'s Linux tests (legacy build): 3113,
3094 passing and 19 skipped, as before (again so with the sandbox APIs). Backend: needs a Windows
backend, to come. Go: Go itself leaves it out of Windows, or a Windows
port of it isn't planned.

| Package | Windows status | What it needs |
|---|---|---|
| runtime (scheduler, fibers, channels, select, timers, semaphores, preemption) | Done | Win64 context switch with TIB fields, CreateThread, WaitOnAddress, IOCP poller with high-resolution timers, SuspendThread preemption |
| runtime (tracebacks, crashes) | Done | RtlVirtualUnwind walks, libbacktrace on PE, vectored exception handler, SEH handler on the fiber's first frame |
| runtime (netpoller for sockets and files) | Done | pollDescs on the completion port, `CancelIoEx` for deadlines and Close (sockets wait for net) |
| sync, sync/atomic, context | Done | nothing beyond the runtime |
| time | Done | QPC and GetSystemTimePreciseAsFileTime; Local from GetTimeZoneInformation; zones from `$ZONEINFO` |
| strings, bytes, strconv, fmt, errors, unicode, unicode/utf8 | Done | `fmt` writes through `os::Stdout` |
| sort, slices, maps, cmp, container/heap, container/list | Done | header-only or pure |
| encoding/base64, hex, binary, csv, json | Done | pure (json and binary use reflection) |
| regexp, regexp/syntax | Done | pure |
| bufio, io, path, html, mime/quotedprintable, testing/iotest | Done | pure |
| text/template/parse | Done | pure |
| text/template, html/template | Done | `ParseFiles` and `ParseGlob` read through os and path/filepath, as Go's do |
| log, log/slog, flag | Done | os (`Stderr`, `Args`, `Exit`) |
| os, io/fs | Done | HANDLE-based files (CreateFileW, UTF-16 names), Windows errors as `syscall.Errno`, `Readdir` with GetFileInformationByHandleEx, overlapped I/O on the poller, processes (`StartProcess`, `Process`, `FindProcess`); `os.Root` through `NtCreateFile` relative to a directory handle |
| path/filepath | Done | Windows paths (volume names, `\`), Go's `filepathlite` and `path_windows.go` |
| os/exec | Done | CreateProcessW, Go's `makeCmdLine`, `LookPath` with PATHEXT |
| os/signal | Done | console control handler (SIGINT, SIGTERM) |
| syscall | Done (subset) | Go's `syscall_windows.go` and `exec_windows.go`: Errno, UTF-16, the file, directory, environment and process calls; the Linux calls (ForkExec, namespaces, Mount, ...) are Linux-only, as in Go |
| net/url | Done | pure |
| net, net/netip, net/textproto, net/smtp | Done | Winsock on the completion port, GetAdaptersAddresses, GetAddrInfoW; AF_UNIX untested under wine; net/smtp is portable (built, its tests not yet run under wine) |
| crypto/rand, crypto/subtle | Done | ProcessPrng |
| net/http, net/http/httptest, net/http/httputil | Done | crypto/tls and compress; `Dir` with `filepath.Localize` |
| net/http/cgi | Builds | its tests run Unix programs and aren't built for Windows |
| crypto/* (OpenSSL), math/big, crypto/tls | Done | OpenSSL 3.5.9 for MinGW (nixpkgs, static); roots from Windows' store |
| compress/flate, compress/gzip, compress/zlib, hash/* | Done | zlib 1.3.2 for MinGW (nixpkgs, static) |
| archive/tar, archive/zip | Done | as in Go, `FileInfoHeader` takes no uid, gid or names from Windows |
| compress/bzip2 | Done | libbz2 1.0.8 for MinGW (nixpkgs, static) |
| mime, mime/multipart | Done | the registry's types |
| database/sql | Done | portable; times formatted with time.Time.String |
| testing/fstest, io/fs's walk | Done | portable |
| x/sys (unix), x/pty | Go | Linux-only, as golang.org/x/sys/unix and creack/pty's ptys are; Windows would be ConPTY for x/pty |
| x/sys (windows), x/sys/windows/registry | Done (subset) | file locks, free space, memory and processors; job objects, SIDs, tokens, restricted tokens, ACLs, security descriptors, AppContainers, console events, file ids, the registry (see "x/sys/windows for Jolt's sandbox"); AppContainers and access checks untested under wine |
| x/term | Done | console modes (GetConsoleMode/SetConsoleMode), as golang.org/x/term does; fd is a console handle |
| x/pflag, x/cmd | Done | portable |
| x/protobuf, x/grpc | Done | net/http's HTTP/2 and crypto/tls; protoc-gen-gopp is a host program, not built for Windows |
| x/zstd, x/lz4, x/xz | Done | libzstd 1.5.7, liblz4 1.10.0 and liblzma 5.8.4 for MinGW (nixpkgs, static) |
| x/jose, x/oauth2, x/oidc | Done | portable over net/http and crypto |
| x/vfs | Done | afero's separator and its Windows branches |
| drivers/sqlite3 | Done | SQLite 3.54.0 for MinGW (static, built by nix/windows.nix) |
| drivers/postgres | Left out | libpq for MinGW: nixpkgs's isn't marked for Windows; left out of the port for now |
