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

Only `dcfs/backing.cc`, the lower layers of `dcfs/backing.cc` and the startup
in `main.cc` may make a backing syscall. `dcfs/backing_syscalls_users.txt`
must list each target that makes a backing syscall.

<!-- background -->

**Syscalls that can reach the backing filesystem, i.e. anything given a
backing fd, file handle or name, are made only in `backing.cc`**, where
the idle guarantees are reasoned about, and in the lower layers it is
built from and that only it calls: `file_handle.cc` (`name_to_handle_at`,
`statx`, `openat`, `open_by_handle_at`) and `device_id.cc` (`fstatfs`,
`ioctl`); plus startup in `main.cc` (`openat` of `--source`, `fstat`).
What decides is what a call reaches, not its name: a call on a backing
descriptor, file handle or name is a `Backing*` call, and a call on the
process's own things (resource limits, credentials, `/proc`, its own mount
namespace and the mount table, the cache database file, dcfs's own
mounts) is a thin `syscalls::` call, which may be made from any file.
That is the rule the descriptor type of
`docs/plan/notes/backing-descriptor-type-2026-12-17.md` makes the compiler's
(a `BackingFd` is accepted only by the backing overloads); until its slice 6
the name check below covers the code not yet converted, and a file whose
calls are all process-local is exempt from it by file, named in
`@bedrock//tools/style_matchers:thin_syscall_twin.query` with its reason
(`dcfs/clone_namespace.cc`: CloneSource's mount-namespace calls, which no
backing descriptor enters). There is no helper that is an exception:
`syscalls.h`'s by-path `open`, `mkdir`, `unlink`,
`stat`, `symlink` and `readlink` are for dcfs's own files off the backing
filesystem (the daemon's lock file in `/run/dcfs`, the fusectl
directory) and never take a backing name. The split is enforced by the
golden and a check: the backing functions are
`@bedrock//bedrock:backing_syscalls`
(`backing_syscalls.h`, `Backing*` in flat `dcfs`), the thin layer is
`@bedrock//bedrock:syscalls` (`syscalls.h`, open to every target), and
`//tools:backing_syscalls_users_test` compares the targets that depend on
the former with `dcfs/backing_syscalls_users.txt` (a new dependent is a
reviewed edit; `dir_cache_fs` and `metadata_cache` are not on the list).
The thin functions that have a `Backing*` twin are called by nothing but
their twins, except in the files the query exempts and the sites of
`tools/thin_syscall_twin_sites.txt` (the `thin_syscall_twin` check), so the
list stays the set of targets that reach the backing filesystem. That is
why the `Backing*` functions are a library of their own (section 1.5):
the split makes the invariant a property of the build graph, which keeps
the fault sweep and the trace recorder, both hooked at `backing.cc`, complete.
`mounts_below` is on it for its `BackingStatx` of the source (it
reads `/proc/self/mountinfo` through the thin `ReadProcFile`, a listed
site). The mount.dcfs wrapper's modules `remount` (a mount),
`startup_channel` (a `BackingOpenat` of `/dev/null`; its pipe
read is a listed site) and `fsck` are on it too; `absolute_paths` is not
(only its test is).
Only the three wrapper files call libc
directly. The cache (`dcfs/metadata_cache.h`) is pure SQLite: it never
sees a descriptor.
