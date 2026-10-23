# dcfs design

This document describes how dcfs works and why, for reviewers and for
whoever implements the next stage. The README covers building and using
dcfs; this covers the reasoning. Where something is planned but not built,
it says so.

File and function names refer to the source tree: `dcfs/schema.sql`,
`dcfs/metadata_cache.{h,cc}` (namespace `cache::`), `dcfs/backing.{h,cc}`
(namespace `backing::`), `dcfs/dir_cache_fs.{h,cc}` (class `DirCacheFS`),
`dcfs/main.cc`. The `mount.dcfs` wrapper is `dcfs/mount_dcfs.{h,cc}` (options,
statuses), `dcfs/startup_channel.{h,cc}` (daemonization), `dcfs/syslog_sink.{h,cc}`
and `dcfs/remount.{h,cc}`.

Contents:

1. [Goals and non-goals](#goals-and-non-goals)
2. [Assumptions](#assumptions)
3. [Architecture and layering](#architecture-and-layering)
4. [Identity model](#identity-model)
5. [File descriptors and handles, never paths](#file-descriptors-and-handles-never-paths)
6. [Filesystem identity and why submounts are refused](#filesystem-identity-and-why-submounts-are-refused)
7. [The schema](#the-schema)
8. [Population policy](#population-policy)
9. [The write-through protocol](#the-write-through-protocol)
10. [Crashes, power loss and recovery](#crashes-power-loss-and-recovery)
11. [Concurrency, today and with coroutines](#concurrency-today-and-with-coroutines)
12. [Writable opens and file contents](#writable-opens-and-file-contents)
13. [Out-of-band change detection](#out-of-band-change-detection)
14. [Caller credentials](#caller-credentials)
15. [Extended attributes](#extended-attributes)
16. [Startup and shutdown](#startup-and-shutdown)
17. [Test strategy](#test-strategy)
18. [Known gaps](#known-gaps)
19. [Future work](#future-work)
20. [The protocol model](#the-protocol-model)

## Goals and non-goals

Goals:

- **Keep spun-down disks asleep for metadata work.** Every read operation
  except reading file contents (lookup, getattr, readdir, readdirplus,
  readlink, getxattr, listxattr, access) is answered from a persistent
  SQLite cache that lives on an SSD. A backing disk spins up for file
  contents, for writes, and the first time a directory is listed.
- **File contents at native speed.** Reads, writes and mmap of file
  contents go from the kernel to the backing file through FUSE passthrough;
  the daemon never copies data.
- **Write-through, with the backing filesystem as the only authority.**
  Every mutation reaches the backing filesystem before the cache records
  it. Deleting the cache database, at any time, never loses or corrupts
  data: it costs a cold cache and stale NFS handles.
- **Safe NFS export.** Handles survive daemon restarts. A handle that
  cannot be honoured fails with `ESTALE`, never by resolving to a
  different object.
- **Never serve state the backing filesystem does not have,** including
  after a daemon crash, a kernel crash or a power loss. What a crash may
  cost is re-reading recently changed entries.
- **Behave like the backing filesystem.** POSIX semantics, ownership,
  errnos and inode numbers as the backing filesystem would give them,
  measured with pjdfstest against raw ext4 (see
  [Behave like the backing, only faster](#behave-like-the-backing-only-faster)).

Non-goals:

- **Caching file contents.** The page cache and the backing filesystem do
  that.
- **Coherence with changes made behind dcfs's back.** dcfs assumes it is
  the only way the backing tree changes (see Assumptions). It notices
  out-of-band changes only where that costs nothing extra, and never polls
  or watches.
- **Several backing filesystems under one mount.** Refused for now, for
  the reason given in
  [the section on submounts](#filesystem-identity-and-why-submounts-are-refused).
- **Handles that survive a cache wipe.** Possible only with kernel work
  that dcfs deliberately does not pursue (see
  [Identity model](#identity-model)).
- **Unprivileged operation.** dcfs runs as root, full stop.
- <a id="rule-no-backcompat"></a>
  **No backward compatibility until the first deployment** (russ, several
  times, 2026-10-10/11: "we've never shipped dcfs", "we haven't shipped. No
  need for back-compat"): a removed option, format or behaviour is simply
  gone, with no shim, deprecation message, migration or test of the old
  spelling. That includes the cache database schema: a schema change before
  the first deployment bumps the version and starts fresh, no migration
  (russ, 2026-10-11: "I don't own trial databases. I don't care about
  migration until we ship ... back-compat is *irrelevant* right now"). The
  migration machinery (`migrate.cc`) stays in place for the day it matters
  and stays tested (russ: "The migration machinery should still be
  tested though"): `migrate_test.cc` (18 cases today) keeps exercising it
  against synthetic older-schema databases built by the test, and keeps
  passing under the coverage gate; what pre-ship schema changes skip is
  writing a migration for the real previous version, not the tests of the
  mechanism.

<a id="rule-behave-like-backing"></a>
### Behave like the backing, only faster

The principle behind every operation: with dcfs out of the loop, what does
the backing filesystem do for this operation, over time? dcfs does that,
only faster. russ, 2026-10-10: "for each fuse operation, I prefer you
implement the same contract that the backing fs implements. If it's
ERANGE-on-races with the backing store, then ERANGE-on-races for us. If the
syscall is supposed to be atomic (like `rename`), then ours _must_ be
atomic (even if that means an infinite retry loop internally)." In
practice:

- **Same results.** Errnos, attributes, ordering rules and inode numbers
  are the backing's.
- **Incremental where the backing is incremental.** `getdents64` streams
  pages; dcfs's listing streams pages, and an interrupted or short batch is
  a valid result. A whole-directory snapshot is a different shape from the
  backing's, even when each answer it gives is correct.
- **Interruptible where the backing is.** A request the kernel can
  interrupt on the backing can be interrupted on dcfs (`AGENTS.md`,
  "Requests are cancellable").
- **Partial results where the backing gives them.** A read interrupted
  after some bytes returns them; so does a listing.
- **Stream where the backing streams.** russ, 2026-10-17: "In general
  though, if the backing streams, we should stream."
- **Bounded, not small.** russ, 2026-10-17: "Bounded is not small. We don't
  need it to be small, we just need it to be bounded reasonably for the
  operation being done."
- **Fetch the minimum needed to serve the request; cache everything you
  fetched.** russ, 2026-10-17: "If the user asks for (hypothetically) just
  the execute bit of a file, we've got to write the file's entire stat
  struct. I wouldn't want you to cache only the X bit, I want you to cache
  all the information you now have on hand. Maybe it's better phrased as
  'fetch the minimum amount of information needed to serve the user's
  request, and cache the data you fetched'." Earlier the same day, on
  xattrs: "Cache each one as it's read. Don't prefetch all of them. ...
  except in the case of listxattrs then cache the keys as you see them."
  Minimal is measured in backing operations (which syscalls, how many),
  not bytes: a statx returns the whole struct and all of it is cached; a
  getdents64 page returns many names and all of them are recorded; but no
  syscall is made that the request does not need (no prefetching of other
  names or other xattrs, no eager probes). So xattr values are read one at
  a time as clients read them; listxattr's name list (one syscall returns
  it whole, with no offset: `fs/xattr.c` `listxattr`) is cached as
  returned; population does not prefetch xattrs. This also applies to
  lookups (today a lookup populates the whole directory for
  negative-lookup completeness), and is decided (russ, 2026-10-17): it
  does. A lookup resolves one name and caches the answer; a directory
  completes only when a client reads its listing to the end (plan step
  22.7).
- **Name limits are the backing's.** russ, 2026-10-17. NAME_MAX (255) is
  not the kernel's limit on a path component (`fs/readdir.c:151-153`:
  PATH_MAX is "the real kernel limit on a possible path component, not
  NAME_MAX"; FUSE allows `FUSE_NAME_MAX` = PATH_MAX - 1,
  `fs/fuse/fuse_i.h:45`), so dcfs imposes none of its own: it reads the
  source's `f_namelen` once (`fstatfs(2)`, `Context::name_max`), and a name
  longer than that skips the cache and is resolved alone on the backing,
  even in an incomplete directory (nothing populates). A complete listing
  would answer ENOENT where the backing answers ENAMETOOLONG (pjdfstest
  `chmod/02.t`). On the supported backings `f_namelen` is the exact byte
  limit and lookup checks it before any I/O (Linux v7.3-rc7: ext4
  `fs/ext4/super.c:7021`, `fs/ext4/namei.c:1768-1769`; xfs
  `fs/xfs/xfs_super.c:982`, `fs/xfs/xfs_iops.c:322-323`; btrfs
  `fs/btrfs/super.c:1815`, `fs/btrfs/inode.c:6094-6095`), so no over-long
  name is ever present in the cache, and the ENAMETOOLONG answer is
  recorded nowhere (see "Bounded memory"). Supporting a filesystem whose
  lookup limit differs from its `f_namelen` (exfat reports a byte upper
  bound, 255 * 6, for a limit of 255 UTF-16 units) means revisiting this
  check.
- **No stronger and no weaker guarantees.** A guarantee the backing does
  not give is not given by dcfs either (a listing is not a snapshot: POSIX
  leaves entries added or removed during it unspecified), and a guarantee
  it gives is not lost (`rename` is atomic). Plan step 12.19 pins the
  non-guarantees so a model or a test notices a stronger dcfs.
- **A cache hit is the intended difference.** Answering without touching
  the backing, and so without spinning the disk up, is the whole point and
  the only divergence that needs no further reason.
- **Any other divergence is a recorded decision with its reason,** in this
  document, and on the questions table for russ if it changes user-visible
  behavior or a guarantee (`docs/plan/process.md`, "Questions for russ").

A claim about what the backing, the kernel or POSIX promises cites its
source where it is written, and a native differential test backs it where
it can be measured (`docs/style.md` 1.12).

- <a id="rule-fuse-op-keeps-backing-contract"></a>
  **Each FUSE operation keeps the backing's contract.** russ, 2026-10-10:
  "for each fuse operation, I prefer you implement the same contract that
  the backing fs implements. If it's ERANGE-on-races with the backing store,
  then ERANGE-on-races for us. If the syscall is supposed to be atomic (like
  `rename`), then ours _must_ be atomic (even if that means an infinite retry
  loop internally)." So the question for any race is: what does the syscall
  promise its caller on a native filesystem? `listxattr`/`getxattr` promise
  nothing across a concurrent writer and answer ERANGE; dcfs answers ERANGE.
  `rename` promises atomicity (rename(2): "If newpath already exists, it
  will be atomically replaced, so that there is no point at which another
  process attempting to access newpath will find it missing"; a rename
  either happened or did not); dcfs's own bookkeeping may never turn that
  into an EAGAIN or a partial answer, so an internal conflict is resolved
  by waiting or by retrying without bound, never reported. `readdir`
  promises no snapshot (POSIX readdir: "If a file is removed from or added
  to the directory after the most recent call to opendir() or rewinddir(),
  whether a subsequent call to readdir() returns an entry for that file is
  unspecified"; getdents64(2) says nothing about consistency across calls):
  entries added or removed during a listing may or may not appear, and dcfs
  owes no more. `unlink` has no atomicity claim here: neither unlink(2) nor
  POSIX promises more than that the name is removed, so a stronger claim
  needs a source or a native differential test first. Every contract claim
  cites its source where it is written (POSIX text, a man page, or the
  kernel code path) and, where it can be measured, a native differential
  test (the same operations with dcfs out of the loop) backs it: an
  unsourced claim of atomicity is how a whole-directory snapshot got built
  where `getdents64` streams pages. A comment at each such site names the
  contract it keeps and where it is written. Behaving like the backing, only
  faster, is `docs/design.md`'s "Behave like the backing, only faster"; 22.7
  (streamed directory population) builds on this paragraph. A claim about
  what a signal does inside one syscall (EINTR when a signal arrives during
  the call) may rest on the kernel code path alone when no deterministic
  native test can place the signal, since a racy test would break
  load-agnosticism; the citation names the kernel path and its version
  (orchestrator ruling, 2026-10-18, from the 22.5 round 3 style review).
- <a id="rule-most-useful-result"></a>
  **Where the contract allows more than one answer, give the most useful
  one.** russ, 2026-10-17: "When there's ambiguity, you should be choosing
  the most _useful_ result." A readdir interrupted after it has built
  some entries replies them as a short listing (a valid getdents result;
  the next call continues) rather than EINTR, which would discard them. (A
  short batch is not the "partial answer" ruled out above: getdents
  returns listings in batches, a short batch is a valid result, and
  entries added or removed during the listing may or may not appear, as on
  the backing.) A read interrupted after some bytes returns them. The same
  test applies to any choice the backing's contract leaves open.

<a id="rule-bounded-memory"></a>
### Bounded memory

A request's working memory is O(1) in the size of the files and
directories it touches: the backing's `getdents64` fills a fixed caller
buffer, and dcfs never holds a whole directory to answer. Total memory is
the configured caches (SQLite's `cache_size`) plus that, times the requests
in flight (bounded by the thread pool). Sizes the kernel bounds (names,
paths, xattr values up to 64 KiB) count as bounded. The cache database
itself grows with the filesystem by design; the bound is on working
memory. Any exception is a recorded decision with its reason. One case of
the rule: an ENAMETOOLONG answer for an over-long name is not recorded
("Behave like the backing", "Name limits are the backing's"). The backing
checks the length before it reads any directory block (`ext4_lookup`,
`fs/ext4/namei.c:1768-1769`; `fs/xfs/xfs_iops.c:323`;
`fs/btrfs/inode.c:6095`), so asking costs a syscall and no disk I/O (no
spin-up), while recording it would need a new dentry state and a row per
probed junk name, which grows without bound. The model
bounds the items buffered per request (`formal/README.md`, "Changing the
model"), and plan step 26.41 measures allocations at two sizes and holds
the slope at zero.

## Assumptions

- **Exclusive access.** All access to the backing tree goes through dcfs.
  Mounting dcfs over its own source directory makes accidental bypass
  impossible for anything that uses the path. Nothing in dcfs is designed
  to be correct otherwise; out-of-band changes are detected where it is
  free and otherwise go unnoticed.
- **One daemon per cache database.** `main.cc` takes an exclusive
  `flock(2)` on the database file for the life of the process. SQLite
  would serialize two daemons' transactions but not their three-phase
  protocols or their in-memory state.
- <a id="rule-test-minimum-kernel"></a>
  **Test against the minimum supported kernel.** The minimum supported kernel
  is Linux 6.12 LTS (russ, 2026-10-18); 6.9 was the minimum until step 24.2
  lands. Under the idea that the kernel is backwards compatible, testing
  against the minimum should make it safe to use dcfs with more recent
  kernels than we test with (russ, 2026-10-18). Planned for step 24.2
  (Thursday 2026-10-22): the test kernel is Alpine v3.22's `linux-virt`
  6.12.x, patch version floating. The kernel headers stay the sysroot's
  Debian trixie `linux-libc-dev` 6.12: they match the 6.12 minimum by
  major.minor, and the UAPI is stable within a series (russ, 2026-10-19:
  "Yes. Keep the Debian 6.12 headers."; `docs/style.md`,
  `rule-kernel-headers-match-test-kernel`). Until 24.2 lands, the test kernel
  is 6.18 (v3.24) and 6.12 is not tested yet. The one exception to the
  headers rule is the `USER_NS_INIT_INO` `#ifndef` block (russ, 2026-10-18).
- <a id="rule-kernel-pin-major-minor"></a>
  **Pin the test kernel by major.minor; let the patch version float** (russ,
  2026-10-18: "if the Alpine precompiled kernels float with their patch
  version, and a pinned one won't be available long-term, I don't want to
  switch to compiling the kernel ourselves. We can change the pin, but when
  we do we'll pin to a major+minor, and let the patch version float."). The
  test kernel is Alpine's `linux-virt`, pinned by its branch's series (6.18
  today, branch v3.24). There is no from-source kernel build; step 3.2 stays
  retired. Lanes' kernel versions may diverge; the 150G disk-cache cap covers
  that (russ, 2026-10-18: "as long as the bazel build cache is large enough
  to handle that, I'm ok with it").
- <a id="rule-root-required"></a>
  **Root.** dcfs needs `CAP_DAC_READ_SEARCH` for `open_by_handle_at`,
  `CAP_SYS_ADMIN` to mount and to register passthrough backing files, and
  `CAP_SETUID`/`CAP_SETGID` to take on callers' filesystem credentials.
  There are no fallback paths for running without them (for example, no
  name-based walk when `open_by_handle_at` fails with `EPERM`).
- **Kernel features.**
  - `FS_IOC_GETFSUUID` (Linux 6.9) on the backing filesystem (a network
    backing, which has none, is identified another way from step 14.10b:
    [Backings without a filesystem
    UUID](#backings-without-a-filesystem-uuid-network-filesystems)).
  - FUSE passthrough (Linux 6.9).
  - File handle support on the backing filesystem (`name_to_handle_at`,
    `open_by_handle_at`).
- **The backing filesystem keeps its promises.** `syncfs` makes earlier
  changes durable; file handles encode enough to reject a stale handle
  (ext4, xfs and btrfs encode the inode generation); inode numbers are
  unique within one filesystem. Nothing is assumed about the order in which
  changes not yet synced persist: a sync point's barrier is always
  `syncfs`, never the fsync of one file or directory. Under Ferrite's
  specification of ext4 a file's fsync may leave its new entry behind, and
  on ext4 itself an fsync of the directory alone left a new file's data
  behind (step 11.2's ACE tests; `formal/README.md`, "The backing
  filesystem's crash consistency"). The kernel's `FSYNC` and `FSYNCDIR`
  get exactly that fsync: dcfs passes it through and adds no barrier
  (step 25.28b; [Sync points](#sync-points)).

## Architecture and layering

```
              kernel FUSE (/dev/fuse)
                       |
                 libfuse low-level session loop (one thread)
                       |
               fuse_ops.cc: one static function per op;
               builds a FuseRequest, runs a sync point if due,
               calls DirCacheFS, replies an error on failure
                       |
               DirCacheFS (dir_cache_fs.cc)
               the FUSE operations: phases of each mutation,
               open files, passthrough registrations, replies
                 |                              |
                 v                              v
      backing:: (backing.cc)            cache:: (metadata_cache.cc)
      the only module that does         pure SQLite: typed reads and
      request work on the backing       writes over schema.sql, no
      filesystem; population policy;    syscalls; fill guards and the
      does I/O first, then one short    dirty set
      cache transaction
                 |                              |
      syscalls::, FileHandle,            sqlite3:: wrapper
      DeviceId, FileDescriptor           (connection factory, statement
      (thin wrappers over the kernel)    cache, transactions)
```

Rules that keep the layering honest:

- **Syscalls that can reach the backing filesystem are made only in
  `backing.cc`** (anything given a backing fd, file handle or name), where
  the idle guarantees are reasoned about, and in the lower-level modules it
  is built from and that only it calls (`file_handle.cc`, `device_id.cc`,
  `fd.cc`); `main.cc` opens SOURCE once at startup. Process-local
  syscalls (resource limits, credentials, `/proc` reads, the cache
  database file, mount tables) may call the `syscalls::` wrappers from any
  file. The point is that the io_uring rewrite replaces one module.
  Two checks enforce the split: the door-guarded backing functions are
  `//dcfs:backing_syscalls` (`dcfs::backing`, CamelCase), and the targets that
  depend on it are a golden (`dcfs/backing_syscalls_users.txt`, checked by
  `//tools:backing_syscalls_users_test`); the thin layer `//dcfs:syscalls`
  is open to every target, so the `thin_syscall_twin` check
  (`docs/style.md` 1.6b) refuses a call of a thin function that has a
  `backing::` twin outside the two layers, bar a short, shrinking list of
  sites on dcfs's own descriptors.
- **`cache::` is pure SQLite.** It never sees a file descriptor. Each write
  function is one transaction, which nests as a savepoint inside a
  caller's transaction.
- **Every cache and backing call takes an explicit `Context&`**
  (`dcfs/context.h`): the database connection, the mount fds, the random
  source for generations, the set of inodes open for writing, the
  in-memory dirty-set bookkeeping and the fill guards. No globals, no
  singletons, no `thread_local`.
- **No transaction spans a backing syscall.** Backing I/O happens first,
  then one short synchronous transaction records the result. No SQLite
  statement cursor is held across a syscall. This is what makes the
  coroutine future mechanical (a transaction will never span a suspension
  point).
- **The SQLite wrapper opens connections through one factory that takes a
  VFS name,** so an io_uring `sqlite3_vfs` can be dropped in later.

<a id="rule-identity-model"></a>
## Identity model

### Node ids

Each backing object dcfs has seen has one row in `inodes`. The row id
(`INTEGER PRIMARY KEY AUTOINCREMENT`, 64-bit) is dcfs's identity for the
object and is the FUSE node id. `AUTOINCREMENT` means an id is never handed
out twice by a database that keeps its committed state. The root is row 1
(`FUSE_ROOT_ID`), created with the database.

Backing identifiers never serve as keys. They are recorded on the row:

| Column | Meaning |
|---|---|
| `device_id` | The filesystem (see [Filesystem identity](#filesystem-identity-and-why-submounts-are-refused)). |
| `backing_ino` | The backing inode number. |
| `backing_gen` | The backing inode generation (`FS_IOC_GETVERSION`), 0 if unknown. |
| `handle_type`, `handle` | The backing file handle from `name_to_handle_at`. |
| `btime_s`, `btime_ns` | The birth time, when the filesystem reports one. |

Rows are unique on `(device_id, backing_ino, backing_gen)`, so hard links
to one backing file share one row.

### Generations

The FUSE generation dcfs reports for a node is `inodes.fuse_gen`, a
uniformly random, nonzero 32-bit value drawn when the row is created
(`cache::UpsertInode`, from `Context::rng`). The root reports 0. The pair
`(node id, generation)` is what the kernel puts in an NFS file handle.

Why random rather than a counter: under `synchronous=NORMAL`, a power loss
can roll back the last few committed transactions, including a row insert
whose `(id, gen)` was already given to the kernel and on to an NFS client.
`AUTOINCREMENT` would then hand the same id out again. With a counter the
next row would also get the same generation (since `id - gen` would be
constant), and the client's old handle would resolve to an unrelated new
object. With a random generation the reissued id gets a fresh generation,
and the old handle gets `ESTALE`, except with probability 2^-32 per
reissued id. The same argument covers a deleted and rebuilt database, whose
ids restart from 2.

### What users see

`st_ino` is the backing inode number, so hard-link-aware tools (`tar`,
`rsync`, `cp -a`, `find`) behave as they would on the backing filesystem.
The kernel does not require `st_ino` to equal the node id. Directory
listings report the same numbers as `d_ino`, `.` and `..` included (`..`
of the root is the root itself, as for a mount's root). `st_dev` is the
FUSE mount's.

<a id="rule-identity-match"></a>
### Matching a row to a backing object

A row describes the same backing object only if all of these hold
(`cache::UpsertInode` when recording, `VerifyBackingIdentity` in
`backing.cc` when reopening):

- the device and inode number match;
- the generations match, when both are known (nonzero);
- the stored handle bytes match;
- the birth times match, when both are known.

The generation is only read for regular files and directories (an ioctl
needs a real file descriptor, and reopening a FIFO or device for one could
block or have side effects), and is 0 on filesystems without
`FS_IOC_GETVERSION`. The handle bytes still encode the real generation on
ext4, xfs and btrfs, so comparing them covers symlinks and special files.
The birth time covers btrfs, which can reissue a byte-identical handle
(same inode number and generation) after its own power loss. All three are
already in hand when a row is written or verified, so this costs no
syscall.

When the backing filesystem recycles an inode number, the old row no
longer matches. dcfs invalidates it (deletes it; see the trigger in
[the schema](#the-schema)) and creates a new row with a new id and
generation. A handle for the old row then gets `ESTALE` from dcfs itself:
the old node id never resolves to the new row, so `OpenNode`'s
`VerifyBackingIdentity` rejects the mismatch whenever the kernel reaches
dcfs for it.

**`ESTALE` from `open_by_handle_at` is not proof of absence** (step
11.3b). xfs and btrfs also return it for an inode the device cannot read,
and dcfs used to forget the row and reply `ENOENT` for a name that
exists: an unknown answered as negative. Now `OpenNode` asks the parent,
through its own descriptor, about the object's name
(`cache::NamesToAskAbout`, `FileHandle::FromDirEntry`): if its present name
is gone (`ENOENT` from a readable parent) or names another handle, the
object is gone, the row is forgotten and the reply is `ESTALE`, as before;
if it names the same handle, or the parent cannot be opened or read, the
reply is `EIO` and the row stays, its attributes unknown. An object whose
names a failed mutation left unknown has no present name, and an unknown
dentry does not say which object it named: the unknown names (at most 16)
are asked instead, and one that names the same handle, one that cannot be
checked, or more unknown names than that, is `EIO`. With no name at all
the `ESTALE` is believed. The parent is opened with `OpenNode`, which may
ask its own parent the same way: the recursion climbs the cached
ancestors one level per call, so it is bounded by the depth, and ends at
the root, which is opened through the mount fd (no handle). The checks
cost a parent open and a `name_to_handle_at` per name, on an error path
only, with no interruption point before them: `OpenNode` also runs inside
some mutations' phase 3 (Setattr's attribute refresh), where an
interruption must not happen.

### Why handles survive restarts but not a cache wipe

Rows persist in the database, so after a restart the same node id still
names the same backing object with the same generation. NFS reconnection
works through two lookups the kernel sends when the node id is not in its
inode cache:

- `LOOKUP(nodeid, ".")`: dcfs answers from the row (`DirCacheFS::Lookup`,
  `EntryFor`), with the row's generation. The kernel compares it with the
  handle's generation.
- `LOOKUP(dir, "..")`, to reconnect a directory to the dentry tree: dcfs
  answers from the directory's cached dentry, or, if that is unknown,
  from the backing filesystem: it opens the directory by handle, opens
  `..` relative to it, identifies the result (handle, inode number,
  generation) and finds or creates its row (`backing::ParentOf`).

After a cache wipe the node id in a client's handle means nothing. The
kernel sends only the node id when reconnecting, so the daemon has no
backing identity to go on. Encoding `(device, ino, gen)` in the node id
would not fit in general, and some filesystems (xfs) need the exact
original generation to decode a handle. Lifting this would mean the daemon
owning handle encoding in the kernel, which is not needed: a wipe yields
`ESTALE` (the new row for a reissued id has a fresh random generation),
which is safe.

<a id="rule-fds-never-paths"></a>
## File descriptors and handles, never paths

After startup the daemon holds no path strings. This is what makes
mounting dcfs over the directory it caches a supported configuration: once
the mount covers the path, the path leads back into dcfs.

1. At startup, before mounting, SOURCE and `dcfs.cache_db` are
   opened by path once. The submount check reads SOURCE's path and
   `/proc/self/mountinfo` in the same window; it is a policy decision that
   identity never depends on. `/proc/sys/kernel/random/boot_id` is read
   once too.
2. Backing filesystems are reached through one **mount fd** per device id
   (`MountFds`). It must be a real directory descriptor (`O_RDONLY |
   O_DIRECTORY`), not `O_PATH`: `open_by_handle_at` resolves its mount fd
   argument through the kernel's non-raw fd lookup (`fs/fhandle.c`,
   `get_path_from_fd()`), which rejects `O_PATH` descriptors with `EBADF`.
   The source's mount fd is the descriptor `main.cc` opened on
   SOURCE.
3. Objects are reopened from their stored handles with
   `open_by_handle_at(mount_fd, handle, flags)` (`FileHandle::Open`,
   wrapped by `backing::OpenNode`, which also verifies identity). The root
   is reached through the mount fd itself (`openat(mount_fd, ".")`).
4. Children are reached with `openat(dir_fd, name, ...)`, never a joined
   path. Everything else uses `*at` calls on descriptors: `statx` with
   `AT_EMPTY_PATH`, `readlinkat`, `linkat` with `AT_EMPTY_PATH`,
   `renameat2`, `unlinkat`, `mkdirat`, `mknodat`, `symlinkat`.
5. Where a syscall rejects `O_PATH` descriptors (`fgetxattr`, `fchmod`,
   `FS_IOC_GETVERSION`), dcfs reopens the descriptor through its
   `/proc/self/fd/N` magic link, for regular files and directories only.
   For symlinks and special files it uses the path-based `*xattr` and
   `fchmodat` calls on the same magic link. These are derived from a
   descriptor, not from a stored path.
6. Handles are stored serialized with their device id and are the only
   durable reference to a backing object.

## Filesystem identity and why submounts are refused

### Device ids

A filesystem is identified by a `DeviceId` (`dcfs/device_id.h`): a 16-byte
UUID, plus, on btrfs, the subvolume id (all subvolumes of one btrfs
filesystem share a UUID but have separate inode number spaces). On ext4
and xfs the UUID comes from `ioctl(fd, FS_IOC_GETFSUUID)` directly. btrfs
does not implement that ioctl at all -- step 5.2 found that no file under
`fs/btrfs/` calls the kernel's `super_set_uuid()` (the call every other
UUID-reporting filesystem, including ext4 and xfs, makes), on any kernel
version, so the kernel's generic handler always returns `ENOTTY` for it;
`GetDeviceId` falls back to `BTRFS_IOC_FS_INFO`'s `fsid` field there
instead, the same UUID `btrfs filesystem show`/`blkid` report. The UUID is
stable across reboots on ext4, xfs and btrfs. There is no fallback to
`f_fsid` and no libmount: a filesystem without either ioctl (ZFS today) is
refused at startup with `Unimplemented`.

The database records the source filesystem's device id when it is created
(`cache_state.source_device_id`), and startup refuses a SOURCE on a
different filesystem. It also refuses a different source directory on the
same filesystem, by comparing the root row's backing inode number,
generation and handle with the directory being opened: otherwise the old
directory's cached tree, whose handles still decode on this filesystem,
would be served under the new one.

### Backings without a filesystem UUID (network filesystems)

Step 14.10's design; step 14.10b builds it. Until then `GetDeviceId`
refuses an NFS backing (`ENOTTY` from `FS_IOC_GETFSUUID`) and README says
network backings are unsupported. russ (2026-10-16): a network backing is
supported for an administrator who can guarantee exclusive access, which
the write-through protocol needs whatever the filesystem.

**What the kernel offers.** Measured on the test kernel against its own
knfsd exporting ext4, by `//test/qemu:nfs_backing_test` (each fact below is
one of its checks, so a kernel that changes one fails that test):

- An NFS client mount has no identity of its own. `FS_IOC_GETFSUUID` fails
  with `ENOTTY` (the client never calls `super_set_uuid()`), `statfs`'s
  `f_fsid` is 0 (`nfs_statfs` does not set it), and `st_dev` is an
  anonymous device number of the client's superblock, shared by every
  mount of one server filesystem (fs/nfs/super.c, `nfs_compare_super`)
  and made anew when the last one goes. The mount's source in
  `/proc/self/mountinfo` (`nas:/export`) is the superblock's: a second
  mount of the same server filesystem through another path shows the
  first mount's source.
- File handles work. `name_to_handle_at` on the client returns the fileid
  (the server's inode number, which is also `st_ino`), the file type and
  the server's own handle (`nfs_encode_fh`, fs/nfs/export.c); the handle
  type is its length in 32-bit words. knfsd's handle carries the export's
  fsid (the `fsid=` number, or by default the filesystem's UUID) and the
  server filesystem's own handle, inode number and generation, so the
  server's generation travels in the bytes, opaque to the client. Measured
  sizes for an ext4 file: 32 bytes under `fsid=1`, 44 under the UUID fsid,
  well inside `MAX_HANDLE_SZ`. `open_by_handle_at` works on it, also after
  the client dropped the inode, when it asks the server with a GETATTR on
  the embedded handle (the probe counts it in `/proc/self/mountstats`);
  while the client still holds the inode it asks the server nothing
  (`nfs_ilookup` in `nfs_fh_to_dentry`).
- Generations: `FS_IOC_GETVERSION` fails with `ENOTTY` (the client has no
  ioctls), so dcfs records generation 0 (`ReadGeneration` already treats
  `ENOTTY` as unknown). The birth time is the server's (NFSv4
  `time_create`) when the server's filesystem has one. A file deleted on
  the server whose inode number is reused leaves the old handle `ESTALE`:
  the new file's handle has the same fileid and other bytes, and the
  server's decode refuses the old generation.
- A server restart (nfsd stopped, the exported filesystem unmounted and
  mounted again, nfsd started) changes nothing the client can see: a
  handle taken before opens after, the same file's handle is
  byte-identical, and a descriptor held across it keeps reading. knfsd's
  handles are persistent as long as the export keeps its fsid.
- An export moved to another path with the same fsid is invisible to a
  mounted client (its handles keep working), and a new mount of the new
  path gives byte-identical handles, the root's included.
- An export whose fsid changes makes every old handle `ESTALE`, the client
  mount's own root included (`ls` of the mount point fails with
  `ESTALE`): that mount is dead until it is mounted again.
- Two filesystems exported under the same `fsid=` number have
  byte-identical root handles (ext4's root is inode 2 with generation 0);
  under the default fsid (the filesystem's UUID) they differ.

SMB/CIFS cannot be a backing whatever its identity: its export operations
are behind `CONFIG_CIFS_NFSD_EXPORT`, which depends on `BROKEN`, and have no
`fh_to_dentry` even then (fs/smb/client/export.c), so it has no
`open_by_handle_at`, and dcfs reaches objects only by handle (Phase 14's
decision of 2026-10-08). The same holds for any filesystem without export
operations; identity is not what keeps them out.

**What identifies the backing.** One value, `SourceIdentity`, built once at
start from whichever source the backing offers and compared and printed
through one interface (russ, 2026-10-08; the rest of the code never asks
which kind it is):

- a filesystem UUID where the kernel gives one (ext4, xfs, btrfs with its
  subvolume id), as today's `DeviceId`;
- for an NFS client (`f_type` `NFS_SUPER_MAGIC`) only, the filesystem
  type. Every other filesystem without a UUID stays refused at start
  (`Unimplemented`), as today: jfs and ntfs3 have export operations but no
  UUID and a root handle that is the same on every instance (a fixed root
  inode number and generation), so the root row's check below could not
  tell two of them apart; OpenZFS has handles but no `FS_IOC_GETFSUUID`.
  NFS is accepted because the root's handle is the server's and carries
  the export's fsid.

The database records it when it is created and the start refuses a
mismatch, naming both values and saying that deleting the database starts
a cold cache (which is always safe). For a backing without a UUID, what
ties the database to the backing is the root row's check (inode number,
generation, handle), which runs as before: the root's handle is the
server's, so it changes when the export's fsid changes, and when another
directory, or another filesystem under its UUID fsid, is exported in its
place; it stays when the export only moved to another path, which keeps
the cache warm. What it cannot tell apart is two filesystems exported
under one `fsid=` number, on one server or on two (their root handles are
byte-identical), which is why README requires a fsid that is unique and
fixed per export, across every server the database is ever used with.
There is no administrator-supplied name and no use of the mount's
source (russ, 2026-10-17): the mountinfo source is the superblock's, not
what was mounted (measured above), and an fsid that is unique and fixed
identifies the export better than any name. `f_fsid` is not part of the
identity either (step 14's 2026-10-08 plan had it): it is 0 on NFS.

The check is a guard against the likely mistakes (a database pointed at
another export, an export re-made with another fsid), not a guarantee.
What the administrator guarantees for a network backing, and dcfs cannot
check, is in README ("Network backings"):

- **Exclusive access**: no other client, and nothing on the server,
  changes the exported tree while dcfs serves it or between its runs.
- **A unique, fixed fsid per export**: no two exports share an fsid,
  across every server this cache database is ever used with (two servers
  that both export `fsid=1` give byte-identical root handles), and an
  export keeps its fsid across server restarts (knfsd: an explicit
  `fsid=`, or a filesystem with a UUID; exports(5) asks for a unique one).
  This is also what makes the server's handles persistent; a server that
  hands out volatile handles cannot give it.
- **No replacement while dcfs runs**: README says (russ, 2026-10-17):
  "NFS failover to a replica under a running dcfs is not recommended. The
  replica answers with the same address, filesystem id and, for a
  block-level copy, the same file handles, so dcfs cannot tell that the
  server changed; and a replica can lag the primary, so dcfs would go on
  serving metadata for changes the new server never received. If the
  exported filesystem is replaced by another copy of it, for example on
  failover to a replica, stop dcfs and delete the cache database before
  using it again." The server also does not serve the export's path
  before the filesystem is mounted on it (knfsd's `mountpoint` export
  option). russ confirmed the three guarantees on 2026-10-17.

README also lists two requirements on the server, which dcfs relies on and
cannot check (review of 14.10, 2026-10-17):

- **The server's handle changes when an inode number is reused.** knfsd
  over ext4, xfs and btrfs puts the inode's generation in the handle
  (measured for ext4: a recycled inode number gives other handle bytes and
  the old handle `ESTALE`). A server whose handle is only the inode number
  would let a recycled number take over an old row (the model's
  `limitations/ident_no_generations`) and, under Phase 14, give a new
  object the old generation digest (`OneHandleOneObject`).
- **`no_root_squash`.** dcfs reaches, probes and lists objects as root
  (see [Caller credentials](#caller-credentials): only mutations run as the
  caller), and a squashed root is the server's anonymous user, who cannot
  read the directories and files a caller can.

Two things are deliberately not required (russ, 2026-10-17):

- *A hard mount.* On a soft mount a server outage turns a backing syscall
  into `EIO` or `ETIMEDOUT` after the timeout, which is a backing error
  like any other: a mutation's records are unknown before its syscall and
  re-probed after, whatever the syscall's answer (the tri-state rule), and
  an error never forgets a row (below). README says nothing about hard or
  soft.
- *A `sync` export.* With an `async` export the server answers before a
  change is stable, so after a server crash the cache may list changes the
  server lost: the cache recorded what the server acknowledged. README says
  so, and that after such a crash the administrator probably wants to
  delete the cache database (a cold cache is always correct). With a `sync`
  export (knfsd's default) a change the server acknowledged survives its
  crash, and the sync point's `syncfs` (which on the client writes back and
  COMMITs the data) leaves nothing a server crash can lose.

**Handles and generations.** Rows are matched as on ext4 (see [Matching a
row to a backing object](#matching-a-row-to-a-backing-object)): inode
number (the fileid), generation (0: unknown on both sides, so it never
decides), handle bytes and birth time. The handle bytes carry the server's
generation and the server's decode refuses a recycled inode, so NFS gives
the evidence the identity model calls `handle_gen` (enforced by the
server, not decoded by dcfs) and, where the server's filesystem has one,
`btime`; `MC_ident_power.cfg` and `MC_ident_btime.cfg` show that either
alone keeps every identity invariant. A server whose handles are longer
than `MAX_HANDLE_SZ` allows (the client's handle is 12 bytes, then the
server's handle with its 2-byte size in front, padded to 4 bytes; 128 in
all, so at most 114 bytes of server handle) cannot be a backing:
`name_to_handle_at` of
SOURCE fails with `EOVERFLOW` at start, and the start says so.

Phase 14 (the nodeid is the backing inode number, the generation the
backing's) meets two differences on NFS. The generation cannot be decoded
from the server's opaque handle; the generation dcfs hands out is then a
digest of the server's handle bytes (russ, 2026-10-17), nonzero, the same
for one object every time it is probed (its handle bytes are stable, see
above) and different for a recycled inode, because the server's handle
changes when an inode number is reused (the requirement above; a server
whose handle does not would hand the new object the old digest, and one
nodeid and generation would stand for two objects). And a nodeid without a row
cannot be opened by inode number, since the client needs the server's
handle: the reply is `ESTALE`. NFS handles of dcfs then survive a daemon
restart (rows persist); after a power loss that loses a row, or a cache
wipe, a handle is `ESTALE` until something finds its object by name again,
and valid again after that (the digest of the same bytes is the same
generation). The identity model checks this as `MC_ident_target_net.cfg`
and `limitations/ident_target_net_wipe`.

**`ESTALE`, outages and what the cache does.**

- *Server restart, persistent handles*: nothing changes in the cache. On
  a hard mount a backing syscall blocks during the outage; dcfs is one
  thread, so every request waits, cached ones included (step 11.6's
  finding for a frozen backing, see [A backing filesystem that is frozen or
  stalled](#a-backing-filesystem-that-is-frozen-or-stalled)), and a
  request blocked in the NFS client cannot be interrupted (it waits
  `TASK_KILLABLE`). On a soft mount the syscall fails after the timeout
  and the request gets the error, as for any backing `EIO`. Requests
  resume when the server answers. A descriptor dcfs holds keeps working
  across a restart that answers nothing but delays (measured), but not
  across a window of transient `ESTALE` (next item): a GETATTR answered
  `ESTALE` marks a non-directory client inode stale for good
  (`__nfs_revalidate_inode`, fs/nfs/inode.c; directories only have their
  caches dropped), and every descriptor on it answers `ESTALE` from then
  on, while a reopen by handle gets a fresh client inode. 14.10b measures
  what that does to dcfs's held descriptors and passthrough files.
- *An error during an outage is not absence.* Only an `ESTALE` that the
  parent check confirms may forget a row (step 11.3b's rule: [Matching a
  row to a backing object](#matching-a-row-to-a-backing-object)); `EIO`,
  `ETIMEDOUT` or an `ESTALE` the check cannot confirm keep it, with its
  attributes unknown. **The check is not sound on NFS yet** (review of
  14.10): `StaleOrUnreadable` takes a parent's `ESTALE` as "that directory
  is gone" (backing.cc, the `continue` after `OpenNode` of the parent), and
  during a window of transient `ESTALE` (the export not loaded yet, which
  nfs.sh saw; a `mountpoint` export whose filesystem is unmounted) a
  parent's `open_by_handle_at` can succeed from the client's inode cache
  (`nfs_fh_to_dentry` finds the inode with `nfs_ilookup` and asks the
  server nothing) while the identity statx after it gets `ESTALE`, which
  `OpenNode` passes up unconfirmed. An object at depth two or more is then
  forgotten although it exists: `known_bugs/ident_net_unconfirmed_estale`.
  (At depth one the parent is the root, opened `O_PATH` through the mount
  fd, and the child's `name_to_handle_at` fails, a name that cannot be
  checked, so the answer is `EIO`.) 14.10b fixes it: a parent's `ESTALE`
  counts as "gone" only if the parent's own row was confirmed gone and
  forgotten; any other `ESTALE` from the parent is a name that cannot be
  checked (`EIO`). The model's `ServerDown` and `ServerUp` (with
  `TransientEstale`), `known_bugs/ident_net_forget_on_error` and
  `known_bugs/ident_net_unconfirmed_estale` show what forgetting on such an
  error costs: a live object's handle answered `ESTALE` once the server is
  back.
- *The export's fsid changed, or another filesystem was exported in its
  place, while dcfs runs*: every handle is `ESTALE` and so is the client
  mount's root, so, once 14.10b's fix is in, no parent check can confirm
  anything and no row is forgotten (today the depth-two case above can
  forget rows here too); requests that reach the backing fail until the
  administrator mounts the export again and restarts dcfs, whose start
  then finds the root's handle changed and refuses (delete the database). A replacement
  that keeps the handles valid (a replica under the same fsid, or the
  export's path served before its filesystem is mounted) is not detected
  while dcfs runs, as any change behind dcfs's back is not
  (`limitations/ident_net_swap_while_running`); that is the guarantee of no
  replacement while dcfs runs.
- *The export moved, same fsid*: invisible while dcfs runs (the handles
  stay valid), and the next start finds the same root handle and starts
  warm, whatever path the administrator mounts.
- *Two filesystems under one fsid number, swapped between runs*: their
  root handles are byte-identical, so the start does not see the swap,
  and handles whose bytes collide reach the other filesystem's objects
  (`limitations/ident_net_same_identity`). Excluded by the guarantee of a
  unique, fixed fsid per export.
- *Volatile handles* (a server that hands out new handles after a restart,
  such as knfsd exporting a filesystem without a UUID and without
  `fsid=`, whose fsid then comes from the device number): every row's
  handle is `ESTALE`, the parent check finds the name with another handle
  and forgets the row, and NFS clients of dcfs get `ESTALE` for live
  objects (`limitations/ident_net_volatile_handles`). That is never another
  object only while no other filesystem gets the old fsid: a device number
  is reused by whatever is mounted next, and old handles would then decode
  on that filesystem. Unsupported: excluded by the guarantee of a unique,
  fixed fsid.

The identity model (`formal/ident.tla`, README "The identity model")
checks these: a backing swapped while dcfs is down (`Swap`) for one whose
root handle differs, refused by the start's root check even if its
objects' handles were byte-identical to the old ones (`MC_ident_net.cfg`;
`known_bugs/ident_net_no_source_check` without the check), and the swap
the check cannot see, two filesystems under one fsid number
(`limitations/ident_net_same_identity`); the outage, answering `EIO` or a
transient `ESTALE`, with the parent check abstracted as "confirmed only
while the server answers" (14.10b's fix; today's depth-two behaviour is
`known_bugs/ident_net_unconfirmed_estale`); volatile handles; and Phase 14
without opening by inode number.

### Why submounts are refused

A FUSE mount is one superblock with one `st_dev`. dcfs shows backing inode
numbers as `st_ino`, and inode numbers are only unique within one
filesystem: every ext4 root directory is inode 2, for example. If dcfs
served a second filesystem under the source, two different objects could
present the same `(st_dev, st_ino)` pair, and tools that rely on that pair
would misbehave: hard-link detection in `tar`, `rsync` and `cp -a`, and
GNU `find`'s loop detection (which was observed to refuse to descend
across such a boundary over NFS). Offsetting or remapping inode numbers
would break the promise that `st_ino` is the backing inode number.

So (amendment 12 of the plan):

- At startup, before mounting, `MountsBelow()` (`dcfs/mounts_below.h`)
  reads `/proc/self/mountinfo` and dcfs refuses to start if any mount
  point lies strictly below SOURCE, naming them. A mount on
  SOURCE itself is fine.
- A boundary that appears at runtime, which the startup check cannot see
  (a filesystem mounted later, or a btrfs subvolume, which is not a mount),
  is detected when its parent is listed or the name is probed:
  `IsBoundary()` in `backing.cc` compares the child's device numbers and
  mount id (`STATX_MNT_ID_UNIQUE`) with its parent's. The name is
  recorded as a `refused` dentry and logged at ERROR, and served as a
  stub directory (below). It is never reported as absent.
- **One instance per filesystem** (plan phase 15, decision 1, russ
  2026-10-04). Submounts and btrfs subvolumes are boundaries
  (`IsBoundary`: a different `st_dev` or mount id), and each filesystem
  gets its own dcfs, so one cache can be wiped, or one daemon restarted,
  without touching the others. Each instance needs exclusive access to what
  it serves, and keeping it so is the administrator's job: dcfs does not try
  to detect overlapping instances (it only keeps two daemons off one cache
  database, by `flock`).
- **Trees need a mount order.** Mount order (parents first) and unmount order
  (children first, `umount -R`) are the administrator's, expressed by fstab
  order or, under systemd, by the path-prefix dependencies of mount units.
  dcfs serves a directory of the caller's namespace and so meets real mounts
  below it: it refuses, as above. The plan's stub records for the submounts
  present at start (which only the removed clone form needed, step 15.9) and
  the rest of step 15.4 are not built; the only stubs today are the runtime
  ones.

### Boundary stubs

Step 23.5 (Phase 15's decision 3, pulled forward): a refused name is shown
as a stub directory, so that it appears in listings and can serve as a
mount point for another instance, while nothing behind it is cached or
served.

- **Identity.** A stub's nodeid is at or above 2^63 (`cache::IsStub`: a
  negative `InodeId`), a range `inodes.id` never reaches. Its inode
  number (`st_ino`, `d_ino`) is its nodeid, so a 32-bit program built
  without large-file support gets `EOVERFLOW` listing a directory that
  holds a stub (the compat `getdents` cannot return it; review L8). From
  Phase 14 on, nodeids are
  backing inode numbers, so dcfs already refuses any backing object whose
  inode number is in that range (`RefuseReservedIno` in `backing.cc`, at
  every probe, `ParentOf` and the source root: ERROR and `ENOTSUP`; ext4's
  inode numbers are 32-bit, xfs's below 2^56, btrfs's objectids count up
  from 256, so none is ever met). A directory containing one cannot be
  listed.
- **Record.** `cache::SetRefused` writes the dentry and its `stubs` row in
  one transaction: the next nodeid up from the highest ever handed out
  (`cache_state.last_stub_id`, advanced in the same transaction, from
  2^63; step 12.4b: a stub's nodeid is never handed out again, since a
  kernel may still hold it), a random nonzero generation (as for inode
  rows), and the boundary root's attributes from the probe's `statx`. A
  name refused again keeps its stub (nodeid and generation) and refreshes
  the attributes, also after its refusal was forgotten meanwhile (the
  kernel's revalidation of the name must find the nodeid it holds:
  another would detach a mount sitting on the stub). They are therefore
  as of the last probe (review L4): the other filesystem's root changes
  through its own mount without dcfs hearing of it, and the stub keeps the
  old values, across restarts, until the directory is listed again. A
  refusal forgotten (a mutation's phase 1, or `ForgetNegativeDentries`
  before an out-of-band relisting) makes the dentry unknown and keeps the
  stub; triggers delete the stub when the dentry is recorded present or
  absent (relisted as something else, or gone) or deleted (a relisting
  that does not find it, recovery), and the foreign key with its parent,
  so a `stubs` row exists while its dentry is `refused`, or `unknown`
  since it was. An unknown dentry is served as unknown (a lookup probes
  it again); its stub only answers requests on its nodeid meanwhile. So a
  forgotten boundary's stub can outlive the boundary until its parent is
  listed again (or the name looked up): bounded, and deliberate, since it
  keeps a mount sitting on the stub attached. The attributes have no unknown state of their own: dcfs never
  changes them (every change to a stub is refused), so the dentry's
  present/absent/unknown/refused state is the record the tri-state rule
  applies to. A listing or probe that could not record its result (a
  concurrent mutation of the directory, possible only under coroutines)
  has no stub to serve and answers `EAGAIN`.
- **Serving.** `ListDir` merges present names and stubs in rowid order
  (each half a range scan of its own partial index). `GETATTR`, `LOOKUP`
  of the stub and of its `.` and `..`, `STATFS` (the source's), `GETXATTR`
  (`ENODATA`: no ACLs, so its mode decides permission checks),
  `LISTXATTR` (empty), `ACCESS` and `FORGET` are answered from the stub's
  row. Everything else -- any lookup, listing, open or creation inside it,
  and `SETATTR` or xattr changes of it -- is refused with `ENOTSUP`
  (`DirCacheFS::RefuseStub`, logged at ERROR once per stub per run, naming
  the errno), `UNLINK`/`RMDIR` of it with `EBUSY` (as for a mount point),
  an ioctl with `ENOTTY`, and a `RENAME` or `LINK` across it, or of the
  stub itself, with `EXDEV`. A stub whose row is gone (its dentry was
  recorded present or absent, or deleted) is a stale nodeid: `ESTALE`, so the kernel looks the
  name up again. The kernel looks a link's or rename's target name up
  before sending the request, so a link or rename *into* a stub fails at
  that lookup, with `ENOTSUP`.
- **Not done here** (Phase 15.4): reverting stubs that are no longer
  boundaries without a relisting, and
  non-directory boundaries (file mount points).

The machinery for several filesystems is kept rather than deleted: device
ids in every row, the `filesystems` table, `MountFds` keyed by device id,
`IsBoundary`, and `StartupPurge`, which today only forgets
`filesystems` rows left by databases built before submounts were refused.

### How kernel submount support would plug in (not built)

The kernel already supports FUSE submounts: an entry whose attributes carry
`FUSE_ATTR_SUBMOUNT` becomes the root of a separate superblock with its own
`st_dev`, so inode numbers no longer have to be unique across filesystems.
Today only virtiofs can use it (the connection must opt in with
`auto_submounts`); a `/dev/fuse` server would need an INIT-time opt-in.
With that, dcfs would, at a boundary: open the child as the new
filesystem's mount fd and register it in `MountFds`; record a
`filesystems` row with the parent inode and boundary name; cache the
child's subtree like the source's; and set `FUSE_ATTR_SUBMOUNT` in the
entry reply. `StartupPurge` would go back to re-checking, at each start,
that every recorded filesystem is still mounted where it was found, and
forget the ones that are not. The comment at `LogRefusedBoundary()` in
`backing.cc` marks the spot.

## The schema

`dcfs/schema.sql` is the full definition, schema version 6. All tables are
`STRICT`. `Migrate()` (`dcfs/migrate.cc`) creates a fresh database in one
transaction, or upgrades an older one (one version step at a time) to
version 6 in one transaction, and refuses versions it does not understand.
The step to version 4 adds the `stubs` table; a version 3 cache's refused
dentries, which have no stub, become unknown and are probed again. The step
to version 5 adds `cache_state.last_stub_id` (a stub's nodeid is never handed
out again) and the partial index `inodes_unlinked`. The step to version 6
adds `dirty.atime_only`: a row that stands for an access time only and does
not drive sync points.

### `cache_state`: one row of cache-wide state

| Column | Meaning |
|---|---|
| `id` | Always 1. |
| `schema_version` | The schema version (`kSchemaVersion` in `dcfs/migrate.h`). |
| `source_device_id` | `DeviceId::Serialize()` of the source filesystem, written once at creation. |
| `clean_shutdown` | 1 after a clean shutdown (backing synced, dirty set empty, WAL checkpointed); set to 0, durably, at every start. 0 at the next start means the last run crashed. |
| `boot_id` | `/proc/sys/kernel/random/boot_id` at the last start, so that recovery can log whether the machine rebooted (a kernel crash or power loss) or only the daemon died. |
| `last_stub_id` | The highest boundary stub nodeid ever handed out (NULL before the first): the next stub's is the one above, so none is handed out twice ([Boundary stubs](#boundary-stubs)). |

Access goes through typed accessors in `dcfs/migrate.h`.

### `filesystems`

| Column | Meaning |
|---|---|
| `device_id` | Primary key. |
| `fstype` | `statfs` `f_type`, for messages. |
| `parent_inode` | The directory containing the filesystem's mount point; NULL for the source. Deleting that inode cascades to this row. |
| `boundary_name` | The mount point's name in that directory; NULL for the source. |

Today it only ever holds the source.

### `inodes`: one row per backing object

| Column | Meaning |
|---|---|
| `id` | The FUSE node id. Never reused. |
| `device_id` | References `filesystems`; deleting a filesystem cascades to its inodes. |
| `backing_ino`, `backing_gen` | Backing identity; see [Identity model](#identity-model). |
| `fuse_gen` | The FUSE generation: random nonzero 32-bit; 0 for the root. |
| `handle_type`, `handle` | The backing file handle. |
| `attrs_valid` | 1: the attribute columns are current. 0: unknown; the values are a stale hint and are never served. |
| `mode`, `nlink`, `uid`, `gid`, `rdev`, `size`, `blocks`, `blksize` | From `statx`. |
| `atime_*`, `mtime_*`, `ctime_*`, `btime_*` | Timestamps, seconds and nanoseconds. |
| `xattrs_complete` | 1: every xattr name without a row in `xattrs` is absent. 0: such a name is unknown. |

Unique on `(device_id, backing_ino, backing_gen)`.

### `dentries`: directory entries with explicit states

| Column | Meaning |
|---|---|
| `parent` | The directory. Deleting it cascades to its entries. |
| `name` | The entry name (a blob; any bytes but `/` and NUL). |
| `state` | `present`, `absent`, `unknown` or `refused`. |
| `inode` | The child, if and only if `state` is `present`. |

- `present`: the name exists and is `inode`.
- `absent`: the name is known not to exist (a negative entry).
- `unknown`: nothing is known (for example, phase 1 of a mutation that is
  about to change it, or the object it named was invalidated).
- `refused`: the name exists but is a mount point or subvolume boundary
  that dcfs will not cache behind. Never reported absent; served as its
  stub directory (its `stubs` row; see
  [Boundary stubs](#boundary-stubs)).

A name with **no** row is absent if its directory's `children_complete` is
set, and unknown otherwise. The table is an ordinary rowid table on
purpose: the readdir cursor is a dentry's rowid, and updating an existing
entry in place (rather than deleting and reinserting it) keeps its rowid,
so a reader part way through a listing never sees an unchanged name twice.
An index on `inode` supports looking entries up by child.

Two partial indexes serve the directory-wide questions a readdir request
asks: `dentries_present (parent) WHERE state = 'present'` makes "the
present names of this directory after rowid `cursor`, in rowid order" a
range scan with no sort (an index's entries are ordered by rowid after its
key columns), and `dentries_unknown (parent) WHERE state = 'unknown'`
answers "does this directory have an unknown name" without looking at the
other entries. Without them SQLite used the primary key's index for
`parent = ?` and scanned and sorted every entry of the directory for each
page of 64 names, which made listing a directory of n names O(n^2): a
cached 10000-name listing took 0.7 s (optimized build; 2.4 s in the
unoptimized one) against 0.03-0.05 s on the backing filesystem, and now
takes about 0.08 s. `ListDir` and `IsDirComplete` must keep the literal
`state = '...'` in their SQL or the planner will not use the indexes; the
unit tests count SQLite virtual-machine instructions per page for that
reason.

**The inode-delete trigger.** Deleting an inode row (an invalidation, or a
cascade from its filesystem) must forget what the object was, not the
names that led to it. `inodes_delete_unknowns` turns every dentry pointing
at the deleted row into `unknown` (never `absent`) before the delete:

```sql
CREATE TRIGGER inodes_delete_unknowns BEFORE DELETE ON inodes BEGIN
  UPDATE dentries SET state = 'unknown', inode = NULL WHERE inode = OLD.id;
END;
```

An `ON DELETE SET NULL` foreign key, which the first schema used, would
have turned those names into negative entries, which read as absent.

### `directories`

| Column | Meaning |
|---|---|
| `inode` | The directory. |
| `children_complete` | 1: every name without a dentry row is absent. Only a full listing sets it; no single-name operation clears it. |
| `epoch` | Bumped by every write that clears `children_complete`. A listing records itself as complete only if the epoch did not move while it was reading (a compare-and-set; see [Concurrency](#concurrency-today-and-with-coroutines)). |

A listing can be served from the cache only if the directory is complete
**and** none of its rows is `unknown` (`cache::IsDirComplete`): a listing
must neither include nor silently omit a name whose state is unknown.

### `stubs`

| Column | Meaning |
|---|---|
| `id` | The stub's nodeid: at or above 2^63, so negative as a SQLite integer. |
| `parent`, `name` | The `refused` dentry it stands for (unique). Deleting the parent cascades. |
| `fuse_gen` | Random, nonzero. |
| `mode`, ..., `btime_*` | The boundary root's attributes, from the last probe. |

A row exists while its dentry is `refused`, or `unknown` since it was
(`cache::SetRefused` and the triggers `dentries_unrefused` and
`dentries_refused_deleted`); `cache_state.last_stub_id` is the highest id
ever handed out. See
[Boundary stubs](#boundary-stubs).

### `symlinks`

`inode`, `target`. Symlink targets are immutable for a given backing
object, so a target is either present or not cached; there is no unknown
state to track.

### `xattrs`: per-name states

| Column | Meaning |
|---|---|
| `inode`, `name` | Primary key. |
| `state` | `present`, `absent` or `unknown`. |
| `value` | The value, if and only if `state` is `present`. |

A row exists only where the name's state differs from what
`inodes.xattrs_complete` says about names without a row: `present` with
its value, `absent` while the set is incomplete, or `unknown` while the
set is complete (for example, during phase 1 of a mutation that is about to
change it). Only a full listing (`cache::ReplaceXattrs`) makes the set
complete; only `MarkXattrsUnknown` and recovery make it incomplete.

### `dirty`: the durable dirty set

`inode` (primary key, no foreign key). Every inode whose cached
attributes, dentries (as a parent), symlink target or xattrs a mutation has
changed since the backing filesystem was last synced. See
[Crashes, power loss and recovery](#crashes-power-loss-and-recovery). No
foreign key, because a row may outlive its inode (recovery skips it) and
must not vanish with it.

`atime_only` (step 23.8, schema v6): 1 for a row that stands only for a
regular file's access time, which the backing filesystem changes on its own
reads (see [Access times](#access-times)); a mutation's phase 1 sets it to
0. Recovery treats both alike; only rows with 0 make a sync point run.

### Completeness flags, summarized

Both aggregate flags have exactly one meaning: **names without a row are
absent**. They are set only by a full listing (of a directory, or of an
inode's xattrs), and cleared only by something that may have added names
nobody knows about: an out-of-band change, recovery after a crash, or an
invalidation. A mutation never clears them; it marks only its own names
`unknown`.

## Population policy

*Plan step 22.7 replaces this policy (russ, 2026-10-17, the fetch-minimum
rule above): a lookup in an incomplete
directory resolves only that name and caches the answer, and a directory
completes only when a client reads its listing to the last page. The text
below is as built and stays until 22.7 lands.*

**One spin-up per directory.** The first time a directory's contents are
needed and its listing is not complete, `backing::PopulateDirectory` reads
all of it: `getdents64`, then for each child `openat(dir_fd, name,
O_PATH | O_NOFOLLOW)`, `statx` (all basic attributes, birth time and mount
id), `name_to_handle_at`, the generation, the symlink target and every
xattr, all through that one descriptor. It pins the inode, so its number
cannot be freed and recycled between the reads, and the statx, the handle
and the generation describe one object whatever their order; read by name
instead, a recycling after the statx would go unnoticed in either order
without a birth time (`formal/README.md`, "The order of the handle and the
generation"). All of this I/O happens first. Then one transaction upserts every
child's row, links its dentry, records refused boundaries, prunes cached
names that no longer exist, and marks the directory complete. After that
every lookup and listing in the directory is answered from the cache,
including lookups of names that do not exist (a complete listing makes a
missing name absent; `LookupOrPopulate` records it as a negative entry).

**Single-name resolve.** If the listing is complete but one name is
`unknown` (left by a mutation, a failed mutation, or an invalidation),
`backing::ResolveName` probes just that name instead of relisting the
directory. A failed mutation (an `rmdir` that gets `ENOTEMPTY`, a `mkdir`
that gets `EEXIST`) re-resolves its names the same way, so the common
failures cost one probe rather than a relist.

**Readdir** needs the listing recorded, not merely read, because its
offsets are dentry rowids: `DirCacheFS::ListCached` populates and
retries if a concurrent mutation prevented the listing from being recorded.
It takes the reply's entries from the cache right after the completeness
check that vouches for them, before any backing syscall ("." and "..",
which may need `ParentOf` or an attribute refresh, come after): a name made
unknown in between would otherwise be left out, since a listing skips
every entry that is not present (the model's finding
`readdirplus_unlocked`). The listing statement is one join of the
dentries with the children's inode rows (`cache::ListDir`), so a child whose
attributes are valid arrives with them (plain READDIR needs only the inode
number and type; READDIRPLUS the whole entry, through the same
`FreshAttr` as any other entry), and only a child with unknown attributes
(or a stub) is read, and refreshed, per entry afterwards. The query reads
only as many rows as the reply can hold at its smallest entry (about 26 for
a 4 KiB READDIRPLUS reply), not the cache's usual 64, and goes on a batch at
a time if more fit. Attributes are therefore read at listing time: under
cancellation or coroutines (Phase 22), a mutation that interleaves during
an earlier entry's refresh does not make a later entry's attributes unknown
before they are served. That is safe: the kernel's `attr_version` discards
stale READDIRPLUS attributes, and today dcfs is single-threaded. The cost
is counted, not timed: `ReaddirWorkTest` (`dir_cache_fs_test.cc`) bounds the
SQLite steps of a warm listing of 100 and of 1000 entries per entry
(about 1.1 to 1.3 steps each, plain or plus), and `readdir_boundary_test`
compares the daemon's CPU ticks listing 6000 entries with 1500 (a linear
listing is about 4x, a quadratic one 10x or more; it fails above 8x).

**What still touches the backing filesystem** when the cache is warm:
opening a file (contents go through passthrough), any mutation, `statfs`
(answered with `fstatfs` on the mount fd; normally served from the
superblock in memory), `fsync`, attribute refreshes of entries left
unknown, and, by design, nothing else.

<a id="rule-write-through-phases"></a>
## The write-through protocol

Every mutation runs in three phases:

```
 phase 1   one transaction, committed durably before the syscall:
           mark the records the mutation will change "unknown",
           insert the affected inodes into `dirty`
               |
 phase 2   the backing syscall(s), as the caller where it matters
               |
 phase 3   short transactions recording the new state, then refreshes
           (attributes, side-effect xattrs) as ordinary guarded fills;
           then the reply
```

### Phase 1

`cache::BeginMutation` runs the "mark unknown" writes and inserts the
affected inodes into `dirty`, in one transaction committed with
`sqlite3::Durability::kSync`: `PRAGMA synchronous=FULL` just before
`BEGIN` and `synchronous=NORMAL` again after `COMMIT` (SQLite refuses to
change it inside a transaction). With WAL and `FULL`, the commit fsyncs the
WAL. The phase 1 of each mutation kind is one named function:

| Mutation | Phase 1 (`cache::Begin*`) | Dirty |
|---|---|---|
| create, mknod, mkdir, symlink | the new name unknown; parent's attributes unknown | parent (the new child is added in phase 3) |
| unlink, rmdir | the name unknown; parent's and child's attributes unknown (after verifying the resolved child, see below) | parent, child |
| rename (incl. `RENAME_NOREPLACE`, `RENAME_EXCHANGE`) | both names unknown; attributes of both parents, the source and any replaced target unknown | all of those |
| link | the new name unknown; new parent's and source's attributes unknown | new parent, source |
| setattr, writable open, fallback write, fallocate, copy_file_range (its destination), an ioctl that sets flags | attributes unknown; side-effect xattrs unknown | the inode |
| setxattr, removexattr | that one xattr name unknown; attributes unknown (ctime changes) | the inode |

**The fast path.** If every inode a phase 1 names is already durably
dirty since the last sync point (tracked in memory in
`Context::dirty.durable`), the transaction commits at normal durability:
recovery after a crash will forget all of those inodes' state anyway, so
nothing this phase 1 writes needs to survive a power loss. A burst of
creates in one directory costs one WAL fsync, not one per file, writable
creates included since step 23.11 (their new rows are born durably dirty:
"Born-dirty create" below).

### Phase 2

The backing syscall, through `backing::`. Syscalls whose outcome depends on
who makes them run with the caller's filesystem credentials (see
[Caller credentials](#caller-credentials)). A failure is replied as is,
after re-resolving the names phase 1 made unknown (one probe each).

### Phase 3

Short transactions record the outcome: the new dentry state (present or
absent), the new child's row (made dirty too, in the same transaction), a
read-back xattr value. Phase-3 writes that are not fills themselves are
made only if the mutation still `Owns()` the inode, meaning no other
mutation of it began since this one's phase 1 and none is in flight (see
[Concurrency](#concurrency-today-and-with-coroutines)); otherwise the
record stays `unknown`. Attribute refreshes after that run as ordinary
guarded fills.

**Once phase 2 has succeeded, nothing is replied as a failure.** A
phase-3 error is logged at WARNING and leaves what it did not record
`unknown` (`DirCacheFS::LogPhase3Failure`). Replying an error for a
rename that happened would make the caller believe nothing changed and
leave the kernel's own dentries wrong.

The one exception is a create (create, mknod, mkdir, symlink) whose new
row cannot be recorded (or, for a create, whose open cannot be set up),
for instance because the cache database's disk is full: its reply must
name the object by a row. If its probe found the object, it is replied as
`EEXIST`, which is true now (`CreatedButNotCompleted`, step 11.4); if the
probe itself failed (the name gone again, `ENOENT`, or a failing backing
filesystem, `EIO`), that error is replied. Any other error left the kernel
with the negative entry of the `LOOKUP` it made before the create, which
answered `ENOENT` for the new file for `--entry_timeout_sec`
(`enospc_cache_test` showed it); on `EEXIST` the kernel drops it
(`fuse_invalidate_entry`, `fs/fuse/dir.c`, Linux 6.6), so the next lookup
asks dcfs, which resolves the name (unknown since phase 1). A caller that
retries on `EEXIST` with another name (`mkstemp`) can leave an empty
object per retry on the backing filesystem while only phase 3 fails (the
README's limitation); dcfs does not fail later creates in phase 1 for it,
since a cache disk that cannot record phase 3 rarely lets the next
phase 1's durable commit through, and that ends the loop with `ENOSPC`. A create whose
row was recorded but whose attributes cannot be refreshed is replied as
done, with the row's last attributes and a zero attribute timeout
(`EntryAfterPhase2`), as a link is.

**Phase 3 never removes dirty rows.** Only a sync point does.

**Born-dirty create** (step 23.11; russ, 2026-10-09: "mirror the way a
real filesystem works as much as possible (files are created dirty until
fsync or dirty_writeback)"; checked in the model first). A create's phase
3 inserts the new row and its dirty mark in one transaction at normal
durability (`backing::RecordNewChild`), so every state a crash may leave
holds the row with its mark, or no row, and with no row the cache claims
nothing about the object (its name is covered by the parent's mark,
durable since phase 1). Such a row therefore counts as durably dirty
(`Context::dirty.durable`), and a `BeginWriting` right after the create (a
writable create, `O_CREAT` with writes) needs no WAL fsync of its own: a
burst of N writable creates in one directory costs one WAL fsync, not
N + 1 (the slope test's create bound). The row stops being dirty as any row
does, at a sync point that covered it. Not only `BeginWriting`: every
phase 1 within the interval that names only durably dirty rows takes the
fast path, so an unlink, a rename or a setattr of the new object, or a
create inside a new directory, commits without a WAL fsync too, sound by
the same argument. Two rules come with it, both found by the model
(`formal/README.md`, "Born-dirty create"):

- Only a row that phase 3's own transaction inserted is born dirty in that
  sense (`UpsertResult::created`; the model's `BornHere`). A lookup or a
  listing of the parent may have inserted the row first, and a sync point
  may have cleared that row's mark since; a crash may still leave it
  clean, so `BeginWriting` then commits with a WAL fsync as before.
- A row that a fill (`RecordChild`, for a lookup or a listing) inserts
  while its parent is in the dirty set is born dirty too, in the fill's
  transaction. Without it the fill records the new object's row clean and
  valid (its fill guard was never touched), and a power loss that loses
  the create, which no `syncfs` has covered yet, leaves a clean row with
  the attributes of an object that does not exist, answered by nodeid (an
  NFS handle's `LOOKUP(".")`, a `GETATTR`) until an open finds it gone:
  without the kernel's directory lock between a create's syscall and its
  phase 3 (the 12.12 audit's G5), and with it, today, after a daemon crash
  between a create's syscall and its phase 3 **or** after a phase 3 that
  fails after the syscall (`CreatedButNotCompleted` replies `EEXIST` and
  the kernel drops its negative dentry), followed by a lookup of the name
  before the next sync point (the parent stays dirty; nothing is in
  flight). The exposure is by nodeid only: an NFS client's or a saved
  handle's `LOOKUP(".")` and `GETATTR` serve the valid attributes of an
  object that is gone until an open or a readdir of it gets `ESTALE`;
  lookups by path and listings stay correct, since the parent's mark is
  durable and recovery forgets its names; the row is never swept (its
  `nlink` is not 0) nor probed (it is not dirty); the window is a power
  loss before the backing filesystem commits the create and before the
  next sync point. A parent with a create in it that a crash may still
  lose is always in the dirty set, so the rule catches every such row; its
  cost is one dirty row, and at a crash's start one probe, per child first
  recorded in a directory changed since the last sync point (the
  directory's mark is read once per fill transaction, and only when the
  fill inserts a row); step 26.4b measures it as "create, then a cold
  listing of a 100k directory, then a crash". Only a mutation's mark
  counts (an atime-only row says nothing about creates). A row a fill
  inserts is not counted as durably dirty, although the argument for a
  phase-3-born row would hold for it too (its mark is in the commit that
  inserts it): a conservative choice, since the case is rare and the
  model has no such rule; a writable open's phase 1 on it still syncs.
  The two rules the audit proposed (record a child's attributes
  only when the parent's fill is allowed; mark the row only when it is
  refused) both miss the daemon-crash and failed-phase-3 cases.
- `ParentOf`, the other fill that inserts a row (a directory's parent,
  read through `..`, when its dentry is unknown), cannot see the
  grandparent's mark, and marks every row it inserts. Through dcfs no
  such row can be of a create that is not durable yet (a directory is
  created in, or renamed into, a directory by its nodeid, so that one's
  row exists first); an out-of-band move into a directory whose create's
  phase 3 never ran can, and the mark is cheap next to the exposure. Not
  measured yet: on this read path the mark can make a sync point run that
  nothing else needed; a narrower rule (mark only under a marked
  grandparent) costs an `openat` and a `statx` more, and waits for a
  measurement that shows the sync points matter.
- Every insert into the dirty table counts in `Context::dirty.inserts`, so
  that a sync point's fast path (`ClearDirty`, which deletes the whole
  table when nothing moved since `BeginSync`) keeps a mark that a fill or
  `RecordTmpfile` added after its snapshot without moving a fill guard
  (the 12.12 audit's G15).

**Kernel caches after dcfs's own mutations** are kept right by the kernel
itself: it invalidates the parent's attributes and dentries for the
operations it forwards (`fuse_dir_changed`, `fuse_update_ctime`,
`fuse_entry_unlinked`). dcfs sends no notifications.

### Row lifetime

Removing a dentry never deletes an inode row by itself, because the number
of cached dentries is not the link count (only some links may be cached).
After an unlink or a rename over an existing file, `SettleUnlinkedFile`
applies the rule: if dcfs holds an open of the file, its attributes are
refreshed from that descriptor and the row is kept until the last release,
which deletes it if the link count is then 0; otherwise the row is deleted
if the backing object is gone or has no links left. A removed directory's
row is deleted at once. Attributes with `nlink` 0 are never recorded as
current, so a crash cannot leave a row serving a deleted file as current.

**Removed objects the kernel still references.** The kernel can keep a
nodeid after its object is removed: a process's working directory, an
`O_PATH` descriptor, a dentry still in use. It keeps sending requests for
it (`GETATTR` for a `stat`, `OPENDIR` for an open of `.`, `GETXATTR` for
its ACLs) until its last `FORGET`. dcfs counts the kernel's lookups in
memory (`lookups_`: +1 for every entry reply that hands out a nodeid --
lookup, mknod, mkdir, symlink, link, create, and readdirplus entries other
than `.` and `..`, which the kernel does not count -- and -n for every
`FORGET`). Before the backing syscall of an unlink, rmdir or rename-over,
dcfs opens an `O_PATH` descriptor on the object if the kernel holds its
nodeid. If the object turns out to be gone (or, for an open file, at its
last release), its row is still deleted at once, but the descriptor and a
copy of the row go into an in-memory record (`removed_`) that answers the
kernel's reads (attributes with `nlink` 0, xattrs, a symlink's target,
`statfs`) until the last `FORGET` closes it. The descriptor keeps the
backing object alive exactly as the kernel's reference would on a local
filesystem.

Nothing about such an object is in the database, so nothing about it
survives a crash or a restart (the kernel of a new mount holds no
nodeids), and an NFS handle to it fails with `ESTALE` as it should: the
`.` lookup that resolves a handle uses the cache rows only.

**Changing a removed object** (step 23.2) works as on the backing
filesystem: `SETATTR` (truncate, chmod, chown, utimes), `SETXATTR`,
`REMOVEXATTR` and `FSYNCDIR` are applied through the record's descriptor
(`backing::SetAttrFd`, `SetXattrFd`, `RemoveXattrFd`, `FsyncDirFd`: the
same calls and credential rules as for an object with a row, reaching it
through `/proc/self/fd` instead of a handle), and `OPEN` (an open of
`/proc/<pid>/fd/<n>` of an `O_PATH` descriptor on an unlinked file)
reopens it through the descriptor and registers it for passthrough like
any open (`MakeBackingFile`); its writes, `FSYNC` and `RELEASE` work as
for any open file, minus the cache bookkeeping. None of these has a phase
1 or 3, and the record needs no tri-state of its own, because the record
caches nothing that can change: every read of the object (attributes,
xattrs, a symlink's target) goes to the descriptor (a `statx` or
`getxattr` of an inode the kernel already holds in memory, no disk
access), so a change leaves nothing stale behind, and a crash loses only
the record, which is in memory and which a new mount never needs. (The
protocol model is unaffected: it has no child objects' attributes.)
`LINK` of a removed object links the descriptor its record holds
(`linkat` with `AT_EMPTY_PATH`, step 23.9: `DirCacheFS::LinkRemoved`), so
the answer is the backing filesystem's own: `ENOENT` for a file with no link
left (`vfs_link` refuses one unless `O_TMPFILE` made it linkable), `EPERM`
for a directory, and success for an `O_TMPFILE` file opened without
`O_EXCL` and closed unnamed while the kernel still held it (an `O_PATH`
descriptor through `/proc/self/fd`): its last release retired its row into
a removed record (`RetireRemoved`), and the kernel's inode is still
`I_LINKABLE`. Its phase 1 is a create's (the name and the new parent's
attributes unknown, the parent dirty: the object has no row a link could be
recorded against). After a failure, the name is resolved again; after a
success, phase 3 records it as `RecordNewChild` records a created object
(`backing::RecordRelinked`): the object's row comes back under the record's
nodeid and FUSE generation (`cache::ReinstateInode`), the name links to it
if the mutation still owns the parent, and the row is dirty, in one
transaction, with no interruption point after the syscall; the record goes.

An unlinked file that dcfs itself still has open keeps its row until the
last release (above); changing it goes the ordinary way, by handle:
`open_by_handle_at` does reach an unlinked inode while something holds it
(the backing filesystem finds it in its inode cache; checked on ext4, xfs
and btrfs by `RemovedTest.ChangingAnUnlinkedOpenFileAnswersAsTheBackingDoes`).

## Crashes, power loss and recovery

<a id="rule-daemon-crash-safe"></a>
### A daemon crash

After a daemon crash the database is exactly its last committed state
(every commit reached the WAL with `write(2)`, which the page cache keeps),
and every backing syscall that returned is kept. Each mutation is
therefore safe at every commit boundary: between phase 1 and phase 3 the
affected records read `unknown` and are re-read on demand.

<a id="rule-power-loss-recovery"></a>
### A power loss or kernel crash

This is harder. SQLite runs in WAL mode at `synchronous=NORMAL`, so an
ordinary commit is not fsynced, and the backing filesystem commits its
journal on its own schedule. Each comes back as some prefix of what was
written, independently. For the database that is the model's abstraction
(`formal/README.md`, "Abstractions"): a normal commit may be lost, a
`kSync` commit that returned may not, and the commits that survive are a
prefix. `sqlite_durability_test` checks it on ext4, xfs and btrfs (step
12.14, `test/qemu/guest/sqlite_durability.sh`) for one WAL generation
after a forced restart, its frames overwriting old ones in place, with no
checkpoint, restart or WAL growth during it: the cache disk under
dm-log-writes, every FLUSH prefix of the log after the start, write
subsets between FLUSHes that keep every FUA write, and torn multi-block
writes (the WAL's writeback among them) replayed and recovered by the
filesystem and by SQLite; each recovered database is the state after some
commit, never before the last acknowledged `kSync` commit. The regime
after a clean shutdown (an empty WAL that grows) and crashes inside a
checkpoint are not tested. Without further measures the database could come
back **behind** the backing filesystem (phase 1 lost, the syscall kept: a
deleted file still cached as present) or **ahead** of it (phase 3 kept, the
syscall lost: a created file cached as present, or an unlinked name cached
as absent while the file still exists, invisible forever).

The durable dirty set closes both:

- **Behind:** phase 1's dirty rows are fsynced before the syscall is
  issued. If the syscall survived, the dirty rows did too.
- **Ahead:** dirty rows are removed only by a sync point, after `syncfs`
  has made the backing filesystem durable. If the syscall was lost, its
  dirty rows are still there (the phase 1 commit was durable, and nothing
  removed them since).

At startup, if `clean_shutdown` is 0 or the dirty set is not empty,
`cache::RecoverDirty` forgets everything cached about each dirty inode, in
one transaction: attributes unknown, xattr rows deleted and the set
incomplete, the symlink target dropped, every dentry in it (as a
directory) forgotten and the listing incomplete (a lost change may have
added names), and every dentry pointing at it unknown (its name may have
changed). Inode rows are kept, so NFS handles still resolve and are
verified when next opened. The dirty set is kept, and a WARNING reports
the count and whether `boot_id` changed. Then, once the mount fds
exist (`backing::Startup`, which main.cc and the tests call: `StartRun`,
`InitRoot`, `StartupPurge`, then the probe), every inode that was in the
set (except the root) is probed by handle (`ProbeRecoveredRows`, step
12.4b): a crash between a removal's backing syscall and its phase 3
leaves the removed object's row, which no name leads to any more (recovery
made them unknown) and whose recorded link count is not 0; if the object is
gone (`ESTALE`) or has no link left, the row goes, a directory's too. One
that still exists keeps its row, its attributes unknown for the next access
to read. The probe is bounded by the dirty set and costs one
`open_by_handle_at` and `statx` per dirty inode: after a daemon crash (same
boot) the inodes are in the backing filesystem's cache, about 10-20 µs each;
after a power loss each is an inode-table read, which on a spinning disk
can take seconds for thousands of dirty inodes. Start-up after a crash is
slower by that much (`BM_Recovery`'s numbers move with it). The probed
inodes stay in the dirty set, as every recovered one does: after a daemon
crash the crashed run's backing changes may be in the page cache only, and
a power loss before the next `syncfs` could still undo them, so only the
first sync point (`syncfs`, then `ClearDirty`; `ctx.dirty.any` makes one
run) takes them out. Recovery may therefore crash and start again any
number of times: a crash during the probe leaves the inodes not yet probed
to the next start, which recovers them again (the second pass finds them
already unknown) and probes them (step 12.6b; before it the dirty set was
emptied with recovery, and such a crash lost them:
`formal/known_bugs/lifetime_probe_list_in_memory`).

So a power loss costs re-reading the entries mutated since the last sync
point, and never serves state the backing filesystem did not keep.

**A crashed backing filesystem** (step 11.5: `FS_IOC_SHUTDOWN`, xfstests'
`godown`, or a disk that fails every I/O): dcfs keeps serving what it has
cached (the backing filesystem's durable state, or a mutation it reported
done, whose dirty row stays); every operation that reaches the backing
filesystem fails with its error (`EIO` after a shutdown): mutations,
including one already past phase 1 whose syscall fails (its names stay
unknown), a create whose syscall succeeded but whose probe of the new
object fails (it replies the probe's error), opens of file contents, and
fills. The clean shutdown's sync point fails, so the
clean-shutdown flag stays 0 and the dirty set survives. A start over the
crashed filesystem without a remount fails on xfs (the open of SOURCE
fails) and over a filesystem that went read-only by itself (below); after
an ext4 shutdown it succeeds, serves nothing new (a create through it
fails: the filesystem refuses it), and what it re-reads of a dirty
directory stays dirty (recovery keeps the rows until a sync point
succeeds, and every `syncfs` fails). Once the backing
filesystem is mounted again, the next start recovers and everything served
matches the backing filesystem (`fault_shutdown_test`, ext4, xfs and btrfs,
each flavour of the ioctl; on the pre-12.6 code its "recrash" scenario, a
daemon crash and a re-read before a `nologflush` shutdown, served a name the
backing filesystem had lost).

**A filesystem that went read-only by itself** after an error (btrfs's
transaction abort, ext4's `errors=remount-ro`, which Linux 6.15 marks
`emergency_ro`) still shows changes its disk never got. btrfs, and ext4
before 6.15, answer `syncfs` with success: `sync_filesystem` returns at
once for a read-only superblock, and the write error reaches only the
first `syncfs` of each open file (ext4 from 6.15 keeps failing it, as
`fault_shutdown_test_ext4` shows). So a sync point after the first one cleared the dirty set of
those changes and the clean shutdown recorded a clean run; after the
operator's remount took the changes back, the next start had nothing to
recover and served the lost objects as present (step 11.5's review;
`fault_shutdown_test_btrfs`'s "ro" showed a lost directory served). Two
guards (step 11.5): a sync point fails, keeping the dirty set, when
`fstatvfs` reports the source read-only and it was writable when the run
started or at any sync point since (`StillWritable` in
`backing::SyncBacking`; a source read-only at the start is exempt only until
a sync point finds it writable, step 11.5b); and dcfs refuses to
start over a source whose superblock is read-only (or `emergency_ro`) under
a read-write mount (`ForcedReadOnly`, `dcfs/mounts_below.h`), since its
memory may show recovery and the fills what a remount takes back. A source
mounted read-only on purpose is read-only in both, and is accepted. One
case looks the same and is not an error: `mount -o remount,ro` of one
mount of a superblock makes the superblock read-only while its other
mounts (bind mounts, btrfs subvolumes) stay read-write. dcfs over such
another mount refuses to start, and a running one fails every sync point
(the dirty set stays, the run ends unclean): remount it read-write again,
or mount SOURCE read-only (step 11.5b).

<a id="rule-sync-points"></a>
### Sync points

A sync point is a point where something is made durable. The **periodic
sync point** (and the clean shutdown's) runs `syncfs` of the backing
filesystems, `ClearDirty` if the dirty set may be non-empty, then the
cache's durable point (below). The kernel's `FSYNC` and `FSYNCDIR` are
**a file's sync points**: the backing fsync, then the cache's durable
point, and no `syncfs`.

`backing::SyncBacking`: `syncfs(2)` on every mount fd, then, if all
succeeded, empty the dirty set in one transaction, except inodes with an
open outstanding (the kernel may still be writing to them, or reading them,
through passthrough) and rows the `syncfs` may not cover. On a `syncfs`
failure nothing is cleared.

A dirty row may go only once a `syncfs` that began after its mutation's
backing syscall has returned. So the sync point first takes a snapshot
(`cache::BeginSync`: the fill guards' clock and the dirty set), then runs
`syncfs`, then (`cache::ClearDirty`) removes only rows that were in the
snapshot and whose inode no mutation began or ended since the snapshot or
has in flight (`CanFill`'s test). A row added after the snapshot, or whose
inode a mutation was changing meanwhile, waits for the next sync point.
Today nothing runs during a sync point; under coroutines a mutation may
issue its syscall while the sync point waits on `syncfs`, or the sync point
may run while a mutation waits on its syscall (the model's finding
`sync_during_mutation`). If the fill guards were pruned since the snapshot
(their floor passed it), every row stays.

Writes through a writable open count the same way. dcfs never sees them
one by one: they lie between the open's phase 1 (`BeginWriting`) and the
last writable `Release`. So a row stays if its inode was open for writing
at any moment between the snapshot and the clear: open at the snapshot
(the snapshot lists `Context::open_for_write`), open at the clear (the
writable opens outstanding then), or opened or released in between (both
are guard events: `BeginWriting` is a phase 1, and the last release calls
`cache::EndWrites`, which advances the clock and touches the inode before
the release records anything). Without that, a release while the sync
point waits on `syncfs` could let the clear drop the row of a file whose
last writes the `syncfs` did not cover, and a power loss could then keep
the attributes the release recorded and lose the writes. The snapshot of
the writable opens is a backstop: the guard event alone covers a release
after the snapshot.

Reads count the same way (step 23.8): the backing filesystem stamps a
read's access time in memory and writes it back lazily, and dcfs records it
only at the next held fill ([Access times](#access-times)). So a row also
stays if its inode was open at all at the snapshot
(`SyncSnapshot::open_files`) or at the clear (`Context::open_files`), and
every record of an open file's attributes touches the inode
(`cache::MarkAtimeDirty`), so that a row recorded after the snapshot stays
too. A file's row is therefore dirty from its cold open until the first
sync point after its last release.

When nothing moved during the sync point (the guards' clock is where the
snapshot left it and no mutation is in flight, which is every sync point
today), `ClearDirty` empties the table in one statement and puts back the
kept rows: every row then is in the snapshot and passes the per-row test,
so the result is the same, without a statement per row.

Sync points run:

- at the start of the first request `--sync_interval_sec` (default 5)
  after the previous sync point (`DirCacheFS::MaybeSyncNow`, called
  from `fuse_ops.cc`); its backing half (`syncfs`, `ClearDirty`) only
  while the dirty set may hold a row that is not `atime_only`
  (`Context::dirty.any`, `DirCacheFS::SyncDue`), and it ends with the
  cache's durable point (below), after its request's reply;
- at clean shutdown (`backing::FinishRun`), which is clean only if no row
  of either kind is left.

The kernel's `FSYNC` and `FSYNCDIR` are sync points that run no `syncfs`
(step 25.28b, russ's decision: a caller that asks for an fsync does not
expect a `syncfs`). dcfs passes the fsync through (`backing::FsyncFd`, `FsyncDir`)
and, before the reply, makes the cache durable (its durable point, below)
if anything committed since the last one: what dcfs cached about the file,
its inode number (which an NFS client's handle carries) among it, is then
as durable as the file. Nothing more: no `syncfs`, the dirty set stays
until the next sync point, and the sync interval goes on from the last
one. The caller gets exactly what the backing filesystem's own fsync gives
(`formal/no_stronger/` pins what that leaves possible, such as a new
file's entry lost after the file's fsync under Ferrite's ext4 model), and
an fsync costs the backing fsync and at most one fsync of the cache's WAL
(`syscall_budgets.txt`'s `fsync` and `fsync-clean`).

An `atime_only` row does not make a sync point run on its own until it is
older than the kernel's dirtytime expiry: the sync point's `syncfs` would
force the backing filesystem's lazy write-back of access times, which an
operator who mounts it `lazytime` deferred on purpose (the kernel writes
them back after `/proc/sys/vm/dirtytime_expire_seconds`, 12 hours by
default, and dcfs lets them drive a sync point from then on), and a
spin-up for an access time is what dcfs exists to avoid. Such rows are
cleared by a periodic sync point that runs its backing half (for a
mutation's row, or their expiry), by the clean shutdown's, or, after a
crash, recovered (their attributes only: [Access times](#access-times)),
staying dirty across the restart until then.

**The clock.** dcfs reads the time only through `Context::clock`, an
`absl::Clock`: the real clock in production, an `absl::SimulatedClock` in
the tests (step 26.10). There are two readers: the periodic sync point
(`DirCacheFS::MaybeSyncNow`, `--sync_interval_sec`) and the relatime
stamp of a directory's or symlink's access time
([Access times](#access-times)). `absl::Now`, `clock_gettime`, `time` and
`gettimeofday` are banned from the shipped binary (`tools/banned_symbols.txt`)
and from the sources (`//tools:raw_syscalls_test`). The kernel's own clock is
not ours: the times a backing filesystem stamps (including `UTIME_NOW` in
`backing.cc`'s `utimensat`/`futimens` calls) stay the kernel's. The sync
interval is measured on that real (wall) clock, so setting the system clock
forward brings the next periodic sync point early and setting it back
delays it.

dcfs is single-threaded inside libfuse's blocking loop, which has no idle
hook, so sync points have no timer: an idle daemon keeps a non-empty dirty
set, and unsynced cache commits, until its next request or shutdown. That
is safe; it only makes the re-read after a crash larger. (libfuse 3.18.2
has no `SYNCFS` handler, and the kernel sends `SYNCFS` only where
`fc->sync_fs` is set (`fs/fuse/inode.c:740`, Linux v7.3-rc7): on fuseblk
mounts (`fs/fuse/inode.c:1746`) and virtiofs (`fs/fuse/virtio_fs.c:1726`),
not on a `/dev/fuse` mount like dcfs's.)

**The cache's durable point** (step 25.28b; `DirCacheFS::MakeCacheDurable`).
Fills and phase 3s commit at `synchronous=NORMAL`: in the WAL, not fsynced.
Without more they would become durable only at the next kSync commit (a
mutation's phase 1) or at SQLite's autocheckpoint, every 1000 pages, so on
a read-mostly server a power loss could take away hours of fills, which
recovery then reads again from the backing, spinning its disks up. The
durable point is one fsync of the WAL (`sqlite3::Connection::MakeDurable`:
SQLite's `SQLITE_FCNTL_JOURNAL_POINTER` gives the WAL's file, and its
`xSync` the fsync), made only if anything committed since the last one
(`CommittedSinceDurable`, SQLite's data version). A commit's frames are in
the WAL by the time it returns, and SQLite's recovery keeps every frame up
to the last commit frame whose checksums hold, so once the fsync returns
every commit so far survives a power loss, the dirty set's clearing
included, as long as no earlier fsync of the WAL failed (below). It is no
checkpoint: copying the frames into the database file
fsyncs that file too, and the next commit then restarts the WAL with an
fsync of its header, three fsyncs where one does. The periodic sync point
makes one, after its backing half if any; an `FSYNC` or `FSYNCDIR` makes
one before its reply. With nothing committed neither does, and no backing
syscall is made for a durable point alone, so the periodic sync point
costs at most one cache fsync per interval.

The bound: a request that starts while a commit a power loss could lose is
one sync interval old ends with every commit durable, unless its durable
point, or one before it in the run, failed (`formal/durability.tla`'s
`BoundAtRequestEnd`); after a failed one, every commit may stay losable
until a power loss or a clean shutdown (below). So, counted at
requests, a power loss loses only about the last interval of cache commits
before the last request's start. `fault_power_test`'s `lag` and `lagclean`
scenarios show, on real disks, a fill older than the interval surviving a
cut and one after the sync point lost; `sqlite_durability_test` judges the
crash states around an `FSYNC`'s and a periodic sync point's durable
points.

Between requests there is no such bound (`limitations/durability_idle.cfg`:
a commit, then time passing with no request): an idle daemon's last
commits wait for its next request. What a power loss can take away in that
window is cache rows only, which recovery reads again from the backing.
The one effect a user can see is on inode rows minted then (by lookups and
listings): an NFS client holding a handle to one gets `ESTALE` after the
restart (README, "Shutdown, crashes and restarts").

The periodic sync point's request does not wait for its durable point
(`DirCacheFS::FinishSyncPoint`): it runs after the reply of the request
whose start ran the sync point, and before dcfs serves the next request.
A request that arrives meanwhile does wait for it (dcfs has one thread).
It is a backing-free step between requests, so it needs no
interruption point. An `FSYNC`'s does make its caller wait: the caller asked for
durability.

A durable point that fails (the cache disk's I/O error) is logged at
WARNING at a sync point, and fails an `FSYNC` or `FSYNCDIR` with `EIO`
(what dcfs cached about the file may not survive a power loss). Nothing
marked its commits durable, so the next durable point fsyncs the WAL
again, but that does not repair it. Linux reports a writeback error to
one fsync only: "After an error has been reported on one request,
subsequent requests on the same file descriptor should return 0, unless
further writeback errors have occurred"
(`Documentation/filesystems/vfs.rst:718`, Linux v7.3-rc7), and the pages
the failed writeback could not write may never reach the disk (ext4, for
one, records the error and ends the folio's writeback without dirtying it
again, so nothing writes it later: `fs/ext4/page-io.c:114`). SQLite's
recovery stops at the first frame whose checksum chain breaks, so every
commit after the gap is lost with it, kSync commits included. Until a
power loss (or a clean shutdown's `TRUNCATE` checkpoint; a crash and
restart in the same boot keeps the on-disk gap), then, a power loss can
take away any commit since the last good durable point: fills, which cost re-reads, but also phase 1s' dirty
marks, whose loss leaves stale entries (a row that names the state before
a backing change that did reach the disk). `BoundAtRequestEnd` and
`LostOnlySinceSync` hold only while no durable point has failed in the run
(`formal/durability.tla`'s `failed` stays set until `PowerLossAndRestart`). Step
25.28d replaces this with a poison: the first failed fsync of the WAL
discards the cache and ends the daemon.

### Why not `synchronous=FULL` everywhere

- **It does not fix "ahead".** Making every commit durable does nothing
  about a backing change that was lost after dcfs recorded it. That needs
  the backing change to be durable before the record is, which per
  mutation means an fsync of the backing directory or a `syncfs`: roughly
  10 to 30 ms per operation on spinning disks. The dirty set gets the same
  guarantee with one `syncfs` per sync interval.
- **It costs the read path.** Every fill (populating a directory, caching
  a negative lookup, refreshing attributes) commits; with `FULL` each would
  pay a flush.
- **It costs mutations several times over.** A create commits about five
  times (phase 1, the new child, the parent refresh, and so on); only phase
  1 needs to be durable.

Measured during development, in QEMU on a virtual disk: about 3.3 ms per
create with the fast path, against 9.4 ms when every phase 1 flushed. For
real devices the race audit estimated one WAL flush at 20 to 60 µs on an
SSD with power-loss protection, 0.2 to 2 ms on a consumer NVMe drive
without it, and 1 to 5 ms on a SATA SSD; an untar-like workload issues two
to four phase-1 commits per file.

### What the clean-shutdown flag adds

`StartRun` writes `clean_shutdown = 0` and the boot id durably before the
first request; `FinishRun` writes 1 durably only after a sync point and a
WAL checkpoint, and only if the dirty set is then empty (a writable open
outstanding at shutdown, possible after a lazy unmount, leaves it 0).
Recovery runs on either signal: a 0 flag, or a non-empty dirty set.

## Concurrency, today and with coroutines

### Today

dcfs serves one request at a time on one thread, in libfuse's
`fuse_session_loop`. `DirCacheFS::Init` explicitly unsets
`FUSE_CAP_OVER_IO_URING`: libfuse enables it by default when the kernel
offers it, and with `FUSE_URING_ENABLE=1` in the environment or
`-o io_uring` it would serve requests from one thread per CPU, against
state that has no locking. dcfs does not request
`FUSE_CAP_PARALLEL_DIROPS`, so the kernel also serializes lookups and
readdirs per directory.

Within one thread, nothing can interleave with a request, so today every
request sees the cache in a consistent state between its own steps.

<a id="rule-no-interim-compromises"></a>
**No interim compromises toward the coroutine design** (russ, 2026-09-27,
when the project was planned): the code today is simple, synchronous and
single-threaded, and reviewable in small chunks. It does not take on
complexity now for the sake of the planned coroutines and io_uring
architecture; the rules that do hold now are the ones listed under "Rules
that hold now so that coroutines need no redesign".

### A backing filesystem that is frozen or stalled

One thread means one request at a time, so a request blocked in a backing
syscall blocks the daemon, and with it every request behind it, a read of
cached state included. Step 11.6 measured it with FIFREEZE
(`guest/fault_freeze.sh`, `//test/qemu:fault_freeze_test`, ext4, xfs and
btrfs alike):

- **Nothing held:** a frozen filesystem refuses writes only. A request dcfs
  answers from its cache or by reading the backing filesystem (stat, readdir
  of a filled directory, a lookup of a present or absent name, the open of a
  file for reading or writing, a passthrough read) is answered. A write
  through passthrough blocks its client in the kernel (the daemon is not in
  it), and the daemon serves what comes meanwhile.
- **A mutation held:** create, mkdir, unlink, rename, chmod, setxattr and
  truncate each block in their phase 2 syscall; the daemon is in state D in
  it. Phase 1 has committed: the database shows the names (or the inode's
  attributes) unknown and the dirty set holds the objects, which the checking
  build's hook before the syscall verified. A request for a name the kernel
  has not cached (a lookup the daemon would answer from its cache) waits
  behind the held one, and nothing is served until the thaw; then the mutation
  completes (phase 3 records the outcome: no name is left unknown) and what is
  served equals the backing filesystem. A power cut while a rename or an
  unlink is held leaves the old names on the disk and the dirty rows in the
  cache: the next start recovers them (`fault_power_kill_test`, `frozen_unlink`
  and `frozen_rename`).
- **A sync point** during a freeze does not block: `syncfs(2)` of a frozen
  filesystem returns at once (everything was flushed by the freeze), and the
  dirty set is cleared. **Shutdown** by `SIGTERM` with nothing held completes
  within a moment, the last sync point included, and is recorded as clean.
  With a mutation held the signal waits behind it; after the thaw the mutation
  completes, the loop ends before the client's `RELEASE` of the created file,
  so the clean-shutdown flag is left unset ("a writable open is still
  outstanding") and the next start recovers the dirty entry, which is correct
  and only costs a re-read.

For the cancellation phase (22): an interruption point is before a backing
syscall, so a request held inside one cannot be interrupted, and with one
thread the whole daemon is held with it. Only running requests on more
threads (coroutines with a thread per queue) would let the rest of the
filesystem go on, and then only for requests that touch no inode the held
one has unknown.

<a id="rule-coroutine-ready-rules"></a>
### Rules that hold now so that coroutines need no redesign

The planned architecture (not built) runs requests as C++ coroutines over
io_uring, with several requests in flight on one thread and possibly
several threads. Every backing syscall becomes a suspension point, and so
might every SQLite call if SQLite's I/O moves onto the ring through a
custom VFS. The code already follows the rules that make that safe:

- **One SQLite connection per thread (per ring), shared by its
  coroutines.** Transactions never span a suspension point: backing I/O
  first, then one short synchronous transaction. Connection pooling is only
  needed if transactions must span awaits, which write-through never
  requires.
- **Fill guards** (`cache::BeginFill`, `CanFill`, `Mutation`;
  `FillGuards` in `dcfs/context.h`). A *fill* reads the backing filesystem
  and then records what it read as present: an attribute refresh, an xattr
  refresh, a directory population. Without a guard, a fill that read before
  a mutation's syscall landed could commit after the mutation's phase 3,
  overwriting the fresh state with stale state forever. The guard:
  - a logical clock `seq`, advanced by every mutation's phase 1 and end;
  - `inflight[id]`: how many mutations of the inode are between phase 1
    and their end;
  - `touched[id]`: `seq` at the latest phase 1 or end of a mutation of the
    inode (pruned past `max_touched` entries, 65536 by default, by raising
    a `floor` below which every snapshot is invalid; also the end of a
    file's writable open, `cache::EndWrites`);
  - a fill takes a snapshot of `seq` before its first syscall, and may
    record something about inode `id` only if, at commit time and in the
    commit's transaction, no mutation of `id` is in flight and none began
    or ended since the snapshot. Otherwise it records nothing and answers
    its own caller from what it read.

  The guard lives in memory, not in the database: it protects only
  in-process concurrency (a crash makes everything a mutation touched
  unknown through the dirty set anyway), and a fill must be able to check
  rows it did not know about when it started (a population's children).
- **Compare-and-set completeness.** A directory listing is recorded as
  complete only if no mutation of the directory interfered (the fill guard)
  and its `epoch` did not move while it was reading (something else, such
  as an invalidation or an out-of-band reconciliation, cleared its
  completeness meanwhile).
- **Mutations own their phase-3 writes** only while no overlapping
  mutation of the same inode exists (`Mutation::Owns`).
- **A sync point clears only what its `syncfs` covers**: rows in its
  snapshot of the dirty set whose inode no mutation touched since (see
  [Sync points](#sync-points)).
- **A check and what it vouches for have no suspension point between
  them.** A directory listing is taken from the cache right after the
  completeness check (`DirCacheFS::ListCached`), and everything that needs
  a syscall comes after.
- **A mutation verifies in phase 1 what it resolved before it.** `Rename`
  resolves its source and destination (which may take syscalls) and phase
  3 links the names to those ids, but `Mutation::Owns` only notices
  overlaps from phase 1 on. So `Rename` takes a fill snapshot before
  resolving, and `cache::BeginRename` checks, in phase 1's transaction,
  that no mutation of the parents, the source or the destination began or
  ended since or is in flight; if one did, it writes nothing and `Rename`
  resolves again (a few times, then `EAGAIN`). `RemoveChild` (unlink,
  rmdir) does the same for the parent and the child it resolved
  (`cache::BeginRemove`): its `unlinkat` removes whatever the name holds
  when it runs, while phase 1 marks the resolved child's attributes
  unknown and phase 3 settles that child's row. Without the check, a
  rename onto the name between the resolve and phase 1 would make the
  unlink remove a different object, whose link count would stay cached as
  current, and settle the wrong row.
- **Credential switches never span a suspension point.** `AsCaller` wraps
  exactly one synchronous syscall, and the switch is per thread (see
  [Caller credentials](#caller-credentials)).
- **Replies can be deferred.** A `FuseRequest` is neither copied nor moved;
  it owns exactly one reply, and libfuse allows replying from any thread.

Places still marked `TODO(coroutines)`: `ListCached` retries a
population a few times when a concurrent mutation keeps it from being
recorded, and `Rename` and `RemoveChild` retry their resolve when phase 1
finds it stale, where a coroutine would wait for the mutation instead.
These loops are not real retries yet: when the resolve is a cache hit,
nothing suspends between the attempts, so an overlapping mutation still in
flight makes every attempt fail at once (`EAGAIN`, which `rename(2)` and
`unlink(2)` callers do not expect). The coroutine design needs "wait until
the overlapping mutation ends" there. The
status macros embed `return` and will need `co_return` variants.

<a id="rule-design-cancellation"></a>
## Cancellation

**Goal** (Phase 22, russ 2026-10-06): a process interrupted while it waits
on dcfs (Ctrl+C, a signal, a timeout) gets its answer promptly, and the
slow work dcfs was doing for it stops. The kernel sends `FUSE_INTERRUPT`
for a request whose caller got a signal, but keeps waiting for the
request's reply, even for a SIGKILLed caller (`request_wait_answer` in
`fs/fuse/dev.c`: once dcfs has read a request, only its reply ends the
wait). So a request dcfs stops must still be replied: `EINTR`.

**Interruption points, not threads** (russ approved option (b), 2026-10-07).
dcfs serves one request at a time, so an interrupt cannot stop a backing
syscall already issued; dcfs looks for one at interruption points
(`CheckInterrupted`, `dcfs/interruption_point.h`), each just before a backing
syscall:

- before `LookupOrPopulate`'s probe of a name; in `PopulateDirectory`
  (a lookup's or a readdir's), before its first read, before each
  getdents64 call (64 KiB of entries each), and every 16 probes (the slow
  case: one request of 14-20 s for 20,000 entries at 10 ms per I/O,
  `cancel_inventory_test`);
- before a refresh of attributes that is the request's own work (a
  `GETATTR`, an `OPENDIR`, a `LOOKUP` of "." or ".."), and before
  `ParentOf` asks the backing filesystem for ".."; in a listing, before
  each entry's backing reads but the first's (below);
- before every mutation's phase-2 syscall (create, unlink, rename, link,
  setattr, the xattr changes, a fallback write, fallocate,
  copy_file_range, ioctl);
- before a cold open's open by handle, and before `FSYNC`'s and
  `FSYNCDIR`'s fsync.

How an interruption point learns of the interrupt: the kernel queues a
request's `FUSE_INTERRUPT` only after dcfs read the request, and libfuse's
own loop reads the next message only once the handler has returned, so a
request never saw its own interrupt. `SessionLoop` (`dcfs/session_loop.h`,
the daemon's loop) drains `/dev/fuse` without blocking at each interruption
point (one `poll`): an interrupt goes to libfuse at once (`do_interrupt`
marks the request, `fuse_req_interrupted` reports it), and the drain stops
at the first other message, which is queued and served after the current
request: at most one request is read ahead per interruption point, so a long
request does not pull the kernel's whole queue into dcfs's memory. The
kernel delivers interrupts ahead of queued requests (`fuse_dev_do_read`),
so the drain finds an interrupt before any request. dcfs turns
`FUSE_CAP_SPLICE_READ` off, so every message arrives in memory and a drained
one is never a pipe that libfuse would have to read during the current
request. No thread, and nothing runs while dcfs is idle. In `cancel_test`
(dm-delay, 10 ms per I/O) an interrupted `ls` of an unlisted 20,000-entry
directory returns 0.7-0.9 s after the signal (12.1 s without interruption
points), and a SIGKILLed `find` of another one 0.7-1.0 s after the kill
(under TCG: 1.2 s and 0.8 s).

Owning the loop also means owning its end. libfuse refuses an `INIT` it
cannot accept (a `max_read` the kernel did not offer, an old protocol
version) by ending the session, and keeps the error in a private field;
its own loop returns it, and `SessionLoop::Run` returns an `EPROTO` status
when the message it just processed was `INIT` and the session has ended, so
the daemon exits non-zero instead of reporting a clean unmount. dcfs's own
refusal of an `INIT` (`DirCacheFS::Init` failing, e.g. without
`default_permissions`) is a wanted capability bit libfuse did not offer,
which libfuse refuses that way; one always exists, since libfuse 3.18.2
offers only the `FUSE_CAP_*` bits it defines, all below bit 32. The loop
also checks the backing door before each message: once a request has
poisoned it ([Caller credentials](#caller-credentials)), the loop serves
nothing more and returns the door's refusal, and the daemon exits non-zero.

**The tri-state rule holds through it** (`formal/dcfs.tla`'s `Interrupt`,
with `GuardsBalanced`; `formal/README.md`): an interrupted fill commits
nothing (a population's probes so far are dropped, the directory stays
incomplete); a mutation interrupted after its phase 1 and before its
syscall ends (`Mutation::End`, releasing its guard) with its names and
attributes still unknown and dirty, which is sound because the backing
filesystem is unchanged; a mutation has no interruption point after its
syscall, so it is never interrupted between its syscall and its phase 3:
the change exists, phase 3 records it, and the request replies success.
A failed mutation's re-resolution of its names (`ReresolveAfterFailure`)
is a fill with interruption points of its own: its first `EINTR` ends the
request with `EINTR` (the names stay unknown), and a rename skips its second
name. An `FSYNC` has one interruption point, before the backing `fsync`; once
the fsync has run, its durable point and the reply follow, so an `FSYNC`
replied `EINTR` did not sync, and repeating it is harmless anyway.
The model's variants show what breaks otherwise (an interrupt after the
syscall that puts the old name back: `CacheNeverWrong`; the same before
the syscall without the kernel's lock: `TriState`; an interrupted mutation
that never Ends: `GuardsBalanced`).

**How soon, counted in work** (step 22.5; `formal/README.md`, "Timely
interrupts"). The model makes acting on an interrupt an obligation: the
interrupt arrives at any moment of a request (`InterruptArrives`), and at
an interruption point an interrupted request can only reply `EINTR`. It
then proves a bound per kind of request on the backing syscalls it takes
after the arrival (`InterruptBound`): two for a create whose syscall was
done (the probe of its new name, then, after phase 3, the refresh of the
parent's attributes), one for any other mutation past its syscall (its
refresh after phase 3) and for a readdirplus (its first entry's refresh),
none for a lookup, a readdir, a getattr or a sync point; and none before
an interruption point it reaches (`InterruptPrompt`). And that an
interrupted request eventually replies, `EINTR` if it reaches an
interruption point, provided no request is postponed forever by the
others (`InterruptedReplies`, `InterruptActedOn`). The count is of the
model's steps, each a few syscalls on one object; it leaves out work with
no backing syscall (cache queries and commits), the syscall a request is
blocked in when the interrupt comes (below), and the probes of one batch
of a population (at most 15 after the interrupt: the model's `PD_commit`
stands for the checks between batches only). `InterruptSweepTest` holds
the code to the bound in its own calls, for each scenario it lists (each
kind of request, F's included), interrupted from each of its backing
calls on. Trace validation holds the code to the obligation where it sees
the interrupt: an interruption point that saw it and let its caller go on
would be rejected (`trace_fault_interruption_point_ignored_test`,
`..._population_test`).

**An interrupted listing replies what it has** (russ, 2026-10-17, the
most useful result, `docs/style.md` 1.12; behave like the backing, the
orchestrator for russ, 2026-10-18). The kernel's own `getdents` never
fails with `EINTR` for a signal before it has delivered an entry: it
checks for one only after the first (`fs/readdir.c:366`, `filldir64`;
Linux v7.3-rc7), and a short batch is then a valid result. So a `READDIR`
or `READDIRPLUS` builds its first entry whatever comes, honours an
interruption point only once it has one, and stopped there replies the
entries it has, which the next call continues from their last offset.
(Its population comes before, and is interruptible: `EINTR`.)

**One rule for what follows a model request.** After the model's request
has replied, the code may still read the backing filesystem for other
objects: a listing's ".." and entries (a `READDIR`'s ".." through
`ParentOf`, a `READDIRPLUS`'s refreshes), and a `LOOKUP`'s reply entry,
refreshed when its attributes are unknown. Such a read has an
interruption point only where a short reply is possible, a listing with
entries already built; a `LOOKUP` has one answer and cannot reply short,
so its reply entry's refresh has none.

**What cannot be interrupted yet**: a backing syscall already blocked in
the kernel: the first I/O to a disk spinning up (seconds), a hung network
mount, `syncfs` or `fsync` of much dirty data, DESTROY's reconciliation
and start-up recovery (no caller). The request answers at its next
interruption point after the syscall returns. The coroutine and io_uring
rewrite lifts this: each request carries a cancellation token checked at
every await (the same interruption points), and `IORING_OP_ASYNC_CANCEL`
cancels in-flight backing I/O that io_uring can cancel; the rules above
carry over unchanged.

## Writable opens and file contents

### One backing file per inode

`Open` and `Create` reopen the object by handle and register the
descriptor with the kernel for passthrough (`fuse_passthrough_open`). The
kernel refuses a second, different backing file for one inode (`EBUSY` in
`fuse_inode_uncached_io_start`), and every `fuse_passthrough_open` call
creates a new kernel-side backing object even for the same descriptor. So
dcfs keeps one `BackingFile` per inode, shared by every open of it,
registered once: opened `O_RDWR` if possible, falling back to `O_RDONLY`
only for `EACCES`, `EROFS` or `EPERM` (an immutable file, a read-only
filesystem). Whether a given open may write is still decided by the
kernel from the FUSE file's own mode; a read-only open cannot write
through a shared mapping even though the backing descriptor is `O_RDWR`.
Passthrough is granted per backing file. The kernel refuses it when the
backing filesystem's stack depth is at or above the connection's
`max_stack_depth` (overlay on overlay, or dcfs over dcfs), with `ELOOP` from
`fuse_backing_open` (fs/fuse/backing.c:111-114 (Linux v7.3-rc7)). dcfs sends
`max_backing_stack_depth = FUSE_BACKING_STACKED_OVER`, so the limit is 2: a
backing on an overlayfs over a disk (depth 1) gets passthrough and one on an
overlayfs over an overlayfs (depth 2) does not (libfuse logs the
refusal; `test/qemu/guest/stacked_backing_test.cc`). Where the kernel refuses
passthrough, `Read` and `Write` serve the data through the same descriptor.
That fallback is the supported path for those files, not a stopgap, and it
needs its own tests and model coverage.

`FUSE_CAP_ATOMIC_O_TRUNC` is turned off, so an `O_TRUNC` open arrives as
an OPEN followed by a separate `SETATTR(size=0)`, which the ordinary
write-through setattr path handles.

### Attributes while a file is open for writing

With passthrough, dcfs never sees the writes. A writable open is therefore
phase 1 of a mutation (`DirCacheFS::BeginWriting`): before the open is
replied to, the file's cached attributes, and the side-effect xattr
`security.capability`, are marked unknown and the inode becomes durably
dirty. They stay unknown until the last writable open of the file is
released (phase 3), however often they are read meanwhile:

- every attribute write for an inode in `Context::open_for_write` stores
  the fresh values but keeps them marked unknown, in the same transaction;
- attribute reads are answered from a `statx` of the shared open
  descriptor, which costs no reopen and no disk access;
- replies carry an attribute timeout of 0, so the kernel asks again each
  time rather than caching values that writes through a shared mapping
  would not invalidate;
- the inode stays in the dirty set across sync points until the first
  sync point that begins after that last release.

`Flush` and `Fsync` refresh the attributes from the descriptor; the last
writable `Release` records them as current and reads `security.capability`
back. A crash while the file is open leaves its attributes unknown, never
the pre-write size and mtime marked current.

The last writable `Release` first tells the fill guards the writes are over
(`DirCacheFS::EndWriting`: `cache::EndWrites` touches the inode, and it
leaves `open_for_write` in the same synchronous step), and only then
refreshes the attributes. A fill that read them while the file was open
can then not record them over the release's fresher ones, and a sync point
whose `syncfs` began before the last writes keeps the dirty row (see
[Sync points](#sync-points)). A writable `Create` runs `BeginWriting` as
`Open` does, right after registering its `BackingFile` and before the
reply: the new row is dirty from phase 3's `MarkDirty`, which no guard
sees, so a sync point while the create waits on a later syscall could clear
it, and the writes after the reply would have no dirty row.

### Access times

(Step 23.8; the decision and the alternatives considered are in
`docs/plan/notes/atime-alternatives-2026-10-08.md`.)

**Regular files: from the held descriptor.** Reads go through
passthrough, so dcfs never sees them, and the backing filesystem stamps the
access time itself, by its mount's rule and the file's own flags
(`FS_NOATIME_FL`; the kernel opens a passthrough open's backing file with
the open's own flags, so `O_NOATIME` holds too). dcfs predicts nothing. While
a file is open (dcfs holds the shared backing descriptor of its passthrough
opens; the `O_PATH` one a written file keeps until its last `FORGET`, see
below, is no reason: no read can move its access time), the file's
attributes come from a `statx` of that descriptor, a *held fill* (`backing::FillHeldAttrs`): at every `FLUSH`, at
every `RELEASE`, and for every attribute reply while it is held (`GETATTR`,
`LOOKUP`: `DirCacheFS::FreshAttr`), unless a writable open is outstanding
(then the attributes are kept unknown as above, and served from the same
descriptor). It costs one `statx` per `FLUSH`, per `RELEASE` and per held
attribute reply, and no transaction when nothing changed since the last
record (the common case: a stat of an open file nobody read since). It is
always current, and needs no disk access:

- an open file pins its dentry and inode (reference counts, not an LRU), so
  the inode cannot be evicted under memory pressure, and ext4, xfs and btrfs
  answer `getattr` from the in-core inode, where `touch_atime` put the read's
  access time;
- every access-time update of a regular file goes through an open file
  description (the read family, `mmap` at map time, `splice`, `sendfile`,
  `copy_file_range`, `execve`, nfsd, io_uring), so there is always a held
  descriptor to ask, and after the last `RELEASE` no read can come until the
  next open: the release's held fill is the truth until then;
- FUSE passthrough reads and mmaps call `fuse_invalidate_atime`, so the
  kernel drops its cached access time and the next `stat` reaches dcfs.

The protocol around it, for the crash cases (the model's "Access times of a
file", `formal/dcfs.tla`):

- The backing filesystem writes the access time back lazily, and only a
  `syncfs` makes it durable. So every record of the attributes of a file
  dcfs holds open (`Context::open_files`), by the held fill or by any other
  path (a population's probe, a mutation's refresh: `cache::UpdateAttr` and
  `UpsertInode` call `cache::MarkAtimeDirty`), marks its row dirty with the
  reason `atime_only` and touches the inode's fill guard in the same
  transaction. A power loss that keeps the record and loses the backing
  filesystem's write-back then finds the row dirty, and recovery forgets
  it: the cache is never ahead.
- A cold read-only open marks the row dirty (`atime_only`, one write
  transaction, no `fsync`, only if it is not dirty already: a read first)
  before the reply, from which on the kernel may read; sync points keep
  the row while the file is open (one whose `syncfs` covered everything
  else the row stood for, a mutation of the open file, keeps it as
  `atime_only`, so that it drives no further sync point)
  ([Sync points](#sync-points)). A daemon crash while the file is open and
  has been read, before any held fill, then finds the row dirty too, and the
  restart reads the attributes again: never behind either. The residue: a
  power loss that loses the open's commit (normal durability: the WAL may
  not have reached the disk) while the backing filesystem's journal kept a
  read's access time leaves the old access time, until the file is next
  opened and closed (`formal/limitations/`, `atime_power_loss_while_open`;
  README "Limitations"). A `fsync` per open would close it, at the cost of
  a cache-disk flush per cold open.
- A held fill whose guard fails (a mutation of the file began or ended
  since its snapshot, or is in flight) records nothing and marks the
  attributes unknown; it touches the inode even with a mutation in flight,
  so that the mutation's phase 3 does not record attributes read before the
  reads the fill saw. A failed `statx` likewise leaves them unknown and the
  row dirty.
- An `atime_only` row does not make a sync point run (see there) until it
  is older than the kernel's dirtytime expiry
  (`/proc/sys/vm/dirtytime_expire_seconds`, read at startup, 12 hours by
  default: `Context::dirty.atime_since`, `atime_expiry`), by which time the
  kernel writes access times back anyway.
- Recovery after a crash makes an `atime_only` row's attributes unknown and
  nothing else: its names, xattrs, symlink target and the listing it is in
  stay, and the start does not probe it (`ListDirty(mutations_only)`). A
  read-mostly workload thus costs, after a crash, one `statx` per file read
  since the last sync point, when it is next looked at.
- At `DESTROY` with files still open for reading (a `SIGTERM`, a lazy
  unmount), the kernel sends no more requests: dcfs makes a last held fill
  of each and stops counting them as open, so that the shutdown's sync
  point clears their rows and the shutdown is clean (the lifetime model's
  `DestroyWithOpens`). Passthrough reads go on without the daemon, so a
  read the kernel still makes after that is not seen, as a write through a
  mapping after the unmount is not: after the restart dcfs may serve that
  file's access time from before it, until its next open and close (README
  "Limitations"). Not modelled (`dcfs.tla`'s `BeginShutdown` waits for the
  release).

**Directories and symlinks: stamped in the cache only.** A listing and a
symlink's target are served from the cache, so the backing filesystem's
access time genuinely does not move (except at dcfs's own population, which
reads the directory). dcfs applies the backing mount's rule
(`Context::atime`, from its `statvfs` flags at startup: relatime, the
default: if the cached access time is not after the modification or change
time, or is a day old; strictatime: always; noatime: never) at every
`READDIR`, `READDIRPLUS` and `READLINK` it serves, with the injected clock,
and records the result in the database only (`cache::TouchAtime`: a read,
and a write transaction only when the time changes). Every later record of
the row's attributes keeps the cached access time when it is the later one,
so a refresh from the backing filesystem does not take it back; an explicit
access time (`SETATTR` with `ATIME` or `ATIME_NOW`) drops the stamp first
(`cache::DropAtimeStamp`), so the backing filesystem's value wins, earlier
or not. The stamp survives restarts and is lost with the cache. It is never
written to the backing filesystem: `utimensat` would bump the change time,
which a real read never does (alternative 4 of the note). The fault tests'
"served equals backing" comparisons therefore leave directories' and
symlinks' access times out, and only those (`guest/lib.sh`'s `snapshot
DIR atime`).

### mmap after close (held-fd workaround)

This section is the reason for a workaround and the condition for removing
it. The code marks each of its three parts with the comment
`// See design.md "mmap after close" (held-fd workaround)`: the written-file
set (`DirCacheFS::written_`), the descriptor held for each file in it
(taken in `DirCacheFS::Release`), and the FORGET hook
(`DirCacheFS::ReconcileWritten`, called from `Forget`, `ForgetMulti` and
`Destroy`). The kernel change that makes it unnecessary is listed in
`docs/plan/README.md` ("Future work").

**Why.** `mmap` of a passthrough file swaps the mapping's file to the
backing file (`backing_file_mmap`, `vma_set_file`), so the mapping keeps
only the backing file, not the dcfs (FUSE) file. `close()` after
`mmap(MAP_SHARED, PROT_WRITE)` therefore drops the last reference to the
dcfs file, and the kernel sends RELEASE before `munmap`, while the mapping
can still store. The last writable release records the file's attributes
as current; stores through the mapping after it reach the backing file
with no FUSE request at all and change its mtime, ctime and blocks
(amendment 16). The mapping's backing file does hold the dcfs file's
*path* (`backing_file_open` takes a reference on its `user_path`), so the
kernel cannot forget the dcfs inode while the mapping exists: its last
`FORGET` comes after the last store, and it is the only later event dcfs
sees. Hence the reconciliation there (steps 23.1 and 23.6): every inode
that had a writable open during this run is in `written_`, and at its last
`FORGET` (and at `DESTROY`, since the kernel sends no `FORGET`s at
unmount) dcfs re-reads its attributes. If they match the cache nothing
happens. If they differ, or are unknown, they are recorded as a mutation
records them: a phase 1 (`cache::BeginAttrChange`: unknown, durably
dirty), then a refresh as a fill, so that a power loss before the next
sync point cannot keep the new attributes and lose the stores. If the
backing object has no link left (removed behind dcfs's back since), the
row goes.

**Why a held descriptor.** At the file's last close (the release that
tears down its shared backing descriptor), dcfs reopens it `O_PATH` and
keeps that until the last `FORGET`. The reconciliation's `statx` goes
through it, and the kernel answers from the pinned inode: no disk read,
so a backing disk that has spun down stays asleep (`idle_short_test` checks it:
the `FORGET` of a written file whose backing inode the caches had dropped;
step 23.1's `statx` by handle read the inode back from the disk there).
`O_PATH` is only a reference: no open file, no writer, no lease. Costs and
limits:

- One descriptor per written file the kernel still caches, as many as its
  inode cache keeps (the same bound as `lookups_`), up to a cap
  (`Options::max_held_fds`, review M-1). `main.cc` raises `RLIMIT_NOFILE`
  to `fs.nr_open` at startup, and the cap defaults to what the soft limit
  leaves after a reserve of half the limit, at least 16Ki and at most 64Ki
  descriptors: 983,040 at the default `fs.nr_open` of 1,048,576, 32,768 at
  a container's 65,536, and none at 16Ki or less (the usual 1,024, when
  the limit cannot be raised without `CAP_SYS_RESOURCE`). `main.cc` warns
  when the raise to `fs.nr_open` fails, and dcfs warns at startup when the
  cap is 0, since the workaround is then off. The reserve is for what requests open (shared
  backing descriptors, removed objects' holds, SQLite's files): without a
  cap, enough cached written files would make every one of them fail with
  `EMFILE`. A file written beyond the cap holds none, and neither does one
  whose descriptor cannot be opened (`EMFILE`): its reconciliation is the
  phase 1 alone (its attributes unknown, no I/O), and the next access
  re-reads them. A `FORGET` gives its descriptor's place back.
- A file whose last link dcfs removes leaves the set at once
  (`RetireRemoved`) and its held descriptor is closed; if the kernel still
  holds the nodeid, the removed record's descriptor keeps the space
  allocated until the last `FORGET`, as the kernel's own reference would
  on a local filesystem. One unlinked behind dcfs's back stays allocated
  until its `FORGET` too.
- The files one `FORGET` batch (`FORGET_MULTI`) lets go of, and those
  `DESTROY` reconciles in batches of 4,096, share one phase 1 for every
  file that needs one (changed attributes, or no held descriptor): one
  durable transaction per batch, not one per file.
- `DESTROY` reconciles every file left in the set: one `statx` through a
  held descriptor each, no disk. Measured (`destroy_test`, review M2):
  with 100,000 written files cached, SIGTERM to exit took 4.8 s, the
  final sync point and checkpoint included, and dcfs held 100,010
  descriptors; the test bounds it at 60 s. It only delays the daemon's
  exit, never `umount(2)`.

**What is still not covered.**

- Between `munmap` and the last `FORGET` (the kernel keeps an inode it is
  not short of memory for as long as it likes), dcfs serves the attributes
  the release recorded, and NFS clients, which detect changes from ctime,
  may serve stale data. A daemon crash or power loss in that window leaves
  those attributes recorded as current.
- A mapping still live at unmount. As root, libfuse's
  `fuse_kern_unmount` closes `/dev/fuse` (which aborts the connection) and
  then unmounts lazily, so a process's passthrough mapping keeps storing to
  the backing file after dcfs has stopped. `DESTROY` reconciles what was
  stored by then, `FinishRun` records a clean shutdown, and the next run
  serves the attributes as of `DESTROY` with nothing to tell it otherwise.
  (`DESTROY` also cannot wait for the mapping: the kernel sends it only for
  fuseblk mounts, and libfuse calls it at session teardown.)

**When to remove it.** The fix belongs in the kernel: a passthrough
mapping should keep the FUSE file referenced, so that RELEASE follows
`munmap` and the last writable release means no more writers. Once that
lands and dcfs's minimum kernel requires it, delete the written-file set,
the held descriptors and the FORGET hook (the three marked places, and
the `RLIMIT_NOFILE` raise in `main.cc`), and let the existing
last-writable-release path cover mmap.

### copy_file_range, reflinks, ioctls and O_TMPFILE

Step 23.4.

- **`copy_file_range`** (`DirCacheFS::CopyFileRange`, `FUSE_COPY_FILE_RANGE`)
  is the backing filesystem's own `copy_file_range(2)` on the two files'
  shared backing descriptors, so btrfs and xfs share the extents (a
  reflink) and ext4 copies in the kernel. The destination's bookkeeping is
  a fallback write's: phase 1 (attributes and `security.capability`
  unknown, durably dirty), the copy, then refreshes as fills. An error is
  replied as the backing filesystem gives it; for `EOPNOTSUPP` and `EXDEV`
  the kernel falls back to copying the data itself.
- **Reflinks** (`FICLONE`, `FICLONERANGE`, `FIDEDUPERANGE`) never reach
  dcfs: `do_vfs_ioctl` handles them through `remap_file_range`, which FUSE
  does not have, so they fail with `EOPNOTSUPP` whatever the backing
  filesystem (verified by `copy_test` on all three). Doing them would need
  that kernel operation; the ioctl path cannot carry them (its argument,
  the source descriptor, is a number in the caller's process).
- **Ioctls** (`DirCacheFS::Ioctl`): an allowlist is forwarded to a real
  descriptor on the backing object (its shared backing descriptor if open,
  else one by handle): `FS_IOC_GETFLAGS`/`SETFLAGS` and
  `FS_IOC_FSGETXATTR`/`FSSETXATTR`, which the VFS's fileattr calls
  (`chattr`, `lsattr`) send as `FUSE_IOCTL` on a private open after
  checking the caller's right to change the flags, and
  `FS_IOC_GETVERSION`. Their arguments are plain buffers. A set is a
  mutation of the object's attributes (its ctime changes): phase 1, the
  ioctl, a refresh. A `SETFLAGS` that changes `FS_CASEFOLD_FL`
  (`chattr +F`/`-F`) is refused with `EOPNOTSUPP` (review M1): on an ext4
  with the casefold feature it would make a directory case-insensitive,
  which dcfs's cache of byte names cannot follow (Phase 16 refuses such
  directories); `FSSETXATTR` has no casefold bit. Everything else, and
  anything from a 32-bit caller, is `ENOTTY`. A kernel gap: after a
  successful set, neither `fuse_fileattr_set` (`fs/fuse/ioctl.c`) nor
  `vfs_fileattr_set` invalidates the FUSE inode's cached attributes, so
  `stat` serves the ctime of the `GETATTR` before the `chattr` until the
  attribute timeout, although dcfs's cache has the new one (the refresh
  above). `copy_test`'s `DISABLED_immutable-ctime` shows it on every run;
  dcfs could push the change with `fuse_lowlevel_notify_inval_inode`, not
  done (the maintainer's call). dcfs requests `FUSE_CAP_IOCTL_DIR` for directories.
- **Writable opens and the flags.** The backing filesystem decides at open
  time whether a file may be written (immutable, append-only, a read-only
  filesystem), and the kernel's check on the FUSE side does not see those
  flags. Since every open of an inode shares one backing descriptor, which
  may predate a `chattr +i` or be read-only only because `O_RDWR` was
  refused while this open's `O_WRONLY | O_APPEND` would be allowed,
  `DirCacheFS::Open` checks every writable open that shares an existing
  descriptor. If that descriptor is read-write, the backing filesystem
  allowed writing when it was opened and cannot be remounted read-only
  while it is open, so only an immutable or append-only flag set since
  can refuse the open, through dcfs or behind its back (review L-b): one
  `FS_IOC_GETFLAGS` on the shared descriptor reads the flags from the
  inode in memory (one syscall, no disk I/O, no open file the backing
  filesystem would see), and the open is refused with `EPERM` as
  `may_open` would (immutable, or append-only without `O_APPEND`). If it
  is read-only, the shared descriptor is reopened through `/proc/self/fd`
  with the open's access mode, refused as the backing filesystem refuses
  it. When the shared descriptor is read-only and the open is allowed, that
  reopened descriptor becomes the inode's write descriptor (the first
  writer's; an `O_APPEND` one gives way to one without, review L-a; it
  goes with the last writable open), which fallback writes,
  `fallocate` and `copy_file_range` use (review L1: they got `EBADF`). (Passthrough opens its own
  backing file with the caller's flags, from dcfs's descriptor's path, and
  without that check.)
- **`O_TMPFILE`** (`DirCacheFS::Tmpfile`, `FUSE_TMPFILE`): an unnamed file
  made in the backing directory with `openat(".", O_TMPFILE | O_RDWR)`, as
  the caller, and recorded as a row without a dentry
  (`backing::RecordTmpfile`: dirty, its attributes unknown while it is
  open for writing). The plan said "an in-memory record"; a row is simpler
  and safe: the nodeid has to come from somewhere rows never collide with,
  and the row-lifetime rule already retires the row at the last release
  with `nlink` 0 (into a `removed_` record while the kernel holds the
  nodeid). Creating it changes nothing cached about the directory (ext4,
  xfs and btrfs change neither its entries nor its times). Linking it into
  a name (`linkat` with `AT_EMPTY_PATH`, or of `/proc/self/fd/<n>`) is an
  ordinary `LINK` of that row (`open_by_handle_at` reaches the unlinked
  inode the descriptor holds), which to the directory is a create whose
  object is already known: the model's `linkcreate` (a create with no
  probe), as which `fuse_ops.cc` reports it to the protocol events
  (`DirCacheFS::IsUnnamedTmpfile`). An `O_EXCL` one cannot be linked (the
  kernel refuses before asking dcfs). A tmpfile whose create fails after
  its row was recorded deletes the row again, and `StartRun` deletes the
  rows whose last release never came (a non-directory with no link and no
  name: `cache::ForgetUnnamedRows`, review L5), so crashed tmpfiles do not
  accumulate rows. It does at every start (step 12.4b), not only after an
  unclean shutdown: a `DESTROY` with an unlinked file or a tmpfile still
  open for reading ends in a clean shutdown. The partial index
  `inodes_unlinked` (`nlink = 0`) keeps it from reading the whole table.

## Out-of-band change detection

dcfs requires exclusive access and does not look for changes made behind
its back: no fanotify, no revalidation timer. But it compares wherever a
fresh `statx` is already in hand, at no extra syscall (amendment 9):

- `backing::OpenNode`, which `statx`es every object it reopens by handle
  to verify its identity;
- `PopulateDirectory`, which `statx`es every child.

If the object is no longer the one the row describes (a recycled inode
number), the row is invalidated and the caller gets `ESTALE`. If it is the
same object but its cached attributes are marked current and differ in
mode, owner, group, link count, size, mtime or ctime,
`backing::ReconcileAttrs` logs one WARNING ("out-of-band change on the
backing filesystem (unsupported)") naming the fields, and then:

- adopts the fresh attributes;
- for a directory whose mtime or ctime changed, forgets its negative and
  refused entries and marks its listing incomplete, so that new names
  become visible on the next lookup or readdir (positive entries are kept,
  which keeps subdirectories' `..` resolvable);
- for any object whose ctime changed, marks its xattrs unknown.

atime and block counts are not compared: reads and delayed allocation
change them legitimately. Nothing is compared when the cached attributes
are already unknown, or when a dcfs mutation of the inode began, ended or
is in flight since the cached values were read (that would be a false
positive). The QEMU tests check that dcfs's own mutations never produce
the warning.

**Not detected:** anything answered purely from the cache. A `stat`, a
lookup, a readdir or an xattr read that needs no backing I/O notices
nothing.

### Why the kernel is not told

dcfs updates its own cache but does not call
`fuse_lowlevel_notify_inval_entry` or `_inval_inode` (amendment 11). The
kernel keeps its cached attributes and dentries until their timeouts expire
or it evicts them. The reason is a deadlock in the single-threaded design:

- A notification is a write to `/dev/fuse` that the kernel processes
  synchronously in the writer's context. `inval_entry` takes the parent
  directory's inode lock (`fuse_reverse_inval_entry`).
- Detection happens while dcfs is serving a request, and the kernel holds
  locks for that request until dcfs replies: the parent's `i_rwsem`
  exclusively for a create, unlink or rename, shared for a lookup or
  readdir.
- If dcfs's only thread writes a notification that needs one of those
  locks, it blocks on a lock that is released only when it replies, which
  it can no longer do.

Doing it safely needs a separate notifier thread that sends notifications
asynchronously while the request thread carries on. That is not worth its
complexity for changes that are unsupported anyway; the accepted cost is
staleness until the kernel's timeouts expire. (The deadlock analysis is
from reading the kernel source; it was not reproduced in a test.)

## Caller credentials

dcfs runs as root, but a backing syscall made for a FUSE request must
behave as if the caller had made it: new objects must belong to the caller
(and take their group from the caller or from a setgid parent), and the
rules for chown, utimes, truncate, xattrs and sticky directories must be
decided for the caller. `AsCaller` in `backing.cc` switches the thread's
filesystem credentials around exactly one syscall, the approach virtiofsd
and nfsd take:

- `setfsgid`, then the caller's supplementary groups through the raw
  per-thread `setgroups` system call (glibc's wrapper applies it to every
  thread), then `setfsuid`; each is read back, since `setfsuid` and
  `setfsgid` report no errors, and a switch that did not take fails with
  `EPERM`;
- afterwards, back to root, each of the three even if another failed. A
  restore that fails (`setgroups` can fail with `ENOMEM`) poisons the
  backing filesystem's door (`dcfs/backing_door.h`, style 1.6b): every
  function of `backing_syscalls.h` passes it before its syscall and refuses
  with `EIO` from then on, so nothing reaches the backing filesystem as the
  wrong user whatever a caller does with a `Status`; `SessionLoop` serves no
  further request and returns the refusal, and the daemon shuts down in
  order (unmount, then a final sync that fails at the door, so the dirty
  set is kept for the next start's recovery) and exits non-zero. What the
  request had made unknown stays unknown and dirty: the tri-state rule
  holds. The flag is the process's one global (russ, 2026-10-11).

Caller identity comes from the FUSE request (`fuse_req_ctx`), and the
supplementary groups from `/proc/<pid>/task/<pid>/status` for the
request's pid (`ReadProcCredentials`, `dcfs/proc_status.h`), which any
process may read: dcfs needs no `CAP_SYS_PTRACE` for them (Docker's
default capability set has none; `caller_capabilities_test`'s
`ADaemonWithoutCapSysPtraceReadsGroupsButNotCaps` runs a daemon without
it). Only requests a process makes (the mutations above) read them; the
kernel's own requests (`FORGET`, `BATCH_FORGET`, `INTERRUPT`) carry no
caller and never do. A pid of 0 comes only from a caller outside the
daemon's pid namespace (the kernel sends `pid_nr_ns` of the caller in the
mount's namespace, 0 if it has none there, fs/fuse/req.c:13 (Linux
v7.3-rc7)) and names no process, so `FuseRequest` holds it as no pid and
reads nothing for it: its uid and gid are real, and the request runs with
no groups, with a WARNING (at most one per minute for the daemon) for the
administrator, who can run the daemon in the callers' pid namespace. The
unit tests forge requests with their own pid, so they read real groups
and log nothing.

Whether the caller holds `CAP_FSETID` is asked in one case only, a write
of a file that carried `security.capability` (below), and `/proc` vouches
for it only where the status file shows it with the request's uid as the
filesystem uid (a kernel caller acting with overridden credentials, nfsd
for a client, shows its own) and the task's `/proc/<pid>/ns/user` is
dcfs's (`FuseRequest::CallerHasCapFsetid`, from the same read of the
status file that gave the groups). The kernel's question is
`capable(CAP_FSETID)` in the init user namespace
(`setattr_should_drop_suidgid`, fs/attr.c:75 (Linux v7.3-rc7)), and
`/proc` shows a task's capabilities in its own namespace; dcfs's own is
the init namespace: `mount.dcfs` refuses to start in any other
(`RequireInitUserNamespace`, by `/proc/self/ns/user`'s inode,
`USER_NS_INIT_INO`, include/uapi/linux/nsfs.h:50 (Linux v7.3-rc7);
`caller_capabilities_test`'s `MountDcfsRefusesAChildUserNamespace`), where
root's capabilities
would not count where the kernel asks for them. Following the `ns/user`
link takes ptrace read access (`proc_ns_get_link`,
fs/proc/namespaces.c:63 (Linux v7.3-rc7)), which a daemon without
`CAP_SYS_PTRACE` lacks for a task of another uid or one holding a
capability the daemon does not. Wherever `/proc` cannot vouch (that, a
pid of 0, a caller that exited), the caller is taken to lack it, with a
WARNING (at most one per minute).

**Run as the caller:** `mkdirat`, `mknodat`, `symlinkat`,
`openat(O_CREAT)`, `unlinkat`, `renameat2`, the chown (including the
otherwise empty `chown(path, -1, -1)` the kernel forwards, which still
updates ctime), utimes, the truncate, `setxattr`, `removexattr`,
`fallocate` (including punch and zero), the write fallback (`WriteFile`),
and `copy_file_range` (`CopyFileRangeFd`). The
truncate, fallocate, write fallback and copy_file_range keep `CAP_FSETID`
(`AsCallerKeepingCapFsetid`: after the switch to a nonzero fsuid took it
from the effective set, `capset` raises it again from the permitted set),
so the backing filesystem's own removal of setuid and setgid
(`file_remove_privs_flags`, fs/inode.c:2371-2395, and do_truncate's
`dentry_needs_remove_privs`, fs/open.c:57 (Linux v7.3-rc7)), which would
decide by the fsuid's capabilities, none for a nonzero one, removes
nothing: the kernel has decided on the FUSE side, with the caller's real
capabilities (the SETATTR that sets nothing before a write, fallocate or
copy_file_range, and a truncate's `FATTR_KILL_SUIDGID`; below). A
passthrough write reaches the backing file with the daemon's credentials,
`CAP_FSETID` included, and removes nothing either. A daemon without `CAP_FSETID` in its permitted set
would fail them with `EPERM` (the `capset`'s), so `mount.dcfs` refuses to
start without it (`backing::RequireCapFsetid`, beside the root and user
namespace checks; `caller_capabilities_test`'s
`MountDcfsRefusesADaemonWithoutCapFsetid`); a thread that dropped it later
fails them so (`ATruncateFailsWhereTheDaemonLacksCapFsetid`). Phase 1 marks
the attributes unknown and phase 3
reads the mode back from the backing filesystem.

**Stay root:**

- reaching objects: `open_by_handle_at` needs `CAP_DAC_READ_SEARCH`, which
  the kernel drops while fsuid is not 0 (together with every other
  filesystem capability), and the `/proc/self/fd` reopens, the one a
  truncate's `ftruncate` goes through included (a truncate needs no
  permission beyond the one the kernel checked on the FUSE side, and an
  `ftruncate` of a descriptor the caller opened for writing must work
  even where the file's mode no longer grants it);
- `linkat` with `AT_EMPTY_PATH` (also needs `CAP_DAC_READ_SEARCH`; a new
  link creates no new owner or group, and the kernel already checked the
  caller's permissions on the FUSE side);
- chmod: a chmod the caller asked for has already been checked by the
  kernel, and the setuid and setgid removal for a write (below) is a mode
  change a non-owner's own chmod would be refused;
- opening an existing file, and every probe, read and refresh.

**Setuid and setgid on writes** (steps 17.2b, 17.2e). A write, fallocate,
copy_file_range, truncate or chown by a caller without `CAP_FSETID`
clears setuid, and setgid where the file is group-executable or the
caller is outside its group (`setattr_should_drop_suidgid`, fs/attr.c:63-77
(Linux v7.3-rc7)); a chown clears setuid from anyone (`chown_common`,
fs/open.c:816-818 (Linux v7.3-rc7)). dcfs negotiates
`FUSE_CAP_HANDLE_KILLPRIV_V2`, which leaves that to the filesystem, and
`DirCacheFS::Init` refuses a kernel that does not offer it (protocol
7.33, Linux 5.11; every kernel
with FUSE passthrough has it), so there is one path. Without it
`fuse_setattr` re-derives the mode by the pre-6.2 rule (setuid always,
setgid only with group execute), which 17.2b had to work around, and the
kernel keeps `SB_NOSEC` off the superblock, so that every passthrough
write first asked for `security.capability` with a `GETXATTR` round trip
(step 17.2c, `docs/plan/notes/passthrough-write-cost-17.2c.md`). What the
kernel sends with it:

- A truncate arrives as a SETATTR of the size, never with a mode, and with
  `FATTR_KILL_SUIDGID` exactly when the caller lacks `CAP_FSETID` in the
  init user namespace: the kernel's own `capable(CAP_FSETID)`
  (`fuse_do_setattr`, fs/fuse/dir.c:2241-2243 (Linux v7.3-rc7)) (libfuse
  hands it over as `FUSE_SET_ATTR_KILL_SUID`). That is not all the native
  rule asks: a caller holding `CAP_FSETID` only in a user namespace of its
  own that maps the file's owner and group keeps setgid natively, outside
  the group too (`setattr_should_drop_sgid`'s `in_group_or_capable`,
  fs/attr.c:42, asks `capable_wrt_inode_uidgid`, fs/inode.c:3040, which is
  `ns_capable` in the caller's namespace with the inode's ids mapped there,
  kernel/capability.c:493-496 (Linux v7.3-rc7)). The flag cannot say so,
  and dcfs clears setgid for it as for any caller outside the group, on a
  truncate and on a write whose removal the kernel sends for setuid
  (`caller_capabilities_test`'s
  `ANamespacedCapFsetidHolderLosesSetgidThroughDcfs`: native 2666, mount
  666): a price on the safe side. So does an
  `O_TRUNC` open's (dcfs leaves `FUSE_CAP_ATOMIC_O_TRUNC` off, so the
  kernel strips `O_TRUNC` from the OPEN, and `FUSE_OPEN_KILL_SUIDGID` with
  it). dcfs obeys the flag both ways, whatever the uid: the ftruncate,
  keeping `CAP_FSETID`, clears nothing, and with the flag dcfs then clears,
  as root, what that caller's write clears (`FUSE_SET_ATTR_KILL_PRIV`,
  `SuidgidClearedByWrite`, below), making no chmod where neither bit is
  set, as every truncate by such a caller carries the flag. A chown of a
  non-directory that changes its owner or group arrives with
  `FATTR_KILL_SUIDGID` always (fs/fuse/dir.c:2231-2234 (Linux v7.3-rc7)),
  a `chown(path, -1, -1)` without it; neither says anything of the
  caller's capabilities, and the chown runs as the caller, so the backing
  filesystem clears the bits by its own rule, with the capabilities
  `AsCaller` leaves: `CAP_FSETID` for fsuid 0 and none for any other. So
  root without `CAP_FSETID` keeps setgid on a chown of a file without
  group execute whose group it is not in, where the native filesystem
  clears it (`setattr_should_drop_sgid`; `credentials.sh`'s
  `sgid-nofsetid-chown`): setgid without group execute grants nothing at
  exec (`bprm_fill_uid` wants both, fs/exec.c:1689 (Linux v7.3-rc7)). And
  a non-root caller that holds `CAP_FSETID` has a chown of a setgid file
  without group execute outside its group decided as if it did not: it
  loses setgid on its own file where the native filesystem keeps it (the
  safe side), and its `chown(path, -1, -1)` of another's such file fails
  with `EPERM` where the native one succeeds and changes nothing
  (`sgid-fsetid-chown`). A write that does not go through passthrough is
  served by `WriteFile`, which keeps `CAP_FSETID` as the fallocate does:
  the kernel sent its removal first (below), and the
  `FUSE_WRITE_KILL_SUIDGID` it carries, which the pinned libfuse 3.18.2
  does not hand over, is not needed. A CREATE with `O_TRUNC` carries `FUSE_OPEN_KILL_SUIDGID`, but it
  makes a new file, which no open truncates.
- A write, fallocate or copy_file_range first goes through the kernel's
  `file_remove_privs` on the FUSE inode (fs/inode.c:2371-2395 (Linux
  v7.3-rc7); `file_modified` in `fuse_file_fallocate` and
  `fuse_copy_file_range`, fs/fuse/file.c:2881 and :2975, and
  `kiocb_modified` in `fuse_cache_write_iter` for a write that does not go
  through passthrough, :1518 (Linux v7.3-rc7)), which sends a SETATTR that
  sets nothing, the request a `chown(path, -1, -1)` makes, in two cases
  only: for a writer without `CAP_FSETID` (in the init user namespace) of
  a setuid or setgid file, and for anyone's write of a file with
  `security.capability`, right after removing that with a REMOVEXATTR
  (`setattr_prepare`'s `security_inode_killpriv`, fs/attr.c:229, which
  `fuse_do_setattr` calls at fs/fuse/dir.c:2167 before it sends the
  SETATTR at :2248), the inode locked from the one to the other
  (fs/fuse/passthrough.c:73; `notify_change` asserts it, fs/attr.c:436
  (Linux v7.3-rc7)), so no other SETATTR or REMOVEXATTR of it comes in
  between. A `removexattr(2)` of the capability, which takes
  `CAP_SETFCAP`, marks the next SETATTR the same way, whichever that is
  (the prices below). That is all dcfs learns: a
  passthrough write reaches the backing file as the daemon (`CAP_FSETID`),
  and dcfs's own fallocate, copy_file_range and write keep `CAP_FSETID`
  (above), so none of them removes anything itself. The removal always
  comes while the file is open for writing, so dcfs takes a SETATTR that
  sets nothing on a file open for writing for the write's
  (`DirCacheFS::Setattr`). If no
  REMOVEXATTR of `security.capability` came right before it
  (`BackingFile::capability_removed`), the writer lacks `CAP_FSETID`
  whatever `/proc` says, and dcfs clears, as root, what that writer's own
  write clears (`FUSE_SET_ATTR_KILL_PRIV`, `SuidgidClearedByWrite`: setuid,
  and setgid with group execute or for a writer outside the group), with
  no `/proc` read. After one, the writer may hold `CAP_FSETID`, and the
  bits stay where `/proc` vouches for it (above); otherwise they go as for
  a writer without it. dcfs runs no chown for it: run as the caller's
  chown, it failed a non-owner's write with `EPERM` (clearing the bits is a
  mode change only the owner may make; the native filesystem allows the
  write and clears them).

  The prices. While anyone has a setuid or setgid file open for writing, a
  `chown(path, -1, -1)` of it is taken for a write's removal: a non-owner's
  succeeds and clears the bits where the native filesystem refuses it with
  `EPERM`; root's clears setgid without group execute in a group root is
  not in, where the native filesystem keeps it (root's `CAP_FSETID`), and
  matches it otherwise (setuid goes either way). If the file carries
  `security.capability`, root's or another `CAP_FSETID` holder's keeps
  setuid where the native filesystem clears it, the unsafe direction: the
  chown has the kernel remove the capability first, a REMOVEXATTR
  (`chown_common`'s `ATTR_KILL_PRIV`, fs/open.c:816-818 (Linux v7.3-rc7)),
  so dcfs cannot tell it from that holder's write, whose bits stay
  (`credentials.sh`'s `setuid-root-capchownheld`, native 0:666, mount
  0:4666); the same after root removed the capability itself
  (`removexattr(2)`, which takes `CAP_SETFCAP`) right before. The holder
  could set setuid with a chmod anyway; what it does not get is the
  native chown's removal. With no writable open it is the caller's chown,
  but under `FUSE_CAP_HANDLE_KILLPRIV_V2` a non-owner's of a setuid or
  setgid file with `security.capability` still has the capability
  removed: `fuse_setattr` drops the mode change that setuid's removal makes
  (fs/fuse/dir.c:2340-2342 (Linux v7.3-rc7)) before `setattr_prepare`'s
  owner check (fs/attr.c:205 (Linux v7.3-rc7)) could refuse it, so the
  REMOVEXATTR comes, and then the chown fails with `EPERM`, where the
  native chown fails before the capability is touched
  (`caller_capabilities_test`'s
  `ANonOwnersChownStripsTheCapabilityThenFails`). A writer of a file with
  `security.capability` whose `CAP_FSETID` `/proc` cannot vouch for loses
  the bits where the native filesystem might keep
  them: a kernel caller with overridden credentials that keeps
  `CAP_FSETID`, a caller outside dcfs's pid namespace, and, with a daemon
  without `CAP_SYS_PTRACE`, root and any writer of another uid
  (`ADaemonWithoutCapSysPtraceReadsGroupsButNotCaps`); and one whose
  `/proc` entry shows a `CAP_FSETID` it does not write with keeps them
  where the native filesystem clears them: an io_uring worker created
  before its process dropped `CAP_FSETID` runs a later request with the
  submitter's credentials of the time (`io_prep_async_work`,
  io_uring/io_uring.c:361-367, then `override_creds` at issue, :1380
  (Linux v7.3-rc7)), while `/proc` shows its own (`task_cap`'s
  `__task_cred`, the `real_cred`, fs/proc/array.c:317 and
  include/linux/cred.h:321-322 (Linux v7.3-rc7)). All of these are in
  that case alone; the kernel patch of
  `docs/plan/notes/kernel-patches.md` row 4 (the kernel's own decision,
  sent on that SETATTR) makes it exact.
- Once a write finds an inode with nothing to remove, the kernel marks it
  `S_NOSEC` and skips the check on its later writes, until its attributes
  are refreshed from dcfs or a `security.*` xattr is set. A setuid or
  setgid file is never `S_NOSEC`, so each of its passthrough writes still
  asks for `security.capability` with a `GETXATTR` (answered from the
  cache).

The cost (2026-10-17, `dcfs_bench`'s Write and SetidWrite, ext4 in the
QEMU guest, 1 MiB overwritten in 64 KiB writes on one open, mean of 5, on
a host with a load average of 20 to 29, so the figures are rough): a plain
file 1.1 ms through dcfs (10.4 ms before 17.2e), a file with setuid and
setgid 12.1 ms (71.6 ms before, when dcfs declined passthrough for it);
the backing filesystem directly 0.1 to 1.1 ms. In `bench_write_test`'s
request counts the plain file's 3200 writes take 2 `GETXATTR` requests
instead of 3200, and the setuid file's no `WRITE` requests instead of
3200.

**`default_permissions` is required** (russ, 2026-10-08). The kernel
checks the caller's permissions against dcfs's cached attributes before a
request is sent, which costs no backing I/O; the alternative, an `ACCESS`
request per permission decision, would be a backing syscall per check or
no more faithful than the kernel's own. `DirCacheFS::Init` refuses a mount
whose options lack it (libfuse then refuses the `INIT` and the daemon
exits non-zero), and `dcfs.fuse_opt=default_permissions` is rejected as
redundant. Under it the kernel never sends `ACCESS`; `Access` stays as a
fail-closed path: it replies `EACCES` and logs "ACCESS received:
default_permissions is not in effect". `ENOSYS` would be wrong there: the
kernel takes it to mean "allow every `access(2)` from now on"
(`fc->no_access`).

**POSIX ACLs** are enforced by the kernel: dcfs requests
`FUSE_CAP_POSIX_ACL`, and the kernel then fetches
`system.posix_acl_access` and `system.posix_acl_default` through
`GETXATTR` (answered from the cache like any xattr; see below) and uses
them in its permission checks. Without it the kernel would check the mode
bits alone, and on a file with an ACL the group bits are the ACL mask, so
named-user and named-group entries would be ignored. The kernel leaves the
rest to the filesystem, and dcfs leaves it to the backing filesystem:
setting an ACL updates the mode (the backing setxattr runs as the caller,
so the backing filesystem also clears setgid for a caller outside the
file's group), a chmod rewrites the ACL (read back as a side effect), and
a create inherits the parent's default ACL. dcfs refuses to mount if the
kernel does not offer `FUSE_CAP_POSIX_ACL`.

**The umask.** Default ACL inheritance means the caller's umask must not
be applied where the parent has a default ACL, so it cannot be applied
before the request reaches dcfs. dcfs requests `FUSE_CAP_DONT_MASK`: the
kernel sends `CREATE`, `MKDIR` and `MKNOD` with the requested mode unmasked
and the caller's umask alongside (`fuse_ctx::umask`), and `AsCaller` makes
that the process umask around the backing syscall, so the backing
filesystem applies it, or the default ACL instead, exactly as for a local
create. The umask is per process, not per thread, which is fine while dcfs
is single-threaded; worker threads will need `unshare(CLONE_FS)`, as
virtiofsd does. Outside a switch dcfs's umask is 0 (set at startup), so the
umask it inherited never alters a mode on the backing filesystem.

## Extended attributes

xattr names and values are cached like everything else; only file
contents bypass the cache.

- **Per-name states.** Each name is present (with a value), absent or
  unknown, as described in [the schema](#the-schema). `getxattr` of an
  unknown name resolves just that name with one backing `getxattr`;
  `listxattr` needs the whole set known and refreshes it with one
  `listxattr` plus a `getxattr` per name otherwise.
- **Setxattr and removexattr** mark only their own name unknown in phase 1
  (and the attributes, since ctime changes). After a successful
  `setxattr`, phase 3 reads the value back through the same object and
  records **what the backing filesystem stored**, not what the caller sent.
  The two differ: ext4, xfs and btrfs store a `system.posix_acl_access`
  that is exactly equivalent to the mode as no xattr at all, and update the
  mode instead.
- **Side-effect names** (the list in `dir_cache_fs.cc`): some operations
  other than setxattr change xattrs on the backing filesystem. Their phase
  1 marks the affected names unknown and their phase 3 reads them back:
  - `system.posix_acl_access` on a chmod the caller asked for, which
    rewrites the ACL to match the mode (not on the chmod dcfs makes to
    clear setuid or setgid, which leaves the ACL as it was: the ACL holds
    none of those bits, `__posix_acl_chmod_masq`, fs/posix_acl.c:516-559
    (Linux v7.3-rc7));
  - `security.capability` on chown or chgrp (even `chown(-1, -1)`),
    truncate, and any write or fallocate, which remove it.

  The kernel also removes `security.capability` itself through the mount
  (`setattr_prepare`, with `FUSE_CAP_HANDLE_KILLPRIV_V2` too), so the
  read-back is a backstop for what the backing filesystem does on its own. LSM relabeling
  and EVM/IMA rewrites are not covered.

<a id="rule-design-names-are-bytes"></a>
## File names are bytes

A name (a directory entry, a symlink target, an xattr name) is a sequence
of bytes: any byte but NUL, and but `/` in a name. dcfs never decodes,
normalizes, folds or reorders one, because nothing about a Linux
filesystem allows it to. WTF-8 and similar schemes were rejected: they
round-trip ill-formed UTF-16, not arbitrary bytes (a lone `0xFF` has no
WTF-8 form).

- **Storage.** Names, targets and xattr names are `BLOB` columns, bound as
  blobs and ordered by `memcmp`; in C++ they are `std::string` and
  `std::string_view`, never `char *`. The only C strings made from them
  are the arguments of the backing syscalls and of libfuse's reply
  functions, where a NUL cannot occur anyway.
- **Printing.** A name must never reach a log line, an error message or
  any other text raw: a name can contain a newline (forging a log line),
  terminal control characters, or invalid UTF-8. `EscapeBytes`
  (`dcfs/escape.h`) is the one escaping for logs and error text: printable
  ASCII stays, `\`, `"`, newline, carriage return and tab get a backslash
  escape, and every other byte becomes `\xNN`. `UnescapeBytes` is its exact
  inverse. Every call site that prints a name, a symlink target or an xattr
  name goes through it. `mountinfo`, `fstab` and `exports(5)` use a
  different, octal escaping (`\040`); the functions for it arrive with
  plan phase 15, next to these.
- **Tests.** `names_test` runs a corpus built from where a name can
  break rather than from every byte value; see the table under
  [Test strategy](#end-to-end-suites-and-what-each-proves).

## Startup and shutdown

### The wrapper (`mount.dcfs`)

dcfs is mounted by `mount(8)`, from fstab or the command line, the same way
(plan decision 5, russ 2026-10-04), so the binary is a mount helper. The
plain `dcfs --source=DIR` command line is gone (decision 8). Run as `dcfs`, the
binary has only `--help` and `--version`.

**Dispatch.** `main()` looks at the basename of `argv[0]`: `mount.dcfs` and
`mount.fuse.dcfs` (`IsMountHelperName`) are the wrapper. mount(8) runs
`mount.<type>` for a type `dcfs`; the second name exists because the FUSE
mount's filesystem type is `fuse.dcfs` (the `subtype=dcfs` it is mounted
with), and libmount looks for a helper by the mountinfo type when it
remounts. Both are symbolic links to the one binary, so an upgrade replaces
one file.

**Option split** (decision 6; `dcfs/mount_dcfs.{h,cc}`, pure functions with
unit tests). Options are not shared: each belongs to the layer it
configures. `dcfs.<name>` is dcfs's own options
(`ro`, `foreground`, `cache_db`, `fuse_opt`; `cache_dir` is
refused until the instance identity exists) and the settable Abseil flags
(`kSettableFlags`: dcfs's flags and the logging ones). An unknown `dcfs.`
option is an error that lists the known ones. Native options are refused:
dcfs makes no underlying mount to give them to. `flags_consistency_test`
keeps the settable flags and the README's tables equal.

For dcfs there is no underlying mount to give native options
to, so they are refused (exit 1) rather than ignored: a silent `noatime`
would claim a behavior nothing provides. What libmount adds
to a helper's options or fstab says for `mount(8)` itself is not native:
`rw`, `defaults`, `nofail`, `_netdev`, `noauto`, `auto`, the `user` family
and `x-*` (`UnhonoredNativeOptions`). Without that list the `rw` libmount
always passes would make the helper unusable under real util-linux.

**Exit statuses** are mount(8)'s, which returns a helper's status verbatim:
1 for a usage mistake or a refusal to run (an unknown option, not root: a
status marked by `MarkUsageError`), and 32 for a failed start whatever its
status code (an errno-derived `InvalidArgument` from `mount(2)` is a failed
start, not a usage mistake). The marks are payloads on
`absl::Status` rather than codes because the code says what failed and the
exit status says who is to blame.

**Opening the backing tree.** dcfs opens SOURCE directly in place in the
caller's mount namespace (`openat`, the one use of a path) and applies the start
checks: nothing mounted below it (`RefuseMountsBelow`, naming the mount points)
and no forced-read-only superblock (`RefuseIfForcedReadOnly`). The descriptor
is a real directory descriptor, not `O_PATH`: `open_by_handle_at`
resolves its mount descriptor as a regular file, which rejects `O_PATH` (see
"File descriptors and handles, never paths"). dcfs walks and decodes handles
through that descriptor; root has `CAP_DAC_READ_SEARCH`, which is what
`open_by_handle_at` asks for (`may_decode_fh`).

**Paths** (SOURCE, MOUNTPOINT, `dcfs.cache_db`) are made
absolute against the working directory before the fork
(`MakePathsAbsolute`), since the daemon has none. The mount point
must be a directory; a file mount point is refused (decision 9, russ
2026-10-04).

**The FUSE mount's source** is SOURCE as written (decision 11): the wrapper
passes `fsname=<spec>` (with libfuse's escaping of `\` and `,`) and
`subtype=dcfs`, so mountinfo, `df` and `findmnt` show `fuse.dcfs` and
SOURCE as written, not a path of a namespace nobody sees.

**Unmount** (step 15.6b; russ, 2026-10-09). The kernel does not wait for the
daemon of a plain FUSE mount: `fuse_conn_destroy` sends FUSE_DESTROY and waits
for its answer only when `fc->destroy` is set, which is for `fuseblk` and
virtiofs, so `umount(2)` returns once the connection is aborted, and the
daemon, which sees ENODEV, then syncs the backing filesystems, checkpoints,
records the clean shutdown, closes the cache database and exits. systemd calls
a mount unit stopped as soon as the mount is gone, so a restart (or `umount X
&& mount X`) started a daemon that found the cache database locked by the old
one ("Cache database ... is in use by another dcfs process", exit 32; for a
mount that `local-fs.target` requires, emergency mode), and the final SIGTERM
at a reboot reached daemons still finishing (an "unclean" start in about half
the runs). Finishing the run inside the answer to FUSE_DESTROY would not
help (the kernel sends none), and a start that waits would need a timer or a
guess about which holder is exiting.

So "unmounted" is made to mean "stopped" by a mount helper, dcfs's binary
dispatching on argv[0]. Which name umount(8) runs depends on how it found the
mount (libmount, measured with `LIBMOUNT_DEBUG=all` on util-linux 2.41 in the
systemd guest, `mount_dcfs_systemd_test`): looked up in `/proc/self/mountinfo`
(`umount -c`, which is what systemd runs, or a path it finds there) the type is
`fuse.dcfs` and it runs `umount.fuse.dcfs`; a plain `umount PATH` takes the type
from `statfs(2)` ("mountinfo unnecessary [type=fuse]"), which has no subtype,
and looks for `umount.fuse` alone. So `umount.fuse.dcfs` is the default helper:
it runs for dcfs's mounts only, and systemd's stops use it. `umount.fuse` is
opt-in, because it runs for every FUSE filesystem on the machine (it then
behaves as `umount -i`, and nothing more), and an administrator who has one of
their own must keep it. The helper runs `umount -i` (no helper: no recursion)
with every option it was given, forwarded unread (a usage error only for no
target, more than one, or an option missing its argument), as a child, so the
unmount, its messages and its exit status are umount(8)'s; then, for a dcfs
mount whose superblock that unmount ended, it waits for the daemon.

What it waits for: **the cache database's instance lock** (orchestrator,
2026-10-21, under russ's ruling that CI must catch the old race without timers
or load; step 26.46). The daemon holds an exclusive `flock` on its cache
database file from startup until it has shut down, and the next daemon's start
tries the same lock and refuses if it is held (fsck.dcfs takes it too). One
type, `InstanceLock` (`dcfs/instance_lock.h`), is that lock for every side:
the daemon and fsck take it through `TryAcquire`, the helper waits for it
through `Probe` and `Await`. So "the helper returned" and "the next start finds
the cache free" are one event, by construction. The flock wrapper is a target
of its own, `//dcfs:syscalls_flock`, whose direct dependents are a golden list
(`dcfs/flock_users.txt`, `//tools:flock_users_test`): in production code only
`instance_lock` and the helper's lock files in `/run/dcfs` take a flock. The
kernel drops the lock however the process dies; the wait is one system call
that only a fatal signal ends (Ctrl-C, or systemd killing the helper: it
installs no handler, and the kernel restarts the call after a signal that has
none). No timer, no poll (docs/style.md, "No timers").

Why not another lock of the daemon's: a killed process's files are released
one at a time (Linux v7.3-rc7: `close_files`, `fs/file.c:474-500`, queues each
last `fput` as task work, `__fput_deferred`, `fs/file_table.c:563-574`, and
`task_work_run`, `kernel/task_work.c:231-236`, runs them newest first with a
`cond_resched()` after each), so a lock on another file can be free while the
database is still locked, for as long as the host does not schedule the dying
daemon (measured 2026-10-21 with the helper's own lock file: 1 cycle in 20 at
77% host CPU pressure, none in 1400 idle). `crashed_daemon_test` makes that
moment last instead of waiting for a loaded host: before the kill it copies the
daemon's descriptors of its database with `pidfd_getfd(2)`, which keep the
flock after the daemon has exited (`kernel_facts_test`, `FlockFactsTest`); the
helper, run with `-v`, must say it is waiting, and only then are the copies
closed. The choice, after surveying how the problem is solved elsewhere:

- **One lock: wait on what the next start checks** (chosen). A waiter that waits
  on the lock the next user takes needs no knowledge of the kernel's order of
  release. The owner check below narrows the wait to the daemon, with one
  margin: `/proc/locks` names the lock's taker, so a forked child that inherited
  the descriptor is waited for if the helper checks before the daemon is reaped
  (a zombie keeps its start time), and not after, when the next start refuses
  the database as in use. SQLite locks the database file itself
  (https://www.sqlite.org/lockingv3.html); LMDB keeps a lock file beside the
  database that every user opens (`lmdb.h`, `MDB_NOSUBDIR`: "the database lock
  file is the path with '-lock' appended"). Either way the next user checks the
  lock a waiter would wait on.
- **Only a pidfd of the daemon**, readable once the process has exited, which
  is after all its files are released (`kernel_facts_test`, `PidfdFactsTest`).
  Not alone: the pid would come from a file the daemon writes, and a killed
  daemon may have been reaped and its pid reused before the helper looks; a
  start time compared after the pid is read removes that, which is how the
  owner check below names the daemon. Waiting on the pidfd after that check
  would be as sound as waiting on the lock; the lock is what the next start
  checks.
- **Order the descriptors** (the database's lock on the highest one).
  Rejected: it relies on the kernel's order of release, which nothing promises.

How the helper finds the database and the daemon: **two links named by the
device.** After `fuse_session_mount` the daemon takes an exclusive `flock` on
`/run/dcfs/<major>_<minor>.lock`, named by the device number of its FUSE mount
(it finds its own line in `/proc/self/mountinfo` by the canonical mount point,
resolved before the mount exists: afterwards a path lookup would ask the
daemon, which is not serving yet), never closes the descriptor, and under that
lock makes two symbolic links: `<major>_<minor>.owner`, to "PID START" (its pid
and its start time in clock ticks after boot, proc(5) `/proc/<pid>/stat` field
22), and `<major>_<minor>.cache`, to its cache database (one `symlink(2)` each,
so a link is whole or absent; ones a killed daemon of the device number left
are replaced, its cache link removed before the owner link is made, so that a
helper that reads the new owner never finds the old database beside it). As it
shuts down it removes the cache link, the owner link and
the lock file, and then lets go of the instance lock. Before the unmount, while
the mount, and so the device number, is this daemon's, the helper reads the
owner link and opens the database through the cache link. An unmount while the
daemon is still starting, before it has made the links, does not wait, as an
unmount before it took the lock file did not.

**Only on its own mount's daemon** (the owner check; 12.30's model and the
review of 26.46 found the gap it closes). A killed daemon's links outlive it.
If another daemon of the same database, started by hand at another mount point,
takes the instance lock before the dead mount is unmounted, the helper of that
unmount opens the database through the stale link and would wait for that
daemon, which the unmount did not stop. So after the unmount the helper takes
`Probe`'s shared lock; if the lock is held, it reads the holder's pid from
`/proc/locks` (flock locks are not visible to `F_GETLK`, which reports POSIX
locks only: `fcntl_getlk`, `fs/locks.c:2437`, through `posix_test_lock`,
`fs/locks.c:1011-1027`) and waits only if that pid is the owner's and the
process with it, read after, started when the owner did (`OwnerHolds`).
`/proc/locks` names the taker in the pid namespace of the `/proc` mount read
(`proc_pid_ns`, `fs/locks.c:2926`): in the initial pid namespace it goes on
naming the taker's pid after the pid is freed (`locks_translate_pid`,
`fs/locks.c:2391-2392`), hence the start time; in any other a freed pid shows
as 0 (`fs/locks.c:2394-2397`). A zombie keeps its start time until it is
reaped. `/proc/locks` names a
file by its superblock's device, which is its mount's in `mountinfo`, not by
`stat(2)`'s `st_dev`, which btrfs makes its subvolume's: the helper finds the
device through the descriptor's `mnt_id` (`LockDevice`; `kernel_facts_test`
runs on btrfs too). The argument: if the
owner is seen holding the lock after the helper opened the link, the owner held
it from before any other daemon could take it until then, so any later holder
began its `TryAcquire` during the unmount, which the helper may wait for. If the
holder is not the owner, the owner has let go and the helper returns, after one
more `Probe`: the owner may have let go between the first and the read of
`/proc/locks`, and the helper then says the lock is free, not another process's.
A removal of stale links at startup was rejected: it is safe only if atomic with
the start's `TryAcquire`, and `flock(2)` and `unlink(2)` are two calls, so a
helper's open can land between them (`formal/instance.tla`, step 12.30).

The price of waiting on the database rather than on the daemon's exit, and its
limits:

- A daemon of the same cache database started while the unmount is in progress
  (not after it; systemd starts a mount only once its stop has finished) can
  take the lock between the old daemon's release and the helper's turn, and the
  helper then waits for that one too.
- The helper's own shared lock (from `Probe` or `Await`) is held until it
  exits: in that moment a start of a daemon or fsck.dcfs on the same database
  is refused as "in use".
- A cache database renamed or replaced while its daemon runs is unsupported:
  the link names the path, and the helper waits on whatever file is there.
- A daemon and a helper in different pid namespaces: `/proc/locks` translates
  pids into the pid namespace of the `/proc` mount the helper reads, the owner
  link holds the daemon's own, so they do not match and the helper does not
  wait.

**`-v`.** umount(8) passes `-v` to a `umount.<type>` helper under `umount -v`
(util-linux v2.41, `libmount/src/context_umount.c`, `exec_helper`). With it the
helper's log threshold is INFO and Abseil's prefix is off, so it says, in lines
that start with `umount.fuse.dcfs:` beside umount(8)'s own, which mount it
unmounts and on which device, where its FUSE connection is, which cache
database it waits on and which pid holds it, and that the database is free.
Without `-v` the threshold is WARNING, as the daemon's: a healthy unmount writes
nothing, as umount(8) does (`crashed_daemon_test`), which xfstests' golden
output needs too. `-v` also goes on to the inner `umount -i`.

**A cache database under the mount being unmounted** (README advises against
it, but nothing refuses it): held open across the unmount it would keep the
mount busy, so if the database the link leads to is on the mount's own device,
the helper closes it, does not wait, and logs a WARNING. A link that cannot be
followed for another reason than its absence is a WARNING too, and no wait.

**Which lock key** (decision for step 15.6b round 2). The device number can be
reused: anonymous device numbers are freed during the unmount, so a mount made
right after may get the same one while the old daemon is still exiting. The
daemon therefore takes the lock by *blocking* `LOCK_EX` (it first tries without
blocking and logs one INFO line, "still shutting down", only if it must wait),
and then compares `fstat` of the descriptor with `fstatat` of the path: the
holder unlinks the file before it exits, so a waiter that was granted the lock
of an unlinked file opens the path again (and a path that is not there is
created). A signal ends the daemon's wait with an error. The alternative, keying
the file by the mount's *unique* mount id (`STATX_MNT_ID_UNIQUE`, which is never
reused), was rejected: the daemon cannot `statx` its own mount point before it
serves it (the call asks the daemon), and the id the mountinfo line of a mount
that is about to be made carries is the old, reusable one; the unique id comes
from `listmount`/`statmount`, a second lookup of the mount that this design avoids.
The device number plus the blocking lock and the identity check is
correct without either.

**Did this unmount end the superblock?** A bind mount of the filesystem, an
rbind, a copy in another mount namespace and `umount -r` on a busy mount all
make `umount` succeed without stopping the daemon: the superblock lives, so a
helper that waited would wait for something the unmount did not do (until the
last copy goes, which may be never). The kernel says which: while the FUSE
connection lives, `/sys/fs/fuse/connections/<minor>` (fusectl) exists, and
`fuse_ctl_remove_conn` removes it in `fuse_conn_destroy`, during the unmount
that drops the last reference. The helper opens that directory (`O_PATH`) before
the unmount, as it opens the lock file, and afterwards waits only if `fstat`
says it has no links left. If fusectl is not mounted it cannot tell, and does
not wait (the old race, documented). This was measured in the busybox guest
(`mount_dcfs_test`, with fusectl mounted, a backing device that delays its
writes so that the daemon is slow to exit): unmounting one of two copies (a
bind mount) returns at once with the daemon alive; the entry exists before the
unmount of the last copy and is gone after it, and that unmount waits until the
daemon has finished; the copy in another mount namespace and `umount -r` on a
busy mount return at once with the daemon alive; and with fusectl not mounted
the helper returns while the daemon is still syncing.

`umount -l` (lazy) does not wait: it detaches at once as it promises, and the
daemon exits when the last user of the mount lets go, which may be never for a
busy mount. `umount -N ns` unmounts in another mount namespace, where this
process's mountinfo and the lock directory are not those of the mount: it is
forwarded and does not wait. An unmount that does not go through the helper
(`umount -i`, `fusermount -u`, a program calling `umount2`, a plain
`umount PATH` without the `umount.fuse` link) has the old race.

**Timeouts and cancellation.** Neither side has a timer. The helper's wait ends
with a signal (Ctrl-C; systemd's stop timeout kills it). The daemon that must
wait for an earlier daemon of the same device number has already made the
kernel's mount, so the mount point is mounted and not served for that long;
`mount(8)` has no timeout and the wrapper waits for the daemon's start; Ctrl-C
ends the wrapper, not the daemon (detached), which finishes starting when the
earlier daemon exits, or can be ended with SIGTERM (the lock wait returns on the signal and the start
fails; no test lands a signal there, docs/coverage.md). `umount -l` of the mount point cancels it too.

**Why `allow_other` is always on** (step 15.8; russ, 2026-10-09). FUSE's
default, that only the user who mounted can reach the mount, exists because an
unprivileged daemon could otherwise serve fabricated data to other users (a
setuid binary, a config file) who never agreed to trust it. dcfs is root and
mounts with `default_permissions`, so the kernel itself enforces the mode bits
and owners of every access from the attributes dcfs reports, which come from
the backing filesystem: the daemon cannot make other users read anything the
backing filesystem would refuse them. Left off, the option would
add nothing but a limit on who can reach the mount, and a root-only mount is a root-only mode on the
directory (`chmod 700`), which the administrator can set where it is wanted.
Making it an option meant every real deployment (any non-root user, nfsd) had
to remember it. So dcfs always passes it, and a `dcfs.allow_other` or bare
`allow_other` in a dcfs line is refused with exit status 1: strictly, so that
a stale line is noticed rather than silently meaning something different from
what it says.

**fsck.dcfs** (step 15.5; russ, 2026-10-09: "add support for the sixth field of
fstab, so you can do fsck via fstab on a filesystem that's set up via dcfs").
`fsck -A` runs `fsck.<type> FLAGS SOURCE` for a line whose passno is not 0, with
the type of the fstab line, `dcfs` (verified for a directory SOURCE in
`mount_dcfs_systemd_test`); systemd's generator makes `systemd-fsck@` units for
device paths only, so it never runs it for a dcfs line (the README says passno 0
there); dcfs installs `fsck.dcfs` by the argv[0] dispatch like its other
helpers. It receives only the device and fsck's flags, so it finds its line (and
the `dcfs.` options) through `findmnt --fstab` run as a child; `-o OPTIONS`
names them for a check by hand with no line (an option of the helper, not a test
hook).

*Why the backing filesystem has no checker here.* dcfs serves a directory
of a filesystem the administrator mounts: there is no device here to check, and
the helper notes that and goes on to the cache database.

*Why the cache is rebuilt, not repaired.* The cache database is derived state:
every row can be read again from the backing filesystem, and a mutation's
tri-state protocol already treats what the database says as possibly stale
(recovery re-reads the dirty set). Repairing a damaged SQLite file would need
format knowledge dcfs has no use for and could keep a half-true cache, which is
worse than none; deleting it costs a cold start, once, which the helper says on
stderr. So with `-a`, `-p` or `-y` a database that fails SQLite's
`integrity_check`, cannot be opened, has no readable schema version, names
dirty inodes that do not exist, or marks a clean shutdown with dirty rows is
deleted (with its `-wal` and `-shm`), status 1; with `-n`, or no mode flag
(nobody to ask), it is reported, status 4. Two things are never deleted: a
database a running daemon holds (the daemon's `flock`; status 8, never waited
for: no timer), and one a *newer* dcfs wrote (schema version above this
build's: not corrupt, status 4). A dirty set a crash left, with rows for inodes
that exist, is normal and is recovered by the next start. The database is
opened read-only, so a check changes nothing, and a missing file is nothing to
check (a check never creates one).

*Statuses* are fsck(8)'s bits, the backing's and the cache's or'ed as fsck(8)
combines several checkers: 0 ok, 1 corrected, 4 uncorrected, 8 operational,
16 usage, 32 cancelled (a checker killed by SIGINT).

**Remount** (decision 10). `mount -o remount` reaches the wrapper through
`mount.fuse.dcfs` with `remount` among the options. It never touches the
underlying filesystem, which the administrator owns. `RemountDcfs` finds
the topmost mount at the mount point in `/proc/self/mountinfo`, requires its
type to be `fuse.dcfs`, and calls `mount(2)` with `MS_REMOUNT`, the
per-mount flags it already has (`MS_REMOUNT` resets what it is not given) and
`MS_RDONLY` if `dcfs.ro` was given, so `dcfs.ro` is a toggle and its absence
is read-write. libmount merges the options of the fstab line into a
remount, so native options turn up in it: they are ignored with a WARNING
naming them, except the ones that are mount(8)'s own (above). The other
`dcfs.` options are validated and not applied: the running daemon's
configuration is fixed at its start.

### Startup (the daemon)

What the daemon does after the wrapper has parsed, validated and forked
(`RunDaemon`, `main.cc`; a foreground run is the same code without the
fork):

1. `umask(0)`, logging set up (`WARNING` and above to standard error until
   the syslog sink replaces it), the open-file limit raised.
2. Open the backing tree (`openat` on SOURCE directly in place in the
   caller's namespace) with the start checks: nothing mounted below SOURCE, no
   superblock that went read-only by itself (see "A filesystem that went
   read-only by itself"). After this the daemon holds the tree by
   descriptor only.
3. Cache database directory: create it mode 0700 if it does not exist; warn
   (but still start) if an existing one is group- or world-accessible. The
   cache holds metadata as sensitive as SOURCE's -- every cached name,
   attribute, xattr and symlink target, including those of directories a
   reader cannot list -- so it must not be readable by anyone but root.
4. Open `dcfs.cache_db` (and check any existing `-wal`/`-shm`) with
   `O_NOFOLLOW`, creating the database mode 0600 (SQLite gives the
   `-wal`/`-shm` files it creates the same mode). Refuse to start if the
   path is a symlink or not a regular file. Refuse if the file grants
   more access than SOURCE's root directory does: its owner must be
   root or that directory's owner; group read/write only if its group is
   the directory's group and the directory grants the group the same;
   other read/write only if the directory grants others the same. The
   error names both sets of owner, group and mode. A file that passes but
   is not mode 0600 (made by an older build) is `fchmod`ed to 0600 with a
   WARNING. This is a configuration check, not a defense against a
   hostile cache directory: the directory is not treated as a trust
   boundary (decision 2026-10-06). Then take an exclusive, non-blocking
   `flock`; refuse to start if another process holds it.
5. Open the SQLite connection: WAL, `synchronous=NORMAL`, foreign keys on,
   `temp_store=MEMORY`, and no busy timeout or busy handler: one daemon owns
   a cache database (step 4's `flock`), so a lock that is not free is an
   immediate, clear error, never a retry that waits for a timer (docs/style.md,
   "No timers"; step 15.6b removed `busy_timeout=5000`, which only a reader
   overlapping FinishRun's checkpoint, such as an administrator's `sqlite3`,
   could have used). dcfs refuses to start if
   SQLite cannot put the database in WAL mode (a filesystem without the
   shared memory WAL needs): in rollback-journal mode a `NORMAL` commit
   is not durable.
6. Probe the root: its device id (`FS_IOC_GETFSUUID`, or `BTRFS_IOC_FS_INFO`
   on btrfs -- see "Device ids" above), filesystem type,
   inode number and generation.
7. `Migrate()`: create the schema and seed the `cache_state` row, the
   source's `filesystems` row and the root row, or upgrade an older
   schema (a schema newer than the build is refused), then check that the
   root row exists.
8. Refuse a database built for a different filesystem
   (`source_device_id`), or for a different directory on the same one (the
   root row's inode number, generation and handle).
9. Read the boot id; `backing::StartRun`: recover the dirty set if the last
   run was not clean or anything is dirty, then durably record
   `clean_shutdown = 0` and the boot id.
10. `backing::InitRoot`: refresh the root row's handle and attributes and
    register the source descriptor as the source filesystem's mount fd.
11. `backing::StartupPurge`: forget any non-source `filesystems` row (left
    by databases built before submounts were refused). The plan said this
    would go with `--source`; it stays until the cache path and instance
    identity (step 15.3) decide what a database may be reused for.
12. Mount FUSE with `default_permissions` and `allow_other` (always: "Why
    `allow_other` is always on"), plus `dcfs.fuse_opt`, `fsname`,
    `subtype=dcfs` and `ro` if `dcfs.ro`;
    install libfuse's signal handlers; run the session loop. `Init` requests
    export support, readdirplus, symlink caching and passthrough; requires
    POSIX ACLs, `FUSE_CAP_DONT_MASK` and `FUSE_CAP_HANDLE_KILLPRIV_V2`
    (refusing the mount without them);
    turns off atomic `O_TRUNC` and FUSE-over-io_uring; and logs whether the
    kernel granted passthrough. The first answered `FUSE_INIT` is the
    "ready" the wrapper waits for (below).

### Shutdown

`SIGTERM`, `SIGINT` or `SIGHUP` stop the session loop (libfuse's
handlers), as does an external unmount. Then, in order:

1. unmount, so the kernel stops sending requests;
2. remove the signal handlers and destroy the session;
3. `backing::FinishRun`: a sync point (`syncfs`, empty the dirty set), a
   `TRUNCATE` WAL checkpoint, and, if the dirty set is then empty,
   `clean_shutdown = 1` committed durably. A failure is logged and leaves
   the flag at 0, so the next start recovers;
4. close the database (releasing the lock with the process).

After a crash the dead FUSE mount stays in place and must be unmounted
before dcfs can start again.

### Daemonization (mount.dcfs)

`mount.dcfs` forks first, before any thread, the database or the mount
exists, so the daemon is a plain child (setsid, working directory `/`, stdio
on `/dev/null`) and the wrapper can wait for it. Not `fuse_daemonize`
(decision 13): it only forks, waits for the child's setsid/chdir/stdio
redirect and always exits 0, so a mount that fails after the fork would
look like a success to mount(8), fstab and systemd. Forking first
also keeps fork out of a threaded process: no thread, SQLite connection or
libfuse state exists yet to be inherited.

The daemon reports once over a socket pair (`dcfs/startup_channel.h`): "ready"
from `SessionLoop` (`SetOnInit`) after the kernel's FUSE_INIT was answered
and the session continues (so ready means serving, and a refused INIT is a
failure whose reason the wrapper prints), or the failure's text and exit
status (`StartupReport`: `R`, or `E`, the status byte and the message). A
refused INIT is the case where libfuse gives `init()` no way to say why, so
`LastErrorSink` (an `absl::LogSink` that lives until the first INIT) keeps
the text of the last ERROR logged, and the report uses it instead of
"fuse_session_loop: -71". The wrapper prints a failure as one ERROR line on
its own standard error and exits with the status; a daemon that dies without
a word is reported with how it died (`waitpid`'s status). The reporter
closes its end after the one report, so the wrapper sees the end of it, and
a failure after "ready" is the daemon's own to log. The exit statuses are
described under "The wrapper".

Readiness is the pipe, not `sd_notify`: systemd mount units do not use
`NOTIFY_SOCKET` for mount helpers; a mount unit is finished when the helper
exits, which the report makes accurate.

**Logging.** A daemon logs to syslog alone, as gocryptfs, s3fs and ntfs-3g
do once they are in the background. `SyslogSink` (`dcfs/syslog_sink.h`) is an
`absl::LogSink` registered after `absl::InitializeLog`: it opens syslog with
the identity `dcfs` and the pid (`LOG_PID`, `LOG_DAEMON`) and sends every
entry's text message at or above its threshold, with the priority from the
severity (`SyslogPriority`). Abseil's own stderr output is silenced
(`SetStderrThreshold(kInfinity)`) because stderr is `/dev/null` there. The
sink takes the configured `stderrthreshold` when it is made (after the
`dcfs.` options were applied), so the one existing knob governs both
destinations and `--v`'s INFO lines need it lowered, as on a terminal. The
syslog calls go through the `syscalls` wrappers like every other syscall.

A foreground dcfs (`dcfs.foreground`, for debugging and the tests) does not
register the sink and logs to stderr only. The plan had it use `LOG_PERROR`,
which copies each message to stderr: glibc's syslog opens and closes a socket
for every line when there is no `/dev/log`, so a foreground run in a test
guest would pay that on every message for nothing.

Under systemd, journald owns `/dev/log` and records the identity, so
`journalctl -t dcfs` finds the lines with no systemd-specific code.

### Logging

dcfs uses Abseil logging with Abseil's own flags and semantics
(`docs/style.md` 1.7 has the rules for code). (The flags are
written `--x` here, and set as `dcfs.x` options of the mount.) A line goes to
standard error (in a daemon: to syslog, see "Daemonization") when its level is
at least `--stderrthreshold` (dcfs defaults it to
WARNING, so an operator sees problems and nothing else) and is dropped
everywhere when it is below `--minloglevel`. `--v=N` turns on `VLOG(n)`
for `n <= N`; `--vmodule=file=N` does so per source file. What each
threshold shows, with an example of a line (the `I20261008 12:00:00.001234
4242 main.cc:540]` prefix is Abseil's):

| Level | Meaning | Example |
|---|---|---|
| `FATAL` | a broken invariant found by the testonly invariant checker (`dcfs/testonly/`); production code never crashes | `F... invariant_checker.cc] invariant violated: FAILED_PRECONDITION: <what>` |
| `ERROR` (default) | the caller got an error dcfs produced, or dcfs refused its job | `E... fuse_request.cc] INTERNAL: RET_CHECK failure: Read on unknown handle 7` |
| `WARNING` (default) | nothing failed for the caller, state is degraded or surprising | `W... backing.cc] inode 42: out-of-band change on the backing filesystem (unsupported): size 4096 -> 8192; adopting the new attributes` |
| `INFO` (`--stderrthreshold=0`) | the lifecycle: start, recovery, sync points, shutdown, the first backing access after an idle period | `I... main.cc] dcfs 1.0 starting: source=/srv/media cache_db=/var/lib/dcfs/media.db mountpoint=/mnt/media mount_options=default_permissions attr_timeout_sec=3600 entry_timeout_sec=3600 sync_interval_sec=5 foreground=true` |
| `--v=1` | one line per request that reached the backing filesystem (the request, how many backing calls, the first), after the lines for the cache decisions behind it | `I... fuse_ops.cc] Lookup(ino=1, name="a") reached the backing: 3 calls, the first getdents64` |
| `--v=2` | every request, with its reply | `I... fuse_ops.cc] Lookup(ino=1, name="a") -> OK` |
| `--v=3` | SQL statements and one line per step | `I... sqlite.cc] sqlite3_step: SELECT ...`, then `sqlite3_step: -> row` |

The INFO lines: the start line (source, cache database, mount point and
options); the recovery summary (`recovery: the last run ended cleanly; 0
dirty entries made unknown, 0 rows of unnamed or unlinked files
forgotten`, then `recovery: probed 12 recovered rows, 3 gone, 0 could not
be probed`); each periodic sync point (`sync point: cleared 14 of 16 dirty rows in
3.2ms`; an fsync's is shown at `--v=1` only); the shutdown (`shutdown: clean (the dirty set is empty and the
clean-shutdown flag is committed)`; one that could not be clean is a
WARNING, `clean shutdown incomplete, the next start will recover the
dirty set: <reason>`, because the next start has work to do); and the
first backing access after an idle period (`first backing access after
1m12s idle (getdents64)`, the first backing call of that request). "Idle"
is a gap of more than 60 seconds (`DirCacheFS::kIdleThreshold`, a constant of
its own: the sync interval is no good, since a sync point only runs while
the dirty set is non-empty, so a read-only workload would log a line after
every five-second pause) between two requests that reached the backing
filesystem, measured from the clock at each request's first backing call
(`Context::first_backing_at`, read once per such request through
`Context::clock`, no syscall). Blind spot: only requests served through
`Serve` (`fuse_ops.cc`) count. Reads and writes of an open file go through
FUSE passthrough and never reach dcfs, and FORGET, the sync points and the
start's own reads do not go through `Serve`, so a daemon whose only traffic
is passthrough I/O logs the line at the next request that does reach the
backing.

A request's failure is logged once, by the FUSE handler that replies: at
ERROR if dcfs produced the error (a status with no errno, one built by
`ProducedErrnoToStatus`, one marked as dcfs's own by `MarkProducedByDcfs` (a
backing change that could not be recorded), or an errno that describes
dcfs's own process: `EMFILE`, `ENFILE`, `ENOMEM`, `EBADF`, `EFAULT`), and
not at all (`--v=2` shows the reply) if the backing filesystem or the
request itself answered with an errno such as `ENOENT`, `ESTALE` or `EINTR`. The
functions below the handler return the status and log nothing
(`docs/style.md` 1.7), so a failure carries one line with all the context
the call chain added.

## Test strategy

<a id="rule-design-everything-in-qemu"></a>
### Everything runs in QEMU

dcfs requires root, real `open_by_handle_at`, `FS_IOC_GETFSUUID` and FUSE
passthrough, so there is no host-side test execution at all (amendment 3).
Every test target, unit tests included, boots the project's own minimal
kernel in a QEMU guest and runs there as root. To make that cheap
(amendment 4), the runner (`test/qemu/scripts/run-qemu.sh`) boots the
`microvm` machine type with qboot and direct PVH kernel boot, no PCI, no
ACPI, virtio-mmio disks, a kernel trimmed to what the guests use, KVM (TCG
fallback), and a small amount of memory. The kernel reaches userspace in about a second.
`qemu_cc_test` wraps a GoogleTest binary in a per-test initramfs;
`qemu_test` runs a guest shell script against the real daemon. Test-only
helpers are fakes, never mocks, and live in test files or `testonly`
targets; syscall fault injection uses link-time `--wrap` fakes, so that
production code carries no test hooks.

<a id="rule-design-test-first"></a>
### Test-first

Every bug found (by audits, review or test failures) gets a regression
test first, shown to fail on the unfixed code, then the fix (amendment 19).
Where a bug cannot be reproduced deterministically (coroutine-only
interleavings, a real power loss), the closest honest test is written and
its limits are stated.

<a id="rule-runtime-invariant-checks"></a>
### Runtime invariant checks

The rules this document states in prose are also checked while tests run
(step 26.2), in a testonly build of the daemon and in the forged-request
harness, never in what ships. Every layer calls hooks through
`Context::events`, the one testonly observer (`dcfs/protocol_events.h`,
step 26.4b: the protocol events, these checks' hooks and the cost
counters, with one no-op in production): `backing.cc` before each
backing syscall it makes from a function holding a `Context` (and before
each call into code without one that makes them: `FileHandle`,
`GetDeviceId`, `AsCaller`, its descriptor-only helpers), `DirCacheFS`
before each of those helpers it calls, `fuse_ops.cc` around every request
(after the reply) and every `FORGET` entry, `Startup` at its end (after
its probe of the recovered rows; `StartRun` marks the run's start, with no
check, so that the opens the harness keeps across it are left out), and
DESTROY. Code without a `Context` cannot open a transaction (the database
is reachable only through `Context::db`), so the hook before such a call
covers every syscall the call makes. Production links the no-op
(`protocol_events_main.cc`): one call to an empty function per hook, per
backing syscall and per request, against syscalls that cost microseconds.
A compile-time switch would have made every object differ between the
two builds; a hook inside the `syscalls::` wrappers would have needed a
global, since they have no `Context`.

Not hooked, because no transaction can be open there: `close(2)` of a
backing descriptor by a `FileDescriptor` destructor (a scope's end, in code
that holds no transaction body open: a body that held one across a close
would also hold it across the syscalls before it, which are hooked);
`main.cc`'s startup `open`, `fstat` and `FileHandle::FromFd` of
SOURCE, which run before anything opens a transaction and outside any
request; and `fuse_passthrough_open`/`close` (`FuseRequest`), an `ioctl`
on `/dev/fuse` that never reaches the backing filesystem. The harness also
holds the hooks in place from below: it wraps, with `-Wl,--wrap`, every
libc call through which `backing.cc`, `file_handle.cc` and
`device_id.cc` reach the backing filesystem (`openat`, `statx`,
`open_by_handle_at`, `name_to_handle_at`, the `*at` mutations, `syncfs`,
the xattr calls, `fstatat`, `fstatfs`, `fstatvfs`, `fallocate`,
`copy_file_range`, `futimens`; not those SQLite itself makes inside its
transactions, `open`, `pread`, `pwrite`, `fsync`, `ftruncate`, `fstat`,
nor the variadic `ioctl` and `syscall`), and each aborts if a transaction
or a cursor is open, so a backing syscall added without its hook fails
there.

The checking build (`//dcfs:main_static_checked`, linking
`dcfs/testonly/main_invariant_checker.cc`) and the harness install
`testonly::InvariantChecker`, which checks:

- at every backing syscall: no transaction is open and no statement is
  part way through its rows (a read cursor holds a read transaction):
  `no-transaction-at-backing-call`; every inode with a mutation in flight
  has its dirty row (`dirty-set`);
- at the end of every request, after its reply, for the rows the request
  changed (SQLite's update hook names them, so the work is proportional to
  them, not to the database) and the inodes it named. A `DELETE` with no
  `WHERE` (`ClearDirty`'s one-statement clear, `RecoverDirty`) would be a
  truncation, which calls no hook and would hide a dropped dirty row of a
  file no request names (one the kernel writes through passthrough); the
  checker gives `dirty` a no-op `TEMP` trigger (its connection's only,
  never in the database file), and SQLite never truncates a table with a
  trigger: no transaction or cursor open (`no-transaction-at-request-end`);
  attributes recorded as current have every column and a link count above
  0, and a dentry is `refused` only with its stub and a stub's dentry is
  `refused` or `unknown` (`tri-state`); only the root has FUSE generation
  0 (`identity`); an inode in `Context::dirty.durable` has
  its dirty row, `dirty.any` false means no row that is not `atime_only`
  and `dirty.atime` false no `atime_only` row (`dirty-set`); an inode with
  an open backing file has its dirty row unless it is a removed object
  (`open-file`, step 23.8);
  an inode open for writing has its attributes unknown, its dirty row, and
  a `written_` entry unless it is a removed object, and a `BackingFile`
  with writable opens is open for writing (`writable-open`); lookup counts
  are positive and no `FORGET` drops more than was counted
  (`lookup-count`); `held_fds_` is the number of `written_` entries holding
  a descriptor, at most the cap (`held-fds`); a removed record exists only
  while the kernel holds a lookup of it, and never beside a `written_`
  entry (`removed-record`);
- at `Startup`'s end and after DESTROY: all of it over the whole database
  and every in-memory entry.

The checks also run after injected failures (step 26.6,
`//dcfs:dir_cache_fs_fault_sites_test`): one short workload per operation
type (lookup, create, write, unlink, rename, mkdir, rmdir, setattr, xattr,
readdir, open and release, forget) is run once recording the backing call
sites it reaches (a hook's location and each wrapped libc call after it:
the harness wraps them for the backstop), then again on a fresh tree and
cache for each site not yet failed, with that site's first call failed:
`EIO`, and each errno the code branches on there (`ENOENT` and `EACCES`
for `openat`, `ESTALE` and `EPERM` for `open_by_handle_at`, `ENODATA`,
`EOPNOTSUPP` and `ERANGE` for the xattr reads). After each: `CheckAll`, an
unclean `Startup` on the same database, and `CheckAll` again; a violation
fails the test. Three hooks are not failed: their calls (`pwrite`,
`fsync`, `getdents64`) are not wrapped, as SQLite makes the first two
inside its own transactions and the third goes through `syscall`.

What the checklist states but the checker does not: "the dirty set equals
the set of unknown rows" is not an invariant of this design (a population
leaves rows unknown that no mutation touched, an invalidation makes names
unknown without dirtying anything, and phase 3 makes a dirty inode's
records present again), so the checks are the one-way rules above; and
"no held descriptor beside a writable shared descriptor" is not one either
(`Release` keeps a held descriptor across a later writable open of the same
file). Trace validation (`formal/`) checks what the checker cannot see
from one moment's state: the order of a mutation's phases.

A violation aborts the daemon (`LOG(FATAL)`: "invariant violated:
FAILED_PRECONDITION: <invariant>: <what> (in request <OPCODE> nodeid <n>)")
after writing the same line, as `DCFS-INVARIANT-VIOLATION ...`, to the console,
where `run-qemu.sh` fails the run on it. Every `small` and `medium` `qemu_test`
(the fast and presubmit tiers) boots the checking build, except
`memory_test` and `readdir_boundary_test`, which measure what ships (its
memory, a listing's time); `large` and `enormous` boot the plain one
(`test/qemu/README.md`, "Test tiers").

The same observer counts what operations cost (step 26.4b,
`dcfs/testonly/cost_counter.h`): SQLite statement steps and outermost
transactions (durable ones apart: each is a WAL fsync), from the cache
database's `Connection` (`set_observer`, kept on the `sqlite3` handle),
FUSE requests by opcode, and backing calls; the checker's own statements
are left out. The harness reads the counts directly; the checking daemon
writes them to `$DCFS_COUNTERS_FILE` after every request, for the guest
budgets (`test/qemu/README.md`, "Budgets").

### Conformance

`pjdfstest_test` runs all of pjdfstest (238 files, about 8800 checks) as
root inside the guest, once through a dcfs mount over ext4 and once
directly on the same ext4 filesystem, and diffs the failure sets. Any
dcfs-specific failure not in the (now empty) baseline fails the test. dcfs
and raw ext4 currently fail the same 28 checks. It also checks that dcfs
logged no out-of-band warning. See `docs/conformance.md`.

### End-to-end suites and what each proves

Each runs the real daemon on a scratch ext4 disk (`/dev/vdb`, with a
second disk where a test needs a second filesystem), checks results both
through the mount and directly on the backing filesystem, and in most
cases repeats after killing and restarting the daemon against the same
database. "Zero sectors" below means the backing device's read counter in
`/sys/block/<dev>/stat` did not move after dropping every kernel cache.

| Test | What it proves |
|---|---|
| `boot_test` | The guest environment works: dcfs and helpers are present, disks mount. |
| `mount_dcfs_test` | The `mount.dcfs` wrapper, run as mount(8) runs it, on an ext4 disk: the tree is served (the FUSE source is the spec as written, unmount stops dcfs, a SIGKILLed dcfs releases the superblock); the option split (`ro` and `dcfs.ro`, unknown `dcfs.` options mount nothing and say why, native options refused, libmount's own accepted); remount changes only the dcfs mount and ignores native options with a warning; daemonization (returns when dcfs serves, stdio on `/dev/null`, session leader, cwd `/`, syslog follows the threshold, a late failure is the exit status 32, `dcfs.foreground` stays and logs to stderr); a directory opened in place, also over the same path; relative paths; a file mounted below SOURCE refused; non-root refused with the reason; `mount.fuse.dcfs`; `umount.fuse.dcfs` and `umount.fuse` (step 15.6b: unmounts as `umount -i`, waits for the daemon of a dcfs mount whose superblock the unmount ended (fusectl says so), which is made slow to exit with a dm-delay backing device: a mount of the same instance right after it works, a crashed daemon's mount unmounts and mounts again, one of two bind copies, `umount -r` on a busy mount and a copy in another mount namespace return at once with the daemon alive, the last copy's unmount waits, `-l` detaches without waiting, with fusectl not mounted nothing waits, a busy mount fails with umount's own status, usage errors are 1, a mount that is not dcfs's is just unmounted), and `fsck.dcfs` (step 15.5: a garbage cache is reported by `-n` and deleted by `-y`, a held database is reported and left, usage errors; a source directory has no device to check, and no backing checker runs). It runs under busybox's `mount`, which runs no `mount.<type>` helpers, so step 15.6 runs the util-linux path. |
| `crashed_daemon_test` | The umount helper with real daemons (step 26.46): for a SIGKILLed daemon it returns only once the cache database is free (the moment of a dying daemon with one lock released and the database's still held, made to last with `pidfd_getfd(2)` copies of its descriptors: deterministic, idle or loaded); a healthy unmount writes nothing without `-v`; `-v` says what it does in lines with no log prefix; it does not wait for another daemon of the same database that took it after a kill; a cache database under the mount being unmounted does not keep the mount busy. |
| `readonly_test` | Read-only operations are served from the cache with backing inode numbers; a warm metadata pass reads zero sectors, also after a restart; startup refuses a mount below `SOURCE`, and a boundary that appears at runtime is refused rather than cached (a stub). |
| `boundary_test` | A mount (every filesystem) and a btrfs subvolume appearing below the source are stub directories: listed, a directory with the boundary root's mode and owner and an inode number at or above 2^63 (`d_ino` agrees), `ENOTSUP` for everything inside (logged once per stub), `EXDEV` for renaming the stub, nothing reaching either side; the same inode numbers after a restart. |
| `passthrough_test` | File contents go through passthrough: reads match, move the backing read counter, and cost the daemon almost no CPU for 64 MiB; opens do not leak descriptors; all of it survives a restart. |
| `lifecycle_test` | Option validation, a bad SOURCE, a database for another filesystem refused, `dcfs.fuse_opt`, clean `SIGTERM` shutdown (exit 0, unmounted, WAL checkpointed), mounting over the source, restarting against a used database. |
| `handles_test` | NFS-style handles via `name_to_handle_at`/`open_by_handle_at`: generation 0 for the root and nonzero and stable otherwise; handles survive a restart; a doctored generation, a recycled inode number and a wiped database each give `ESTALE`; no handle can be made behind a boundary, and the stub's own handle decodes to the stub. |
| `setattr_test` | chmod (file, directory, FIFO; `EOPNOTSUPP` on a symlink), chown, truncate and utimes land on the backing filesystem and are then served from the cache with zero sectors, also after a restart. |
| `create_test` | mkdir, create, mknod, symlink and link, including error cases; the whole tree's listing agrees with the backing filesystem; zero sectors for a full metadata pass over everything created; `EEXIST` for a boundary stub's name and `ENOTSUP` inside it. |
| `rename_test` | unlink (including of an open file, whose row and handle live until the last close), rmdir, and every rename variant (across directories, over an existing file, `RENAME_NOREPLACE`, `RENAME_EXCHANGE`, a directory with its cached subtree); negative entries and completeness are recorded, not re-read. |
| `atime_test` | A `stat` through dcfs reports exactly the access time the backing filesystem has: after an open that reads nothing (unchanged), a read, a read while the file stays open (a stat while held), `chattr +A` and `O_NOATIME` (unchanged), an mmap read, lsattr's private open (unchanged), and from the cache with no backing read once closed; a directory listing and a readlink stamp the relatime "now" in the cache only (the backing filesystem's stays), a second within the day changes nothing, and all of it survives a restart of dcfs. (The power cut after a read: `fault_power_test`'s `atime` scenario.) |
| `copy_test` | `copy_file_range` through dcfs shares extents on btrfs and xfs as natively and leaves the copy's attributes cached; `FICLONE` fails `EOPNOTSUPP` (the VFS's answer); `lsattr`/`chattr` (`FS_IOC_GETFLAGS`/`SETFLAGS`, `FSGETXATTR`) and `FS_IOC_GETVERSION` match the backing file, `chattr +i` is enforced (also for a file already open for writing), other ioctls get `ENOTTY`; `O_TMPFILE` linked by `AT_EMPTY_PATH` and through `/proc/self/fd`, `O_EXCL` and never linked, each as on the backing filesystem; a warm metadata pass reads nothing. |
| `write_test` | Writes, appends, `O_TRUNC`, a 64 MiB passthrough write, concurrent opens of one file (the one-backing-file rule), fsync, fallocate, xattrs on files, directories and symlinks, ACL read-back after setxattr and chmod, `security.capability` removal on chown, truncate and write; a store through a shared mapping after the last close is reconciled at the inode's last `FORGET` (no out-of-band warning); served from the cache after a restart. |
| `credentials_test` | As two unprivileged users: ownership of every create, setgid inheritance, supplementary groups, chown and chgrp rules, sticky directories, truncate, utimes, chmod and user xattrs, allowed and denied, agree with the backing filesystem; so do the setuid and setgid bits left by writes, fallocate, copy_file_range and truncate from owners, non-owners outside the file's group and group members, root with and without `CAP_FSETID`, a non-root holder of `CAP_FSETID` and the root of a user namespace, through passthrough and with a read-only open held, warm and after the kernel's caches are dropped, with the known divergences pinned; `mount.dcfs` refuses a child user namespace; POSIX ACLs (named entries denying and granting access, default ACL inheritance and the umask) are enforced as on the backing filesystem; the daemon is back to root afterwards. |
| `crash_test` | `SIGKILL` while files are open for writing with unflushed passthrough writes: after a restart, sizes and mtimes match the backing files (this failed before writable opens marked attributes unknown). An out-of-band change is noticed on open and logged exactly once; dcfs's own mutations log no false positive. |
| `power_test` | The state a power loss leaves, produced deterministically: mutate through the mount, `SIGKILL`, undo each mutation directly on the backing filesystem, restart. Recovery logs a warning, every touched entry shows the backing filesystem's truth, untouched entries stay warm. With recovery disabled, the checks fail. A periodic sync point empties the dirty set. It cannot produce a real power loss, since a guest's page cache survives anything short of a reboot. |
| `enospc_backing_test`, `enospc_cache_test` | Out of space (step 11.4): the backing filesystem full (create, write, mkdir, setxattr, rename through dcfs fail with `ENOSPC`, as on the backing filesystem, and nothing is served as done; btrfs reserves metadata apart, so only the write must fail there), and the cache database's filesystem full before a create's phase 1, between a create and its close (the release cannot record the attributes, so a listing of the directory fails), during a create's phase 3 and a rename's, and before a sync point. Requests fail with `ENOSPC` or are replied as done; the kernel never answers "no such file" for a created file; the dirty set survives; after space is freed (and a restart) everything served matches the backing filesystem. |
| `fault_shutdown_test` | An instant crash of the backing filesystem under a running dcfs (`FS_IOC_SHUTDOWN` in each flavour on ext4 and xfs; a dead disk on btrfs): completed unsynced mutations, a create held in phase 1 and in phase 2, an idle crash, a daemon crash before the backing crash, starts without a remount. Mutations and reads of contents fail, nothing new is served, the dirty set survives the failed clean shutdown, and after the remount everything served matches the backing filesystem. |
| `fault_backing_test`, `fault_cache_test`, `fault_power_test` | Real disk failures through dm-flakey and dm-error (`test/qemu/README.md`, "Fault injection"): read and write errors on the backing disk, write errors on the cache disk, and power cuts (both disks drop writes at one instant) placed in a create's phases and in a sync point with fsfreeze. The error goes back to the caller, the mutation does not reach the backing filesystem when phase 1 failed, the dirty set survives a failed clearing, and after a restart everything served matches the backing filesystem. The power cuts also run as real ones (`fault_power_kill_test`: the host kills QEMU at the cut and a second boot checks), and as bounded sequences of operations with a cut after them (`fault_ace_a_test`, `fault_ace_b_test`, `fault_ace_fs_test`). |
| `release_leak_test` | A failed attribute refresh on the last writable close (forced by holding the SQLite write lock) does not leak the backing descriptor or passthrough registration. |
| `removed_test` | A removed working directory (`stat` reports `nlink` 0, `open(".")` works, listing it fails `ENOENT`) and an `O_PATH` descriptor on an unlinked file behave as on the backing filesystem instead of failing `ESTALE`, also when their rows and attributes were cached, including changing them (truncate, chmod, chown, utimes, xattrs, fsync, through an open descriptor, an `O_PATH` descriptor's magic link or a removed working directory), reopening an unlinked file through `/proc/self/fd`, and linking a removed file or directory back (the backing filesystem's `ENOENT` and `EPERM`) and a closed, unnamed `O_TMPFILE` file (linked, under its own inode); no `FORGET` exceeds dcfs's lookup count after a tree walk and dropping the kernel's caches. |
| `readdir_boundary_test` | A directory too large for one READDIR or READDIRPLUS reply lists every entry exactly once across several replies, and in time linear in its size (the daemon's CPU ticks for 6000 entries against 1500, at most 8x). |
| `names_test`, `names_random_test` | File names are bytes: about 60 names, one per hazard class (format delimiters, control and high-bit bytes, invalid UTF-8, the overlong "fake slash", NFC/NFD and other look-alike sets in the spirit of xfstests generic/453 and generic/454, path-walk specials, ordering and prefixes, 255-byte names), go through create, mkdir, symlink (including a 4095-byte target; 1023 on xfs), link, xattrs with NUL-containing values, a rename chain, handles, listing and removal, both created directly on the backing filesystem (dcfs populates from it) and created through dcfs, and are compared with the backing filesystem byte for byte; after a restart the same checks pass, the handles taken before it still open and a metadata pass reads zero sectors. Errors for `.`, `..` and 256-byte names match the backing filesystem's, a directory chain deeper than `PATH_MAX` works by descriptors and handles, and a newline in a logged name cannot forge a log line. The random test makes 1,000 seeded names of random bytes, half through dcfs and half on the backing filesystem, and compares the trees. |
| `mount_dcfs_systemd_test` | The wrapper through util-linux's `mount(8)`, fstab and systemd in a released Debian cloud image booted with systemd as PID 1, two boots (`test/qemu/README.md`, "The systemd guest"): `mount -t dcfs`, libmount's options, remount by `mount.fuse.dcfs`, the exit statuses `mount` returns, fstab lines of each kind by `mount -a` and by the generated mount units, the daemon's log in the journal under its unit, fstab mounts at boot after a reboot with the cache warm and the previous daemons shut down cleanly, a `nofail` mount of a missing device not holding the boot. `systemctl restart` of a mount (also of one `local-fs.target` requires) and the reboot's clean shutdown of every daemon work through `umount.fuse.dcfs`, which systemd's `umount -c` runs; which helper libmount runs for `umount -c`, plain `umount`, the `umount.fuse` fallback and `-N` is pinned too (step 15.6b); `fsck` runs `fsck.dcfs` for a passno-2 line, with the statuses of fsck(8) (step 15.5), and the boot-time `systemd-fsck@` does not. |
| `nfs_test` | dcfs re-exported over loopback NFSv4 from a Debian chroot: listings match, a metadata pass over NFS reads zero sectors, contents match, a file held open over NFS survives a dcfs restart (after `exportfs -f`), writes over NFS land, and a wiped database gives `ESTALE` for an old handle without touching the backing file; nothing behind a boundary is reachable even with `crossmnt` (the stub is listed). |
| `pjdfstest_test` | POSIX conformance, as above. |

What is not covered: real concurrency (there is none to test until
coroutines exist). Step 5.2 built the per-filesystem suites the plan
promised: every e2e test in the table above (and pjdfstest; see
docs/conformance.md) now runs against ext4, xfs and btrfs, not just ext4.

## Known gaps

These are known and accepted for now; the README's Limitations section
lists the user-visible ones.

- **Access times of directories and symlinks are the cache's.** See
  [Access times](#access-times): stamped in the database only, lost with
  it; and a power loss while a file is open and has been read may leave its
  access time behind until its next open and close.
  `st_blocks` may lag behind delayed allocation until the next attribute
  refresh, when dcfs no longer holds the file.
- **A residual "ahead" window depends on the backing filesystem.** The
  dirty-set argument assumes `syncfs` really makes earlier changes durable
  on the backing device.

## Future work

None of this is built.

- **C++ coroutines over io_uring.** FUSE-over-io_uring for requests
  (libfuse's `fuse_uring.c` is already compiled in through the BCR module,
  and the test kernel has `CONFIG_FUSE_IO_URING`), io_uring for backing
  I/O (`statx`, `openat2`, `read`/`write`, `fsync`, `fallocate`, xattrs,
  `linkat`, `unlinkat`, `renameat`, `mkdirat`, `symlinkat`), possibly an
  io_uring `sqlite3_vfs` for SQLite's own I/O, and one ring plus one SQLite
  connection per worker thread. Needs a coroutine task type, `co_return`
  status macros, and waiting on in-flight mutations where today's code
  retries.
- **Kernel io_uring operations** for what io_uring lacks today:
  `getdents64`, `open_by_handle_at`, `name_to_handle_at`, and `ioctl`
  (for `FS_IOC_GETVERSION`).
- **Kernel FUSE submounts for `/dev/fuse` servers**, an INIT-time opt-in
  to `FUSE_ATTR_SUBMOUNT`, so that filesystems mounted below the source can
  be cached with their own `st_dev` (see
  [above](#how-kernel-submount-support-would-plug-in-not-built)).
- **A kernel fix for passthrough shared writable mappings,** so that
  RELEASE is not sent while a writable mapping still exists (FORGET
  reconciliation covers the stores, but only once the kernel lets go of
  the inode; see [mmap after close](#mmap-after-close-held-fd-workaround)).
- **A notifier thread** for kernel cache invalidation, if out-of-band
  detection ever needs to reach the kernel.
- **ZFS**, once OpenZFS ships `FS_IOC_GETFSUUID`. A test gated on
  `DCFS_TEST_ZFS_PATH` documents today's `ENOTTY` and is meant to flip.

<a id="rule-design-protocol-model"></a>
## The protocol model

`formal/dcfs.tla` is a TLA+ model of the write-through protocol described
above: the three phases of a mutation, fills and their guards
(`CanFill`, `Mutation::Owns`, the completeness epoch), the durable dirty set
and its fast path, sync points, crashes that keep any prefix of each disk's
unsynced writes, and `StartRun`/`RecoverDirty`/`FinishRun`. Requests
interleave at every backing syscall, as they will under coroutines. The TLC
model checker checks, within small bounds, that nothing served from the
cache disagrees with the backing filesystem (also after a crash and
recovery), that a mutation's records read unknown from phase 1 until phase 3,
that completeness never hides a name, and that recovery terminates. It also
checks what each request replies, in SibylFS's terms (call, effect,
return): a mutation's effect is its backing syscall and nothing else, and
it replies that syscall's result; an answer (an entry, a negative entry, a
listing, attributes) is one the backing filesystem gave at some instant
between the request's arrival and its reply; `EAGAIN` and `EINTR` come only
from a request whose syscall, if any, did not succeed. Variants
that put back the historical bugs (from the audits: crash F1 and F3,
tri-state F1 and F4; found by the model: the gaps below, once fixed) must
produce counterexamples. `bazel test //formal/...`
runs all of it; `formal/README.md` explains the model, what it leaves out,
and how to read a counterexample.

The model describes the code as it is. It found three gaps that only today's
single thread and the kernel's per-directory lock kept unreachable, all
fixed since (plan step R4), and each now a known-bug variant: a sync point
cleared the dirty rows of mutations still in flight (see
[Sync points](#sync-points)); Readdirplus listed after a suspension point
without checking completeness again (see Readdir under
[Population policy](#population-policy)); and Rename's phase 3 trusted a
source resolved before its phase 1 (see the rule on resolves under
[Rules that hold now](#rules-that-hold-now-so-that-coroutines-need-no-redesign)).
The configurations that found them are now part of the real model.

Trace validation checks the other direction: that the code does what the
model says. Every step of the protocol the model has (a mutation's phase 1,
its syscall and its phase 3, a fill's read and commit, an answer served
from the cache, a sync point, a crash, recovery, shutdown) is reported
through `Context::events` (`dcfs/protocol_events.h`), which production
binaries implement as a no-op; testonly builds link a recorder instead
(`dcfs/testonly/`), which writes each step as a line of the trace of every
directory it concerns, with that directory's cached state after it.
`formal/Trace.tla` takes one model step per event and requires the model's
state to match the recorded one after each; TLC must find a behavior of the
model that matches the whole trace. The traces come from the forged-request
harness (`dcfs:dir_cache_fs_trace_test`: the interleavings coroutines will
produce, such as the stale-resolve races and mutations during a sync
point's syncfs) and from guest runs of the crash, power-loss, rename and
create tests; a build whose phase 1 skips marking a name unknown is
rejected at that phase 1. A step the model does not have (a link, a rename
across directories, an out-of-band change, a syscall error it does not
know) ends that directory's trace where it happens, and only such steps
may: a step the model forbids fails validation. Validation found places
where the code is more conservative than the model (recovery forgot more
dentries than the model's, which the model now has), listed with the event
table, the projection and the action coverage in `formal/README.md`
("Trace validation").

A second model, `formal/reval.tla`, covers what dcfs reuses across a
change of the backing filesystem's state that should have invalidated it:
a file's shared backing descriptor and its access mode, the write
descriptor beside a read-only one, the cached mode the kernel's
`default_permissions` check reads, and cached negative entries and
complete listings. Its invariant: a dcfs open succeeds exactly when the
backing filesystem would allow it at that moment, nothing dcfs holds
grants more than that (an open descriptor keeps the rights it was granted
with, as in POSIX), and every write dcfs makes has a descriptor that can
carry it. Variants put back Phase 23's bugs of this kind (the shared
descriptor reused without the GETFLAGS re-check, `chattr +F` forwarded,
the missing write descriptor and the one handed to the last writer). The
fix that was declined, re-checking only after a flag change through dcfs,
holds under exclusive access and fails without it; with changes behind
dcfs's back the model also shows what does not survive whatever the fix
(the cached mode and the cached directory answers), which is the
exclusive-access assumption stated as a checked one. Files' traces from
the forged-request harness are validated against it (`formal/README.md`,
"The revalidation model").

A third model, `formal/lifetime.tla`, covers nodeids (see
[Row lifetime](#row-lifetime) and
[mmap after close](#mmap-after-close-held-fd-workaround)): the kernel's
lookup counts (entry replies minus `FORGET`s, batched or not), open files,
and what dcfs keeps for each nodeid (its row, the removed record, the
`written_` entry and its held descriptor), through unlinks and renames over
an object, `DESTROY`, crashes and the start's sweep of unnamed rows. Its
invariants: a nodeid the kernel holds resolves to the object it was handed
out for (never to another, and not to `ESTALE` while the kernel's reference
keeps the object alive); a row or removed record goes only when nothing
references it; a held descriptor lasts at most from a written file's last
close to its last `FORGET` (or `DESTROY`, or dcfs's removal of its last
link; the cap may leave none); dcfs's count is the kernel's, so no `FORGET` is for a lookup it did
not count and nothing it keeps outlives the last `FORGET`; and after a
crash the start sweeps every unnamed row. Variants put back a non-final
`FORGET` dropping the held descriptor or the removed record, the pre-23.7
crash that left an `O_TMPFILE` row behind, and a `FORGET_MULTI` counted as
one, and three gaps the model found, fixed in step 12.4b: a stub's nodeid
handed out again while the kernel still holds it, and a removed object's
row surviving a crash between an unlink's syscall and its phase 3, or a
`DESTROY` with the unlinked file still open for reading (a clean shutdown,
after which the start did not sweep). Nodeids' traces from the forged-request harness are validated
against it (`formal/README.md`, "The lifetime model").

A fourth model, `formal/ident.tla`, covers identity (see
[Identity model](#identity-model)): what a nodeid and its generation stand
for, how a request (`OpenNode`: the handle, then `VerifyBackingIdentity`)
and an NFS client's handle (the kernel's inode, or `LOOKUP(nodeid, ".")`
and the kernel's generation compare) resolve, through inode-number
recycling, renames, crashes, power losses, cache wipes, stubs and changes
behind dcfs's back, for today's identity and for Phase 14's (nodeid = inode
number), and with what the filesystem lets dcfs see (the handle's
generation, `FS_IOC_GETVERSION`, the birth time). Its invariants: one
`(nodeid, generation)` never stands for two objects; a nodeid the kernel
holds, or a handle it accepts, reaches its object or `ESTALE`, never
another and never `EIO` (dcfs never replies with a generation other than
the kernel's inode has, which would make `fuse_iget` mark it bad); a handle
of an object that still exists is served, and a row whose object is gone
is caught at every entry point. Variants put back an `OpenNode` without the
identity check, a probe reading by name instead of through one descriptor
(in either order of handle and generation), generations from a counter, a
stub generation reused and row ids from `MAX(id)`. What it shows does not
hold is checked too: today a cache wipe, and a power loss that rolls back
rows recorded since the last durable commit, lose the handles of objects
that still exist (`ESTALE`, never another object); a filesystem with
neither generations nor birth times can take a recovered row over for a
recycled inode; and Phase 14's identity, with a recycling behind dcfs's
back, makes the kernel mark the old inode bad, and, for a held nodeid
whose row went, would reach the new object unless it checks the generation
it handed out (only `LOOKUP(".")` has the kernel compare). Each reopen
reports its outcome (`IdentityResolved`), and nodeids' identity traces
from the forged-request harness are validated against it
(`formal/README.md`, "The identity model").

<a id="rule-fuse-only-fallback"></a>
## FUSE-only machinery is a fallback with an expiry (russ, 2026-10-11)

Some of what dcfs ships exists only because it is a FUSE daemon standing
in for a filesystem: the umount helper and its per-mount lock files (the
kernel does not wait for a plain `fuse` daemon at unmount), the fusectl
dependence of that helper, the handle work that connectable handles would
make unnecessary. russ: this was always the intent, the timeline is just
long. The rule (russ, 2026-10-11, corrected the same day): a corner that
exists only because we are a FUSE daemon gets its workaround first, in
wrapper code or as a documented limitation, because the kernel's
timelines are so long that filing the patch last in our own order adds
no time to when it lands; the patch (`docs/plan/notes/kernel-patches.md`)
is sent after everything else is done, and the workaround is written to
be deleted: a comment at its top naming the patch that retires it, no new
features once the patch is sent, deletion when the production kernel has
it. The
synchronous `FUSE_DESTROY` opt-in (patch 6) retires the most at once: the
umount helper, the lock files, the fusectl dependence and the
mount-after-unmount limitation.

Over-mounting is not FUSE-only machinery and stays: dcfs opens SOURCE as a
directory before mounting and never uses a path again, so `mount -t dcfs ...
/srv/media /srv/media` hides the backing under dcfs, which is also the hygiene
property russ values (nothing reaches the backing except through the daemon's
descriptor). Production mounts the disk by fstab at a raw path and serves it
from there (the native-type capture that once mounted the block device itself
was deleted in plan step 15.11).

<a id="rule-link-time-fault-injection"></a>
## Syscall fault injection stays link-time (russ, 2026-10-16)

On 2026-10-12 russ approved replacing the link-time `-Wl,--wrap` fakes with
an injected virtual `Syscalls` class; the temporary orchestrator's
implementation (one 90-method interface over the backing, process-local
and process-control calls, a global `RealSyscalls::Default()` beside the
injected instance, test fakes as virtual-inheritance mixins) was reverted
before it merged, on the regular orchestrator's recommendation and russ's
agreement ("I agree. Revert it."). Reasons: it collapsed the three syscall
libraries whose split lets the build graph prove that only `backing.cc`
reaches the backing filesystem (russ, 2026-10-09: "Keep it. Mechanical
invariant enforcement is more valuable."); it left two ways to call a
syscall; virtual inheritance is what Google style discourages; and
`--wrap` works (the 49-site fault sweep). The work is kept, unpushed, on
the `attic/virtual-syscalls` branch of the lane-1 checkout. If a concrete
limit of `--wrap` bites (a call inside one object file, link-time
optimisation, target proliferation that hurts), redo it deliberately:
three interfaces mirroring the three libraries, each its own Bazel
library so the backing one stays reachable only from `backing.cc`,
injected through `Context` with no global default other than the one
`main` constructs, fakes as wrappers holding a delegate.
