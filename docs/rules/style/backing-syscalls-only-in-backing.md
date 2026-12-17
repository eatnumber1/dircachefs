---
id: rule-backing-syscalls-only-in-backing
kind: local
mechanized: none
audience: [author, style-review, correctness, protocol]
strength: rule
section: 1.8
order: 40
layout: bullet
title: Backing syscalls are made only in backing.cc
index: code
index_order: 420
index_text: Conventions derived from the tree, not ratified rules: these texts had no marker, date or ruling before the split, so none is russ's ratified wording:
---

**Syscalls that can reach the backing filesystem, i.e. anything given a
backing fd, file handle or name, are made only in `backing.cc`**, where
the idle guarantees are reasoned about, and in the lower layers it is
built from and that only it calls: `file_handle.cc` (`name_to_handle_at`,
`statx`, `openat`, `open_by_handle_at`) and `device_id.cc` (`fstatfs`,
`ioctl`); plus startup in `main.cc` (`openat` of `--source`, `fstat`).
Process-local syscalls (resource limits, credentials, `/proc` reads, the
cache database file, mount tables) may call the `syscalls::` wrappers
directly from any file; `syscalls.h`'s by-path `open`, `mkdir`, `unlink`,
`stat`, `symlink` and `readlink` are for dcfs's own files off the backing
filesystem (the daemon's lock file in `/run/dcfs`, the fusectl
directory) and never take a backing name. The split is enforced by the
golden and a check: the door-guarded backing functions are
`//dcfs:backing_syscalls`
(`backing_syscalls.h`, namespace `dcfs::backing`), the thin layer is
`//dcfs:syscalls` (`syscalls.h`, open to every target), and
`//tools:backing_syscalls_users_test` compares the targets that depend on
the former with `dcfs/backing_syscalls_users.txt` (a new dependent is a
reviewed edit; `dir_cache_fs` and `metadata_cache` are not on the list).
The thin functions that have a `backing::` twin are called by nothing but
their twins, which the `thin_syscall_twin` check enforces (1.6b), so the
list stays the set of targets that reach the backing filesystem. That is
why the door functions are a library of their own (section 1.5): the split
makes the invariant a property of the build graph, which keeps the fault
sweep and the trace recorder, both hooked at `backing.cc`, complete.
`mounts_below` is on it for its `backing::BackingStatx` of the source (it
reads `/proc/self/mountinfo` through the thin `ReadProcFile`, a listed
site). The mount.dcfs wrapper's modules `remount` (a mount),
`startup_channel` (a `backing::BackingOpenat` of `/dev/null`; its pipe
read is a listed site) and `fsck` are on it too; `absolute_paths` is not
(only its test is).
Only the three wrapper files call libc
directly. The cache (`dcfs/metadata_cache.h`) is pure SQLite: it never
sees a descriptor.
