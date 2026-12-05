# Sandboxes: namespaces, mounts and a PID 1 from a go++ program

## Intent

Jolt runs every job's command in a Linux sandbox (Jolt's ADR-0008 and
ADR-0020): new user, mount, PID, network, UTS, IPC and cgroup namespaces;
an empty tmpfs as the root with only the allowed paths bind-mounted into
it, most of them read-only; a private loopback; the command as uid 1000 in
a nested user namespace, on the CPUs the job was given; and a PID 1 that
reaps what the command leaves behind and kills it at a time limit. Jolt's
ADR-0021 says that Jolt makes no raw system calls: everything goes through
go++. This spec records how a go++ program builds such a sandbox, and what
go++ provides for it.

Go starts a child through `SysProcAttr`, whose fields the child applies
between `clone` and `exec`. Go's own fields cover the namespaces
(`Cloneflags`, `Unshareflags`), the ID maps (`UidMappings`, `GidMappings`,
`GidMappingsEnableSetgroups`), `Chroot`, `Setsid`, `Setpgid`, `Pdeathsig`,
`UseCgroupFD`/`CgroupFD`, `PidFD` and `AmbientCaps`; go++ has all of them.
What a sandbox needs beyond them (a list of bind mounts, `pivot_root`, the
loopback, CPU affinity, later a seccomp filter) could either become more
such fields, or be done by the program itself after it starts again inside
the new namespaces, before it starts the job's command (as runc does).

## Decision: the re-executed init, with syscall's functions

go++ adds no sandbox fields to `SysProcAttr`. A program that builds a
sandbox starts itself again (`/proc/self/exe`, or `os::Executable()`) with
Go's `SysProcAttr`: `Cloneflags` with `CLONE_NEWUSER_` and the other
namespaces, and `UidMappings`/`GidMappings` that map its user to root.
That child, an ordinary go++ program with its runtime running, sets up the
sandbox with the functions Go has (in `syscall` or `x/sys/unix`):

| Step | go++ |
| --- | --- |
| private mount tree, tmpfs root, bind mounts, read-only remounts, `/proc` | `syscall::Mount`, `syscall::Statfs` (the flags a bind mount must keep), `unix::Statx` (`STATX_MNT_ID_`) |
| directories, files and links in the new root | `os::MkdirAll`, `os::OpenFile`, `os::Symlink`, `os::WriteFile` |
| switch to the new root | `syscall::Chdir`, `syscall::PivotRoot(".", ".")`, `syscall::Unmount(".", MNT_DETACH_)` |
| the private loopback up | `syscall::Socket`, `unix::NewIfreq`, `unix::IoctlIfreq(SIOCGIFFLAGS_/SIOCSIFFLAGS_)` |
| the command's CPUs | `unix::SchedSetaffinity(0, &set)` on the thread that starts it (below) |
| the command, as another user in a nested user namespace | `syscall::ForkExec` (or `os/exec`) with `Cloneflags` or `Unshareflags = CLONE_NEWUSER_` and ID maps (below) |
| PID 1: reap everything, kill at a limit | `syscall::Wait4(-1, ..., WNOHANG_)` and `syscall::Kill(-1, ...)`, woken by `os::signal::Notify(c, SIGCHLD_)` and a `time::Timer` in a `select`; or, without the scheduler, by `unix::Poll` on the command's pidfd (`SysProcAttr::PidFD`) with a timeout (below) |
| later: a seccomp filter and its supervisor | `unix::Prctl(PR_SET_NO_NEW_PRIVS_)`, `unix::SeccompSetModeFilter` with `SECCOMP_FILTER_FLAG_NEW_LISTENER_`; the listener as an `os::File` (`os::NewFile`), which is on the netpoller, so that the supervisor parks; `unix::IoctlSeccompNotifRecv`/`Send` |

### Why not more `SysProcAttr` fields

- **The child can't run ordinary code.** go++'s `ForkExec` makes the child
  with `clone(CLONE_VM|CLONE_VFORK)` (or `clone(CLONE_VM)` without
  `CLONE_VFORK` when it waits for the parent to write its ID maps), and the
  child may make only raw system calls until `exec`: no
  allocation, no locks, no runtime, no errno. A sandbox's setup is a
  program: it creates directories and mount points, resolves symbolic
  links, skips paths a parent mount already shows, sorts mounts, and
  reports which path failed and why. Fields for it would need a mount list,
  a small interpreter in the child, and a way to report "which mount"
  through the error pipe that carries one errno. In the re-executed init,
  it is ordinary C++ with go++'s `os` and `syscall`, and its errors are
  ordinary errors.
- **Go has no such fields.** Go programs that build containers (runc,
  containerd's shims, gVisor's runsc) re-execute themselves into the
  namespaces and call `unix.Mount`, `unix.PivotRoot`, ... there. go++
  keeps Go's API, so code that does the same in Go reads the same here.
- **No new API is needed.** Every step above is a Go function go++
  already has (most of them added for Jolt's ADR-0021 in `syscall` and
  `x/sys`). This spec adds a test that runs the whole sequence, so that a
  change to `ForkExec`, the runtime or these functions that breaks it
  fails in go++.

### Constraints the design relies on

- **User namespaces come from clone flags.** `syscall::Unshare(CLONE_NEWUSER_)`
  fails in a multithreaded process (`EINVAL`), and a go++ program is
  multithreaded once its runtime runs (and io_uring's workers are threads
  of the process too). `Cloneflags = CLONE_NEWUSER_` on a child works from
  any go++ program, the re-executed init included, since `clone` makes a
  new process. `Unshareflags` with `CLONE_NEWUSER_` works as well: the
  child is single-threaded between `clone` and `exec`.
- **Whose `/proc` writes the maps.** With `Cloneflags`, the parent writes
  the child's maps to `/proc/<pid>/uid_map`, as Go does, with the pid
  `clone` returned, which is a pid of the parent's PID namespace. A parent
  in a new PID namespace that hasn't mounted its own `/proc` (it still sees
  the host's) would write another process's file. Such a parent uses
  `Unshareflags = CLONE_NEWUSER_` instead: the child unshares and writes
  its own maps through `/proc/self`, which is right in any `/proc`.
- **Mount, PID and network namespaces are the process's.** Namespaces made
  at `clone` are those of every thread the init's runtime starts, so
  `Mount`, `PivotRoot` and `Socket` work from any fiber. `pivot_root` and
  `chdir` change the root and the working directory of every thread (they
  share one `fs_struct`).
- **CPU affinity is per thread, and a child gets its creator's.** Go has no
  `SysProcAttr` field for it either. The init sets it with
  `unix::SchedSetaffinity(0, ...)` on the thread that then calls
  `ForkExec`: `main` runs on the process's main thread, which is a thread
  of its own to go++ (not a fiber that a P could move to another thread),
  so the setting and the clone happen on the same thread. A fiber that
  wants to do the same must not park between the two calls.
- **PID 1 and Pdeathsig.** With `CLONE_NEWPID_` and `Pdeathsig`, the child
  sees a parent pid of 0, so `ForkExec`'s "parent already died" check
  sends the child its own `Pdeathsig`; as the namespace's init, it ignores
  a signal from inside its namespace, so this is harmless, as in Go.
- **A short-lived init can stay off the scheduler.** go++ starts its
  scheduler (sysmon, Ms, the netpoller) lazily, on the first `go`, timer or
  `os::signal::Notify`; `main` runs on the main thread, which isn't one of
  its Ms, and a blocking call there (`Wait4`, `Poll`) blocks only that
  thread. An init that waits with `unix::Poll` on the command's pidfd,
  with the time left to its deadline as the timeout and `Wait4(-1, ...,
  WNOHANG_)` after each wake-up (and every so often, for orphans that
  exited), never starts the scheduler's threads. For a job of a few
  milliseconds, that saves the threads' start and sysmon's wake-ups on a
  loaded machine. Jolt's init does this; the test uses `os::signal`.
- **Signals in the command.** `ForkExec` resets the signals the program
  handles to their default, keeps the ignored ones ignored and restores
  the starting thread's signal mask, as Go does. A sandbox that must reset
  ignored signals too has no Go API for it; Jolt doesn't ignore any.

## Testing

`tests/syscall_sandbox_linux_test.cpp` (`SyscallSandbox.ReexecInitInNewNamespaces`)
runs the test binary as a helper in new user, mount, PID, network, UTS and
IPC namespaces, which, after starting a fiber so that the runtime is
multithreaded: makes the mounts private, mounts a tmpfs root, bind-mounts
a host directory read-only, mounts `/proc`, pivots into the root, brings up
the loopback, restricts its thread to one CPU, and starts the helper
again as uid 1000 in a nested user namespace (`Unshareflags`). That command reports its
ids, its CPU count, the read-only mount (readable, `EROFS` on a write),
that a host path is gone, the loopback's state and its pid, and leaves a
process behind; the init reaps the command, kills the rest with
`Kill(-1, SIGKILL_)`, and reaps it after `SIGCHLD`. The test skips when
the machine doesn't allow unprivileged user namespaces.
