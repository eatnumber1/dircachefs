---
id: rule-syscall-wrappers
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.5
order: 10
layout: block
title: One thin wrapper per syscall
index: code
index_order: 170
index_with: no-raw-syscalls
---

A syscall wrapper must make a single syscall. A syscall wrapper must carry the
name of the manpage. The return type of a syscall wrapper must state whether
the syscall fails.

<!-- background -->

One thin wrapper per documented Linux syscall or libc call, named for its
manpage in lower case (`man 2 openat`, `man 3 ...`; `syscalls::setxattr`; the
`Backing*` twin of a wrapper that reaches the backing filesystem is the
CamelCase `BackingSetxattr` of `backing_syscalls.h`, 1.6b),
returning `absl::Status` or `StatusOr` through `bedrock::ErrnoToStatus`. One
call, no composition (no retry loops, no decoding into containers, no
policy). **The wrapper's return type is the one place that records
whether a call can fail** (russ, 2026-10-10: "for the most part all
syscalls will return a Status indicating failure (that's _why_ we have
syscalls.h)"): a wrapper returns `Status`/`StatusOr` unless the manpage
says the call cannot fail, in which case it returns the value or nothing
(`umask`), and the special cases where failure comes back inside the
result (a struct with a per-item error, a partial count, or `setfsuid`'s
silent refusal that only a read-back with the -1 sentinel detects, which
the wrapper does and returns as a `Status`, 25.15) are decoded by the
wrapper into a `Status`/`StatusOr` or documented at the wrapper. Callers never need to know which
is which: `Status` is `[[nodiscard]]`, so a call that can fail cannot be
dropped, and a bare call compiles only for one that cannot (1.6a). Anything else is a helper in `backing.cc` built on the
`Backing*` functions: the `/proc/self/fd/N` trick is a backing helper calling
`BackingGetxattr(path, ...)`. A wrapper that is thin but has a
non-manpage name is renamed to its manpage name, with a comment on any
per-thread raw-syscall detail (`setgroups_thread` becomes `setgroups`).
Nothing that is not a wrapper lives in `dcfs::syscalls`, so no ADL hook can
be found through it: checked by grep, the only template there is `ioctl`,
and `LogOpenFlags`/`AbslStringify` live in `dcfs/log_open_flags.h` as a
hidden friend at `dcfs` scope. Two documented irregulars: `dup` is
`fcntl(fd, F_DUPFD_CLOEXEC, 0)` under the name of the manpage's `dup(2)`,
and `linux_dirent64` is a type (glibc has no `struct linux_dirent64`; the
layout is from `man 2 getdents`), not a wrapper. The process-control wrappers
(`fork`, `execv`, `waitpid`, `kill`, `dup2`, `_exit`) are in
`bedrock/syscalls_process.h`, a separate library for `bench/` and the
`mount.dcfs` wrapper's daemon fork, the umount helper and fsck.dcfs,
the only one `tools/banned_symbols.txt` lets reference `execv`. `flock` is
alone in `dcfs/syscalls_flock.h` (step 26.46). Why four libraries (25.57):
`backing_syscalls.h` is its own target, the `Backing*`
functions, so that `//tools:backing_syscalls_users_test`'s golden list
enforces, in the build graph, that every backing-reaching syscall is made in
`backing.cc` and its lower layers, which keeps the fault sweep and the trace
recorder complete, since both hook `backing.cc`; `syscalls.h` is the thin
layer, in which the calls that take a backing fd, file handle or name are
reached only through their `Backing*` twins (the `thin_syscall_twin` check;
a call on the process's own namespace or `/proc` is thin, in a file the
check exempts by name);
`syscalls_process.h` exists so that `bench/` and the tools get wrappers
without dcfs's libraries; and `syscalls_flock.h` is its own target so that
`//tools:flock_users_test`'s golden list keeps every flock in production
code to `//dcfs:instance_lock` and the umount helper's lock files (1.8).

A wrapper whose descriptor or directory argument is on the backing filesystem
also has an overload of the same name in `bedrock/backing_syscalls.h` taking
`BackingFd` or `BackingDirFd` (`bedrock/backing_fd.h`); the thin functions of
`syscalls.h` do not accept those types, so a backing call reaches the
overload. The typed overloads in that header are where fault injection and
tracing live: each is one thin call, and the hooks are link-time wraps of its
symbol.
