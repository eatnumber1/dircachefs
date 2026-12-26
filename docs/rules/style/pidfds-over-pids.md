---
id: rule-pidfds-over-pids
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.5
order: 20
layout: block
title: Prefer pidfds over pids
index: code
index_order: 190
index_text: Prefer pidfds over plain pids (russ, 2026-10-18).
---

Code should hold a process as a pidfd. Code should signal a process through the
pidfd. Code should await a process through the pidfd.

<!-- background -->

**Prefer pidfds over plain pids** (russ, 2026-10-18). A child or daemon is
held as an owned pidfd (a `FileDescriptor`, from `clone3` with
`CLONE_PIDFD` or `pidfd_open`), signalled with `pidfd_send_signal`, and
waited on with `waitid(P_PIDFD)` or `poll`. A `pid_t` is only for printing
or for an API that takes nothing else. A pidfd names one process for its
lifetime (no pid-reuse race), has no in-band `0` or `-1` meaning "all" or
"none" (the `kill(0, SIGKILL)` bug), and is an event to wait on (no timers,
1.11). There are three sources: `clone3(CLONE_PIDFD)`, `pidfd_open(2)`, and
`open("/proc/<pid>", O_RDONLY|O_DIRECTORY)`, which `pidfd_send_signal(2)`
names with the other two. Only `clone3` has no window: each other source
learns the pid first and opens it after, and the pid can be reused in
between. The uses differ. Checked against the Linux 7.3-rc7 source
(`~/Sources/linux`; older kernels are not checked): `pidfd_send_signal`
accepts a `/proc/<pid>` fd (`kernel/signal.c:4074`, which falls back to
`tgid_pidfd_to_pid` at `fs/proc/base.c:3408`), but `waitid(P_PIDFD)`
(`kernel/exit.c:1786`) and `poll` need a pidfs fd, because `pidfd_get_pid`
(`kernel/pid.c:594`) and `pidfd_pid` (`fs/pidfs.c:725`) return `-EBADF` for
any other file. A proc directory has no `poll` operation, and a file with
none reports ready at once (`include/linux/poll.h:80`). So a `/proc/<pid>`
fd is for signalling only: wait on a `clone3` or `pidfd_open` fd.
