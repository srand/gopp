# go++ on Windows x86-64

Status: milestones 1 (runtime core and the pure packages) and 2 (syscall,
os, io/fs, path/filepath) on the `windows-port` branch. Asked for on 2026-12-11, for Jolt's Windows client
and workers (Jolt's ADR-0001: Windows builds need GCC 16 targeting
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
  `ctrlHandler` does, and blocks the handler thread until the signal is
  delivered for the close events.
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
- `os.Root`, `os.OpenInRoot` and `os.DirFS`'s `Root` variant aren't ported
  to Windows yet (Go's `root_windows.go` uses `NtCreateFile` relative to a
  directory handle).
- The godebugs `winsymlink` and `winreadlinkvolume` keep Go 1.23+'s
  default; they can't be changed.
- `File.ReadFrom`/`WriteTo` copy through `io.Copy` (Go's Windows port has
  no `sendfile` for files either).
- `Close` waits for operations still in flight only on overlapped
  handles; a synchronous call in another thread holds the handle open
  until it returns (Go's Windows `FD.Close` behaves the same for
  non-pollable handles).

## Packages beyond the runtime (later milestones)

- `os/exec`: `CreateProcessW` with Go's command-line quoting
  (`syscall.EscapeArg`, `makeCmdLine`), `LookPath` with `PATHEXT`, handle
  inheritance through `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`, waiting through
  the process handle.
- `net`: Winsock 2 with overlapped `WSARecv`/`WSASend`/`AcceptEx`/
  `ConnectEx` on the completion port; `GetAdaptersAddresses` for
  `Interfaces`; the DNS configuration from the adapters (Go's
  `dnsconfig_windows.go`).
- `crypto/rand`: `ProcessPrng` (`bcryptprimitives.dll`), as Go 1.22+.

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
directory entries, reparse tags in directory entries). Backend: needs a Windows
backend, to come. Go: Go itself leaves it out of Windows, or a Windows
port of it isn't planned.

| Package | Windows status | What it needs |
|---|---|---|
| runtime (scheduler, fibers, channels, select, timers, semaphores, preemption) | Done | Win64 context switch with TIB fields, CreateThread, WaitOnAddress, IOCP poller with high-resolution timers, SuspendThread preemption |
| runtime (tracebacks, crashes) | Done | RtlVirtualUnwind walks, libbacktrace on PE, vectored exception handler, SEH handler on the fiber's first frame |
| runtime (netpoller for sockets and files) | Done | pollDescs on the completion port, `CancelIoEx` for deadlines and Close (sockets wait for net) |
| sync, sync/atomic, context | Done | nothing beyond the runtime |
| time | Done | QPC and GetSystemTimePreciseAsFileTime; Local from GetTimeZoneInformation; zones from `$ZONEINFO` |
| strings, bytes, strconv, fmt, errors, unicode, unicode/utf8 | Done | `fmt` writes through the C runtime's stdout |
| sort, slices, maps, cmp, container/heap, container/list | Done | header-only or pure |
| encoding/base64, hex, binary, csv, json | Done | pure (json and binary use reflection) |
| regexp, regexp/syntax | Done | pure |
| bufio, io, path, html, mime/quotedprintable, testing/iotest | Done | pure |
| text/template/parse | Done | pure |
| text/template, html/template | Backend | `ParseGlob` and `ParseFiles` need os and path/filepath |
| log, log/slog, flag | Backend | os (`Stderr`, `Args`, `Exit`) |
| os, io/fs | Done | HANDLE-based files (CreateFileW, UTF-16 names), Windows errors as `syscall.Errno`, `Readdir` with GetFileInformationByHandleEx, overlapped I/O on the poller; not yet `os.Root`, processes (`os/exec`, `StartProcess`) |
| path/filepath | Done | Windows paths (volume names, `\`), Go's `filepathlite` and `path_windows.go` |
| os/exec | Backend | CreateProcessW, Go's `makeCmdLine`, `LookPath` with PATHEXT |
| os/signal | Backend | console control handler (SIGINT, SIGTERM) |
| syscall | Done (subset) | Go's `syscall_windows.go`: Errno, UTF-16, the file, directory and environment calls; the Linux calls (ForkExec, namespaces, Mount, ...) are Linux-only, as in Go |
| net, net/netip, net/url, net/textproto, net/http and its subpackages | Backend | Winsock on the completion port (net); the rest only needs net |
| crypto/* (OpenSSL), math/big, crypto/tls | Backend | OpenSSL built for MinGW; crypto/rand with ProcessPrng |
| compress/*, hash/crc32, hash/adler32, archive/* | Backend | zlib built for MinGW; archive needs os |
| mime, mime/multipart | Backend | os (temporary files, mime.types) |
| database/sql | Backend | portable, builds once its tests' dependencies do |
| testing/fstest, io/fs's walk | Done | portable |
| x/sys (unix), x/pty | Go | Linux-only, as golang.org/x/sys/unix and creack/pty's ptys are; Windows would be x/sys/windows and ConPTY |
| x/term | Backend | console modes (GetConsoleMode/SetConsoleMode), as golang.org/x/term does |
| x/jose, x/oauth2, x/oidc, x/protobuf, x/grpc, x/pflag, x/cmd, x/vfs, x/zstd, x/lz4, x/xz, compress/bzip2, drivers | Backend | their dependencies (net/http, os, the C libraries for MinGW) |
