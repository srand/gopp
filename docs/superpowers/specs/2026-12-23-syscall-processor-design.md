# System calls that keep their processor

Date: 2026-12-23

## Problem

Every blocking call handed its P off before the call and got one back
after it: `entersyscall` took `sched.lock` and woke or started another M,
and `exitsyscall` took the lock again. A file system call on a cached path
takes about a microsecond; the hand-off around it cost ten times that, and
with many fibers making such calls the Ms queued on `sched.lock`.

Measured on a build tool that walks a tree of 70,000 files with one
`lstat` each, on 20 CPUs: about 15 µs of CPU per entry, 7% of the
process's samples in `lockT::lockSlow` under `handoffp` and `reacquirep`,
and threads created and woken throughout the walk.

## Decision

Go's two kinds of system call, by Go's names:

- `entersyscallblock` hands the P off at once. `runtime::blockingCall` and
  `runtime::blocking` use it, as before: calls that are known to wait
  (`Wait4`, `Flock`, a C library call), and code that runs long without a
  P.
- `entersyscall` leaves the P with its M. `runtime::inSyscall` uses it:
  file system calls (`uringOrBlocking`'s direct calls, `os`'s and
  `syscall`'s file calls, `close`, `getdents64`) and `syscall::Syscall`.

`exitsyscall` ends either.

### The P in a system call

`entersyscall` clears `m->p`, remembers the P in `m->oldp`, counts the call
in `P::syscalltick` and sets `P::insyscall` to 1. Whoever changes
`insyscall` from 1 to 0 has the P:

- the M, in `exitsyscall`, which sets `m->p` again and goes on: one
  compare-and-swap, no lock;
- sysmon, which then hands the P off (`handoffp`);
- the preemption handler on the M's thread, which gives it to sysmon as it
  does a running fiber's P.

When the M finds its P taken, `exitsyscall` does what it did before: takes
an idle P, or queues the fiber and stops the M.

A P in a system call is anyone's, as in Go. An M whose call lasted may find
the P it left in a system call again when it returns: taken from it, handed
to another M, whose fiber has since entered a call of its own. The first M
takes it, and the other finds it gone when its call returns. So the M that
takes a P back checks whose it is (`P::m`), and if it isn't its own any
more, makes it so and starts a new run on it (`schedtick`), which also
voids a preemption that sysmon asked the other M for. The test
`Runtime.SyscallsThatLastAndShortOnesShareProcessors` covers it.

The P keeps `P::m` and `P::running` while it is in a system call: for
sysmon it runs on its M, and the fiber's run on it goes on (`schedtick`
doesn't change). Clearing them, as `releasep` does, gave sysmon a P that
was neither running nor in a system call between the two stores, and each
time it saw one it started to time the fiber's run again: a fiber that
looped on short calls was never preempted. The test
`Runtime.FiberThatLoopsOnSyscallsIsPreempted` covers it.

### When sysmon takes it

As Go's `retake` does for `_Psyscall`:

- A call that sysmon saw a round ago already (the same `syscalltick`) has
  lasted at least one round, 20 µs and more. Its P is taken, unless it has
  nothing queued and other Ps are idle or their Ms look for work; then it
  is taken after 10 ms.
- A round that first sees a call it would take the P from keeps sysmon's
  delay at 20 µs, so that the next round comes soon.
- A fiber that makes one short call after another is preempted after 10 ms
  while work waits, as a fiber that computes is. Seen in a call, its P is
  taken without a signal; the fiber gets a P, or is queued, when the call
  returns, so no thread is added and the budget of preempted fibers
  doesn't apply.

Taking the Ps of system calls doesn't depend on preemption:
`GODEBUG=asyncpreemptoff=1` leaves it on.

## What waits longer

- Fibers queued on a P whose M is in a system call wait for the call, for
  another M to steal them, or for sysmon: with every other P busy, up to a
  sysmon round. Before, another M got the P at once.
- With one running fiber in a long file call and nobody polling the
  network, a network event waits for sysmon's poll (10 ms), as in Go.

## Not changed

- When a file call goes through io_uring (`uringWorth`): while the P has
  other fibers to run. That choice was made when a direct call cost a
  hand-off; it should be measured again.
- Windows, whose file calls are `runtime::blockingCall`s.
