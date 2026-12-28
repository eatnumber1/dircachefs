# `stress_short_test_ext4`: actors, alphabet and closure (report, part 1)

> Written 2026-10-31 on a branch that never landed, and added here on
> 2026-12-28 for F361, less its line numbers. The lanes, branches and drafts
> it names are gone.

Author: foreman-8 (claude-sonnet-5-5), 2026-10-31. Part 1 of the report the
design note promises (`nondeterministic-test-closure-design-2026-10-31.md`,
approved by Main): the actor table and the operation alphabet. The closure, the
witnessed edges and the remainder follow in later parts. Everything cited here
was read in this session: the pinned xfstests v2026.05.17 (its tarball matches
`MODULE.bazel`'s integrity), `test/qemu/guest/stress.sh`, and
`formal/README.md`.

## The test

`stress_short_test_ext4` (medium, the checking daemon build): fsx alone first,
then fsstress, then three digest comparisons, on ext4
(`test/qemu/guest/stress.sh`, F189 note section 1).

| Part | Parameters | Source |
|---|---|---|
| fsx | `-N 2500 -l 131072 -S 1` on one file, `$MNT/fsx.dat` | `stress.sh` |
| fsstress | `-p 4 -n 250 -s 1 -v`, with `bulkstat`, `bulkstat1`, `resvsp`, `unresvsp` set to 0, in the directory `$MNT/fsstress` | `stress.sh` |
| after | digests after the run, after `drop_caches`, after a restart (SIGTERM, unmount, remount) | `stress.sh` |

## Actors

| Actor | What it does in this test | Where |
|---|---|---|
| fsx (1 process) | random read, write, truncate, punch, zero, fallocate and mmap operations on one file, checked against its own byte model | `stress.sh` |
| fsstress (4 processes) | each runs 250 of the operations in the table below, chosen by a seeded generator from a shared tree under one directory; the processes run concurrently on two vCPUs | `stress.sh`, `ltp/fsstress.c` |
| the guest kernel | VFS, the FUSE layer with its entry and attribute caches and their timeouts, FORGET, the page cache and writeback, reclaim | the guest's `linux-virt` kernel (`test/qemu/README.md`) |
| dcfs | single-threaded event loop, the cache database, fill guards, the dirty set, sync points | `dcfs/session_loop.h` |
| ext4 | the backing file system on `/dev/vdb` | `stress.sh` |
| the harness | starts and restarts the daemon; verdict code | `stress.sh`, `lib.sh` |

The nondeterminism is the interleaving of the 4 fsstress processes (and their
interleaving with fsx's neighbour phases in the kernel), not the operations:
`-s 1` fixes each process's operation sequence, but not when each runs against
the others.

## The operation alphabet

fsstress's operation table (`ltp/fsstress.c`, the number is its
frequency; 0 means off) by what dcfs sees. `Modelled` means the request kind
maps onto a request of `formal/dcfs.tla` as the trace-validation projection does
(`formal/README.md`, "The projection, and why it is sound").

| fsstress operations (frequency) | FUSE requests | In the model |
|---|---|---|
| `creat` (4) | CREATE (and a lookup first) | modelled: create |
| `mkdir` (2), `mknod` (2), `symlink` (2) | MKDIR, MKNOD, SYMLINK | modelled: create |
| `unlink` (1), `rmdir` (1) | UNLINK, RMDIR | modelled: unlink |
| `rename` (2), within one directory | RENAME with no flags | modelled: rename |
| `rename` (2) across directories | RENAME | NOT modelled: the model has one directory; the trace is cut ("link"/rename cuts, `formal/README.md` cut table) |
| `rnoreplace` (2), `rexchange` (2), `rwhiteout` (2) | RENAME with flags | NOT modelled: the projection lists only RENAME "with no flags" (`formal/README.md`); to be confirmed against the recorder |
| `link` (1) | LINK | NOT modelled: "the model's objects never get a second name"; the directory's trace ends at a `link` cut (`formal/README.md`) |
| `getdents` (1) | READDIR / READDIRPLUS | modelled: readdir, readdirplus |
| `stat` (1), `getattr` (1) | LOOKUP, GETATTR | modelled: lookup, getattr |
| `readlink` (1) | READLINK | a file's content: outside |
| `chown` (3), `setattr` (0), `setxattr` (1, off by the XFS ioctl), `setfattr` (2), `removefattr` (1), `attr_set`/`attr_remove` (0) | SETATTR, SETXATTR, REMOVEXATTR | attrchange models only a *directory's own* attributes (`formal/README.md`); on a file: outside |
| `getfattr` (1), `listfattr` (1) | GETXATTR, LISTXATTR | outside (a file's) |
| `write` (4), `writev` (4), `dwrite` (4), `write_dontcache` (4), `mwrite` (2), `truncate` (2), `fallocate` (1), `punch` (1), `zero` (1), `collapse` (1), `insert` (1), `write_zeroes` (1), `copyrange` (4), `splice` (1), `exchangerange` (2), `unshare` (1) | passthrough data operations | outside: dcfs is off the data path; the model has no file contents (`stress-test-coverage-2026-10-25.md`, R6, R12) |
| `read` (1), `readv` (1), `dread` (4), `mread` (2), `read_dontcache` (1), `fiemap` (1) | passthrough reads | outside |
| `fsync` (1), `fdatasync` (1), `sync` (1) | FSYNC, SYNCFS | a sync point (`CacheMadeDurable` for an FSYNC, step 25.28b); modelled as the sync request |
| `clonerange` (4), `deduperange` (4), `bulkstat`/`bulkstat1`/`resvsp`/`unresvsp` (off here), `snapshot`/`subvol_*` (btrfs-only, off by the build), `aread`/`awrite`/`afsync`, `uring_*` (no AIO or io_uring in the build, `third_party/xfstests/README.md`) | ioctls or absent | no effect on dcfs (an ioctl fails), or not built |

Count of the modelled alphabet: create (creat, mkdir, mknod, symlink), unlink
(unlink, rmdir), rename within one directory, lookup, getattr, readdir,
readdirplus, sync. Unmodelled and still run: cross-directory and flagged
renames, link, every file operation. Each is listed with what it hides:

- link and cross-directory rename: the second name of an object and a name that
  moves between directories (R2, `stress-test-coverage-2026-10-25.md`); the
  directory's trace ends at the cut, so nothing after it in that directory is
  witnessed by this run's validation.
- file attributes and contents (R1, R3, R6, R12): outside the model by design.

## What exists already

`formal/README.md`, "Action coverage", lists which model actions the valid
traces took and in which tests (the run of 2026-10-06, with later additions).
That is the action-level version of the witnessed set this report computes at
the edge level. Two facts follow before any computation: the actions
`UnlinkFailed`, `RenameFailed` and `RenameFailed2` are taken by no trace and are
unreachable in the model's own configurations too (they report 0), so they are
in neither the closure nor the remainder; and the actions `ReaddirplusStat`,
`ReaddirplusFill` and `GetattrFill` were taken only by the harness (and one
guest) when the table was made, so the guests' traces are thin where the
stress test is dense (readdirplus is part of every `ls`-like workload).

## Next parts

2. The TLC configuration for this alphabet (slots, names, no faults but the
   restart), its exhaustible bounds, and the closure's states and edges.
3. The extraction of the witnessed edges from validated traces.
4. The subtraction and the remainder, by action and state feature.
5. The per-residual list of what stays outside the model, and the options.
