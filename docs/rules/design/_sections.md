# dcfs design

This document describes how dcfs works and why, for reviewers and for
whoever implements the next stage. The README covers building
dcfs and `docs/manual.md` using it; this covers the reasoning. Where something
is planned but not built,
it says so.

File and function names refer to the source tree: `dcfs/schema.sql`,
`dcfs/metadata_cache.{h,cc}` (the cache, in `dcfs`), `dcfs/backing.{h,cc}`
(the backing layer, in `dcfs`), `dcfs/dir_cache_fs.{h,cc}` (class `DirCacheFS`),
`dcfs/main.cc`. The `mount.dcfs` wrapper is `dcfs/mount_dcfs.{h,cc}` (options,
statuses), `dcfs/startup_channel.{h,cc}` (daemonization), `dcfs/syslog_sink.{h,cc}`
and `dcfs/remount.{h,cc}`.

Contents:

1. [Goals and non-goals](#goals-and-non-goals)
1. [Assumptions](#assumptions)
1. [Where dcfs is going](#where-dcfs-is-going)
1. [Architecture and layering](#architecture-and-layering)
1. [Identity model](#identity-model)
1. [File descriptors and handles, never paths](#file-descriptors-and-handles-never-paths)
1. [Filesystem identity and submounts](#filesystem-identity-and-submounts)
1. [The schema](#the-schema)
1. [Population policy](#population-policy)
1. [The write-through protocol](#the-write-through-protocol)
1. [Crashes, power loss and recovery](#crashes-power-loss-and-recovery)
1. [Concurrency, today and with coroutines](#concurrency-today-and-with-coroutines)
1. [Writable opens and file contents](#writable-opens-and-file-contents)
1. [Out-of-band change detection](#out-of-band-change-detection)
1. [Caller credentials](#caller-credentials)
1. [Extended attributes](#extended-attributes)
1. [Startup and shutdown](#startup-and-shutdown)
1. [The spin-ups dcfs avoids](#the-spin-ups-dcfs-avoids)
1. [Test strategy](#test-strategy)
1. [Known gaps](#known-gaps)
1. [Future work](#future-work)
1. [The protocol model](#the-protocol-model)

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
- **Several backing filesystems under one mount.** dcfs serves a
  private, non-recursive clone of SOURCE's mount, so a mount below SOURCE
  is not served: the directory it covers is served as itself (see
  [Filesystem identity and submounts](#filesystem-identity-and-submounts)).
- **Handles that survive a cache wipe.** Possible only with kernel work
  that dcfs deliberately does not pursue (see
  [Identity model](#identity-model)).
- **Unprivileged operation.** dcfs runs as root, full stop.
<!-- rules: no-backcompat -->

### Behave like the backing, only faster

<!-- rules: behave-like-backing -->

<!-- rules: fuse-op-keeps-backing-contract -->
<!-- rules: most-useful-result -->

### Bounded memory

<!-- rules: bounded-memory -->

## Assumptions

- **Exclusive access.** All access to the backing tree goes through dcfs.
  Mounting dcfs over its own source directory makes accidental bypass
  impossible for anything that uses the path. Nothing in dcfs is designed
  to be correct otherwise; out-of-band changes are detected where it is
  free and otherwise go unnoticed.
- **One daemon per cache database.** The daemon takes an exclusive
  `flock(2)` on the database file (`InstanceLock`,
  `dcfs/instance_lock.h`) from startup until it has shut down; fsck.dcfs
  holds it too. SQLite
  would serialize two daemons' transactions but not their three-phase
  protocols or their in-memory state.
- **A cache filesystem that keeps the cache database's crash contract.**
  `docs/manual.md`, "Requirements", says which do. dcfs warns of a cache
  outside it at each start and serves (row F1564; russ, 2026-12-16: "Warn
  and start"; 2026-12-17: "Warn, except tmpfs", as a tmpfs cache does not
  outlive the crash). The in-memory cache is such a tmpfs, and no code of
  dcfs's (russ, 2026-10-17: "That way we don't have to rewrite any of the
  existing code, and the fsyncs can stay but are no-ops"): a daemon's crash
  leaves the database for ordinary recovery, and a reboot leaves none, which is
  a first start
  (`CacheFsRegimeTest.ACacheOnATmpfsOutlivesTheDaemonAndNotAReboot`).
<!-- rules: test-minimum-kernel -->
<!-- rules: undocumented-kernel-behaviour -->
<!-- rules: root-required -->
- **Kernel features.**
  - `FS_IOC_GETFSUUID` (Linux 6.9) on the backing filesystem (a network
    backing, which has none, is identified another way from step 14.10b:
    [Backings without a filesystem
    UUID](#backings-without-a-filesystem-uuid-network-filesystems)).
  - FUSE passthrough (Linux 6.9).
  - File handle support on the backing filesystem (`name_to_handle_at`,
    `open_by_handle_at`).
- **The backing filesystem keeps its promises.** `fsync` makes a file's data
  and attributes durable, and a directory's names, each with an object no older
  than its create; `syncfs` everything before it; file handles encode enough to
  reject a stale handle (ext4, xfs and btrfs encode the inode generation); inode
  numbers are unique within one filesystem. Nothing is assumed about the order
  in which changes not yet synced persist, but where a filesystem's own scheme
  names it ([Sync points](#sync-points), "What a sync is"). Under Ferrite's
  specification of ext4 a file's fsync may leave its new entry behind, and on
  ext4 itself an fsync of the directory alone left a new file's data behind
  (step 11.2's ACE tests; `formal/README.md`, "The backing filesystem's crash
  consistency"). The kernel's `FSYNC` and `FSYNCDIR` get exactly that fsync:
  dcfs passes it through and adds no barrier (step 25.28b; [Sync
  points](#sync-points)).

## Where dcfs is going

Designs and models assume this target, not today's code. Each fact below is
stated in this document or in the plan, and its source says where. A fact
that holds only today is marked as such where this document states it, and a
model that relies on it lists it as temporary
([design from the intent](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/process/design-from-intent.md)).

- **dcfs becomes multi-threaded, with a worker pool.** The memory bound
  counts the requests in flight, which the thread pool bounds
  ([Bounded memory](#bounded-memory)). A worker thread will need its own
  umask, through `unshare(CLONE_FS)` ([Caller credentials](#caller-credentials)).
  Each worker thread has one io_uring ring ([Future work](#future-work)). How
  they share the cache database is in
  [Rules that hold now](#rules-that-hold-now-so-that-coroutines-need-no-redesign).
  Plan step: none numbered yet.
- **dcfs requests `FUSE_PARALLEL_DIROPS` once it is multi-threaded**
  (russ, 2026-10-31: "Dcfs will request parallel directory operations when
  it's multi-threaded."). Today it does not request it; what the kernel
  serializes today is in [Today](#today). Plan step: none numbered yet.
- **Requests run as C++ coroutines over io_uring**, with FUSE over io_uring
  for requests and io_uring for backing I/O. Both are required, with no
  fallback (russ, 2026-10-17, `docs/plan/README.md`, "Coroutines over
  io_uring"; russ, 2026-12-27: "Fusewire should become a fuse library for
  using fuse over io_uring." and "There should not even be library bindings
  generated that don't use coroutines + io_uring"). FUSE over io_uring
  arrived in 6.14; the minimum supported and tested kernel is 6.18, a
  long-term one (russ, 2026-12-27, and again on 2026-12-30, on a call: "let's
  keep 6.[18] for DCFS"; it replaces "Keep 6.12 as the minimum and make
  io_uring optional." of 2026-12-10; row F1431, documented D1 2026-12-31).
  D2 drops product branches for kernels before 6.18 and refuses to start
  without the ring; today's shipped dcfs still runs on 6.12 until then. The
  kernel offers the ring only while the `fuse` module's
  parameter `enable_uring` is on, and it is off by default
  (`fs/fuse/dev_uring.c:15-17`; `fs/fuse/inode.c:1522-1523`; Linux v6.18).
  dcfs has no option for it (russ, 2026-12-27: "NO NEW KNOBS") and never
  turns it on (russ, 2026-12-27: "no, don't override this if it's off");
  while it is off, dcfs refuses to start and says how the administrator
  turns it on. fusewire speaks `FUSE_IO_URING_CMD` itself and owns the rings and
  their threads
  ([design note](https://claude.ai/artifact/Jfu4Lyj9ZN5QraE7kTzL4S)).
  Today `Init` leaves out `FUSE_OVER_IO_URING`.
  Plan step: none numbered yet; see [Future work](#future-work).
- **Cancellation is a per-request token, checked at every await, and in-flight
  backing I/O on the ring is cancelled with `IORING_OP_ASYNC_CANCEL`;
  the synchronous calls of the next-to-last fact stay uninterruptible.** Source:
  `docs/plan/phases/22-cancellation.md`, "Coroutines + io_uring". Plan step:
  phase 22 wrote the plan; no numbered implementation step yet.
- **The readdir attribute argument is checked again under coroutines.** The
  population policy says it holds "today dcfs is single-threaded"
  ([Population policy](#population-policy)), and phase 22 says "the coroutine
  design should re-check it" (`docs/plan/phases/22-cancellation.md`). Plan
  step: none numbered yet.
- **Single-request work counts stay possible under io_uring through a
  deterministic test executor.** Source: `docs/plan/phases/26-bumpers.md`
  ("the io_uring phase keeps that possible with a deterministic test
  executor"), and `docs/plan/README.md`, "Coroutines over io_uring". Plan
  step: none numbered yet.
- **dcfs builds without kernel io_uring support for `getdents64`,
  `open_by_handle_at`, `name_to_handle_at` and the `FS_IOC_GETVERSION`
  `ioctl`, a constraint.** These four have no io_uring operation. dcfs
  hands each of them to a worker thread and awaits the result (a
  suspension point like the ring operations), even after everything else
  moves to io_uring. No design may assume that the kernel adds io_uring
  operations for them (russ, 2026-10-31: "the io_uring operations being
  added to the kernel is aspirational and we need to build without them for
  now, even after we add io_uring support for everything else."); if the
  kernel ever adds them, using them is a later change ([Future
  work](#future-work); entry 12 of the kernel patches list,
  `docs/plan/notes/kernel-patches.md`). The same holds for any other
  backing call without an io_uring operation: a design uses a ring
  operation only where one exists in the pinned kernel's
  `include/uapi/linux/io_uring.h`, and otherwise makes the call as a
  synchronous call on a worker thread. A request inside such a call is not
  cancellable until it returns. Plan step: none numbered yet.

## Architecture and layering

```
              kernel FUSE (/dev/fuse)
                       |
                 dcfs's session loop (session_loop.cc, one thread)
                       |
               fuse_dispatch.cc: one function per op;
               builds a FuseRequest, runs a sync point if due,
               calls DirCacheFS, replies an error on failure
                       |
               DirCacheFS (dir_cache_fs*.cc)
               the FUSE operations: phases of each mutation,
               open files, passthrough registrations, replies
                 |                              |
                 v                              v
      backing (backing.cc)             cache (metadata_cache.cc)
      the only module that does         pure SQLite: typed reads and
      request work on the backing       writes over schema.sql, no
      filesystem; population policy;    syscalls; fill guards and the
      does I/O first, then one short    dirty set
      cache transaction
                 |                              |
      syscalls::, FileHandle,            sqlite3:: wrapper
      SourceIdentity, FileDescriptor     (connection factory, statement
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
  Two checks enforce the split: the backing functions are
  `@bedrock//bedrock:backing_syscalls` (`Backing*`, CamelCase), and the targets
  that depend on it are a golden (`dcfs/backing_syscalls_users.txt`, checked by
  `//tools:backing_syscalls_users_test`); the thin layer
  `@bedrock//bedrock:syscalls` is open to every target, so the
  `thin_syscall_twin` check (`docs/style.md` 1.6b) refuses a call of a thin
  function that has a `Backing*` twin outside the two layers, bar a short,
  shrinking list of sites on dcfs's own descriptors.
- **The cache is pure SQLite.** It never sees a file descriptor. Each write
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

## Identity model

<!-- rules: identity-model -->

### Matching a row to a backing object

<!-- rules: identity-match -->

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
  generation) and finds or creates its row (`ParentOf`).

#### Handles below a mountpoint name

After the `LOOKUP` of `..` the kernel opens the parent, reads it for an entry
with the child's inode number, closes it, and looks that name up in it
(`fs/exportfs/expfs.c:reconnect_one`). A name of `mountpoints` is an empty
directory to every program, and a handle from below it must open all the same,
as natively below a bind. So the kernel's own requests are answered with what
is there (`dcfs/handle_walks.h`, `formal/handle_walks.tla`):

- The listing is told by its `OPENDIR`, whose flags are 0: the kernel opens the
  parent with `O_RDONLY` alone, and an open of a 64-bit program has
  `O_LARGEFILE`. It gives only the names of children that the kernel holds,
  which the opened one is. This is no promise of the kernel's, so
  `kernel_facts_fuse_handles_test` pins it on each kernel tested; on one that
  adds a flag the listing is empty, and the handle gets `ESTALE`. A 32-bit
  program that opens the directory with no flag sees those names too.
- The lookup comes after the `RELEASEDIR`, and carries nothing that tells it
  from a program's. So the names that such a listing gave are found by whoever
  asks for them, until the kernel's last `FORGET` of the child: the kernel keeps
  the name in its own memory for as long, and would answer from there. A name
  that leads to another object by then, or to none, is not found: the mount over
  the directory changes it with no request.
- Any other name in it is `ENOENT` from memory, with no disk access.

So a program that knows the name of what an NFS client has in use below can open
it by its path, if the directories on the way let it, as it could on the
backing. The kernel checks that (`default_permissions`), for a program as for an
NFS client whose export has `subtree_check`. So such a directory shows the
owner, group, mode and extended attributes (its ACL among them) of the one on
the backing, read each time the kernel asks: what is mounted over the name
changes them with no request. What is empty about it is its listing, its number
of links and its times. A listing of the root gives the name alone, as reading
those attributes would wake the disk for a directory that a mount hides.

A name made up for the child, which no program could guess, was not taken: the
kernel keeps the name it found, so `getcwd` and `/proc/PID/fd` would show that
one where the native mount shows the real one. Nor was a permission for the
thread that read the listing alone: a lookup by another took the name from the
kernel's memory, and from whoever had the directory open.

#### After a cache wipe

The node id in a client's handle then means nothing. The
kernel sends only the node id when reconnecting, so the daemon has no
backing identity to go on. Encoding `(device, ino, gen)` in the node id
would not fit in general, and some filesystems (xfs) need the exact
original generation to decode a handle. Lifting this would mean the daemon
owning handle encoding in the kernel, which is not needed: a wipe yields
`ESTALE` (the new row for a reissued id has a fresh random generation),
which is safe.

## File descriptors and handles, never paths

<!-- rules: fds-never-paths -->

## Filesystem identity and submounts

### What identifies the backing

A filesystem is identified by a `SourceIdentity` (`dcfs/device_id.h`): a 16-byte
UUID, plus, on btrfs, the subvolume id (all subvolumes of one btrfs
filesystem share a UUID but have separate inode number spaces). On ext4
and xfs the UUID comes from `ioctl(fd, FS_IOC_GETFSUUID)` directly. btrfs
does not implement that ioctl at all -- step 5.2 found that no file under
`fs/btrfs/` calls the kernel's `super_set_uuid()` (the call every other
UUID-reporting filesystem, including ext4 and xfs, makes), on any kernel
version, so the kernel's generic handler always returns `ENOTTY` for it;
`IdentifySource` falls back to `BTRFS_IOC_FS_INFO`'s `fsid` field there
instead, the same UUID `btrfs filesystem show`/`blkid` report. The UUID is
stable across reboots on ext4, xfs and btrfs. There is no fallback to
`f_fsid` and no libmount: a filesystem without either ioctl (ZFS today) is
refused at startup with `Unimplemented`. An NFS client is the exception: its
identity is its type alone (see [Backings without a filesystem
UUID](#backings-without-a-filesystem-uuid-network-filesystems)).

### Whose cache it is

The database records the source's identity when it is created
(`cache_state.source_identity`), and one function, `Migrate()`
(`dcfs/migrate.cc`), decides at the start whether an existing database is
SOURCE's, before anything is written, the WAL's checkpoint included: a refused
database keeps every byte, also one a crash left with a write-ahead log
(`ACrashedCacheOfAnotherSourceIsLeftAsItWas` in
`test/qemu/guest/crashed_daemon_test.cc`). That decision is all that ties the
rows, and the handles in them, to their filesystem
(`formal/known_bugs/ident_net_no_source_check` is the start without it). It
refuses, saying which:

- a stored value that is no identity, as a damaged database
  (`AMalformedSourceIdentityIsADamagedDatabase` in `dcfs/migrate_test.cc`);
- another filesystem's identity (`ACacheOfAnotherFilesystemIsRefused`);
- another source directory on the same filesystem, by the root row's backing
  inode number and handle, and its generation and birth time where both sides
  know them: otherwise the old directory's cached tree, whose handles still
  decode on this filesystem, would be served under the new one;
- on NFS, a cache of which nothing is as SOURCE has it (below).

All of this is judged before a kept cache of an older schema takes any step
("The schema" below), so that a refused one stays as it was. One from before
v0.3 is replaced without a look at whose it is.

### Backings without a filesystem UUID (network filesystems)

Step 14.10's design; row F1628 builds it. The identity and the proof at the
start are built; the rest is not, so `main.cc` still refuses an NFS SOURCE, and
the manual says network backings are unsupported. russ (2026-10-16): a network
backing is supported for an administrator who can guarantee exclusive access,
which the write-through protocol needs whatever the filesystem.

**What the kernel offers.** Measured on the test kernel against its own
knfsd exporting ext4, by `//test/qemu:nfs_backing_test_uml` and, for the
birth time, `//test/qemu:nfs_backing_qemu_test` (each fact below is one of
their checks, so a kernel that changes one fails that test):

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
  ioctls), so dcfs records generation 0, and does not ask: the question needs
  an open, a request to the server for each file. The birth time is the
  server's (NFSv4 `time_create`) when the server's filesystem has one. A file
  deleted on the server whose inode number is reused leaves the old handle
  `ESTALE`: the new file's handle has the same fileid and other bytes, and the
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
  byte-identical root handles, whatever they are: the handle of an export's
  root is the fsid and no inode (fs/nfsd/nfsfh.c, `_fh_update`, Linux v6.12
  and v6.18; `//test/qemu:nfs_source_test_ext4` and `_btrfs`);
  under the default fsid (the filesystem's UUID) they differ.

SMB/CIFS cannot be a backing whatever its identity: its export operations
are behind `CONFIG_CIFS_NFSD_EXPORT`, which depends on `BROKEN`, and have no
`fh_to_dentry` even then (fs/smb/client/export.c), so it has no
`open_by_handle_at`, and dcfs reaches objects only by handle (Phase 14's
decision of 2026-10-08). The same holds for any filesystem without export
operations; identity is not what keeps them out.

**The identity.** One value, `SourceIdentity`, built once at
start from whichever source the backing offers and compared and printed
through one interface (russ, 2026-10-08; the rest of the code never asks
which kind it is):

- a filesystem UUID where the kernel gives one (ext4, xfs, btrfs with its
  subvolume id);
- for an NFS client (`f_type` `NFS_SUPER_MAGIC`) only, the filesystem
  type. Every other filesystem without a UUID stays refused at start
  (`Unimplemented`): jfs and ntfs3 have export operations but no UUID;
  OpenZFS has handles but no `FS_IOC_GETFSUUID`.

There is no administrator-supplied name and no use of the mount's source
(russ, 2026-10-17): the mountinfo source is the superblock's, not what was
mounted (measured above). `f_fsid` is not part of the identity either (step
14's 2026-10-08 plan had it): it is 0 on NFS.

**The proof.** The type says nothing of which server's filesystem this is, and
the root's handle and inode number say too little: they differ when the
export's fsid does, and are equal for any two filesystems exported under one
number. So on NFS an equal root is not enough. The start needs one of
(`HasProof` in `dcfs/migrate.cc`; `Proven` in `formal/ident.tla`):

- SOURCE's mount is the one the last start served: the same boot id and unique
  mount id (`cache_state.boot_id`, `mount_id`). One mount is of one export.
- The root's change time, which the probe has read anyway, is its row's. This
  is the usual start: it costs the server nothing more.
- One other row's object is on SOURCE as the row has it: the handle opens, and
  the object has the row's inode number and change time (`LookAtObject`). At
  most 16 rows are tried (`kMaxRowsToTry`), oldest first, after one INFO line,
  as the server may have a disk to spin up; the first that is unchanged ends
  it. A row is tried only if its attributes are known and it is not dirty: a
  file open for writing or mapped has unknown attributes, and a dirty row's
  object may have been changed by what a crash cut. If no row's are known, as
  after a start that doubted them all (`ForgetEveryOwner`), those that are
  unknown are tried: an unchanged object is proof, and a changed one shows
  nothing.

A change time in second 0 is no proof: a filesystem that keeps none for its
root makes it up (FAT's at each mount, `fs/fat/inode.c`, `fat_read_root`). Nor
is one a sign of another server, in the row or on SOURCE: a FAT root that dcfs
changed is back at 0 once the server has mounted it again.

If there is no proof, the start says one of three things:

- *Another server's or export's cache*, only if something shows it: the root,
  whose row is known and not dirty, or an object that opened, has another change
  time. The way on is to delete the database.
- *The server says nothing of the objects*: it may not be able to now, so the
  start is refused and the message says to look at the server and start again,
  before it names the other cause. `open_by_handle_at` answers `ESTALE` for
  every failure of the filesystem's decode but `ENOMEM`
  (`fs/fhandle.c:do_handle_to_path`, Linux v6.12 and v6.18), and an NFS
  client's decode is a request to the server
  (`fs/nfs/export.c:nfs_fh_to_dentry`), so a server that is starting again, or
  answers `EACCES`, looks like one that has never had the file. (The model's
  `RightSourceNotCalledAnother`; `known_bugs/ident_net_estale_is_another`.)
- *Nothing to compare* (the root dirty or unknown, and no other row to try, or
  only unknown ones, each of whose objects answers and has changed): the
  cache is not known to be right and has little in it, so a cold one takes its
  place, with a WARNING; that is refused while a mount of the cache's lives
  (`RefuseColdStartOverLiveMount`), as every cold start over an old cache is.

The change time decides, and not the handle, because the handle of a file can
be equal too: btrfs's generation is the number of the transaction that made the
inode (`fs/btrfs/inode.c`, `btrfs_create_new_inode`), so two filesystems filled
alike give their files equal handles (`//test/qemu:nfs_source_test_btrfs`). The
change time is the server's, dcfs records it after each change of its own, and
by the guarantee of exclusive access nothing else changes it: an unchanged
object of SOURCE therefore always passes. This is no assumption about how fine
the server's clock is, or where its change times come from: they may only fail
to tell another filesystem's object with the same handle. A server with coarse
change times does by chance. A filesystem without change times gives another
time for one: squashfs and erofs the modification time that the image has
(`fs/squashfs/inode.c`, `fs/erofs/inode.c`), so two images made alike are equal.
And a copy that keeps change times, a block-level replica, is equal in all
(`limitations/ident_net_same_identity`). The manual's requirement excludes the
three: a fsid that is unique and fixed per export, across every server.

The check is a guard against the likely mistakes (a database pointed at
another export or server, an export re-made with another fsid), not a
guarantee.
What the administrator guarantees for a network backing, and dcfs cannot
check, is below; the manual's text of it comes with step 14.10b (today it
says only that network backings are not supported):

- **Exclusive access**: no other client, and nothing on the server,
  changes the exported tree while dcfs serves it or between its runs.
- **A unique, fixed fsid per export**: no two exports share an fsid,
  across every server this cache database is ever used with (two servers
  that both export `fsid=1` give byte-identical root handles, and only the
  change times are left to tell them apart), and an
  export keeps its fsid across server restarts (knfsd: an explicit
  `fsid=`, or a filesystem with a UUID; exports(5) asks for a unique one).
  This is also what makes the server's handles persistent; a server that
  hands out volatile handles cannot give it.
- **No replacement while dcfs runs**: the manual is to say (russ, 2026-10-17):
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

The manual also lists two requirements on the server, which dcfs relies on and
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
  an error never forgets a row (below). The manual says nothing about hard or
  soft.
- *A `sync` export.* With an `async` export the server answers before a
  change is stable, so after a server crash the cache may list changes the
  server lost: the cache recorded what the server acknowledged. The manual says
  so, and that after such a crash the administrator probably wants to
  delete the cache database (a cold cache is always correct). With a `sync`
  export (knfsd's default) a change the server acknowledged survives its
  crash, and the sync point's `fsync` of each file (which on the client writes
  back and COMMITs the data) leaves nothing a server crash can lose.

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

**What a listing asks the server for.** The client gives the handles and
attributes with the names, if it asks for them (`READDIR` with attributes),
which it does at a directory's start, and further on only while the entries of
the last batch are looked up (`fs/nfs/dir.c:nfs_use_readdirplus`, Linux v6.12
and v6.18). So it serves NFS that a listing probes the names of each part
before it reads the next, if the listing asks for attributes: of 5,000 files, 1
`LOOKUP` is left where reading all names first makes 4,687
(`kernel_facts_nfs_test`, `TheCallsOfAColdListingOfManyNames`). There
(`BackingFilesystem::attributes_come_with_names`) a request reads one
`getdents64` alone, though that left room for more. On a disk each turn between
the directory and the inodes is a seek or two: with 100,000 files some 95 more
on btrfs and up to 52 on xfs than with all names read first. What is left on NFS
is one `LISTXATTRS` for each file, which is asked for while the server's disk is
up (`nfs_listing_test`). Three more answers of `BackingFilesystem` keep the rest
away:

- `has_generations`, false: no open for a generation.
- `derived_xattrs`, `system.nfs4_`: the ACLs that the server makes from
  the mode where an object has no list of its own
  (`fs/nfsd/nfs4acl.c:nfsd4_get_nfs4_acl`). A `chmod` changes them, so dcfs
  records none, asks the backing at each `getxattr`, and adds their names to
  each `listxattr`, as the client lists the same ones for every
  object but a symlink.
- `mount_flags_rule_atime`, false: the client moves no access time
  (`S_NOATIME`), the server does by its own mount's flags. So dcfs predicts none
  (`AtimePolicy::kNever`), and shows the access time that it last read.

**Who gets in.** On a network filesystem two have to say yes: the kernel, by
the mode and the ACL that dcfs gives it, and the server, asked as the caller.
The kernel alone would let in whom only this machine knows to have the right:
the holder of a capability, and a member of a 17th group, of which `AUTH_SYS`
tells the server sixteen. Neither has the kernel all that the server decides
by. So where `BackingFilesystem::checks_the_requester` is true, dcfs asks as
the caller before it does as root what the caller wants
(`DirCacheFS::AskAsCaller`, `faccessat(2)` with `AT_EACCESS`): at an open what
the open is for, the right to run where an `execve(2)` opens; at an `opendir`,
a `listxattr` and a `getxattr` of `user.*` the right to read; at a `link(2)`
the right to change the directory. The NFS client asks the server and remembers
the answer for these credentials. Everything else that changes something runs
as the caller already, on NFS a `truncate(2)` too, by the object's path, as the
client sends an `ftruncate(2)` with the identity of the descriptor's open.

Such a question may wake the server's disk, where the listing itself comes from
dcfs's cache. So a read of what the cache has, a listing or `user.*` xattrs, is
asked about only if the server's yes is not sure (`ServerSurelyLetsRead`). It
is sure where the mode says all that the ACL does, and lets the owner read, or
the group and everybody else alike. A right that hangs on a group never is: the
server may take the groups that the client sends or look up its own for the
user (`mountd(8)`, `--manage-gids`; `net/sunrpc/svcauth_unix.c:unix_gid_find`,
Linux v6.18). What only this machine knows of the caller, its groups, its
capabilities and its user namespace, makes nothing sure and is not looked at.
The mode is the one that the kernel was told: the ACL is recorded as the server
has it, and compared with that mode when it is used (`ModeSaysAll`), as the
mode may be older. Attributes that are marked unknown make nothing sure, nor
does an owner whom the client cannot map (`nobody`). A file's ACL is read and
recorded with its xattrs if it has a `user.*` one, else at the first such
question. The proofs of `//tools/parser_proof:acl_sure` cover the ACLs of up to
three entries with every mode, whatever groups the server knows
(`harness_acl_access.cc` there says what they leave out). All of it rests on a
uid meaning the same user on both sides, and 0 root: `sec=sys`, `no_root_squash`
and no `all_squash`, which the start has to check (step 10 of row F1628) before
NFS is allowed. An open of a file is always asked about, as the client sends the
server an `OPEN` then anyway, and so is a `link(2)`.

What the kernel says yes to without a request to dcfs stays the kernel's
answer: `stat`, `access(2)`, `chdir(2)`, the open of a device or a FIFO, and
the walk along a path, but for the directories below ("A walk that the server
is asked about"). The walk gives contents away: dcfs asks the server about
the object, by its handle, and not about the directories that lead to it. The
owner's home directory of mode 0700 with a file of mode 0644 in it is closed to
the root of a container whose ids the kernel maps over the owner's
(`CAP_DAC_OVERRIDE` in its user namespace), and to a member of a 17th group
where the directory is open to that group alone. The kernel lets both walk, the
server says yes to the file, and they read it through dcfs, not natively. That
stays so (russ, 2026-12-28, given the times of both ways: "Keep the names"). A
walk through such a directory could be asked about if the kernel did not
remember the names in it, which would cost everybody with a closed directory a
request for each step of each path. Or the server could be asked at each `OPEN`
and `OPENDIR` whether the caller may search the parent: that would cost others
nothing, but covers one level and no names or attributes,
refuses a descriptor that was handed to the caller and is opened again through
`/proc/self/fd`, and has no one parent to ask about for a file with several
names.

The kernel's own check needs the ACL: with one the mode's group bits are the
ACL's mask, and the mode alone would let in a member of a group whom the ACL
refuses, or keep out somebody named. So where `BackingFilesystem::nfs4_acls` is
true, dcfs answers the kernel's question for `system.posix_acl_access` with the
POSIX ACL that it makes of the server's `system.nfs4_acl` (`dcfs/nfs4_acl.h`),
and records it, an empty value for none. A file's is read when the kernel first
asks (no row: not asked for yet), so a listing pays nothing for it, but with its
xattrs if it has a `user.*` one (`AskToRead`). A directory's is read with its
name: walks through it ask the server nothing else, and would wake its disk.
What the POSIX ACL cannot say, or dcfs cannot know, is refused. (An entry of the
id 4294967295, for which the kernel would refuse the whole ACL with `EINVAL`, is
taken for one of a name: it may be about anybody. To give the kernel no ACL of
such a list would refuse those who are named beside it.) The test
`NobodyGetsInWhomTheServerRefuses` tries every ACL of up to four entries with
every mode and everybody who may ask. Of the ACLs that a Linux server makes of
its own POSIX ones nothing is lost (`nfs_acl_test`). An ACL that cannot be read
is an error of the kernel's question, and of nothing beside it. A `chmod`, a
`chown`, a removal of the setuid bit and a set of `system.nfs4_acl` forget the
recorded one.

**A walk that the server is asked about.** Of two kinds of directory the
kernel's own check is not the server's, even as far as a mode and an ACL go
(`KernelSearchesAsServer`):

- The mode gives the group nothing. The kernel then asks for no ACL
  (`fs/namei.c:acl_permission_check`) and lets in by the mode one whom the list
  names and refuses. (A Linux server over a POSIX ACL does the same; one that
  decides by the NFSv4 list itself does not.)
- The client cannot map the owner or the group and shows `nobody`: the kernel
  takes the owner or a member for somebody else, or somebody else for them.

There the kernel is told to keep no name, present or absent (a timeout of 0:
`NameTimeoutIn`, `NegativeTimeoutIn`), so each step of a walk brings a LOOKUP,
and dcfs asks the server as the caller whether it may search the directory
(`RefusesTheWalk`). Where everybody may search it does not matter who is who,
and nothing is asked. A directory whose attributes or ACL the cache does not
know counts as one of these: that costs requests, never a wrong answer.

One who is refused gets `EACCES`, but `ENOMEM` ("Cannot allocate memory") for a
name that the kernel holds, or of which dcfs cannot tell, and so does everybody
where the question fails: at any other error of
a LOOKUP but `EINTR` the kernel drops the name and detaches every mount on it or
below ("A name whose attributes cannot be read"), and a user whom the server
refuses could take away what root mounted there. A native NFS mount asks before
it looks at the name. A wrong error is better than a lost mount.
`nfs_acl_test` walks with everybody, with a mount on the name and without,
beside a native mount.

Names that the kernel got before the directory became one of these, by a
`chmod`, a `chown` or a new list, or that a rename brings into it, are left
over: their timeout has no end, so the kernel walks them without a question
until it drops them (memory pressure, `drop_caches`, an unmount).
`FUSE_NOTIFY_INC_EPOCH` is no cure: every name of the mount becomes stale by
it, and the next walk detaches the mounts on each
(`fs/fuse/dir.c:fuse_dentry_revalidate`, Linux v6.18). Row F3210 has one that
may be.

After a set of `system.nfs4_acl` the client may show the mode from before it:
it does not mark the mode then, and while it holds a delegation of the file it
asks only for what is marked (`fs/nfs/nfs4proc.c:__nfs4_proc_set_acl`,
`nfs4_bitmap_copy_adjust`, Linux v6.18), `AT_STATX_FORCE_SYNC` or not. With a
mode that gives the group nothing the kernel does not ask for the ACL, and
would go on refusing somebody whom it lets in now. A chown does have the client
ask, so where the mode shown is not the one that the ACL makes on a Linux
server (`ModeIsOfAcl`), dcfs sends one to the owner that the file has
(`AskForModeAfterAcl`). The server takes setuid, setgid and a capability at a
chown, so dcfs sends none for a file with one of the two bits, nor for one
whose owner the client may have failed to map: it shows and keeps that mode. It
does not make one of the ACL instead: that would be right for a Linux server,
whose group bits are the ACL's mask, and wrong for one that takes them from
`GROUP@`.

The removal of the setuid and setgid bits by a write is dcfs's own, as root:
the write goes to the server with dcfs's identity, for which it leaves them. A
`chmod` would set the ACL's mask and the others' rights by a mode that may be
older than the ACL. So dcfs sends a chown to the group that the file has, or to
its owner: the server takes the bits from its own mode, and the reply brings
that mode (`ClearSuidgidOnServer`). It names no id that the client may have
failed to map (`nobody`, `nogroup`), as that would change the file's; if both
are such, the write is refused with `EPERM`. Only what is left then goes by a
`chmod` of the mode by then. At a truncate dcfs leaves the bits to the server,
as the NFS client does (`fs/nfs/inode.c:nfs_setattr`, Linux v6.18); a Linux one
keeps them.

A server that refuses root (`root_squash`, the default of exports(5)) refuses
dcfs its own opens and listings. dcfs says so once in the log, with the option
that the export needs (`NoteIfRootIsRefused`).

**A close.** A `close(2)` of a file open for writing writes its pages to the
server and answers with what that gave (`fs/nfs/nfs4file.c:nfs4_file_flush`,
Linux v6.12 and v6.18). So where `BackingFilesystem::flushes_at_close` is true,
which it is not for ext4, xfs, btrfs and tmpfs, `Flush` closes a dup of the
inode's backing descriptor and answers with its error. Each close of several
opens is told, as natively (`kernel_facts_nfs_test`,
`EachCloseOfTwoOpensTellsTheError`). No signal ends the wait of a program for
that answer (`fs/fuse/file.c:fuse_flush`, `force`); natively a fatal one ends the
wait for the server's `COMMIT`, though not for the writes before it. Where
`Flush` would do nothing, for a reader and on those four filesystems, the open
is answered with `FOPEN_NOFLUSH`, and the kernel sends no `FLUSH` (russ,
2026-12-28: "Yes to turning off requests from FUSE that dcfs does nothing
with"). An open for writing without passthrough keeps its `FLUSH`: the flag
would also stop the kernel from writing the file's cached pages at the close,
and from telling the program of one that failed. Only stores through a
`MAP_SHARED` mapping leave such pages. The kernel keeps their error for the
inode, not for each open, and tells the first close that has a `FLUSH`
(`mm/filemap.c:filemap_check_errors`, Linux v6.18 and v7.3). So a reader's open
has none, with passthrough or without: its close gives 0, as natively, and the
error is left for the writer (`stacked_backing_test`,
`AReadersCloseTakesNoWritersError`). Two writers still share one error: the
kernel tells the first to close, without a `FLUSH`, and dcfs answers the
`FLUSH` of the other with what the source's close gives, which may be 0. An
`fsync` or `msync` tells each. A close without a `FLUSH` succeeds on a dead
mount too: it does not tell the program that dcfs is gone. What was written
through the mount after dcfs died is in the source
(`destroy_open_file_test`, `TheShutdownWithAWriterLeftIsNotClean`).

**A removal.** The NFS client makes the removal of a name that a descriptor
holds, `O_PATH` too, a rename to `.nfsXXXX`, and sends the `REMOVE` when the
last descriptor closes, with no request that dcfs sees
(`fs/nfs/dir.c:nfs_unlink`). What dcfs read after the first is then wrong: the
count of a file's other name is one too many, and the directory's times too
early. So where `BackingFilesystem::removal_renames_held_files` is true, dcfs
takes no descriptor over a removal or a rename over a file (`HoldForRemoval`): a
removal is one request, and phase 3 reads the file by its handle. A file with
another name answers with its true count. `ESTALE` takes one link off the row's
count, which is never below the file's (`inodes.nlink`; `ReadRemoval`), and
retires the row only if none is left: it is never taken for "gone" of a file
that may have another name (`nfs_removal_test`). The descriptor of a written
file, which dcfs keeps until its last `FORGET`, it closes just before the
removal, and takes none again until that `FORGET` (`WrittenFiles::LoseName`):
the kernel may have the file mapped, with no request, on the `.nfs` name, and
then a later descriptor may be on that one too, and keep it. If the server then
refuses the removal, or the file has another name, the file goes on without: its
last `FORGET` leaves its attributes unknown, and the next stat asks once.

A file that a program has open is opened by a name that the cache has
(`OpenNodeToServe`): an `O_PATH` open of the name in the parent, a comparison of
its handle with the row's, and then the open through that descriptor, so what is
there is never opened before it is known. Its removal then leaves it a hidden
name, and the program keeps it (`nfs_removal_test`). By its handle, after the
client's dentry cache has dropped the name, the descriptor would be on a
nameless dentry: the client removes the file at once, and the next read may be
`ESTALE`. Its row is left with that link; when the program has closed it and the
`.nfs` name has gone, the handle answers `ESTALE`, and dcfs passes that on. That
is no evidence that the file is gone, so its row stays (F1628 has what NFS needs
for those rows).

A change whose outcome dcfs could not record leaves the file without a name in
the cache, and the name as unknown. dcfs asks for the unknown names then, one
after the other, until one leads to the file (`AskForLostNames`), and records
what each is, so none is asked for twice. After a crash every name of a changed
directory is unknown: each is read alone, and if the directory itself cannot be
opened, the open goes on to the next one. A signal that the program outlives
ends none of this, though it ends a listing early: such signals come at any
time, and a file that is opened without its name is lost to the program if it is
removed. After one that ends the program (`Interrupts::Killed`) the open fails
with `EINTR`, before the next name: that is safe if the program lives on after
all, as when a tracer that dcfs cannot see drops the signal. Nothing below a
name of `mountpoints=` is recorded, so nothing there is asked for. A run that is
killed after such an open has thus left the file on a name, and a removal by the
next run leaves its program the file.

The open is on a nameless dentry still where no name leads to it, as for an NFS
client of dcfs that opens by handle, or after a change behind dcfs. And the
client itself takes the name from a dentry when the server has carried out a
rename and answers it with `ENOENT` (`fs/nfs/dir.c:nfs_rename`): the program of
a killed run loses that file if the next run removes it. An open by handle gets
one natively too (`NfsFactsTest.AnUnlinkBesideANamelessDentryRemovesTheFile`).

If the name goes between a program's `LOOKUP` and its `OPEN`, dcfs opens the
file by a name that it still has. If it has none the `OPEN` is `ESTALE`, and the
kernel looks the name up once more and opens what is there now. Natively the
open under way holds the dentry, so the client keeps the file under a `.nfs`
name and that open gets it (`fs/nfs/dir.c:nfs_unlink`, Linux v6.18; read, not
tested). If the name goes a second time, during that one more try, the program's
open fails with `ESTALE`, where natively it succeeds.

One descriptor serves all opens of a file, so of several names only one is held:
the first in the cache, not always the program's. A removal of the held one, in
another directory perhaps, leaves a hidden name there until the program's close;
a removal of the program's own leaves none. The second open sends no name to an
NFSv4.1 server (`fs/nfs/nfs4proc.c:_nfs4_do_open`, Linux v6.18:
`NFS4_OPEN_CLAIM_FH`), so nothing can come between the two. Where the client has
the dentry, from a listing of dcfs's too, an open asks no more than natively;
else one `LOOKUP` more, which the client itself saves by asking for the name
with the `OPEN`.

dcfs keeps a removed file itself, too (`formal/nfs_removal.tla`): the removal of
a last name, or of a name that a program may have the file by, is a rename to a
hidden name, `.dcfs-removed-...`, which goes once the kernel has forgotten the
file. No program is told of that name or sees it counted as a link, so an open
file that was removed has a link count of 0, as on a local file system, where
the client itself shows 1. A directory that has nothing but hidden names can be
removed: those that a program may still need move to the directory above. The
server moves the times of the directory when a hidden name goes, and dcfs puts
them back (`nfs_removal_test`). The daemon refuses an NFS source as yet, so it
does not set this up; a test's own mount does (`HiddenFiles::Open`).

What a run cannot know of an earlier one costs requests. A new cache does not
say whether dcfs ran over the source before it, so a run on this boot may have
left names which the client will remove and the cache was not told of. Until the
machine restarts, it asks for the link count of each file with several names
each time (`HiddenNameNotes::Before::cache_missed_removals`).

A `.nfs` name can still come of a file that nobody has open: where a server's
write delegation has a space limit above 0 (knfsd's is 0), a close may return
before the client's writes are done, and those hold the file
(`fs/nfs/nfs4file.c:nfs4_file_flush`, Linux v6.18). dcfs then lists the
directory again until the name is gone.

**What a killed run was changing** the server may still change after the next
start (row F3155): a signal ends the wait of a system call on an NFS mount, not
its request, and no request of the next run's tells of the change. dcfs makes
one change at a time. So a start after a kill in the same boot notes the dirty
rows whose attributes are unknown (`NoteLateObjects`), beside the key of the
hidden names, where they outlive the cache. Of a noted object nothing is
recorded (`IsNeverRecorded`), this run's own changes of it included, and the
kernel keeps nothing: each use asks the client, whose cache the server's change
attribute checks. An object that is found in a noted directory without a row, or
that a run makes, links or moves there, is noted too: a create has a second
request that sets its attributes, and a request goes by names, whatever has them
by then. As a rename takes a name's timeout with it, the kernel gets no name
with one while anything is noted.

A listing of a noted directory gives the names that the server has now, but with
the offsets of any other listing, the numbers of their rows (row F3218). A name
without a row gets one, which says that it is unknown (`ReadNamesAlone`, as on a
disk whose reads fail). So an NFS client that was in the middle of a listing
goes on with it over the kill, and over the boot that ends the notes. An open
directory reads the names once and again from the start; nfsd opens it for each
part.

The notes end with the boot. The server gives a client machine that has booted
no session while it does a request of the boot before
(`NfsFactsTest.ABootedClientWaitsForTheOldOnesCalls`). It knows the machine by
its hostname; and a cache that is deleted between a kill and the next start
takes with it what that start would note. Both are limitations ([NFS as a
source](nfs-source.md)). The model is `formal/late_requests.tla`.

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
  attributes unknown. On an NFS client a parent's `open_by_handle_at` can
  succeed from the client's inode cache (`nfs_fh_to_dentry` finds the inode
  with `nfs_ilookup` and asks the server nothing) while the identity statx
  after it gets a transient `ESTALE` (the export not loaded yet, which an early
  `nfs_test` saw; a `mountpoint` export whose filesystem is unmounted). So
  `OpenNode` sends that statx's `ESTALE` through the same check. Its own
  `ESTALE` means that the row went, unless the object has no cached name to
  check (`MayBeGone`). A parent counts as "that directory is gone" only once
  its row went; any other error of it is a name that cannot be checked
  (`EIO`). A program is told `ESTALE` in place of that `EIO`, as by the NFS
  mount itself (`BackingFilesystem::passes_on_a_stale_handle`): the kernel then
  makes a call by path once more (`retry_estale`), and it succeeds if the
  server has the file again. A call by descriptor is not made again, on either.
  The model's `ServerDown` and
  `ServerUp` (with `TransientEstale`),
  `known_bugs/ident_net_forget_on_error` and
  `known_bugs/ident_net_unconfirmed_estale` show what forgetting on such an
  error costs: a live object's handle answered `ESTALE` once the server is
  back.
- *The export's fsid changed, or another filesystem was exported in its
  place, while dcfs runs*: every handle is `ESTALE` and so is the client
  mount's root, so no parent check can confirm anything and no row is
  forgotten; requests that reach the backing fail until the administrator
  mounts the export again and restarts dcfs, whose start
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
  root handles are byte-identical; the start's proof above finds nothing as
  its row has it and refuses. A copy that keeps the change times is not told
  apart (`limitations/ident_net_same_identity`): excluded by the guarantee of
  a unique, fixed fsid per export.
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

The identity model (`formal/ident.tla`; `formal/README.md`, "The identity
model") checks these: a backing swapped while dcfs is down (`Swap`) for
one whose root handle differs, refused by the start's root check even if its
objects' handles were byte-identical to the old ones (`MC_ident_net.cfg`;
`known_bugs/ident_net_no_source_check` without the check), and for one whose
root is equal, refused for want of proof (`MC_ident_net_same_root.cfg`, with an
outage in which no object opens;
`known_bugs/ident_net_root_alone_proves`, `ident_net_handle_alone_proves` and
`ident_net_unproven_kept` without it); the swap the proof cannot see, a copy
with its change times (`limitations/ident_net_same_identity`); the outage,
answering `EIO` or a transient `ESTALE`, with the parent check abstracted as
"confirmed only while the server answers" (14.10b's fix; today's depth-two
behaviour is `known_bugs/ident_net_unconfirmed_estale`); volatile handles; and
Phase 14 without opening by inode number.

### One filesystem, one `st_dev`

dcfs refused a mount below SOURCE until row F1346's slice S4b (2026-12-15;
russ: "I think we can remove all of that, including the mount
rejection."). It reads the backing only through a private, non-recursive
clone of SOURCE's mount, which holds no mount below SOURCE, so a directory
a mount covers is served as the directory it covers and nothing is refused
at the start or at runtime: see
[Subvolumes and the clone of SOURCE](#subvolumes-and-the-clone-of-source).
The reasoning below is why one filesystem is one `st_dev`, and so why a
btrfs subvolume, which is in the clone, is a stub.

A FUSE mount is one superblock with one `st_dev`. dcfs shows backing inode
numbers as `st_ino`, and inode numbers are only unique within one
filesystem: every ext4 root directory is inode 2, for example. If dcfs
served a second filesystem under the source, two different objects could
present the same `(st_dev, st_ino)` pair, and tools that rely on that pair
would misbehave: hard-link detection in `tar`, `rsync` and `cp -a`, and
GNU `find`'s loop detection (which was observed to refuse to descend
across such a boundary over NFS). Offsetting or remapping inode numbers
would break the promise that `st_ino` is the backing inode number.

- **A subvolume is a boundary.** `IsBoundary()` in `backing.cc` takes a
  directory whose device numbers differ from its parent's for one: in the
  clone, only a btrfs subvolume (or a snapshot's placeholder of a nested
  one). It is found when its parent is listed or the name is probed. The
  name is recorded as a `refused` dentry, logged only at `v=1` (it is
  the intended layout, not an error: russ, 2026-12-16, F1550), and served
  as a stub directory (below). It is never reported as absent.
- **One instance per filesystem** (plan phase 15, decision 1, russ
  2026-10-04). Each filesystem gets its own dcfs, so one cache can be
  wiped, or one daemon restarted, without touching the others. Each
  instance needs exclusive access to what it serves, and keeping it so is
  the administrator's job: dcfs does not try to detect overlapping
  instances (it only keeps two daemons off one cache database, by
  `flock`).
- **Trees need a mount order.** Mount order (parents first) and unmount order
  (children first, `umount -R`) are the administrator's, expressed by fstab
  order or, under systemd, by the path-prefix dependencies of mount units.
  The administrator binds over the dcfs mount: a mount over a name of dcfs
  costs dcfs no request and keeps dcfs's own mount busy
  (`test/qemu/guest/deployment_test.cc`). A name of SOURCE's root that a
  bind is expected over can be named in `mountpoints`: dcfs then
  serves it as an empty directory of its own, refuses changes in it with
  `EROFS`, and records nothing of what is below it, which an NFS client may
  still have handles of (`dcfs/mountpoints.h`, `formal/names_below.tla`;
  dcfs(8), "Binding a raw directory over its name"; and
  [Handles below a mountpoint name](#handles-below-a-mountpoint-name)).

### Boundary stubs

A boundary is shown as a stub directory (step 23.5, Phase 15's decision 3,
pulled forward), so that it appears in listings and can serve as a mount
point for the administrator's bind, while nothing behind it is cached or
served. A btrfs subvolume (and a snapshot's placeholder of a nested one) is a
stub; where its identity and attributes come from is in
[Subvolumes and the clone of SOURCE](#subvolumes-and-the-clone-of-source). So is
an automount point, and a case-insensitive or encrypted directory (both below).

- **Identity.** A stub's nodeid is at or above 2^63 (`IsStub`: a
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
- **Record.** `SetRefused` writes the `refused` dentry and its
  `subvolumes` row in one transaction. A refusal forgotten (a mutation's
  phase 1, or `ForgetNegativeDentries` before an out-of-band relisting)
  makes the dentry unknown and keeps the row; triggers delete the row when
  the dentry is recorded present or absent (relisted as something else,
  or gone) or deleted (a relisting that does not find it), and
  the foreign key with its parent, so a row exists while its dentry is
  `refused`, or `unknown` since it was. An unknown dentry is served as
  unknown (a lookup probes it again); its stub only answers requests on
  its nodeid meanwhile, which keeps a mount sitting on the stub attached.
  dcfs never changes a stub (every change to one is refused), so the
  dentry's present/absent/unknown/refused state is the record the
  tri-state rule applies to. A listing or probe that could not record its
  result (a concurrent mutation of the directory, possible only under
  coroutines) has no stub to serve and answers `EAGAIN` (`WithStub` in
  `backing.cc`).
- **Serving.** `ListDir` merges present names and stubs in rowid order
  (each half a range scan of its own partial index). `GETATTR`, `LOOKUP`
  of the stub and of its `.` and `..`, `STATFS` (the source's), `GETXATTR`
  (`ENODATA`: no ACLs, so its mode decides permission checks),
  `LISTXATTR` (empty) and `FORGET` are answered. Everything else -- any
  lookup, listing, open or creation inside it, and `SETATTR` or xattr
  changes of it -- is refused with `ENOTSUP`
  (`DirCacheFS::RefuseStub`, logged at ERROR once per stub per run, naming
  the errno), `UNLINK`/`RMDIR` of it with `EBUSY` (as for a mount point),
  an ioctl with `ENOTTY`, and a `RENAME` or `LINK` across it, or of the
  stub itself, with `EXDEV`. A stub whose row is gone (its dentry was
  recorded present or absent, or deleted) is a stale nodeid: `ESTALE`, so
  the kernel looks the name up again. The kernel looks a link's or
  rename's target name up before sending the request, so a link or rename
  *into* a stub fails at that lookup, with `ENOTSUP`.

**An automount point** is a directory where the filesystem mounts another one by
itself when a path is walked through it: an NFS client does that where the
server has another export (`STATX_ATTR_AUTOMOUNT`; `fs/nfs/inode.c:nfs_fhget`,
Linux v6.12 and v6.18). The kernel cannot mount there on dcfs's clone of SOURCE,
which is in no namespace, also not once somebody has walked into the same
directory on SOURCE's own mount (`kernel_facts_nfs_test`,
`ACloneOfAnNfsMountAndOfItsAutomountedChild`). dcfs never tries: it opens the
directory with `O_PATH` alone (without it the kernel WARNs, and `O_DIRECTORY`
asks for the mount), and does not reopen it by handle. The stub has a nodeid
from the counter that a snapshot's placeholders use, as the server's number may
be any, and a random generation. Its attributes are its row's, which the listing
wrote, with the normal timeouts: to ask again is a request to the server at each
`stat`, which would wait for one that is away, for a directory that is there to
be mounted over (`AnAutomountPointIsAStubAnsweredFromTheCache`;
`nfs_automount_test`). A `chmod` of the other export's root, or a file made in
it, changes them on the server, and the stub shows the listing's when the mount
over it goes: they decide nothing, as everything inside the stub is refused.

Once listed, a stub stays one and a directory a directory until the directory
above is listed again (`AnAutomountPointStaysAStubUntilTheNextListing`), over
restarts too. A server that exports another filesystem below SOURCE, or no
longer does, changes the backing behind dcfs, so the manual asks that all of
them
are mounted and exported before SOURCE is served, and that the cache is deleted
after a change. A look at the stubs at each start would find only the export
that went, and not the worse case of one that came, at a request for each.

**A case-insensitive or encrypted directory** (phase 16; russ, 2026-10-05: no
support, and refused if to find it costs nothing) is served as an automount
point is, with its row's attributes and a nodeid from the same counter. It is
on SOURCE's own filesystem, but its names are none to cache: one file of a
`chattr +F` directory answers to many names, and those of an encrypted one
change with its key, of which no time tells. Without the refusal a write to
`NAME` put its data into `Name` while dcfs listed two files.
`WhyNamesCannotBeKept` (`dcfs/backing.h`) tells one by `STATX_ATTR_ENCRYPTED`,
which each statx has, and by `FS_IOC_GETFLAGS`, one more open and ioctl of a
directory whose inode the probe has just read, and only where the filesystem may
have such directories (`BackingFilesystem::has_casefold_directories`). It is
asked:

- of SOURCE, where the start fails;
- of each directory that a listing or a lookup probes, which becomes the stub;
- of a directory about to be listed, or to have an unknown name of it read, for
  one that the cache has as any other (an older dcfs made the row, or the flag
  was set behind dcfs): `ENOTSUP`. This is one `ioctl` more for each on ext4, on
  the descriptor that reads the names, and nothing from the disk;
- of a directory that an NFS handle opens or leads up to: refused too.

Nothing makes one through dcfs: a new directory takes both properties from its
parent alone, `chattr +F` is refused, and the ioctls of fscrypt are not
forwarded. The owner in the row is of SOURCE's id mapping, so a start that finds
another mapping forgets each refused name (`cache::ForgetEveryOwner`).

One database serves one filesystem, so no row and no handle says which it is
of, and `MountFds` holds one descriptor, SOURCE's (`dcfs/mount_fds.h`). What
keeps another filesystem's objects out of the rows is `IsBoundary`: a directory
with another `st_dev` than its parent's, or an automount point.

### Subvolumes and the clone of SOURCE

Row F1346, built in slices S4a to S5d (2026-12-15 and -16; the plan is
`docs/plan/notes/clone-of-source-plan-2026-12-15.md`; the model is
`formal/ident.tla` and `formal/subvol_pins.tla`, `formal/README.md`, "The
identity model"). It replaced the mount refusal, and the stubs' nodeid
counter (`cache_state.last_stub_id`) and `stubs` table.

**The clone.** `CloneSource` (`dcfs/clone_source.h`) makes, before
the daemon serves, a private, non-recursive clone of SOURCE's mount
(`open_tree` with `OPEN_TREE_CLONE` and no `AT_RECURSIVE`) rooted at SOURCE,
and every backing call goes through its root. It makes the clone in a mount
namespace of its own, whose mounts it made private (`MS_REC | MS_PRIVATE`),
so no mount made outside reaches the clone on any kernel (russ, 2026-12-15,
"Clone in a private namespace"; `kernel_facts_clone_test`), finds SOURCE
again there by the path `/proc/self/fd` shows for the descriptor it opened,
and returns to the caller's namespace, root and working directory; failing
to return is the start's error, so dcfs never serves from the private
namespace (`HostMountsKept`). The clone is in no namespace anyone sees, so it
is not in `/proc/self/mountinfo`: the checks that read mountinfo
(`ForcedReadOnly`, `BackingStackDepth`) run on the descriptor opened on
SOURCE's own mount (`HeldSourceMount`), never on the clone. The start refuses
a SOURCE whose path names another directory, or another mount of it with
other per-mount flags (its whole `statvfs` `f_flag` differs), by then. The
other mount with the same flags that an idmapped bind of SOURCE over itself
is, made at that moment, is not told apart: a known, accepted race (russ,
2026-12-15: "Just let the race exist, but add a test to show that the race is
present"; `ACloneOfAnIdmappedBindOverTheSourceIsAccepted`).

**What the clone shows.** A mount below SOURCE is not in it, so its covered
directory is served as itself (the model's `cview`), and a file made through
the clone there lands in the covered directory (`kernel_facts_clone_test`, C8).
`rmdir`, `rename` and `unlink` of a name the host has a mount on fail with
`EBUSY`, because dcfs is back in the host's namespace when it makes them
(C6). The clone takes SOURCE's per-mount flags as they are when it is made
(C7): a later bind remount of that mount does not reach it, a remount of the
filesystem itself does, but for its access-time rule, which is the one mount's
(russ, 2026-12-15: "Accept and document"), and the
access-time policy (`Context::atime`) is read from the clone once, at the
start. The clone is another mount and does not keep SOURCE's own mount busy.
dcfs also holds a descriptor on SOURCE as opened in the caller's mount
namespace (russ, 2026-12-10: "Keep it. Hold a descriptor on the original
mount."), so unmounting SOURCE while dcfs runs still fails with `EBUSY`
(`fs/namespace.c:do_umount`, Linux v6.18), as the manual says, and the unmount
order above (children first, dcfs before the mounts it requires) still
guards the disk. The model checks it as `SourceBusyWhileServing`
(`MC_ident_mounts.cfg`; `known_bugs/ident_source_not_held` is the clone
alone).

**A second clone, for dcfs's own reads.** `CloneSourceToServe` makes another
such clone with `MOUNT_ATTR_NOATIME`, in the same private namespace. Through
it dcfs reads the target of each symlink that it caches, which no program
asked for (`ReadTarget`): a `readlinkat` moves the symlink's access time by
its mount's rule, and has no flag against that. It is a mount of its own, so
SOURCE and the first clone keep their flags, and a read-only SOURCE has it
too. A btrfs subvolume below SOURCE is a stub, with nothing read through it.
On NFS the server moves the time of a symlink that is read, whatever the
client's mount says (row F3147).

**A subvolume's identity** is derived from it and stored nowhere
(`DeriveSubvolumeIdentity`, `dcfs/subvolume.h`): nodeid 2^63 plus its tree id,
generation the XOR of the four little-endian 32-bit words of its uuid
(`BTRFS_IOC_GET_SUBVOL_INFO`), never 0 (0 maps to 1; russ, 2026-12-04, "Yes
to using the UUID hash"). A tree id of 2^62 or more is refused with
`ENOTSUP`, so that subvolume nodeids stay below 2^63 + 2^62, where a
snapshot's placeholder takes its own (below). A derived identity is the same
after a restart and after a cache wipe. It differs from the native
filesystem's on both numbers: btrfs's `getdents` gives the tree id as `d_ino`
and the root's `st_ino` is 256 (B2, `kernel_facts_btrfs_subvol_test`), dcfs
gives 2^63 plus the tree id for both. The cache still has a `refused` dentry
and a `subvolumes` row for each stub name (see the schema), which a request
that names the stub by its nodeid is answered from; the `stubs` table, its
counter `cache_state.last_stub_id` and the high-water mark `SetRefused` kept are gone,
with no migration: a cache of a schema before v0.3's starts fresh (`Migrate`,
with a WARNING).

**Attributes are live.** Writes inside a subvolume never pass through dcfs
(it refuses them; the administrator's bind of the subvolume carries them), so
the row's attributes, from the probe, would go stale. dcfs pins each subvolume
root it has looked up with a held `O_PATH` descriptor and answers GETATTR,
LOOKUP and the READDIRPLUS entry of the stub from a `statx` of it, with an
attribute timeout of 0 (`DirCacheFS::StubEntry`, `PinnedRootStat`; russ,
2026-12-15, "Yes. Option 2."; model `formal/subvol_pins.tla`: `AttrsLive`).
Before each reply its handle is reopened through the clone
(`CheckPinLive`), which reads no disk; a subvolume deleted or
replaced at its name is `ESTALE` and the name unknown (russ: "Check on each
stat, accept residue"). A pin outlives the kernel's nodeid and stays until dcfs
stops (russ, 2026-12-16: "Pin for dcfs's lifetime"), so that a stat after the
host evicted the root's inode reads nothing. It goes earlier when the check
finds it dead, when a request finds that its row is gone, and at a sync point
if it has no row and its subvolume is deleted (`DirCacheFS::SweepPins`). The
accepted residue: a pin of a deleted subvolume that no request touches stays
until one of these.
Calls on a pinned root are left out of the cost counter.

**The handle** of a stub at nodeid 2^63 + T decodes from T alone
(`FindSubvolume`): the btrfs handle of tree T's root (type `0x4d`,
objectid 256, generation 0), opened on the clone, then one `..`. It is
`ESTALE` when the subvolume is deleted (B7), and refused when the root is on
SOURCE's own device (SOURCE itself, or above it), when `..` is `ENOENT`
(outside the clone, B5) and when the parent is on another device (nested in
another subvolume): the `OnlySourceDecoded` check, which is dcfs's own because
`open_by_handle_at` on a clone opens a subvolume outside it. Any other
failure is returned as it is: it is no evidence that the subvolume is gone.
A subvolume whose root item an older kernel wrote has no uuid of its own:
btrfs draws a random one at each mount until it writes the item back, so its
handles are `ESTALE` after a remount, never another object's (russ,
2026-12-04, "Yes"; `formal/README.md`, `OldRootItems`).

**A snapshot's placeholder.** A snapshot of a subvolume that holds a nested
subvolume shows an empty directory, inode 2, where it was (B9; its handle
does not decode). dcfs serves it as a stub with a nodeid of its own from
2^63 + 2^62 up, from `cache_state.last_placeholder_id`, and a random
generation drawn with its row, so that a wiped cache does not make its handle
the other placeholder's. Its attributes are made as btrfs makes them at each
lookup (`fs/btrfs/inode.c:new_simple_dir`; `DirCacheFS::PlaceholderAttr`):
mode 0755, one link, owner and access time those of its parent as dcfs serves
them (an access time that is no time as replied), change and modification
time the time of the lookup, and no birth time, with no backing call. The
instance is kept while the kernel holds the nodeid, as btrfs keeps a held
one, and the entry timeout is 0, so each walk looks the name up again.
FUSE keeps an unused dentry with a zero timeout unless `delete_stale`, which
only virtiofs sets (`fs/fuse/dir.c:fuse_dentry_settime`), so a LOOKUP is the
only sign of a new walk, and the bounded gap is that a walk of a name the
kernel holds makes a new instance where btrfs finds the held one, so a held
descriptor then follows it (russ, 2026-12-16: "Maybe synthesize snapshot
placeholders from the parent in the same way btrfs does?").

**Refused inside, and `rmdir`.** Everything inside a stub is refused as
[Boundary stubs](#boundary-stubs) says (`ENOTSUP`, `EXDEV` for a rename of
the stub). `rmdir` of a stub is `EBUSY`, stricter than btrfs, where it
deletes an empty subvolume (B8, `kernel_facts_btrfs_subvol_test`).

**Creating and deleting a subvolume through dcfs** is not forwarded:
`BTRFS_IOC_SUBVOL_CREATE` and `BTRFS_IOC_SNAP_DESTROY` are not in the ioctls
dcfs forwards, so dcfs answers `ENOTTY` (russ, 2026-12-15, chose to forward
them; 2026-12-16: "Let's defer creating and deleting subvolumes to later";
row F1545). A subvolume made on the backing in a directory dcfs has not
listed is seen at the next probe (`ASubvolumeMadeWhileRunningIsSeen`); in a
directory it has listed, it is an out-of-band change, unseen until the cache
is wiped. One deleted on the backing is gone at the next stat.

### How kernel submount support would plug in (not built)

The kernel already supports FUSE submounts: an entry whose attributes carry
`FUSE_ATTR_SUBMOUNT` becomes the root of a separate superblock with its own
`st_dev`, so inode numbers no longer have to be unique across filesystems.
Today only virtiofs can use it (the connection must opt in with
`auto_submounts`); a `/dev/fuse` server would need an INIT-time opt-in.
With that, dcfs would, at a boundary, serve the child's subtree as another
filesystem's and set `FUSE_ATTR_SUBMOUNT` in the entry reply; each row, handle
and mount fd would then have to say which filesystem it is of again. The
comment at `LogRefusedBoundary()` in `backing.cc` marks the spot.

## The schema

`dcfs/schema.sql` is the full definition, of the version `kSchemaVersion`. All
tables are `STRICT`. `Migrate()` (`dcfs/migrate.cc`) creates a fresh database
in one transaction, keeps one of this version, and refuses a version newer than
the build's. An update keeps the cache from v0.3 on (russ, 2026-12-24: "Yes
after v0.3"): an older schema takes the steps from its version to the build's
(`kSchemaSteps`, one for each version), all in one transaction, so that a crash
leaves the old schema or the new one. `dcfs/released_schemas` has the schema of
each release, and `schema_steps_test` fails when `schema.sql` changes without a
step from the last. Of a cache from before v0.3 every table goes and the
database is created again for the source, in one transaction, with a
WARNING. Every fresh database, this one or the first mount's, has
`sync_owed` set, so the start syncs the backing once before it caches
anything (`InitRoot`): the backing may hold changes not yet durable that
no dirty row covers, as after a poisoned cache (`formal/durability.tla`'s
`UnsyncedIsDirty`). On NFS that is two `syncfs` (`formal/nfs_sync.tla`), as
the first may return 0 before the server has put a file on its disk. If the
server restarts between the two, neither waits for what the client then
writes again, and the start hears nothing if that fails: wrong times or a
wrong size of a file that was being written while dcfs started, until
something changes it. The history, for reading an old cache
(`kSchemaVersion` in `dcfs/migrate.h`): version 4 added the `stubs` table;
version 5 `cache_state.last_stub_id` (a stub's nodeid is never handed out
again) and the partial index `inodes_unlinked`; version 6 `dirty.atime_only`:
a row that stands for an access time only and does not drive sync points;
version 7 made an unknown birth time NULL in `inodes` and `stubs` (rebuilt
with nullable `btime_*`); version 8 replaced `stubs` with `subvolumes` (a
nodeid derived from the tree id, not handed out), `last_stub_id` with
`cache_state.last_placeholder_id`, and added `cache_state.sync_owed`;
version 9 added `cache_state.subvolume_rows_dropped`; version 10 the
`held_mounts` table; version 11 `dirty.seq`; version 12 the `held_inodes`
table; version 13 keyed `held_mounts` by the connection's number alone;
version 14 added `cache_state.mount_id` and `dirty.carried`; version 15
`dirty.reason`, `held_inodes.written` and `xattrs.recorded`; version 16
`dirty.needs`; version 17 removed the `filesystems` table and
`inodes.device_id`, and named `cache_state.source_device_id`
`source_identity`; version 18 gave it a leading byte for its kind. Later ones
are in `dcfs/migrate.h` alone.

### `cache_state`: one row of cache-wide state

| Column | Meaning |
|---|---|
| `id` | Always 1. |
| `schema_version` | The schema version (`kSchemaVersion` in `dcfs/migrate.h`). |
| `source_identity` | `SourceIdentity::Serialize()` of the source filesystem (its kind, then a UUID's bytes and a subvolume id), which every row and handle is of; written once at creation. |
| `clean_shutdown` | 1 after an orderly stop (its commits on the disk, no writer's row left; the backing is not synced and the dirty set stays); set to 0, durably, at every start. 0 at the next start means the last run crashed, or stopped with a file still open for writing or without being able to record the stop. |
| `boot_id` | `/proc/sys/kernel/random/boot_id` at the last start: a start whose boot id differs recovers the dirty set, and recovery logs whether the machine rebooted (a kernel crash or power loss) or only the daemon died. |
| `mount_id` | The unique mount id (`statx` `STATX_MNT_ID_UNIQUE`) of SOURCE's mount at the last start: the instance of the backing filesystem that run served. A start after a clean stop on the same boot over the same instance carries the dirty set as it is. |
| `source_id_map` | How the mount SOURCE was opened in mapped ids at the last start ('' if not at all): owners, groups, ACLs and file capabilities are cached as that mount shows them ("A SOURCE that maps ids otherwise", below). NULL where it is not known. |
| `sync_owed` | 1 in every fresh database: the start syncs the backing once before it caches anything, then clears it. |
| `made_on_boot` | The boot of the start that paid the sync, if SOURCE's filesystem can tell of a write that failed before that, and one may have; else, and from the first start on another boot on, NULL. A new cache knows nothing of such a write, and the kernel shows what it changed until the disk is read anew. So that start asks the filesystem ("A write that failed before the cache was made", below). If one may have failed, the first start on another boot, and each over another mount until then, forgets every listing, attribute and xattr (`ForgetAFreshCache`; `formal/writeback.tla`, `DoubtsFresh`). Every row stays, and with it what only the cache knows: nodeids, handles, a name's place in a listing, a directory's later access time, the dirty set. |
| `subvolume_rows_dropped` | How many `subvolumes` rows have been deleted (trigger `subvolumes_dropped`): the sweep of the stub pins (`DirCacheFS::SweepPins`) looks for a pin whose row went only once it has moved. |
| `last_placeholder_id` | The highest nodeid ever handed to a snapshot's placeholder of a nested subvolume (NULL before the first): the next one's is the one above, so none is handed out twice, even after one went ([Subvolumes and the clone of SOURCE](#subvolumes-and-the-clone-of-source)). A wipe resets it and a power loss may roll it back: the new row's random generation keeps an old handle of the nodeid stale. |

**A write that failed before the cache was made.** What a start that pays the
sync asks, and what it cannot find out (`AskForFailedWrites`;
all Linux v6.12, v6.18 and v7.3-rc7):

- *ext4* is asked. A file with no name, opened in the root, starts a journal
  handle: that fails with `EIO` or `EROFS` if the journal aborted or a block
  could not be written to its final place. Then the filesystem's count of errors
  (`/sys/fs/ext4/*/errors_count`) has to be 0. With a journal the count may come
  late, so a remount that changes nothing waits for it first; the file, held
  open over it, keeps that remount from making a read-only filesystem writable.
  A count stays until an `e2fsck`: it costs each new cache one cold start, and
  no later one. A sound ext4 may give no answer: with no free inode, over a
  SOURCE whose root is no directory or an immutable one, or if dcfs has no
  `/sys`. Then a WARNING says so, and the cache is kept: no sound one may start
  cold. Asking reads the disk, once for each new cache.
- *What ext4 does not tell.* The blocks of a file's data that it could not
  allocate ("This should not happen!! Data will be lost",
  `fs/ext4/inode.c:mpage_map_and_submit_extent`): the kernel shows a larger size
  than the disk has, and only its log says so. A flush of the disk's cache that
  failed, after which the disk works on: the journal looks at no result of
  `blkdev_issue_flush` (`fs/jbd2/commit.c:jbd2_journal_commit_transaction`,
  `fs/jbd2/checkpoint.c:jbd2_cleanup_journal_tail`), and without a journal one
  caller is told, once. And over a SOURCE that is mounted read-only, where no
  file can be made: a journal that aborted with nobody there to notice
  (`formal/limitations/writeback_new_cache_ext4_data.cfg`).
- *xfs and btrfs* stop when a write of metadata fails, which the start's sync is
  told of, but do not tell of a file's data. So they are asked of each regular
  file when it gets its row (`AskTheDisk`): beside the size that the kernel
  shows they have the disk's own, in xfs's `XFS_IOC_FSBULKSTAT_SINGLE`, and in
  the inode's item of btrfs's tree, with the times. The row of a file that
  differs, or that is not answered for, is made as after an `fsync` that failed:
  the first start on another boot reads the file again. A file that another
  program wrote just now differs too, and costs that one read. `st_blocks` is
  not compared: for an overwritten clone xfs counts in it the room that it
  reserves, with no failure at all, so a sound file would differ. Asking wakes
  no disk that making the row does not: the file is open, so xfs answers from
  memory, and btrfs reads the leaf of the tree that the file's xattrs were just
  looked for in. No cached answer waits for it. A file whose row an older dcfs
  made is not asked.
- *No cache is doubted whole* but ext4's: every sound one would start cold for a
  failure that hardly any has seen (russ, 2027-01-01: "No to slow starts"). Of a
  type that dcfs has no choices for it knows no way to ask
  (`formal/limitations/writeback_new_cache_generic.cfg`). An NFS client shows
  what the server has, but while it holds a write delegation of a file, the size
  of a write that the server refused
  (`NfsDelegationFactsTest.ARefusedWriteShowsUnderADelegation`; row F4197). Such
  a cache keeps a size that the disk has not until something changes the file
  (docs/limitations.md).

History: until version 8 this table had `last_stub_id`, the highest boundary
stub nodeid ever handed out ([Boundary stubs](#boundary-stubs)). A subvolume's
nodeid is derived from its tree id now, and needs no counter.

Access goes through typed accessors in `dcfs/migrate.h`.

### `inodes`: one row per backing object

| Column | Meaning |
|---|---|
| `id` | The FUSE node id. Never reused. |
| `backing_ino`, `backing_gen` | Backing identity; see [Identity model](#identity-model). |
| `fuse_gen` | The FUSE generation: random nonzero 32-bit; 0 for the root. |
| `handle_type`, `handle` | The backing file handle. |
| `attrs_valid` | 1: the attribute columns are current. 0: unknown; the values are a stale hint and are never served. |
| `mode`, `nlink`, `uid`, `gid`, `rdev`, `size`, `blocks`, `blksize` | From `statx`. |
| `atime_*`, `mtime_*`, `ctime_*` | Timestamps, seconds and nanoseconds. |
| `btime_*` | The birth time, seconds and nanoseconds; both NULL when the backing reported none (unknown), never one alone. |
| `xattrs_complete` | 1: every xattr name without a row in `xattrs` is absent. 0: such a name is unknown. |

Unique on `(backing_ino, backing_gen)`.

### `dentries`: directory entries with explicit states

| Column | Meaning |
|---|---|
| `parent` | The directory. Deleting it cascades to its entries. |
| `name` | The entry name (a blob; any bytes but `/` and NUL). |
| `state` | `present`, `absent`, `unknown` or `refused`. |
| `inode` | The child, if and only if `state` is `present`. |
| `d_ino`, `d_type` | Of a *listed* name, an `unknown` one whose directory was read: the inode number and the type (`S_IFMT`'s bits; NULL if it gave none) that `getdents64` gave. NULL of any other. |

- `present`: the name exists and is `inode`.
- `absent`: the name is known not to exist (a negative entry).
- `unknown`: nothing is known (for example, phase 1 of a mutation that is
  about to change it, or the object it named was invalidated). One with a
  `d_ino` is *listed*: the name exists, as its directory was read, and nobody
  has looked at the object. A plain `READDIR` gives it as it is; to everything
  else it is unknown, so it is probed. Whatever makes a name unknown takes the
  two columns away.
- `refused`: the name exists but is a btrfs subvolume (or a snapshot's
  placeholder of one) that dcfs will not cache behind. Never reported absent;
  served as its stub directory (its `subvolumes` row; see
  [Subvolumes and the clone of SOURCE](#subvolumes-and-the-clone-of-source)).
  Until version 8 a mount point was one too.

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
key columns), and `dentries_unknown (parent)`, of the unknown names with no
`d_ino`, answers "does this directory have an unknown name" without looking at
the other entries (`dentries_listed (parent)` has those with one, the listed
names). Without them SQLite used the primary key's index for
`parent = ?` and scanned and sorted every entry of the directory for each
page of 64 names, which made listing a directory of n names O(n^2): a
cached 10000-name listing took 0.7 s (optimized build; 2.4 s in the
unoptimized one) against 0.03-0.05 s on the backing filesystem, and now
takes about 0.08 s. `ListDir` and `ListUnknownRows` must keep the literal
`state = '...'` in their SQL or the planner will not use the indexes; the
unit tests count SQLite virtual-machine instructions per page for that
reason. A third, `dentries_refused (parent) WHERE state = 'refused'`, gives
`ListDir` the stubs it merges with the present names in rowid order.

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

A listing can be served from the cache only if the directory is complete,
and only up to its first `unknown` row: a listing must neither include nor
silently omit a name whose state is unknown.

### `subvolumes`

| Column | Meaning |
|---|---|
| `parent`, `name` | The `refused` dentry it stands for (its primary key). Deleting the parent cascades. |
| `id` | The stub's nodeid, negative as a SQLite integer: 2^63 plus the subvolume's tree id, derived and not handed out (not unique: a subvolume moved behind dcfs's back is at its old name until that is relisted); a placeholder's is its own, from 2^63 + 2^62 up (`cache_state.last_placeholder_id`). Indexed by `subvolumes_id`. |
| `fuse_gen` | Nonzero: derived from the subvolume's uuid; a placeholder's is random, drawn with its row. |
| `mode`, ..., `ctime_*` | The subvolume root's attributes from the last probe. A reply uses the pinned root's `statx` instead (a placeholder's are made as btrfs makes them), and a READDIR reads only the type here. |
| `btime_*` | Its birth time, both NULL when the backing reported none. |

A row exists while its dentry is `refused`, or `unknown` since it was
(`cache::SetRefused` writes both, and the triggers `dentries_unrefused` and
`dentries_refused_deleted` delete it when the dentry is recorded present or
absent, or deleted). See
[Subvolumes and the clone of SOURCE](#subvolumes-and-the-clone-of-source).

History: until version 8 this was the `stubs` table, whose `id` was handed out
from `cache_state.last_stub_id`, with a random `fuse_gen`, for a mount point
as well. See [Boundary stubs](#boundary-stubs).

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
change it). Only a full listing (`ReplaceXattrs`) makes the set
complete; only `MarkXattrsUnknown` and recovery make it incomplete.

### `dirty`: the durable dirty set

`inode` (primary key, no foreign key). Every inode whose cached
attributes, dentries (as a parent), symlink target or xattrs a mutation has
changed since the backing filesystem was last synced. See
[Crashes, power loss and recovery](#crashes-power-loss-and-recovery). No
foreign key, because a row may outlive its inode (recovery skips it) and
must not vanish with it.

`reason` (schema v15; before it `atime_only`, step 23.8, schema v6):
`atime` for a row that stands only for a regular file's access time, which
the backing filesystem changes on its own reads (see
[Access times](#access-times)): a last release's record that found the
file read or changed, or a late close's that did, and this run's last
release of a file kept for a dead connection; `store` for an unseen
store's (row F3014: a written hold's late close, or the last `FORGET` of a
written file whose row a sync point cleared); `mutation` otherwise, which
a mutation's phase 1 sets whatever it was. Recovery makes an `atime` row's
attributes unknown, a `store` row's attributes and `security.capability`
(`RecoverDirty`). Only `mutation` rows make a sync point run, and `atime`
rows once old. The row of a file kept for a dead connection makes none run
while the connection lives (row F3020): no sync point clears it, so one run
for it would wake the disk every expiry for nothing.

### `held_inodes`

`inode` (primary key, a foreign key to `inodes`, deleted with it),
`copied`, and a copy of the attribute columns. One row per regular file
dcfs holds a passthrough descriptor of, whose attributes are therefore
unknown on read, and per file kept for a dead connection: written by a
cold read-only open (with a copy of the attributes if they were current,
`copied` 1), by a last writer leaving a reader behind, at `DESTROY` for a
writer left, and by a start that finds a connection alive (no copy);
deleted by the last release's record or the late close. See
[Access times](#access-times).

### `held_mounts`

`connection` (primary key): the number of a FUSE connection of one of
this cache's runs (the minor of its mount's device, its directory's name
in fusectl), which may outlive its run while a program holds a file open
or mapped on the dead mount. A run adds its own once mounted, before it
serves; a row goes with its own run's clean stop, if the mount is gone by
then, when a start or a run finds its connection gone, when a start keeps
no file for it, and after a reboot. See "The dead connection" under
[Access times](#access-times).

### The notes of hidden names

NFS sources only (`dcfs/hidden_name_notes.h`; `formal/nfs_removal.tla`, rules 4,
5 and 13). `hidden_name_key` has the key of the names that dcfs gives to removed
files, never logged; `noted_directories` the directories where a run made one;
`taken_name` the name, if any, that a replacement took from its file and that
has to come back if the replacement did not happen; `late_objects` what the
server may still change for a killed run, until the machine boots. Nothing else
has any of it, so the cache is the source of truth for it, as it is for the
handles that NFS clients have (russ, 2026-12-28: "Just put it in the main db.
We're accepting being the source-of-truth for some things with NFS already (e.g.
handles), so there's no reason to make it separate."). So a start that makes a
cold cache in the place of one leaves these four tables (`kTablesOfNotes`), and
`docs/nfs-source.md` says what a deleted cache costs.

### Completeness flags, summarized

Both aggregate flags have exactly one meaning: **names without a row are
absent**. They are set only by a full listing (of a directory, or of an
inode's xattrs), and cleared only by something that may have added names
nobody knows about: an out-of-band change, recovery after a crash, or an
invalidation. A mutation never clears them; it marks only its own names
`unknown`.

## Population policy

**A request reads what it asks for, and no more** (russ, 2026-10-17, the
fetch-minimum rule above; 2026-12-28: "No, read only what was asked").

**Single-name resolve.** A lookup, or a change, of a name that the cache does
not know reads that name alone (`ResolveName`), whether or not a program has
listed the directory, and the cache keeps the answer, also that the name is
absent. So a lookup never waits for the rest of a big directory, and leaves the
directory's listing as incomplete as it was. The cost, which russ accepted:
another name of the directory, or its listing, may wake a disk that went to
sleep since (`formal/limitations/spinup_lookup_apart.cfg`). A failed mutation
(an `rmdir` that gets `ENOTEMPTY`, a `mkdir` that gets `EEXIST`) re-resolves its
names the same way.

**A listing reads one part of the directory.** While a directory's listing is
not complete, a request that has no name to give reads the next part of its
names (`PopulateDirectory`): one `getdents64` of 64 KiB, and one more if that
left room, which nearly always finds the end and reads no disk (not on NFS:
"What a listing asks the server for"). So a directory
of up to a thousand names or so is complete after its first request, and a
request for a larger one leaves the open directory and the names that it read
in memory for the next (`Context::interrupted_readings`). They stay when the
directory is closed, as nfsd opens it for each request, and go with the kernel's
last lookup of it. Nothing is read between two requests.

The names of a part get their rows in one transaction, with nothing probed: a
name that a lookup has read already keeps its row, if `getdents64` gives it the
inode number that the cache has (`RecordListedName`): the first `ls` after a
bind mount was made over a directory would else take what changed below the
mount for a change behind dcfs. If the directory's completeness was ever
cleared, all its names become unknown as the reading begins
(`ForgetPositiveDentries`): one of a part not yet read may be gone.
Each other name is listed: it has a row with the inode number and type that
`getdents64` gave. (One that may be dcfs's own or the NFS client's is unknown,
as only a probe tells whether a program may see it: `RowOf`, proved.) The
part that finds the end prunes the names that no
longer exist and marks the directory complete. From then on a lookup of a name
that does not exist is answered from the cache (a complete listing makes a
missing name absent: `CachedLookup` answers it negative, with no row).

The rows of a part are in the order of the inode numbers, which `readdir` keeps
and in which the names are probed. `getdents64` gives a large directory's names
by a hash, and an aged ext4 has their inodes all over the disk: of 100,000
files, cold, the head then goes 35 GiB where it went 2.8 TiB, with 2,762 moves
of over 1 MiB in place of 3,532; an aged xfs makes 216 in place of 331.
(Measured with the names of the whole directory sorted, not of each part.) A new
xfs and btrfs, whose inode numbers are the order of a tree and not of the disk,
gain nothing and lose nothing.

**A probe** of a name (`ProbeChild`) is `openat(dir_fd, name,
O_PATH | O_NOFOLLOW)`, `statx` (all basic attributes and the birth time),
`name_to_handle_at`, the generation, the symlink target and every
xattr, all through that one descriptor. It pins the inode, so its number
cannot be freed and recycled between the reads, and the statx, the handle
and the generation describe one object whatever their order; read by name
instead, a recycling after the statx would go unnoticed in either order
without a birth time (`formal/README.md`, "The order of the handle and the
generation").

**Readdir** needs the listing recorded, not merely read, because its offsets
are dentry rowids: `DirCacheFS::ListCached` has a part of an incomplete
directory read if the parts before have no name left for it. A plain `READDIR`
gives the listed names as they are, with no system call for any of them. While
the directory is being read again, after another program changed it, the names
of the parts to come are unknown: such a request stops before them, and the
next reads its part first (`NextStep`, proved), which lists them. To a
`READDIRPLUS` they are unknown names like the others, since it gives attributes.
The unknown names that a reply has room for it resolves (`ResolveNames`), at
most 16 (`kProbesOfOneRequest`) unless none of those is there any more: the
probes first, then one transaction for all of them, since each writes some ten
pages to the log. What can end a reply early (an interrupt, a name that cannot
be recorded) ends it before that name, never with an empty reply, which would
end the listing (`formal/listing.tla`). A name that it just found gone it leaves
out, recorded or not (the cache's disk may be full). It takes the reply's
entries from the cache right after the look for unknown names that vouches for
them, before any backing syscall ("." and "..", which may need `ParentOf` or an
attribute refresh, come after): a name made unknown in between would otherwise
be left out, since a listing skips every entry that is not present (the model's
finding `readdirplus_unlocked`). The listing statement is one join of the
dentries with the children's inode rows (`ListDir`), so a child whose
attributes are valid arrives with them (plain READDIR needs only the inode
number and type; READDIRPLUS the whole entry, through the same `FreshAttr` as
any other entry), and only a child with unknown attributes (or a stub) is read,
and refreshed, per entry afterwards. If that read fails, the entry has the
row's inode number and type and nodeid 0, as the backing's own `getdents64`
lists a name whose inode cannot be read (`fault_lookup_test`). If the read
finds the object gone, its row goes and the name is unknown: the reply ends
before it, or, if it would then be empty, is made again, with what the name
leads to now (`ListPlus`). The query reads only as many rows as the reply can
hold at its smallest entry (about 26 for a 4 KiB READDIRPLUS reply), not the
cache's usual 64, and goes on a batch at a time if more fit. Attributes are
therefore read at listing time: under cancellation or coroutines (Phase 22), a
mutation that interleaves during an earlier entry's refresh does not make a
later entry's attributes unknown before they are served. That is safe: the
kernel's `attr_version` discards stale READDIRPLUS attributes, and today dcfs
is single-threaded. The cost is counted, not timed: `ReaddirWorkTest`
(`dir_cache_fs_listing_test.cc`) bounds the SQLite steps of a warm listing of 100 and
of 1000 entries per entry (about 1.1 to 1.3 steps each, plain or plus), so a
listing's work is linear in its size; `readdir_boundary_test` checks that a
6000-entry listing returns every entry exactly once, and times nothing.

**A listing on a backing that fails** gives what the backing's own `getdents64`
gives: every name, or those before the error and then the error
(`fault_lookup_test`, on ext4, xfs and btrfs). `getdents64` reads no inode, and
a disk with an error may take seconds for each failure. So after the first read
that fails for it (a probe, the directory's names, an entry's attributes) an
open directory asks for no inode until it is closed
(`OpenDirectory::read_failed`): `ReadNamesAlone` reads the names to their end
or to the error, each has a row, an unknown one if it had none, so that it has
an offset, and `ListAlone` gives those of the reading. A name that the cache
does not know goes out with the reading's inode number and type and nodeid 0;
the kernel looks it up when it is used, and that alone fails. A listing from
offset 0 reads the names again, as `rewinddir` does. The access time of its
replies asks for the directory's attributes no more either
(`OpenDirectory::stamp_failed`): if the cache does not know them, no time is
recorded, where natively the inode in memory takes it. What was probed before
the failure is recorded, and the other names stay unknown: a
lookup fails for its own name only (`formal/listing.tla`, rule 5).

**What still touches the backing filesystem** when the cache is warm:
opening a file (contents go through passthrough), any mutation, `statfs`
(answered with `fstatfs` on the mount fd; normally served from the
superblock in memory), `fsync`, attribute refreshes of entries left
unknown, and, by design, nothing else.

## The write-through protocol

<!-- rules: write-through-phases -->

## Crashes, power loss and recovery

### A daemon crash

<!-- rules: daemon-crash-safe -->

### A power loss or kernel crash

<!-- rules: power-loss-recovery -->

### Recovery rebuilds state

<!-- rules: recovery-rebuilds-state -->

### Sync points

<!-- rules: sync-points -->

### Why not `synchronous=FULL` everywhere

- **It does not fix "ahead".** Making every commit durable does nothing
  about a backing change that was lost after dcfs recorded it. That needs
  the backing change to be durable before the record is, which per
  mutation means an fsync of the backing directory: roughly
  10 to 30 ms per operation on spinning disks. The dirty set gets the same
  guarantee from sync points that wait for the kernel's own writeback.
- **It costs the read path.** Every fill (populating a directory, caching
  a negative lookup, refreshing attributes) commits; with `FULL` each would
  pay a flush.
- **It costs mutations several times over.** A mkdir commits twice (phase 1
  and phase 3's one transaction), an open's create three times (with its
  writable open's phase 1); only phase 1 needs to be durable.

Measured during development, in QEMU on a virtual disk: about 3.3 ms per
create with the fast path, against 9.4 ms when every phase 1 flushed. For real
devices the race audit estimated one WAL flush at 20 to 60 microseconds on an
SSD with power-loss protection, 0.2 to 2 ms on a consumer NVMe drive without
it, and 1 to 5 ms on a SATA SSD; an untar-like workload issues two to four
phase-1 commits per file.

### A SOURCE that maps ids otherwise

An idmapped mount changes the ids its callers see: the owner and group of a
stat, the ids in a POSIX ACL and the root id in `security.capability`. dcfs
caches them as SOURCE's mount shows them, so they are true of that mapping
only, and the next start may find SOURCE on a mount with another. `StartRun`
compares the two (`ForgetOwnersMappedOtherwise`, `dcfs/backing.cc`) and, where
they differ, makes every attribute and every xattr value unknown; names,
listings, targets, absent xattrs, the dirty set and the access times dcfs
stamped itself stay. Linux 6.15 and later show a mount's mapping
(`STATMOUNT_MNT_UIDMAP`). Before that only the same mount on the same boot is
known to map alike, because nobody can change the mapping of an attached mount.
v0.3.0 recorded no mapping and kept the owners over a change of it, so even the
same mount does not vouch for its cache: the column is NULL there, and the first
start forgets them. The start makes it NULL in the transaction that forgets the
owners, and records its own mapping with the boot id, so a start cut short
leaves the next one to forget them again.

### What the clean-shutdown flag adds

`StartRun` writes `clean_shutdown = 0`, the boot id and the unique mount id
of SOURCE's mount durably before the first request; `FinishRun` writes 1
durably, with no sync of the backing (russ, 2026-12-22: "One thing we should
optimize around here is avoiding spinups during shutdown. Because the shutdown
may be an emergency one due to a power outage, and spinning up is a large power
draw."), unless a writer's hold outlives the stop (a writable open outstanding
at shutdown, possible after a lazy unmount, leaves it 0). The flag now means
the stop was orderly, not that the dirty set is empty ("we're allowed to have
dirty sets that live indefinitely"). A start after a clean stop on the same
boot over the same instance, with no dead connection alive, carries the dirty
set as it is and makes no request to the backing device: the cache matches
what that instance shows, as if dcfs had never stopped. Any other start
recovers it: a 0 flag, a new boot id, a new mount id (the backing was
mounted again, perhaps after it failed and lost what the rows stand for),
or a dead connection (russ, 2026-12-22: "Ok to your option 2
recommendation", then with no sync at the start: `formal/dcfs_steps.tla`,
`StartTrusts`; `known_bugs/start_trusts_new_instance` and
`start_trusts_after_reboot`).

A crash of the daemon alone, on the same boot over the same instance with
no dead connection alive, recovers only the rows the crashed run touched.
A row carried from an orderly stop is marked so (`dirty.carried`), and the
phase 1 that marks its inode again clears the mark in its own commit,
before the backing changes; a row still marked after the crash is what the
orderly stop left, and so is its object, so the start carries it once more
(`formal/dcfs_steps.tla`, `CarriedAcross`). So a crash of a run that wrote
nothing reads nothing from the disk (the ratchet's
`start-recovery-carried` window). A row the crashed run did touch may not
be trusted, though phase 1 made unknown all its mutations could change: a
file it had open for writing may have been written on through the dead
mount after the crash, unseen (`known_bugs/carry_touched_row`,
`known_bugs/crash_rows_carried`).

### What a first find costs with a mountpoint name

Without a name in `mountpoints` a first find leaves nothing dirty. With
one, each object that it records is marked dirty (`FirstRecordNeeds`; the
the manual says why), so the find is paid for twice more: at the sync point
after it, and at any start that recovers the marks. Counted in guests after a
find of 2,000 files, which leaves 2,021 marks:

| Backing | The sync point | The marks after it |
|---|---|---|
| xfs | an `fsync` of each object: 2,021, with 2,002 flushes of the disk, and as many commits of the cache | cleared |
| btrfs | 2,000 calls that together are one commit: 2 flushes | cleared |
| ext4 with a journal | one `syncfs`, and no flush, as nothing was dirty | stay |

On ext4 a mark goes only when a later change through dcfs has been committed:
that commit proves the ones before it, and a find makes none. On ext4 without a
journal, and on a filesystem dcfs has no choices for, no sync point before the
next boot clears such a mark.

A start reads again what is still marked, unless it trusts the last run: any
other boot, and any other mount of SOURCE, makes it recover, not a power loss
alone, and after a crash of the daemon it recovers what that run marked
(`StartRun`). It clears no mark, and what an earlier run left makes no sync
point run (`SetDriving`). So the marks that outlived the find's own sync point
are read again at each boot, until something is changed through dcfs: always on
ext4, and on xfs and btrfs if a reboot came before that sync point.

**Such a start reads in the order of the backing's inode numbers**
(`OrderByPlace`), first the rows that a change marked and then those of an
access time alone. The ids of the cache are in the order in which the names were
found, which on a disk is no order of the inodes. Read requests of a start after
a find of 100,000 files in 1,000 directories, which begin more than 1 MiB from
the end of the one before, with the files made directory by directory, and with
them made in all directories in turn:

| Backing | In the order of the ids | In that of the inode numbers |
|---|---|---|
| ext4 | 835, 1,038 | 21, 21 |
| xfs | 2,044, 3,824 | 93, 96 |
| btrfs | 599, 1,882 | 471, 473 |

It reads as many bytes in both orders. The order is for the disk alone: where an
inode number says nothing of the place, it is as good as any other, and nothing
rests on it.

## Concurrency, today and with coroutines

### Today

dcfs serves one request at a time on one thread, in its own loop
(`SessionLoop`, `dcfs/session_loop.h`), which reads `/dev/fuse` itself,
answers `INIT` and `DESTROY`, and hands every other message to
`FuseDispatch`. `DirCacheFS::Init` leaves out `FUSE_OVER_IO_URING`: its
INIT reply never asks for it (`ChooseInit`), so the kernel sends no
requests over io_uring, which would be served from one thread per CPU,
against state that has no locking. dcfs does not request
`FUSE_PARALLEL_DIROPS`, so the kernel also serializes lookups and
readdirs per directory, except a lookup that revalidates a positive cached
entry (row F1076).

Within one thread, nothing can interleave with a request, so today every
request sees the cache in a consistent state between its own steps. dcfs
starts no other thread: what a dead connection of an earlier run needs is
looked at between requests, on the same thread ("The dead connection",
under "Access times").

That one thread also makes dcfs's forks, so none can fall inside a read of
`/dev/fuse`. With a second thread, or io_uring, one could: the kernel does
not pin the reader's page against the copy-on-write of a fork, and the
request it was copying is lost (`fs/fuse/dev.c:fuse_copy_fill`; Read, not
pinned: that request's caller waits for ever) or arrives with wrong bytes
(seen in a stress run of fusewire on Linux 6.18.44). Then the buffers that
requests are read into have to be in a shared mapping, or left out of the
fork with `MADV_DONTFORK` (row F3117).

<!-- rules: no-interim-compromises -->

### A backing filesystem that is frozen or stalled

One thread means one request at a time, so a request blocked in a backing
syscall blocks the daemon, and with it every request behind it, a read of
cached state included. `guest/fault_freeze_test.cc` measures it with FIFREEZE,
on ext4, xfs and btrfs alike:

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
  cache: the next start recovers them (`fault_power_kill_test`).
- **A sync point** during a freeze does not block: a sync of a frozen
  filesystem returns at once (everything was flushed by the freeze), and dcfs
  makes no change of its own, which would wait for the thaw. On ext4 the rows go
  with the first change after it (`frozen_sync_test`). **Shutdown** by `SIGTERM`
  with nothing held completes within a moment, with no sync of the backing, and
  is recorded as clean. With a mutation held the signal waits behind it; after
  the thaw the mutation completes. The shutdown is clean if the client's
  `RELEASE` of the created file came before the loop ended; if not, the file is
  a writer left at `DESTROY`, whose row the stop keeps, so the shutdown is not
  clean (see [Access times](#access-times)).

For the cancellation phase (22): an interruption point is before a backing
syscall, so a request held inside one cannot be interrupted, and with one
thread the whole daemon is held with it. Only running requests on more
threads (coroutines with a thread per queue) would let the rest of the
filesystem go on, and then only for requests that touch no inode the held
one has unknown.

### Rules that hold now so that coroutines need no redesign

<!-- rules: coroutine-ready-rules -->

## Cancellation

<!-- rules: design-cancellation -->

## Writable opens and file contents

### One backing file per inode

`Open` and `Create` reopen the object by handle and register the
descriptor with the kernel for passthrough (`FUSE_DEV_IOC_BACKING_OPEN` on
the session's device, `PassthroughRegistrar::Register`). The
kernel refuses a second, different backing file for one inode (`EBUSY` in
`fuse_inode_uncached_io_start`), and every registration
creates a new kernel-side backing object even for the same descriptor. So
dcfs keeps one `BackingFile` per inode, shared by every open of it,
registered once, and opened `O_RDONLY` whatever the opens ask. An open file
that may write keeps a program from starting from the backing's own path
(`ETXTBSY`: include/linux/fs.h:get_write_access, Linux v7.3-rc7), as natively
only a program that has the file open for writing does (F3096). The kernel opens
its own backing file for each passthrough open with that open's flags, from the
registered file's path, so a read-only registration carries writes.

dcfs keeps a write descriptor beside it (`BackingFile::write_fd`), until the
last writable open's RELEASE, only where it must
(`DirCacheFS::KeepsWriteFd`):

- without passthrough, for the writes dcfs makes itself. RELEASE is
  asynchronous, so there a program just written may be refused with `ETXTBSY`
  for a moment after its writer's close(2) has returned;
- where a write's error may be told at the close
  (`BackingFilesystem::flushes_at_close`: NFS, and any filesystem dcfs has no
  choices of its own for), for `Flush` to close and hear it. If another
  descriptor that may write is closed beside it, the error that close is told is
  recorded for the writers', as nobody else would hear it. NFS has no flag that
  could refuse a later open (`BackingFilesystem::has_inode_flags`), so there no
  other is opened: its close would wait until the server has the writers' data
  (fs/nfs/nfs4file.c:nfs4_file_flush).

Elsewhere the kernel's own open files alone say who writes, and they go before
a writer's close(2) returns (fs/fuse/file.c:fuse_prepare_release). There
`fallocate` and `copy_file_range`, which passthrough does not carry, open a
write descriptor for the one call and close it before the reply. If the file was
made append-only since it was opened, that open is refused for a copy, which the
kernel then makes itself (dcfs answers `EOPNOTSUPP`).

Passthrough is granted per backing file. The kernel refuses it when the
backing filesystem's stack depth is at or above the connection's
`max_stack_depth`, with `ELOOP` from `fuse_backing_open`
(fs/fuse/backing.c:fuse_backing_open, Linux v7.3-rc7).

### The stack depth dcfs declares

At INIT dcfs declares its backing filesystem's own stack depth as
`max_backing_stack_depth`; its INIT reply (`ChooseInit`) sends one more as
`max_stack_depth` (as libfuse's did, lib/fuse_lowlevel.c:_do_init, libfuse
3.18.2), which is also the depth of
dcfs's own superblock (fs/fuse/inode.c:process_init_reply, Linux v7.3-rc7).
There is no setting: dcfs works the depth out at startup
(`BackingStackDepth` in `dcfs/mounts_below.h`), from the mount its SOURCE
directory is on in `/proc/self/mountinfo`. overlayfs is one above the
deepest of its upper, lower and data layers
(fs/overlayfs/super.c:ovl_fill_super_creds and ovl_get_lowerstack), read
back from its mount options (fs/overlayfs/params.c:ovl_show_options) and
followed recursively; ecryptfs is one above its lower directory, the mount's
source (fs/ecryptfs/main.c:ecryptfs_get_tree); a FUSE filesystem (`fuse`,
`fuseblk`, `fuse.<subtype>`, `virtiofs`) is at the depth its daemon declared,
which nothing shows. Every other filesystem is at 0 except proc,
binfmt_misc and hugetlbfs, which pin their depth to the kernel's limit so
that nothing stacks on them (fs/proc/root.c:proc_fill_super,
fs/binfmt_misc.c:bm_fill_super, fs/hugetlbfs/inode.c:hugetlbfs_fill_super;
all Linux v7.3-rc7); none of the three has file handles, which dcfs's
backing needs, and overlayfs and ecryptfs refuse them as layers, so dcfs
never meets them. dcfs reads through a non-recursive clone of SOURCE's
mount (`dcfs/clone_source.h`), which holds no mount below SOURCE, and opens
every backing file by handle on that one filesystem, so its depth is every
backing file's.

- Over ext4, xfs or btrfs dcfs declares 0 and is itself at depth 1, so an
  overlayfs can take a directory of dcfs as its upper or lower layer
  (Docker's overlay storage on dcfs;
  `test/qemu/guest/overlay_over_dcfs_test.cc`). A passthrough FUSE
  filesystem above dcfs (mergerfs) is no longer refused by depth either, by
  the same kernel check; no test covers that yet.
- Over an overlayfs on a disk (depth 1) dcfs declares 1 and its files get
  passthrough (`test/qemu/guest/stacked_backing_test.cc`).
- dcfs never compares the depth with the kernel's limit
  (`FILESYSTEM_MAX_STACK_DEPTH`, 2;
  [reuse the paths you
  have](https://github.com/eatnumber1/bedrock/blob/main/docs/rules/design/reuse-existing-paths.md)). Over an overlayfs
  over an overlayfs (depth 2) it declares 2; the kernel takes no
  `max_stack_depth` over its limit and leaves passthrough off, silently, so
  every registration fails with `EPERM` (fuse_backing_open again; dcfs holds
  `CAP_SYS_ADMIN`, so `EPERM` means passthrough is off). dcfs logs that
  once, asks no more for the connection, and serves the files itself, as
  below. It registers through its own ioctl, not libfuse's
  `fuse_passthrough_open`, which logs every refusal as an error.
- A layer whose depth dcfs cannot learn makes the depth a lower bound: a FUSE
  filesystem's (its daemon chose it at INIT, and nothing shows it), and a
  layer path that is relative, no longer resolves, or resolves to a mount
  that hides it (an overlayfs mounted over its own lower directory). dcfs
  then declares at least `FUSE_BACKING_STACKED_OVER` (1), its declaration
  before it worked the depth out; a file the kernel then refuses with
  `ELOOP` is served by dcfs, each file asked for on its own, and the first
  refusal logged once.
  An upper directory with a backslash in its path is such a layer too: the
  options show a path as its mounter wrote it, with escapes, or as the kernel
  names it, without, and not which.
  The probe F169 describes for a FUSE filesystem's depth (a throwaway FUSE
  connection declaring 1, then 2, and registering one of its files) is not
  built.
- A layer that was given as a descriptor of a detached mount (on Linux v6.18 and
  v7.3, not v6.12; fs/overlayfs/params.c:ovl_parse_layer) is shown by its path
  in that mount, "/" for its root, and dcfs takes that for a path of its own
  mount namespace. The depth is then wrong and dcfs does not know it. Nothing in
  the text tells such a layer from another. Where dcfs declares 1 and the depth
  is 2, the kernel refuses each file with `ELOOP`, as above.

Any declaration is safe: a wrong one only costs passthrough or the stacking
of something on dcfs, never a result (`test/qemu/guest/stacked_backing_test.cc`
compares each case with the backing). Where the kernel refuses
passthrough, `Read` and `Write` serve the data through that shared descriptor
(a write through `BackingFile::WriteFd`), except a request whose flags carry
`O_DIRECT` or `O_NOATIME`: `DirCacheFS::IoFd` serves it through a descriptor of
the open's own, reopened with those flags, because the backing treats I/O by
the flags of the descriptor it goes through
(`docs/plan/notes/per-open-flags.md`; pinned by
`test/qemu/guest/per_open_flags_test.cc:PerOpenFlagsTest`).
That fallback is the supported path for those files, not a stopgap, and it
needs its own tests and model coverage.

#### Hints to read ahead

A program's `posix_fadvise(POSIX_FADV_WILLNEED)` or `readahead(2)` on a
passthrough file does not reach the backing by itself. The kernel reads ahead
into the mount's own page cache, which no read of a passthrough file uses, and
sends dcfs a READ for it (mm/fadvise.c:generic_fadvise,
fs/fuse/file.c:fuse_readahead, Linux v7.3; entry 11 of
`docs/plan/notes/kernel-patches.md`). `DirCacheFS::Read` gives the backing file
the same hint for the same bytes (`ReadAhead` in `dcfs/backing.h`) and answers
with an error. The program is not told of the error: its call has returned. The
pages of the mount's cache are left not up to date, so nothing reads them as
data. A short answer would be wrong: the kernel takes it for the end of the file
(`fuse_short_read`).

A READ does not say whether a program waits for it. On a file with passthrough
none does: reads, splices and mappings go to the backing file
(`fuse_file_read_iter`, `fuse_splice_read`, `fuse_file_mmap`), and the kernel
lets no open without passthrough join one with it (both pinned by
`test/qemu/guest/kernel_facts_passthrough_rights_test.cc:PassthroughRightsFactsTest`).
A READ of any other file is answered with its data.

The backing then has the same pages cached as after a hint of its own, and the
file's access time stays (`test/qemu/guest/per_open_flags_test.cc:PerOpenFlagsTest`).
What is not as on the backing:

- dcfs does not wait for the data, but its one thread may wait for the file
  system's metadata that says where the data is, or for room in the disk's
  queue, as the program itself would natively.
- The kernel cuts a hint to the mount's readahead window, 128 KiB by default,
  before dcfs sees it, where the backing's own limit may be larger (row F3267).
- A second hint for the same bytes does nothing while the mount's cache still
  has their pages, though the backing may have dropped its own.
- The other advices (`POSIX_FADV_SEQUENTIAL`, `RANDOM`, `DONTNEED`, `NOREUSE`)
  send no request, so dcfs cannot pass them on.

#### A count short of what was asked

What the kernel makes of a count depends on who asked (`FileIo` in
`dcfs/backing.h`; fs/fuse/file.c, Linux v7.3-rc7):

- *A WRITE of a write(2)* is one pwritev2(2), whose count goes back as it is.
  The kernel ends the write(2) at a short count and returns the bytes written so
  far (`fuse_perform_write`), and the error that cut it short is the next
  write's, as natively. Asking again for the rest would answer with that error
  and never tell the bytes that are in the file: an appending program that tries
  again has them twice (row F3101).
- *A WRITE of a mapping's pages* (`FUSE_WRITE_CACHE`) is all of it or the error:
  the kernel looks at the error alone, not at the count (`fuse_writepage_end`),
  so after a short one msync(2) would say that the data is there. It comes with
  no flags of the file (`fuse_writepage_args_setup`, on zeroed memory), so it
  never goes through an `O_DIRECT` descriptor and needs no aligned buffer.
- *A READ* is read up to the end of the file, or the error: the kernel takes a
  short answer for the end of the file and shows the file that short
  (`fuse_short_read`). A program still gets the good bytes before a bad block:
  after a failed readahead the kernel asks for each page alone.
- *Direct I/O* is one call either way, through a buffer aligned for any block
  device, so that the backing's own rules judge the offset and the length as
  they would the program's (EINVAL on ext4 and xfs,
  fs/iomap/direct-io.c:iomap_dio_bio_iter; buffered on btrfs,
  fs/btrfs/direct-io.c:check_direct_IO; pinned by
  `test/qemu/guest/kernel_facts_passthrough_test.cc:ODirectPassthroughTest`). A second call
  would be at an offset that is not aligned.

`FUSE_ATOMIC_O_TRUNC` is turned off, so an `O_TRUNC` open arrives as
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
  descriptor, which costs no reopen and no disk access, and record nothing
  (`ReadAttrsFromFd`): a record would only store values marked
  unknown, which nothing reads as current, at the price of a write
  transaction per GETATTR (`formal/dcfs_atime.tla`, "Writable opens");
- phase 3 of a SETATTR, FALLOCATE or COPY_FILE_RANGE of it whose phase 1
  forgot no side-effect xattr for it to read back (a change of times; or
  a size change, fallocate or copy, whose `security.capability` is never
  recorded while the file's written hold stands) records
  nothing and begins no transaction, for the same reason
  (`DirCacheFS::AttrChangePhase3`; `formal/dcfs_atime.tla`:
  `FSetRecordsNothing`: skipping only leaves records unknown, so no
  version of the skip is unsafe and it has no known bug);
- replies carry an attribute timeout of 0, so the kernel asks again each
  time rather than caching values that writes through a shared mapping
  would not invalidate;
- the inode stays in the dirty set across sync points until the first
  sync point that begins after that last release.

`Flush` and `Fsync` record nothing: what they would record is stored
unknown and read by nothing, since every reply reads the descriptor. The
last writable `Release` reads the attributes only for the row's lifetime
(a last link gone), records nothing, and reads no `security.capability`:
nothing records either while the written hold stands. The attributes
stay unknown after it too, until the kernel's last `FORGET` of the
file, since a `MAP_SHARED` mapping may outlive the open and store
unseen (plan step 26.40b: see
[mmap after close](#mmap-after-close-held-fd-workaround)). A crash while
the file is open leaves its attributes unknown, never the pre-write size
and mtime marked current.

The last writable `Release` first tells the fill guards the writes are over
(`DirCacheFS::EndWriting`: `EndWrites` touches the inode, and it
leaves `open_for_write` in the same synchronous step), and only then
reads the attributes. A fill that read them while the file was open
can then not record them over the release's fresher ones, and a sync point
whose sync of the file began before the last writes keeps the dirty row (see
[Sync points](#sync-points)). A writable `Create` runs `BeginWriting` as
`Open` does, right after registering its `BackingFile` and before the
reply: the new row is dirty from phase 3's `MarkDirty`, which no guard
sees, so a sync point while the create waits on a later syscall could clear
it, and the writes after the reply would have no dirty row.

### Access times

(Step 23.8; the decision and the alternatives considered are in
`docs/plan/notes/atime-alternatives-2026-10-08.md`.)

**Regular files: unknown on read.** Reads go through passthrough, so dcfs
never sees them, and the backing filesystem stamps the access time itself,
by its mount's rule and the file's own flags (`FS_NOATIME_FL`; the kernel
opens a passthrough open's backing file with the open's own flags, so
`O_NOATIME` holds too). dcfs predicts nothing, and records nothing of a
file's attributes while it holds the file (russ, 2026-12-19, row F1630:
"Yes" to unknown on read; `formal/dcfs_atime.tla`, `formal/dcfs.tla`'s
`HeldUnknown`). While a file is held (dcfs holds the shared backing
descriptor of its passthrough opens, `Context::open_files`), its attributes
are unknown, and every attribute reply (`GETATTR`, `LOOKUP`, the type check
of an open: `DirCacheFS::FreshAttr`) is a `statx` of that descriptor,
recorded nothing (`ReadAttrsFromFd`). A `FLUSH` records nothing. The last
`RELEASE` records them (`FillReleasedAttrs`). A file written in this run is
kept unknown until its last `FORGET` as well (see below), and read through
the `O_PATH` descriptor it keeps until then. It costs one `statx` per
attribute reply while held and one per last `RELEASE`, no transaction for
a reply, and one write transaction per cold read-only open and per last
`RELEASE`. The `statx` is always current, and needs no disk access:

- an open file pins its dentry and inode (reference counts, not an LRU), so
  the inode cannot be evicted under memory pressure, and ext4, xfs and btrfs
  answer `getattr` from the in-core inode, where `touch_atime` put the read's
  access time;
- every access-time update of a regular file goes through an open file
  description (the read family, `mmap` at map time, `splice`, `sendfile`,
  `copy_file_range`, `execve`, nfsd, io_uring), so there is always a held
  descriptor to ask, and after the last `RELEASE` no read can come until the
  next open: the release's record is the truth until then;
- FUSE passthrough reads and mmaps call `fuse_invalidate_atime`, so the
  kernel drops its cached access time and the next `stat` reaches dcfs
  (fusewire's `kernel_facts_fusectl_test`, its
  `fuse_invalidate_atime` case).

The protocol around it, for the crash cases (the model's "Access times of a
file", `formal/dcfs.tla`):

- A cold read-only open, before the reply from which on the kernel may
  read, makes the attributes unknown and writes the file's `held_inodes`
  row, with a copy of the attributes if they were current, in one write
  transaction at normal durability (`cache::HoldInode`;
  `dcfs_atime.tla`'s `OpenMarkCode`). It marks nothing dirty and takes no
  `statx` of its own. A writable open writes no such row (its mutation's
  dirty row stands for the hold) and forgets the copy if the file is held
  already (`cache::BeginWrites`; `FOpenW`); its last writer leaving while
  a read-only open keeps the file held writes the row, with no copy
  (`cache::MarkHeld`; `WriterLeavesMark`), and an open that joins a hold
  with no row writes it. A removed object has no row, so its read-only
  hold has none either; if it gets a name again (a link of an
  `O_TMPFILE` file) while held, its row comes back with its hold's
  (`cache::ReinstateInode`). The model's F has no names, so it has no
  such step.
- While the file is held, every record of its attributes, by a
  population's probe or a mutation's phase 3, keeps them unknown
  (`UpdateAttr`, `UpsertInode`, `WriteAttrs`: `MayStoreUnseen` covers
  `Context::open_files`; `FAttrs`), and a sync point clears its dirty row
  like any other: there is nothing current in it to be behind the backing.
- The backing filesystem writes the access time back lazily, and only a
  sync makes it durable. So the last `RELEASE`'s record (`HeldFill`),
  in one transaction that also deletes the `held_inodes` row, records the
  attributes its `statx` read (unknown if a mutation of the file began or
  ended since its snapshot or is in flight, if a time is no time, or if
  the file has no link left or was written in this run). If they are
  exactly what the cold open copied (`ReleaseClean`: nothing read or
  changed the file while it was held, as for an open that reads nothing,
  `lsattr`'s), that is all: the row is what it was, durable or dirty for
  its own reason. Otherwise it marks the row
  dirty with the reason `atime` (a mutation's row stays one) and
  touches the inode's fill guard, so that a sync point that began before
  keeps the row and a mutation in flight does not record attributes read
  before these reads. A power loss that keeps the record and loses the
  backing filesystem's write-back then finds the row dirty, and recovery
  forgets it: the cache is never ahead. A failed `statx` ends the hold the
  same way, with the attributes unknown. A release that leaves another
  open only drops its count. The last writer's own release, when no
  read-only open joined the hold (no `held_inodes` row), makes no such
  record: its row is a mutation's, dirty since `BeginWriting` and kept by
  every sync point while the file was open for writing
  (`SyncKeepsWriting`), `EndWriting` has just touched the guard, the
  attributes stay unknown until the last `FORGET`, and there is no row to
  delete, so the record's transaction would change nothing
  (`HeldFillMarkCode` on a row already a mutation's).
- An `atime` row does not make a sync point run (see there) until it
  is older than the kernel's dirtytime expiry
  (`/proc/sys/vm/dirtytime_expire_seconds`, read at startup and on each
  change, 12 hours by default: `Context::dirty.atime_since`,
  `WritebackSettings::atime_expiry`), by which time the kernel writes access
  times back anyway.
- Recovery after a crash makes an `atime` row's attributes unknown and
  nothing else: its names, xattrs, symlink target and the listing it is in
  stay, and the start does not probe it (`RowsToRecover::accessed`). A
  read-mostly workload thus costs, after a crash, one `statx` per file read
  since the last sync point, at the start.
- At `DESTROY` with files still open (a `SIGTERM`, a lazy unmount), the
  kernel sends no more requests: each such file's attributes stay unknown
  and it keeps its `held_inodes` row, for the next start. A file still
  open for writing has its writes ended for this run (`EndWriting`; no
  phase 1) and gets a `held_inodes` row with no copy beside its mutation's
  dirty row, durably unless that row is known durable already
  (`DirCacheFS::KeepHolds`; `dcfs_steps.tla`'s `DestroyWriting`). A row
  that has both a `held_inodes` row and a mutation's mark (a writer left,
  or a reader whose file a mutation marked: `ListHeldMutationRows`;
  `StopKeepsF`) keeps the stop from being clean, and the next
  start forgets the file's attributes and xattrs (`RecoverDirty`): the dead
  mount may still write it (`DeadConnectionTest.TheStopKeepsAWritersRow`,
  `destroy_open_file_test`'s `TheShutdownWithAWriterLeftIsNotClean`). A
  writer whose `held_inodes` row cannot be written keeps the stop from
  being clean all the same (`Context::unmarked_holds`;
  `//tools/parser_proof:finish_run`). Passthrough reads and writes
  go on without the daemon: the FUSE write path checks no connection
  (`fs/fuse/file.c:fuse_file_write_iter`,
  `fs/fuse/passthrough.c:fuse_passthrough_write_iter`, Linux v6.18 and
  v7.3-rc7), and a write's `file_remove_privs` of the FUSE file reads the
  capability through the dead mount, gets `ENOTCONN`, counts it as none
  (`security/commoncap.c:cap_inode_need_killpriv`), and lets the backing
  filesystem remove it alone; a setuid bit a caller without
  `CAP_FSETID` must clear is a `SETATTR` the dead mount refuses, so that
  write fails with `ENOTCONN` (`kernel_facts_dead_mount_test`,
  `DeadMountFactsTest`). A read the kernel still makes after that moves the
  access time on the backing alone; the attributes being unknown, the next
  start reads them afresh when asked.
- A start that finds no FUSE connection of an earlier run alive (below)
  delivers the close of each hold the last run left (a crash, or a stop
  with files still open), the late close (`dcfs_steps.tla`, `LateClose`;
  `StartRun`, after `cache::RecoverDirty`), one transaction per hold,
  before the start writes the boot id (so a start that fails here keeps
  the last one: `AtimeTest.AStartWhoseLateCloseFailsKeepsTheLastBootId`).
  On the same boot it is a `statx` by handle (an `open_by_handle_at` and a
  `statx` per held file) recorded as the last release would have: clean
  if it is what the open copied, else current and dirty, atime only, and
  a mark after a clean shutdown sets `clean_shutdown` to 0 in the same
  commit (`AtimeTest.AHoldACrashEndedIsClosedCleanWhenNothingChanged`,
  `AtimeTest.AHoldACrashEndedIsClosedDirtyAfterARead`); the `statx` may
  read the disk, if the dead mount's holder has exited and the inode was
  evicted. After a power loss (the boot id changed) the backing is all
  on its disk: the hold ends with nothing read, the attributes unknown
  and the row as dirty as it was; the start's re-read, which follows while
  the disk is up, then reads them, so that the first `stat` of the file
  does not wake it
  (`AtimeTest.AHoldAPowerLossEndedIsClosedCleanAndReadAgainOnce`).
  That rests on the backing filesystem honouring flushes, a kernel fact
  not yet pinned by a test (row F3012); the model's `PowerLoss` says what
  survives. A mutation's row, or a file with no link left, only ends its
  hold.
- A last release whose record does not commit (the cache disk failing)
  does not end the hold: the file stays in `Context::open_files`, so no
  record makes its attributes current until a later last release
  records, and its `held_inodes` row, which the rollback kept, ends at
  the next start. A hold whose `held_inodes` row cannot be written keeps
  its dirty row through every sync point until a later reconcile writes
  it (`Context::unmarked_holds`): a failed step never ends the hold.
- **An open for reading that cannot be recorded** (the cache's disk is full; row
  F3122; `formal/full_cache.tla`) is answered all the same
  (`FileHolds::HoldForReading`). The file joins `Context::unmarked_holds`, and
  while it is there no answer comes from its row (`GetAttr`, `ListDir`). The
  next start has to learn of it without a row, so first the mark goes
  (`CacheMark`, a file `-recorded` beside the database, made while there was
  space), durably: a removal needs no free block. If it cannot go, the open
  fails. Where no read moves an access time (`ReadsMoveNoAtime`: the source's
  mount has `noatime`) the row stays right, and so the mark stays. Once every
  such file has its row durably, the mark is made again
  (`DirCacheFS::RemakeMark`). A start that finds none (`ForgetUnrecordedReads`)
  takes no file's attributes for known and syncs the backing before it records
  any; while a dead connection lives, whose programs may read files that nobody
  recorded, it records none (`Context::files_unseen`), and it syncs again when
  the last has gone.
- **The dead connection** (row F1630, option 1; `dcfs_steps.tla`'s
  `DeadOpenRow`, `DeadGone`, `StopKeepsF`; russ, 2026-12-19). A program
  that held a file open when a run stopped or crashed goes on reading and
  writing it through that run's dead mount, with no daemon. dcfs does not
  look for those programs; while any FUSE connection of an earlier run of
  the cache lives, it keeps every file that was open when a run ended
  unknown, and it starts no thread for it.
  - Each run records its connection's number durably in `held_mounts`
    once mounted, before it serves (`main.cc`, `RecordHeldMount`; the
    minor of its mount's device, the name of its directory in fusectl).
    The row goes with the run's own clean stop if the mount's superblock
    is gone by then (*The stop's proof*, below), else when a later start
    or run finds the connection gone.
    The connection's directory is looked up in fusectl, which dcfs mounts
    for itself, detached (`fsopen`, `fsconfig`, `fsmount`), first thing at
    its start, and holds for the run; a start that cannot make that mount
    refuses to start, naming the call and its errno (`bedrock/fusectl.h`;
    russ, 2026-12-19: "We should fail to start if fusectl is not
    mounted"). The directory exists exactly as long as the connection's
    superblock, which an attached mount, an open file or a mapping pins
    (`fuse_ctl_add_conn`, `fuse_conn_destroy`;
    `kernel_facts_fusectl_test`).
  - A connection is named by its number alone. A number can be reused by
    a later connection, and two such reuses are known for certain: this
    run's own mount got the number (a live superblock never shares one),
    or, within one run, the directory's inode number changed since the
    start looked (this run's fusectl mount pins fusectl's one superblock,
    so a new inode is a new directory: `AReusedNumberIsANewDirectory`).
    The inode number cannot be stored for a later run: fusectl has one
    superblock (`fs/fuse/control.c`, `fuse_control_sb`), killed with its
    last mount, and the next mount makes every directory again with a new
    inode number (`ARemountedFusectlRenumbersALiveConnection`;
    `destroy_open_file_test`'s `WithoutFusectlAtSysTheStartStillKeeps`).
    A number another connection reused, unseen, only keeps the files
    unknown longer: an efficiency cost, never a wrong answer (row F3001).
  - Before `Startup`, the start looks up each recorded number
    (`LiveDeadConnections`) and forgets the gone ones. With one alive,
    `RecoverDirty` gives every hold a mutation's row, every regular file
    with a mutation's row a `held_inodes` row, and drops every copy, in
    one durable commit, which also stops the database saying clean
    (`DeadOpenRow`; `known_bugs/dead_open_keeps_clean`), and the start keeps
    those files
    (`Context::dead_held`) instead of closing them late. While kept, no
    record makes their attributes current (`MayStoreUnseen`: the
    checker's `DeadConnUnknown`), no xattr is recorded (`CanFillXattrs`:
    a dead mount's write removes `security.capability` on the backing
    alone; `CapFillable`), every sync point keeps their rows
    (`SyncKeepsWriting`), their attribute timeout is zero, and this run's
    own last release marks the row atime-dirty and keeps the
    `held_inodes` row (`HeldFillMark`'s `LastHold`).
  - `DirCacheFS::CheckDeadConnections` looks again at each of the session
    loop's end checks (twice a request: after its wait and after the
    request), one `fstatat` per tracked connection in the fusectl mount
    and no backing I/O; an inotify `IN_DELETE` watch on the mount (sent
    from Linux 6.17 on, not by 6.12) only wakes the loop. No timer: a
    going is noticed at the next wake-up. When the last tracked
    connection has gone (which connection held which file is not
    recorded), each kept file's guard is advanced and, unless this run
    holds it now, its late close is made (`DeadGone`; on a mutation's row
    the close only ends the hold). A late close that fails keeps the file
    kept and is made again at each end check, logged once.
  - Nothing is tracked, and the rows of the connections found alive go at
    once, when the start kept no file; after a reboot every row goes in
    the commit that records the boot id, since no connection of an
    earlier boot lives (`AStartThatKeepsNoFileTracksNoConnection`,
    `AStartAfterARebootTracksNoConnection`).
  - A program whose only hold is a writable shared mapping whose
    descriptor is closed is seen by its file's written hold (row F3014: a
    `held_inodes` row with `written` 1, from the writable open's phase 1
    to the kernel's last `FORGET`), which no sync point and no stop ends:
    the start keeps the file while a connection of the last run lives
    (`destroy_open_file_test`'s `AMapping...IsKept` cases). With none
    alive the late close ends each written hold reading nothing and, on
    the same boot, marks its dirty row an unseen store's (`reason`
    `store`: recovery forgets the attributes and `security.capability`;
    it drives no sync point), in one transaction. A stop that leaves a
    written hold is clean all the same: a mapping changes no name, not the
    size, and no xattr but `security.capability`
    (`kernel_facts_mapping_test`). So a start that trusts it carries every
    other row and distrusts these files alone: each is read at its first
    access. A start that recovers reads them again itself
    (`RereadRecovered`), also one whose dirty row a sync point had cleared
    (row F3056). Mostly there is none: the stop ends the written hold of
    each file no mapping is left of (*The stop's proof*, under "mmap after
    close").
  - Known gaps. After an administrator deletes the database, the fresh
    one has no `held_mounts` rows, so files a dead mount still holds are
    not kept (row F1607). Where the cache's disk had failed, the start
    refuses instead (`RefuseFailedCache`). A lazy late
    close on the same boot, which would keep the `held_inodes` row past
    the start and compare at the file's first fill, so that a start
    reads nothing of the backing, is not built (row F3010).

**Directories and symlinks: stamped in the cache only.** A listing and a
symlink's target are served from the cache, and what dcfs itself reads to
fill it moves no access time either. It lists a directory (F3156; a listing, a
lookup or a start may ask for it) and reads a symlink's target through a clone
of SOURCE's mount that moves none (`CloneSourceToServe`). `OpenToList` alone
opens a directory to be listed, and what it gives is all that `ReadNames`
takes. (`O_NOATIME` would not do: the kernel refuses it for an object whose
owner an idmapped mount does not map.) The kernel lists too: to open a
directory by its handle, it may look for its name in the parent, through the
mount that is asked. So dcfs opens a directory's handle on that clone first,
and on the serving clone after it, when the name is known
(`FileHandle::Open`; a link or a rename takes no two mounts). So the backing
filesystem's access time does not move. (What is below a mountpoint name is
another matter: nothing is recorded of it, so a listing goes through the
serving clone, and a readlink stamps the source.)
dcfs applies the backing mount's rule
(`Context::atime`, from its `statvfs` flags at startup: relatime, the
default: if the cached access time is not after the modification or change
time, or is a day old; strictatime: always; noatime: never) at every
`READDIR`, `READDIRPLUS` and `READLINK`, wherever the answer came from (if
the row's attributes are unknown they are read first:
`DirCacheFS::StampAtime`), with the kernel's clock for
files (`FileClockNow`), and records the result in the database only
(`TouchAtime`: a read,
and a write transaction only when the time changes). Each part of a listing is
stamped by the rule, as each `getdents64` is natively. When a time is due,
`SourceStamps` asks whether the source takes one at all: not where it (its
mount, file system or btrfs subvolume) is read-only, not of a directory under
`nodiratime` or with `chattr +A`, and not of an object whose owner or group an
idmapped mount does not map. A stat shows such an owner as 65534 (a setting,
`kernel.overflowuid`), and a mount may map one to that very id, whose access
time does move. So on an idmapped source an object that looks so is read there
once, as the program read it; the row takes the source's time, and whether it
moved is kept in memory (`Context::owner_is_mapped`) until a change of its
attributes or the kernel's last `FORGET`. That is the one stamp that may read
the disk. The setting, and `kernel.overflowgid` beside it, may change at any
time, and a stat shows the new id at once. So on an idmapped source dcfs reads
the two before each request (`DirCacheFS::FollowOverflowIds`) and at each start,
and where they are not the ones recorded with the mapping
(`cache_state.source_id_map`) it forgets every owner before it answers. If that
cannot be recorded the request fails, but for a flush and the two releases,
which give back what an open holds and show no owner. For the
request to come at all, the kernel keeps no attributes of an object that looks
unmapped: each stat of one is a request (`OwnerMayShowOtherwise`). A setting
that is changed and changed back while one request is served is not noticed.
While no row of the cache changes, a time that was
not due is not asked for again (`Context::atimes_not_due`). dcfs reads the
`+A` flag only where it has the directory open anyway, at a listing of the
source and at a change of the flags, and keeps it in memory until the kernel's
last `FORGET` of the directory (`Context::keeps_atime`): one listed from the
cache alone since then is stamped, flag or not. Every later record of
the row's attributes keeps the cached access time when it is the later one,
so a refresh from the backing filesystem does not take it back, and the reply
that a refresh is for says the same (`WithStatx`, F4074), as does every reply
of an object that was removed and is still held; an explicit
access time (`SETATTR` with `ATIME` or `ATIME_NOW`) drops the stamp first
(`DropAtimeStamp`), so the backing filesystem's value wins, earlier
or not. The stamp survives restarts and is lost with the cache. It is never
written to the backing filesystem: `utimensat` would bump the change time,
which a real read never does (alternative 4 of the note). A stamp that the cache
cannot record is given by one more read of the object on the serving mount
(`StampOnSource`), which the backing filesystem stamps by its own rule; the row
says the old time until its attributes are read again. The fault tests'
"served equals backing" comparisons (`CompareTrees` of `guest/guest.h`) leave
access times out; `atime_test` and `power_cut_pairs_test` compare files'.

### mmap after close (held-fd workaround)

This section is the reason for a workaround and the condition for removing
it. The code marks each of its three parts with the comment
`// See design.md "mmap after close" (held-fd workaround)`: the written-file
set (`DirCacheFS::written_`), the descriptor held for each file in it
(taken in `DirCacheFS::Release`), and the FORGET hook
(`DirCacheFS::ReconcileWritten`, called from `Forget`, `ForgetMulti` and
`Destroy`'s `EndHoldsNothingCanStoreTo`).
The kernel change that makes it unnecessary is listed in
`docs/plan/README.md` ("Future work").

**Why.** `mmap` of a passthrough file swaps the mapping's file to the
backing file (`backing_file_mmap`, `vma_set_file`), so the mapping keeps
only the backing file, not the dcfs (FUSE) file. `close()` after
`mmap(MAP_SHARED, PROT_WRITE)` therefore drops the last reference to the
dcfs file, and the kernel sends RELEASE before `munmap`, while the mapping
can still store. Stores through the mapping after it reach the backing
file with no FUSE request at all and change its mtime, ctime and blocks
(amendment 16), and `munmap` sends nothing either. Nothing tells dcfs
when a writable mapping goes, and nothing cheap whether one is there: a
write lease asks it (*The stop's proof*, below), but an open of another
program waits while dcfs holds one, so dcfs asks only as it stops. The
mapping's backing file does hold the dcfs file's *path*
(`backing_file_open` takes a reference on its `user_path`), so the kernel
cannot forget the dcfs inode while the mapping exists: its last
`FORGET` comes after the last store, and it is the only later event dcfs
sees. So every inode that had a writable open during this run is in
`written_` until then, and while it is (plan step 26.40b,
`formal/kcache.tla`'s `unknown_until_forget`) its attributes stay unknown
as a writable open's do (every record of them marks them unknown:
`Context::written`), every reply of them carries a zero attribute timeout
(`DirCacheFS::AttrTimeoutFor`), and a stat reads the held descriptor below,
recording nothing. The kernel thus never serves them from its cache, and
dcfs never serves a record a store may have outdated; nor a present
`security.capability`, which a mapping's `MADV_REMOVE` removes
(`MayBePunched`). Its other xattrs no mapping changes, and the capability
it can only remove (`kernel_facts_mapping_test`): so its last writer's
release, a reader left or not, while the disk is up, reads its whole
xattr set and records it in one transaction, a present capability left
unknown, marked the record's own (`xattrs.recorded`; `RecordXattrSet`;
`formal/dcfs_atime.tla`, `WriterCap`), and no xattr request after it
reads the backing, but for a present capability's, before the last
`FORGET` or after (row F3014; russ, 2026-12-22: "we should be optimizing
on minimizing spinups"). The read is made once: a later last release that
finds the set recorded whole (no name unknown but a capability the record
itself kept unknown: `XattrsRecordedWhole`) reads nothing, nor does the
release of a file kept for a dead connection (no fill records then) or of
a relinked object not yet settled (no model with mappings has a relink);
a record that failed leaves the set unknown, and the next last release
reads it again. Each such file has a written hold
(`held_inodes.written`) until then, for a crash or a stop (see "Access
times"). One rule says when a capability may be recorded
(`MayRecordCapability`): of a file that may be mapped, only an absent one,
and only while the file is open for writing (that release counts) or at a
mutation's phase 3, where a dirty row that no sync point clears too early
covers it (`AbsentCapFillable`). A getxattr, a listxattr or a reader's last
release after the last writer's may see what a punch took in memory only,
and a power loss gives back: they leave the capability unknown. At the last
`FORGET` dcfs re-reads the attributes
(steps 23.1 and 23.6), and no xattr (an xattr read may need the disk where
the `statx` below does not), and records them in one transaction per batch,
which ends each written hold; the `FORGET` is a guard event. A row a sync
point cleared since the open is marked an unseen store's in the same
transaction, so that a power loss before the next sync point cannot keep
the new attributes and lose the stores; a start after a reboot or a remount
then reads the file again. Not a file that reads as the last release read
it, or the phase 3 of a mutation dcfs made of it since, such as the rename
of a temporary file (`RecordPhase3Attrs`; `NotedAgain`): the same mode,
size, blocks and three times (`WrittenFiles::StoreFields`), and its
capability recorded absent. It is what the sync point made durable. (On a
coarse clock a store, or a punch over a hole, in the tick of that read
moves none of the six. The store then changes nothing
dcfs records; the punch removes a capability, which is why one that was
present asks for the mark: `formal/dcfs_atime.tla`, `ForgetMarks`;
`known_bugs/forget_trusts_store_fields`.) The kernel sends no `FORGET`s
at unmount: `DESTROY` ends the same way the written hold of each file that
no program can store to any more (*The stop's proof*, below), and leaves
the others, unread, for the next start. If the backing object has no link left
(removed behind dcfs's back since), the row goes. A removed object leaves
`written_` (its row is gone) but may still be mapped: dcfs answers it from
its held descriptor, and with a zero timeout too.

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
  cap is 0, since the workaround is then off. The reserve is for what
  requests open (shared backing descriptors, removed objects' holds,
  SQLite's files) and for the descriptor dcfs pins for each btrfs subvolume
  it has handed out (F1549): without a
  cap, enough cached written files would make every one of them fail with
  `EMFILE`. A file written beyond the cap holds none, and neither does one
  whose descriptor cannot be opened (`EMFILE`): a stat after its last close
  goes by its handle, and its last `FORGET` reads nothing and leaves its
  attributes unknown, its row marked an unseen store's, and the next access
  re-reads them; a stop leaves it held. A `FORGET` gives its descriptor's
  place back.
- A file whose last link dcfs removes leaves the set at once
  (`RetireRemoved`) and its held descriptor is closed; if the kernel still
  holds the nodeid, the removed record's descriptor keeps the space
  allocated until the last `FORGET`, as the kernel's own reference would
  on a local filesystem. One unlinked behind dcfs's back stays allocated
  until its `FORGET` too.
- Nothing rests on the pin for a write error: if the inode goes, the error goes
  with it, and the next open reads the size that the disk has
  (`file_data_error_test`,
  `FileDataErrorFactsTest.AnEvictedInodeTakesItsErrorAndTheNewSizeWithIt`;
  `formal/writeback.tla`, `KForgetsError`). Over NFS the error goes too
  (`NfsFactsTest.AnEvictedInodeTakesItsWriteErrorWithIt`).
- The files one `FORGET` batch (`FORGET_MULTI`) lets go of, and those a
  stop ends, are recorded in one transaction, not one per file.

**The stop's proof** (row F3038; russ, 2026-12-22: "Hold the mapping fix
until the stop-time proof exists. I do not accept this as a necessary
spinup."). Any stop, by an unmount or by a signal, may end a file's written
hold if no program can store to the file any more. dcfs has two ways to
know it, and needs both.

*The mount's superblock is gone* (`SuperblockProbe`,
`dcfs/superblock_probe.h`): then no open file and no mapping of any file is
left through the mount, whatever dcfs still counts. It may count too many.
The `RELEASE` of a `close(2)` is a background request, and an ordinary
`umount` ends a plain FUSE connection by aborting it, with no `DESTROY`
first, which drops what is queued (`fs/fuse/inode.c:fuse_conn_destroy`:
`fc->destroy` is fuseblk's; the same on 6.12, 6.18 and the latest kernel).
So a program that writes, closes and is followed at once by an umount can
leave dcfs with a file open for writing that no program has: its stop was
not clean, and the next start read the disk. When the superblock is gone the
stop does for such a file what the lost `RELEASE` would have
(`EndOpensNoProgramHas`), ends every hold, is clean, and takes its own row
out of `held_mounts` in the flag's commit (row F4045: the kernel gives the
connection's number out again). The device's `ENODEV` does not say that the
superblock is gone: an abort through fusectl, or `umount -f` of a busy
mount, gives it too (`formal/known_bugs/stop_trusts_abort`); and it comes
from inside the superblock's teardown, before the connection leaves
fusectl, so one look there may be too early. So dcfs asks `quotactl(2)`
(`Q_GETFMT`) of a block special file with the mount's device number: it
takes the superblock's `s_umount`, which the teardown holds to its end, so
the answer waits for the teardown with no timer, and reads no disk. `ENOSYS`
is a live superblock (FUSE has no quota operations), `ENODEV` none. The
probe is asked once of the live mount, before dcfs serves, and its later
`ENODEV` counts only if that answer was `ENOSYS`: a kernel without a block
layer always says `ENODEV`, and 6.12 and 6.18 say it of a live superblock
while an older dying one with the same number is listed ahead of it. It is
asked again only once the device read gave `ENODEV`: with the connection
alive, a `syncfs(2)` that holds `s_umount` and waits for dcfs would never
let it return (`kernel_facts_fusectl_test`; `stop_proof_test`). Two cases
it misses, both on the safe side: `umount -f` aborts the connection while
the superblock still lives, so a `RELEASE` it drops may still make the stop
unclean; and a kernel without `CONFIG_QUOTACTL` answers `ENOSYS` always,
so there the probe never says gone.

*Else, file by file, no open file of it is left.* After a signal, a lazy
unmount or an abort the mount may live on, held by one program, and says
nothing of the other files; without this question each file written in the
run would be read again. dcfs asks the kernel of each file it does not count
as open (`NoOpenFileLeft`, `dcfs/backing.h`): it opens the backing file
for reading, through the descriptor it holds, and asks for a write lease
(`fcntl(2)`, `F_SETLEASE`), which the kernel grants only if that is the
file's one open file. A mapping counts, as it keeps the file it was made
from open, and a passthrough mapping's is the backing file itself, whatever
the mapping's protection and wherever its mount is by then
(`kernel_facts_lease_test`, on each tested kernel over ext4, xfs and
btrfs). The invariant is the order (`DirCacheFS::EndHoldsNothingCanStoreTo`;
`formal/dcfs_steps.tla`, `StopEndsHold`;
`known_bugs/stop_ends_live_holds`): first the connection ends, so that no
new open comes through dcfs; then the lease, which finds no open left; so
the `statx` after it, through the held descriptor, reads what the file stays
at; then the record, as the last `FORGET`'s, and the end of the hold, one
transaction for all files. The open, the lease and the `statx` read memory
only, and there is no xattr call, so the stop makes no request to the
backing device. (ext4 does write its superblock at the first open of a
regular file after a mount; a file dcfs wrote was opened before.) The next
start on the same boot and mount trusts the rows and reads nothing
(`stop_proof_test`; the spin-up ratchet's `walk-after-umount-start` and
`walk-after-same-mount-start`).

- A file dcfs still counts as open is asked about too, whether it was open
  for reading or for writing. A daemon that a signal stops reads no request
  more, so the `RELEASE` of a program that has just ended stays queued, and
  the hold it would have ended costs the next start a `statx` by handle,
  which may wake the disk (`formal/spinup.tla`, `CleanStartReadsNothing`;
  `known_bugs/stop_keeps_closed_open`). Reading the queue first would not
  do: it has no end while programs run, and an abort has dropped what was in
  it. dcfs's own descriptors count as open files, and so does the kernel's
  passthrough registration, which has the file open itself. So the daemon
  ends every registration before it ends the connection
  (`DirCacheFS::EndPassthrough`), keeps an `O_PATH` descriptor alone, and
  asks (`DirCacheFS::NoProgramHasOpen`). A program that does have the file
  open has the kernel's own open of it, which the registration's end leaves
  alone: the lease is refused, the hold stays, and its late close with it.
  dcfs asks once and waits for nothing, so it asks as late as the stop can,
  right before the clean flag: a program that waits in `close(2)` for the
  answer to its `FLUSH` lets go of the file only once the connection's end
  has woken it. One that has not by then costs the next start the read, or,
  a writer, leaves the stop not clean (`formal/spinup.tla`, `LateCloses`;
  `limitations/spinup_closed_after_the_question`).
  If none has, the open ends as its `RELEASE` would have ended it, with one
  `statx` of an inode the descriptor keeps in memory. Without passthrough the
  backing file does not count a program's open, so nothing is asked and the
  hold stays.
- Where an open, a lease or a `statx` may wait for a server, the stop makes
  none (`BackingFilesystem::inode_answers_from_memory`: known of ext4, xfs,
  btrfs and tmpfs, and of no other type), whether the mount is gone or not:
  every file stays held, and the next start reads it. An NFS client grants a
  write lease only under a write delegation
  (`fs/nfs/nfs4proc.c:nfs4_add_lease`; NFSv3 none at all), and the open
  before it, the `statx`
  and the close of the last descriptor each wait for the server as long as
  it is away. So a stop there still ends only when the process's own closes
  do, which come after the clean flag is written.
- Over a stacking filesystem neither answer ends a written hold, and every
  written file stays held (`DirCacheFS::Options::backing_stack_depth`,
  unless it is known to be 0). overlayfs's own `mmap` puts the file below
  in the mapping (`fs/overlayfs/file.c:ovl_mmap`,
  `fs/backing-file.c:backing_file_mmap`),
  so the overlayfs file dcfs would ask about counts as closed while the
  mapping still stores (`kernel_facts_lease_test`). There a mapping also
  need not keep the dead connection alive: before the kernel gave a backing
  file the first file's path (`file_user_path`; 6.18 has it, 6.12 does not),
  the file below holds the overlayfs path and nothing of dcfs's, so on 6.12
  the kernel may forget the dcfs file, and a dead mount go, while the
  mapping lives, and the hold ends too early. overlayfs as SOURCE is not
  decided yet (rows F323, F630).
- With no stacking the kernel may refuse the lease of a file nothing can
  store to, never grant it for one something can: a program that reads the
  file, a
  filesystem without leases, `fs.leases-enable` 0, a program that has just
  ended with the file mapped while another reads its `/proc/PID/status`
  (`fs/proc/array.c:proc_pid_status`). Such a file stays held, as
  does one with no descriptor (past the cap), and the next start distrusts
  it.
- The answer rests on the inode's two counts of open files, for writing
  (`i_writecount`) and for reading alone (`i_readcount`). The kernel keeps
  the second whenever it has file locking (`CONFIG_FILE_LOCKING`) since Linux
  5.3 (387e3746d01c, "locks: eliminate false positive conflicts for write
  lease"), so on every kernel dcfs supports (6.12 and later). A kernel built
  without file locking has no leases and answers `EINVAL`
  (`include/linux/filelock.h:fcntl_setlease`): every file then stays held.
- A write lease asks for more than "no writer": also that nobody reads. So
  the access time dcfs records is final too.
- A lease lasts for one call of the stop, one file at a time (its descriptor
  is closed at once). A program that opens the backing file in that moment,
  even for reading, waits until it is given up, an instant later, or gets
  `EWOULDBLOCK` with `O_NONBLOCK`. That is acceptable since only a program
  that goes behind dcfs opens it, which dcfs assumes there is none of
  (`docs/limitations.md`). dcfs would then be told by a signal that ends a
  process by default (`SIGIO`), so it asks for one that does not (`F_SETSIG`).

**What is still not covered.**

- The cost of the window from the last close to the last `FORGET` (the
  kernel keeps an inode it is not short of memory for as long as it
  likes): every stat of a written file is a `GETATTR` and a `statx` of its
  held descriptor (no disk), or past the cap a refresh by handle. Before
  26.40b these were served from the kernel's cache, and stale after a
  store through a mapping until the inode was evicted.
- A file whose mapping outlives the run: it stays held, and the start after
  the mapping has gone reads it at its first access. A crash of the daemon
  asks nothing, so its start reads again each file written in the run that
  the kernel had not forgotten.
- A stop whose question is not free. With an IMA policy that measures the
  files root reads (`ima_policy=tcb`) the open for reading may hash the
  file, from the disk if it is not in memory
  (`security/integrity/ima/ima_main.c:ima_file_check`), and a program that
  listens for `FAN_OPEN_PERM` delays it until it answers.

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
  reflink) and ext4 copies in the kernel. A copy of bytes ends at a signal
  natively, so on ext4 dcfs copies 8 MB at a time and looks for an interrupt
  between two pieces (`CopyPieces`). The destination's bookkeeping is
  a fallback write's: phase 1 (attributes and `security.capability`
  unknown, durably dirty), the copy, then refreshes as fills. An error is
  replied as the backing filesystem gives it; for `EOPNOTSUPP` and `EXDEV`
  the kernel falls back to copying the data itself.
- **Sync opens.** After a write on an `O_SYNC` or `O_DSYNC` open the kernel
  sends an `FSYNC`; after a `copy_file_range` or an `fallocate` it sends
  none, nor does it say that they need one. So dcfs keeps the flags of each
  open and syncs the file itself before it replies (`SyncIfAsked`), as
  natively, where the filesystem does so inside the call; and after an
  `fallocate` on btrfs, which does not (`sync_open_test`, by a power cut). A
  failed sync is the call's error, and is told like that of an `fsync`.
- **`lseek`** (`DirCacheFS::Lseek`, `FUSE_LSEEK`): `SEEK_DATA` and
  `SEEK_HOLE` are the backing filesystem's answer on the open file's shared
  backing descriptor, and its error (`ENXIO` past the last data) is the
  reply's. Without the operation the kernel answers them from the file's
  size alone (`fuse_lseek` falls back to `generic_file_llseek` on `ENOSYS`),
  as if no file had holes, and `cp(1)` writes every hole out: xfstests'
  generic/251 copied sparse fsstress trees to full size and filled its 1 GB
  disk. The kernel sends no `FUSE_LSEEK` for `SEEK_SET`, `SEEK_CUR` or
  `SEEK_END`, nor for a directory (its `llseek` is `generic_file_llseek`,
  `fs/fuse/dir.c`), so there is nothing to forward for a directory.
  A file removed while open is seeked through the same descriptor. It is no
  mutation: no phase, no refresh. The exception is an inode with no
  passthrough (the kernel declined it) that is open for writing: a store
  through a `MAP_SHARED` mapping then dirties the kernel's page cache and
  reaches the backing only at writeback or at the unmap
  (`fuse_vma_close`), so the backing may still show a hole where the file
  has data, and `lseek` is answered as the kernel does without the
  operation, from the size alone: `SEEK_DATA` gives the offset, `SEEK_HOLE`
  the size, and both `ENXIO` at and past the size. A negative offset is
  first asked of the backing: ext4 and xfs refuse it with `ENXIO`, btrfs
  takes it as 0. A read-only open, or a passthrough one, is forwarded.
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
  ioctl, a refresh. The set runs as the caller ("Caller credentials"), on
  the descriptor root opened: the kernel checks ownership and
  `CAP_LINUX_IMMUTABLE` on the FUSE side (`vfs_fileattr_set`,
  `fileattr_set_prepare` in `fs/file_attr.c`), but the backing filesystem
  makes checks of its own on the caller's capabilities, which must not see
  the daemon's: ext4's journal-data flag (`chattr +j`) needs
  `CAP_SYS_RESOURCE` (`fs/ext4/ioctl.c:ext4_ioctl_setflags`), xfs's
  `FSSETXATTR` keeps setuid and setgid only for `CAP_FSETID` and ignores
  project quota limits for `CAP_FOWNER`
  (`fs/xfs/xfs_ioctl.c:xfs_fileattr_set`), and ext4's project id change
  ignores them for `CAP_SYS_RESOURCE` (`dquot_transfer`; all Linux
  v7.3-rc7). A uid-0 request keeps the daemon's capabilities there, but
  for a `SETFLAGS`'s `CAP_SYS_RESOURCE`, which is the caller's own ("Caller
  credentials", which capabilities a uid-0 request carries). A `SETFLAGS`
  that changes `FS_CASEFOLD_FL`
  (`chattr +F`/`-F`) is refused with `EOPNOTSUPP` (review M1): on an ext4
  with the casefold feature it would make a directory case-insensitive,
  which dcfs's cache of byte names cannot follow (Phase 16, which is to
  refuse such directories, is planned, not built); `FSSETXATTR` has no
  casefold bit. Everything else, and
  anything else from a 32-bit caller, is `ENOTTY`. After a successful set,
  neither `fuse_fileattr_set` (`fs/fuse/ioctl.c`) nor `vfs_fileattr_set`
  drops the FUSE inode's cached attributes, so `stat` would serve the
  ctime of the `GETATTR` before the `chattr`, and on xfs the setuid and
  setgid bits the set cleared, for as long as it kept them (they never
  expire: `kKernelCacheTimeout`), although
  dcfs's cache has the new ones (the refresh above). So dcfs drops them
  itself before it replies (`KernelCache::DropAttributes`,
  `dcfs/kernel_cache.h`): `fuse_lowlevel_notify_inval_inode` with a
  negative offset, attributes only. Unlike the entry notifications ("Why
  the kernel is not told"), that takes no inode lock
  (`fs/fuse/inode.c:fuse_reverse_inval_inode` takes only the inode's
  spinlock for it, and `fs/fuse/notify.c:fuse_notify_inval_inode` holds
  the connection's `killsb` shared, which nothing holds exclusively
  across a request; Linux v7.3-rc7), so dcfs's one thread sends it from
  inside the request on that very inode. The set's reply is the backing's
  whatever the drop does: the backing change happened. The caller's open
  file pins the inode and a handler runs only after `INIT`, so a drop can
  fail only on a connection aborted (`fusectl` abort or `umount -f`: the
  kernel refuses notifications with `EINVAL`,
  `fs/fuse/dev.c:fuse_dev_do_write`, Linux v7.3-rc7), which fails every later request
  too, or for want of memory (`ENOMEM`). The kernel would then go on showing
  the old attributes, so dcfs ends the connection, as it does when the kernel
  does not take a reply, which a program would wait for for ever
  (`ReplySink::NotTaken`). Any failure is one ERROR (`AFileAttributeSetDropsTheKernelsCachedAttributes`).
  `FileAttributeIoctlsGoAsNatively` (`caller_capabilities_test`: mode and
  ctime by `stat` right after the set) and `copy_test`'s
  `immutable-ctime` show it. dcfs requests `FUSE_HAS_IOCTL_DIR` for directories.
- **Discard and the label** (russ, 2026-12-11: "yes I want them. Behave like
  the backing."): `FITRIM`, `FS_IOC_GETFSLABEL` and `FS_IOC_SETFSLABEL` are
  forwarded too, on the same descriptor, as the caller
  (`FilesystemIoctlFd`), so that the backing filesystem's own
  checks decide: `CAP_SYS_ADMIN` for a trim and a label set, write access to
  the backing's mount for a set (`EROFS` on a read-only one), its limits on
  the range and the label's length (`EINVAL`), and a disk without discard
  support (`EOPNOTSUPP`) (`fs/ext4/ioctl.c`,
  `fs/xfs/xfs_discard.c:xfs_ioc_trim`, `fs/xfs/xfs_ioctl.c`,
  `fs/btrfs/ioctl.c`; Linux v6.12 and v7.3-rc7;
  `kernel_facts_trim_label_test` pins each filesystem's answers,
  `trim_label_test` that dcfs gives them). `CAP_SYS_ADMIN` is their one
  check and the kernel makes none for a FUSE ioctl, so they carry the
  capabilities `/proc` shows for the caller whatever its uid
  (`FuseRequest::CallerWithItsCapabilities`), root's included, where other
  calls as root keep the daemon's: a root that dropped `CAP_SYS_ADMIN` (a
  container's) is refused as natively (`caller_capabilities_test`,
  `ARootWithoutCapSysAdminIsRefusedATrimAsNatively`). A failure comes back
  with the bytes the filesystem wrote into the caller's input, as natively
  (a btrfs trim that fails partway writes its range back;
  `fs/fuse/ioctl.c:fuse_do_ioctl` copies a reply's bytes out and then
  returns its result); a failure that left the input as it came, an early
  refusal, and a failed get come back with none
  (`//tools/parser_proof:ioctl_of_filesystem_proof_test`). The kernel frames
  them for a FUSE server from their `_IOC` encoding
  (`fs/fuse/ioctl.c:fuse_do_ioctl`):
  `FITRIM`'s `struct fstrim_range` goes in and comes back, the label's
  `char[FSLABEL_MAX]` comes back from a get and goes in with a set. `fstrim`
  and `xfs_io` open the mount point, so they arrive on the root directory.
  They address the backing filesystem, not the object: no object's
  attributes change and nothing dcfs records does, so there is no mutation,
  refresh or drop (`formal/README.md`, "What is modelled, and what is not");
  a trim discards the backing's free space, never that of dcfs's cache
  filesystem. Their arguments are the same for a 32-bit caller, whose are
  forwarded. A reply has the bytes that the backing writes and no more: of
  `FS_IOC_GETVERSION`'s long each filesystem writes an int, and of a label ext4
  writes 17, xfs 13 and btrfs the label without its NUL. No ioctl says how many
  they were, so dcfs asks for a label twice, with its buffer full of one value
  and then of another, and answers with the bytes before the first that differs
  (`FilesystemIoctlFd`, `dcfs/backing.cc`). That holds for each type of filesystem. The
  kernel copies to the caller as many as the reply has
  (`fs/fuse/ioctl.c:fuse_do_ioctl`, Linux v6.18), and a caller's buffer may be
  no longer than what is written natively. Until 2027-01-01 dcfs answered with
  the whole argument, zeros behind, which overwrote 4 bytes behind a caller's
  int. `trim_label_test` compares each command's buffer with the backing's, and
  `ioctl_that_reads_proof_test` and `ioctl_of_filesystem_proof_test` prove that
  no reply has more than what the kernel is known to write.
  Two differences remain, each FUSE's, and a limit of dcfs's. A trim runs on
  dcfs's one thread until it is done: a fatal signal to the caller, which
  stops a native trim between groups (`ext4_trim_interrupted`,
  `xfs_trim_should_stop`), does not reach the daemon's thread, and other
  requests wait for it (row
  F1485). And a read-only view does not refuse a label set: the
  kernel makes no write check for a FUSE ioctl, and dcfs refuses nothing for
  it, so a mount started `ro`, one remounted read-only and a
  `mount --bind -o ro` of it all let the set through to a writable backing,
  where natively each gives `EROFS` (`trim_label_test`,
  `AMountStartedReadOnlyDoesNotRefuseALabelSet`,
  `AMountRemountedReadOnlyDoesNotRefuseALabelSet`,
  `AReadOnlyBindOfTheMountDoesNotRefuseALabelSet`); a read-only backing
  refuses it itself. Row F1474 is to decide the read-only state at
  request time from the daemon's own mountinfo entry. dcfs's own limit: a
  caller outside dcfs's pid namespace comes with pid 0, for which `/proc`
  vouches for nothing, so a root there trims and sets the label with no
  capability and gets the backing's `EPERM`, where natively a root holding
  `CAP_SYS_ADMIN` in the init user namespace succeeds
  (`ARootOutsideDcfsPidNamespaceTrimsWithoutCapSysAdmin`). The same limit
  holds for ext4's journal-data flag on `FS_IOC_SETFLAGS`, which such a
  root sets without `CAP_SYS_RESOURCE`, refused where natively it is not
  (`ARootOutsideDcfsPidNamespaceSetsFlagsWithoutCapSysResource`; "Caller
  credentials", rule 2).
- **Stopping the backing filesystem** (row F1442; russ, 2026-12-11: "For
  filesystem shutdown on a dcfs mount, yes I want it. Behave like the
  backing."; the design is `docs/plan/notes/fs-ioc-shutdown-2026-12-19.md`):
  `FS_IOC_SHUTDOWN` (xfstests' `godown`) is forwarded on the object's
  descriptor as the caller, with its capabilities as for a trim
  (`StopFilesystemFd`): `CAP_SYS_ADMIN` is the one check. Its number says
  `_IOR`, so FUSE sends the server the caller's pointer alone, with no input
  (`kernel_facts_test.cc:FuseShutdownFactsTest`); dcfs reads the flag at it
  in the caller's memory with `process_vm_readv(2)` (russ, 2026-12-19:
  "Read the caller's memory"; `FuseRequest::ReadCallerMemory`), which it
  may because the caller waits in the call for the reply, and sends that
  flag unchanged. The caller's memory is read only for a caller that holds
  `CAP_SYS_ADMIN`, as the backing would check it first: any other caller's
  flag goes down unread, as a null pointer, and the backing answers
  `EPERM` (a read may fault in a page of a filesystem that never answers,
  and dcfs serves on one thread). `process_vm_readv` reads only what the
  caller itself may read (no `FOLL_FORCE`: `mm/process_vm_access.c`,
  Linux v6.12 and v7.3-rc7; `kernel_facts_test.cc:ProcessVmReadvFactsTest`),
  where
  `/proc/<tid>/mem` would force its way into a `PROT_NONE` page whose
  native `get_user` faults. A flag the caller could not read (nothing
  there, a page it may not read, a flag that runs off its memory) goes down
  as a null pointer, so the backing filesystem answers as it does natively
  for a bad pointer (`EPERM` before `EFAULT`, `ENOTTY` where it has no such
  ioctl: btrfs before Linux 7.1) and stops nothing; a caller that cannot be
  read at all (no such task, or a security module refusing the daemon's
  ptrace access, as Yama's `ptrace_scope` 3 does) gets that read's error.
  The guest kernels have `CONFIG_CROSS_MEMORY_ATTACH` for it (the need
  `cross_memory_attach`). On a kernel without it a privileged caller's
  `FS_IOC_SHUTDOWN` is answered `ENOTTY`, as before dcfs forwarded it, with
  one WARNING in the run naming the option, and an unprivileged caller's
  still gets the backing's `EPERM` (`AShutdownWithoutProcessVmReadvIsEnotty`);
  dcfs needs the option for this ioctl alone. A privileged caller can still
  stall dcfs, which serves on one thread, through a pointer into memory of a
  filesystem that does not answer the fault; row F1635's FUSE change, which
  would copy the argument in, removes that. The reply carries
  no bytes, so the caller's u32 stays as it was, as natively
  (`dir_cache_fs_ioctl_test`, `AShutdownGoesToTheBackingWithTheCallersOwnFlag` and
  the three tests after it; `kernel_facts_shutdown_test.cc` pins the
  native answers). Then dcfs is over a crashed backing filesystem ("A
  crashed backing filesystem", under "Power loss and recovery"), with the
  stop at a request boundary; `shutdown_through_dcfs_test` pins it. Row
  F1635 is the FUSE change that would carry the flag.
- **Writable opens and the flags.** The backing filesystem decides at open
  time whether a file may be written (immutable, append-only, a read-only
  filesystem), and the kernel's check on the FUSE side does not see those
  flags. So `DirCacheFS::Open` asks the backing at every writable open: the
  shared descriptor is reopened through `/proc/self/fd` with the open's access
  mode, `O_APPEND` and `O_NONBLOCK` (without which it waits for the holder of a
  lease, as natively), and refused as the backing filesystem refuses it,
  whether a flag was set through dcfs or behind its back (review L-b). It costs
  one open and close, no disk I/O; a program that watches the backing file with
  inotify sees them. Only after an `EPERM` does dcfs read the flags, to name
  the one that refuses in the log. Over NFS, which has no such flags, only the
  first writer's open asks (above: "One backing file per inode").
  Where dcfs keeps a write descriptor, that reopened one becomes it (the first
  writer's; an `O_APPEND` one gives way to one without, review L-a, because
  `copy_file_range` refuses an `O_APPEND` destination, and until then a copy
  opens a descriptor for itself, F3234; it
  goes with the last writable open), which fallback writes without
  `O_DIRECT` or `O_NOATIME`, `fallocate` and `copy_file_range` use (review L1:
  they got `EBADF`). Fallback writes with either flag use the open's own
  descriptor (`dcfs/dir_cache_fs_data.cc:DirCacheFS::IoFd`), which keeps the
  caller's `O_APPEND`. A fallback write lands at the offset the kernel
  sent, through an `O_APPEND` descriptor too (`backing::WriteFile`): the
  kernel gives an appending write the file's size as its offset and an
  unappended one (`pwritev2` with `RWF_NOAPPEND`, which is musl's `pwrite`)
  the caller's, and the request carries `O_APPEND` for both
  (`test/qemu/guest/kernel_facts_test.cc:FuseRequestFactsTest`), so dcfs
  writes with `pwritev2(RWF_NOAPPEND)` at that offset (a plain `pwrite` on
  an `O_APPEND` descriptor appended whatever the offset, F3065). An
  append-only backing file answers that flag with `EPERM` at any offset;
  there dcfs appends if the offset is the file's end, and otherwise replies
  that `EPERM` and writes nothing (russ, 2026-12-04, "Yes I approve the
  candidate for case 2"), as `DirCacheFSTest.AWriteOffTheEndOfAnAppendOnlyFileIsRefused`
  shows. Passthrough opens its
  own backing file with the caller's flags, from dcfs's descriptor's path,
  and without that check.
- **`O_TMPFILE`** (`DirCacheFS::Tmpfile`, `FUSE_TMPFILE`): an unnamed file
  made in the backing directory with `openat(".", O_TMPFILE | O_RDWR)`, as
  the caller, and recorded as a row without a dentry
  (`RecordTmpfile`: dirty, its attributes unknown while it is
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
  probe), as which `fuse_dispatch.cc` reports it to the protocol events
  (`DirCacheFS::IsUnnamedTmpfile`). An `O_EXCL` one cannot be linked (the
  kernel refuses before asking dcfs). A tmpfile whose create fails after
  its row was recorded deletes the row again, and `StartRun` deletes the
  rows whose last release never came (a non-directory with no link and no
  name: `ForgetUnnamedRows`, review L5), so crashed tmpfiles do not
  accumulate rows. (After a reboot it does not go by their recorded counts:
  "Where a row is deleted".) It does after an orderly stop too (step 12.4b): a
  `DESTROY` with an unlinked file or a tmpfile still open for reading ends in a
  clean shutdown. The partial index `inodes_unlinked` (`nlink = 0`) keeps it
  from reading the whole table.

## Out-of-band change detection

dcfs requires exclusive access and does not look for changes made behind
its back: no fanotify, no revalidation timer. But it compares wherever a
fresh `statx` is already in hand, at no extra syscall (amendment 9):

- `OpenNode`, which `statx`es every object it reopens by handle
  to verify its identity;
- `PopulateDirectory`, which `statx`es every child.

If the object is no longer the one the row describes (a recycled inode
number), the row is invalidated and the caller gets `ESTALE`. If it is the
same object but its cached attributes are marked current and differ in
mode, owner, group, link count, size, mtime or ctime,
`ReconcileAttrs` logs one WARNING ("out-of-band change on the
backing filesystem (unsupported)") naming the fields, and then:

- adopts the fresh attributes (or leaves them unknown when a time in them
  is no time);
- for a directory whose mtime or ctime changed, forgets its negative and
  refused entries and marks its listing incomplete, so that new names
  become visible on the next lookup or readdir (positive entries are kept,
  which keeps subdirectories' `..` resolvable);
- for any object whose ctime changed, marks its xattrs unknown.

A directory a `mountpoints` name covers changes below its mount by
design: its fresh attributes are adopted with no warning and nothing else
marked (`Context::mountpoints`).

atime and block counts are not compared: reads and delayed allocation
change them legitimately. Nothing is compared when the cached attributes
are already unknown, or when a dcfs mutation of the inode began, ended or
is in flight since the cached values were read (that would be a false
positive). The QEMU tests check that dcfs's own mutations never produce
the warning.

**Not detected:** anything answered purely from the cache. A `stat`, a
lookup, a readdir or an xattr read that needs no backing I/O notices
nothing.

### The kernel's cache timeouts

The kernel keeps a name, a missing name and an inode's attributes dcfs
replied for as long as the reply's timeout says, and dcfs says forever
(`dcfs/dir_cache_fs_internal.h:kKernelCacheTimeout`; russ, 2026-10-17: "I want
invalidation to be part of the formal model, but after that you can make
attr/entry timeouts effectively infinite"). There is no flag for them
(russ, on the flags: "we're now doing the Right Thing and don't need to ask
the user to figure it out"). Every change comes through dcfs, which drops
what it changes from the kernel's caches before it replies
(`DirCacheFS::DropKernelAttrs`); `formal/kcache.tla`'s
`KernelServesCurrent` holds with nothing expiring (`MC_kcache.cfg`), and
`formal/reval.tla` has no fairness on an expiry. What may change unseen is
replied with a zero timeout instead: a file open for writing, or written in
this run until the kernel's last `FORGET` of it, and a removed object
(`DirCacheFS::AttrTimeoutFor`); times the backing reported that are no
times (`ReplyTimeoutFor`); a btrfs subvolume's stub, and a placeholder's
entry (`StubEntry`); a reply made from the row when phase 3 failed
(`EntryAfterPhase2`, `Link`), or for a directory whose attributes cannot be
read (["A name whose attributes cannot be
read"](#a-name-whose-attributes-cannot-be-read)).

The value on the wire: libfuse turns the infinite `absl::Duration` into
`+inf` seconds and replies `ULONG_MAX` seconds and 999999999 ns
(`lib/fuse_lowlevel.c:calc_timeout_sec` and `calc_timeout_nsec`, libfuse
3.18.2: anything above `(double) ULONG_MAX` is `ULONG_MAX`).
`fs/fuse/dir.c:fuse_time_to_jiffies` passes it to
`kernel/time/time.c:timespec64_to_jiffies`, which clamps any count of
seconds from `MAX_SEC_IN_JIFFIES` up to about `MAX_JIFFY_OFFSET` jiffies
(`include/linux/jiffies.h`: `LONG_MAX >> 1`, 2^62 on a 64-bit kernel,
millions of years at any `HZ`), and the expiry it stores, `get_jiffies_64()`
plus that, stays ahead of now for `time_before64` (`fuse_dentry_revalidate`,
`fuse_update_get_attr`; all Linux v6.12 and v7.3-rc7). The guest test
`kernel_facts_test.cc:FuseTimeoutFactsTest.TheLongestTimeoutHasNotEndedAtTheNextWalk`
pins it: with that timeout a second stat of a name, a missing name and
attributes asks nothing. A finite count of seconds near 2^64 would not do:
2^64 is exactly a double, `t > (double) ULONG_MAX` is false for it, and its
conversion to `unsigned long` is undefined.

### A name whose attributes cannot be read

The kernel asks dcfs again for a name it holds at each `mkdir` or exclusive
create of it, at a rename onto it and when it retries after `ESTALE`, whatever
the entry's timeout (`fuse_dentry_revalidate`, Linux v7.3-rc7 and v6.12). An
error but `ENOMEM` and `EINTR` has it drop the name, and detach every mount on
it or below (`fs/dcache.c:d_invalidate`), without a word: a `mkdir -p` through a
bind mount over a dcfs directory could take the mount away when the backing
could not be read, or the cache's disk was full (row F3103). Pinned:
`FuseRevalidateFactsTest.AFailedLookupDetachesWhatIsMountedOnTheName`.

So a LOOKUP whose name and object the cache knows does not fail for the
object's attributes, if that is a directory
(`DirCacheFS::EntryOfKnownDirectory`): it gets the entry with the row's last
known ones and an attribute timeout of 0. The node id, the generation and the
type, which the kernel compares (`fuse_stale_inode`), are the row's own and
never change; the others may be old, and nobody is served them (pinned:
`FusePermissionFactsTest.AWalkAsksForAttributesWhoseTimeoutHasEnded`):

- a `stat` sends a GETATTR, which gets the error (one with
  `AT_STATX_DONT_SYNC` is served the old ones, as it asks for);
- so does every walk through the directory: `fuse_permission` asks again first
  when the timeout has ended, before it looks at the mode. In an RCU walk
  `fuse_perm_getattr` says `-ECHILD`, and the walk is done again with a
  reference; one that starts at a descriptor already open begins with the same
  check (`fs/namei.c:may_lookup`, whose shortcuts are for filesystems that ask
  for them, which FUSE does not). Only the directory descriptor's own reads
  need no permission, as natively;
- the kernel checks a chmod's owner, and a sticky directory's at an unlink or
  rename, without asking first. Those changes run as the caller ("Caller
  credentials"), so the backing filesystem judges again. Of the directory this
  is read, not pinned: an unlink that the kernel lets through is the caller's.

`formal/kcache.tla`'s `LookupUnread` is this step: with the usual timeout the
kernel serves the old attributes (`known_bugs/kcache_unread_lookup_timeout`).

A file gets the error still. The kernel installs a reply's size whatever the
timeout, and without passthrough an `O_APPEND` write goes to the size it holds
(`fuse_cache_write_iter`), so an old one could have it write over data. Pinned
for the held size:
`FuseRequestFactsTest.AnUnappendedWriteOfAnAppendingFileCarriesItsOffset`. That
a reply installs it is read, and nothing rests on it: a file has the error. To
answer for a file that nobody has open would take a count of all opens, and an
open that the kernel has allowed already may be on its way. A directory whose
row never had times (the backing reported none that is a time) gets the error
too: there is nothing to answer.

A stub and a `mountpoints` name need none of this: they are answered
without the disk. But a snapshot's placeholder is made from its parent's
attributes at each walk; when those cannot be read the kernel gets the instance
it holds (`DirCacheFS::PlaceholderAttr`). A daemon that has died answers nothing
(`docs/limitations.md`).
`test/qemu/guest/fault_lookup_test.cc:MountOverANameTest` shows each beside the
native answer.

### Errors the kernel remembers

At an `ENOSYS` the kernel takes the operation for one that dcfs does not have,
and asks for it no more while the mount lasts: an `fsync` and a `close` then
succeed without dcfs, and ACLs are not asked for (`fuse_fsync`, `fuse_flush`,
`fs/fuse/file.c`; `fuse_getxattr`, `fs/fuse/xattr.c`; Linux v7.3-rc7 and v6.12).
Pinned: `FuseEnosysFactsTest.AnOpAnsweredEnosysIsAskedForNoMore`.
A backing call can fail with it although the kernel has the call, under a
seccomp filter that does not know it: a container runtime's, or one of systemd's
with `SystemCallErrorNumber=ENOSYS`. So an errno known only at run time goes to
the kernel by `ReplyError::IfError`, which makes `EOPNOTSUPP` of an `ENOSYS`,
and only the opcodes that dcfs does not serve are answered `ENOSYS`, by name
(`FuseRequest::ReplyUnsupported`). fusewire's `proofs/proof_only/harness_reply.cc`
proves the first for every int.

### Why the kernel is not told

dcfs updates its own cache but does not tell the kernel of a change it
finds behind its back: no `fuse_lowlevel_notify_inval_entry` or
`_inval_inode` for it (amendment 11). The
kernel keeps its cached attributes and dentries until it evicts them: dcfs
replies them with a timeout that never ends
(`dcfs/dir_cache_fs_internal.h:kKernelCacheTimeout`), so an out-of-band change can
stay unseen through the mount until the unmount. The reason is a deadlock
in the single-threaded design:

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
staleness until the kernel evicts what it cached. (The deadlock analysis is
from reading the kernel source; it was not reproduced in a test.) This is
about changes made behind dcfs's back. For changes of its own dcfs does
send one notification, an attributes-only `_inval_inode`, which takes no
inode lock (`DirCacheFS::DropKernelAttrs`, `dcfs/kernel_cache.h`; see
[Phase 3](#phase-3) and "Ioctls" under "copy_file_range, reflinks, ioctls
and O_TMPFILE").

## Caller credentials

dcfs runs as root, but a backing syscall made for a FUSE request must
behave as if the caller had made it: new objects must belong to the caller
(and take their group from the caller or from a setgid parent), and the
rules for chown, utimes, truncate, xattrs and sticky directories must be
decided for the caller. `AsCaller` in `as_caller.h` switches the thread's
filesystem credentials around exactly one syscall, the approach virtiofsd
and nfsd take:

- `setfsgid`, then the caller's supplementary groups through the raw
  per-thread `setgroups` system call (glibc's wrapper applies it to every
  thread), then `setfsuid`; each is read back, since `setfsuid` and
  `setfsgid` report no errors, and a switch that did not take fails with
  `EPERM`;
- afterwards, back to root: fsuid, then the groups, then fsgid
  (`RestoreRoot`), the first that fails ending the process. A
  restore that fails (`setgroups` can fail with `ENOMEM`) leaves the thread
  running as the wrong user, so the process ends at once:
  `ExitAfterFailedCredentialRestore` (`dcfs/as_caller.cc`, style 1.6b) logs
  why, flushes the log sinks and `_Exit`s with `kMountExitFailure`, running
  no destructor and no shutdown code, which could touch the backing as the
  wrong user (russ, 2026-12-17: "Running as the wrong user is a huge risk
  in that case since we won't remember."). Nothing is synced or closed in
  order: the next start finds the cache as a crash leaves it and recovers
  it (`FailedRestoreTest`), and the dirty set is kept for that recovery.
  Its mount stays, dead, until the administrator unmounts it, as after any
  shutdown: dcfs never unmounts itself (russ, 2026-12-11: "Yes, on a signal
  just leave a dead mount."). What the
  request had made unknown stays unknown and dirty: the tri-state rule
  holds.

One function does this for every such syscall (`RunAsCaller`), and
`tools/banned_symbols.txt` lets nothing else that serves a request change
credentials, so what `//dcfs:as_caller_test` shows holds for each of them:
whatever the calls of the switch answer, the syscall runs as the caller or
not at all, and afterwards the thread is root's again or the process has
ended.

Caller identity comes from the FUSE request (`fuse_req_ctx`), and the
supplementary groups from `<pid>/task/<pid>/status` for the
request's pid, read through the descriptor on `/proc` that the daemon
opens at startup (`ProcDir::ReadCredentials`, `fusewire/proc_dir.h`;
never a `/proc/...` path after startup, and `mount.dcfs` refuses to start
unless `/proc` is procfs of its own pid namespace, its `self/status`
showing one pid, the daemon's: FUSE sends a caller's pid in that
namespace, and another's `/proc` would name another process by it),
which any process may read. Only requests a process makes (the mutations
above) read them; the kernel's own requests (`FORGET`, `BATCH_FORGET`,
`INTERRUPT`) carry no
caller and never do. A pid of 0 comes only from a caller outside the
daemon's pid namespace (the kernel sends `pid_nr_ns` of the caller in the
mount's namespace, 0 if it has none there, fs/fuse/req.c:13 (Linux
v7.3-rc7)) and names no process, so `FuseRequest` holds it as no pid and
reads nothing for it: its uid and gid are real, and the request runs with
no groups, with a WARNING (at most one per minute for the daemon) for the
administrator, who can run the daemon in the callers' pid namespace. The
unit tests forge requests of root with their own pid, and another's with that of
a thread of theirs that has the uid, so they read real groups and log nothing.

The groups of two kinds of caller are not in `/proc`: of the one just named,
and of an nfsd acting for its client, whose thread shows its own ids
(`Credentials::groups_unknown`). The backing filesystem would refuse such a
caller what only one of its groups allows, and NFS clients get much by their
groups. So where a call asks for the mode or the ACL of a directory or of an
object, its one system call has `CAP_DAC_OVERRIDE`:

- a create, a mknod, a mkdir, a symlink, a rename, an unlink, an rmdir and an
  `O_TMPFILE` ask for the right to write to the directory
  (`DirCacheFS::CallerTheKernelJudged`);
- a set or a removal of a `user.*` xattr asks for the right to write to the
  object, and a read of one that no cache has for the right to read it
  (`fs/xattr.c:xattr_permission`, Linux v6.18; the same function);
- both times set to now ask for the owner, or the right to write to the object
  (`fs/attr.c:may_setattr`, Linux v6.18; `ChangeTimes`).

A chgrp by the object's owner asks whether the caller is in the new group. So
that one call is made as one who is (`SetAttrFd`): the kernel lets an owner who
is no root give it to no other group (`fs/attr.c:chgrp_ok`, Linux v6.18).

This rests on `default_permissions`: before the kernel sent the request it asked
the same of the caller, with its true groups. Every other question is still the
backing's to ask of the caller's own uid: who owns the object, for a chmod, a
chown, an ACL, a given time and in a sticky directory, and who holds another
capability, for a `trusted.*` or a `security.*` xattr. Nothing is added for a
caller whose groups are known, or where the filesystem judges the caller itself
(`BackingFilesystem::checks_the_requester`).

Between the kernel's check and the call the mode can change only behind dcfs:
the kernel holds the lock of the directory, or of the object that changes, from
the one until dcfs has answered, and a chmod through the mount waits for it
(`fs/open.c:chmod_common`, `fs/namei.c:filename_create`, `lock_rename` and
`lookup_open`, `fs/xattr.c:vfs_setxattr`, Linux v6.18). A change behind dcfs in
that time would let the caller do what it might a moment before. A hard link has
the same window, for every caller (`LinkFd`).

The making of a file has `CAP_FSETID` too, as the kernel has already taken
setgid from the mode of one who is not in the directory's group
(`RequiredToMakeAFile`; `kernel_facts_test`'s
`SetgidIsAskedForByAMemberOfTheGroupAlone` pins it). The tests of all this are
`nfs_test`'s `AMemberOfADirectorysGroupChangesItAsNatively` and
`AFileOfAnothersGroupIsNotSetgidAsNatively`, and those of what nfsd does over
the disk itself `kernel_facts_nfs_test`'s `AMemberOfADirectorysGroupChangesIt`
and `AFileOfAnothersGroupIsNotSetgid`.

Whether the caller holds `CAP_FSETID` is asked in four cases only, a
write of a file that carried `security.capability`, a chown, a SETATTR
that removes privilege and a set of the access ACL (all below; the last
three ask it of the caller's own user namespace, over the file's owner and
group). `/proc` vouches for
it only where the status file shows it with the request's uid as the
filesystem uid (a kernel caller acting with overridden credentials, nfsd
for a client, shows its own), from the same read of the status file
that gave the groups, and then by the task's user namespace: for the
init-namespace question (`FuseRequest::CallerHasCapFsetid`) its
`/proc/<pid>/ns/user` is dcfs's; for the namespaced one
(`FuseRequest::CallerHasNamespacedCapFsetidOver`) it is not dcfs's, and
its `uid_map` and `gid_map` map the file's owner and group
(`ProcDir::MapsUid`, `MapsGid`: the kernel's
kernel/capability.c:capable_wrt_inode_uidgid (Linux v7.3-rc7)). The
kernel's question is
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
fs/proc/namespaces.c:63 (Linux v7.3-rc7)), which the daemon has through
`CAP_SYS_PTRACE` unless a security module refuses it
(kernel/ptrace.c:__ptrace_may_access (Linux v6.18.68)). Wherever `/proc`
cannot vouch (that refusal, a pid of 0, a caller that exited), the caller
is taken to lack it, with a WARNING (at most one per minute).

dcfs requires a fully privileged root (russ, 2026-12-10, on a daemon
without `CAP_SYS_PTRACE`: "Yes, refuse to start. dcfs requires a fully
privileged root to run"). `mount.dcfs` refuses to start unless its
effective and permitted sets hold every capability the kernel headers
name, and its refusal names each one missing and the sets it is missing
from (`RequireFullPrivileges`, `dcfs/backing.h`;
`caller_capabilities_test`'s
`MountDcfsRefusesADaemonWithoutEveryCapability`). There is no degraded
mode. Every capability, not only those dcfs asks for itself
(`CAP_SYS_ADMIN`, `CAP_DAC_READ_SEARCH`, `CAP_SETUID`, `CAP_SETGID`,
`CAP_FSETID`, `CAP_SYS_PTRACE`): a backing call made for a caller carries
the caller's capabilities from the daemon's (below), so one the daemon
lacked would be one a caller loses on the backing where the native call
keeps it. The bounding set is not read: what dcfs uses is its
permitted and effective sets, and a capability the permitted set lacks is
refused whatever its cause. An exec as root makes the permitted set the
union of the bounding and inheritable sets
(security/commoncap.c:handle_privileged_root (Linux v6.18.68)), so a
capability dropped from the bounding set is refused unless the
inheritable set kept it, and then the daemon holds it; beyond that a
bounding set limits only the programs a process executes, and the daemon
executes none while it serves.

A non-root caller's filesystem capabilities (`CAP_FS_SET`,
`kFilesystemCapabilities`, include/linux/capability.h:CAP_FS_SET (Linux
v7.3-rc7)) come from the same read, vouched for the same way
(`Credentials::capabilities`, `CapabilitiesShown`, F1374): the bits of the
status file's `CapEff` in that set, only where it shows the request's uid
as the filesystem uid and the task's user namespace is dcfs's. The switch
to a nonzero fsuid drops them from the effective set
(security/commoncap.c:cap_task_fix_setuid (Linux v7.3-rc7)), so without
them a caller holding `CAP_CHOWN`, `CAP_FOWNER` or `CAP_DAC_OVERRIDE`
failed on the backing filesystem calls the kernel had already allowed on
the FUSE side (`caller_capabilities_test`'s
`ANonRootCallersCapabilitiesReachTheBacking`, each case against the
backing filesystem natively). Every switch to the caller (`AsCaller`)
raises exactly those the caller holds, from the daemon's permitted set,
which holds every one (`CallerEffective`), never one more; root keeps all
of its own. The
backing filesystem then decides with the caller's own capabilities, as
natively, and stays a second check of what the caller may do. The design
fails closed: a capability `/proc` cannot vouch for is not raised, and the
request may fail where a native one succeeds. Two such differences from
native are known and kept (russ, 2026-12-10). A caller in another user
namespace gets none, with no WARNING, even where the kernel would count
its namespace's capabilities over the inode (per capability and per inode:
`capable_wrt_inode_uidgid`). A caller acting under overridden credentials
(nfsd for a client, overlayfs as its mounter, an io_uring worker) gets
none where its status shows another fsuid. A caller `/proc` cannot vouch
for otherwise (a caller that exited, a security module's refusal)
gets none, with a WARNING (at most one per minute).

Overridden credentials can also err the other way, which does not fail
closed. `/proc` shows the task's own credentials (`task_cap`'s
`__task_cred`, fs/proc/array.c (Linux v7.3-rc7)), not the overriding
ones the kernel checked on the FUSE side. Where the task's own fsuid
equals the overriding fsuid, `CapabilitiesShown` vouches for the task's
own `CapEff`: an unprivileged overlayfs mounter's uid shared by a task
that holds capabilities the mounter's credentials lack, or an io_uring
worker whose process gained a capability after it submitted. The backing
call can then be given capabilities, `CAP_SYS_RESOURCE` included, that
the credentials the request was made with do not hold. The kernel's
FUSE-side check (`default_permissions`) still ran with the overriding
credentials, which bounds what the request can ask for, but not what the
backing filesystem decides with the capabilities dcfs raises. This was
not reproduced.

Beyond the filesystem set, a backing call made as a caller other than
root carries exactly the caller's capabilities (russ, 2026-12-10).
`Credentials::capabilities` is the caller's whole `CapEff`, vouched for
as above (`kEveryCapability`), and `AsCaller` sets the effective set to
it, from the daemon's permitted set, plus what the call requires
(`CAP_FSETID` for the four calls below) (`CallerEffective`). That raises
the filesystem capabilities the switch took out and takes out the rest
of the daemon's the caller lacks, which the switch leaves, since they are
not in `CAP_FS_SET`. The one that changes what a backing call does is
`CAP_SYS_RESOURCE`: it lets ext4 give the blocks reserved for root
(fs/ext4/balloc.c:ext4_has_free_clusters), and lets quota hard limits
(fs/quota/dquot.c:ignore_hardlimit) and, under `quota_override`, btrfs
qgroup limits (fs/btrfs/qgroup.c:qgroup_reserve) be skipped (all Linux
v7.3-rc7). xfs has no such allowance: its quota exempts the dquot of id 0
(fs/xfs/xfs_trans_dquot.c:xfs_trans_dqresv), and the owner is already the
caller. ext4's other two ways into the reserve, the `resuid` and the
`resgid`, ask the fsuid and the groups, which the switch already makes
the caller's. The others the daemon holds (`CAP_SYS_ADMIN`, `CAP_SETUID`,
`CAP_SYS_PTRACE`, ...) go too, as the native call would go without them:
`CAP_SYS_ADMIN` decides `trusted.*` xattrs, which the kernel has already
allowed on the FUSE side only for a caller holding it, and which `/proc`
then shows. One stays: `CAP_SETFCAP`, which the kernel's own killpriv
removal of `security.capability` needs, sent as the caller (a REMOVEXATTR
that the native kernel makes internally, with no check); a caller's own
request for that xattr is checked with its own capabilities on the FUSE
side. The switch back to fsuid 0 raises `CAP_FS_SET` alone
(cap_task_fix_setuid), so a call that took a capability out puts the sets
read before back with a `capset`, before that switch (which needs
`CAP_SETUID` and `CAP_SETGID`), on every path; one that fails ends the
process, as a failed switch back does. Unknown means absent: a caller `/proc`
cannot vouch for gets none of them. Root's calls keep every capability
of the daemon's, except at the sites listed under rule 2 below (FITRIM,
the label set, the journal-data flag). A root caller that dropped
`CAP_SYS_RESOURCE` still gets ext4's reserve through the default
`resuid` 0, as natively (`ARootWithoutCapSysResourceGetsTheReserveAsNatively`).
`caller_capabilities_test`'s `CallsAsTheCallerUseRootsReserveAsNatively`
checks a fallocate and a mkdir at the reserve, natively and through dcfs,
for a caller with and without `CAP_SYS_RESOURCE`; `backing_fault_test`
checks the sets.

**Which capabilities a uid-0 request carries** (F1471; russ, 2026-12-11
and 2026-12-12). FUSE sends a request's uid, gid and pid, not its
capabilities, and `/proc` shows the calling task's own credentials, which
are not the request's where a kernel path acts with others inside the
task: overlayfs acts on its layers with its mounter's
(fs/overlayfs/copy_up.c:ovl_copy_up_flags, fs/overlayfs/inode.c:
ovl_fileattr_set, `with_ovl_creds` (Linux v7.3-rc7)), so its requests of
a layer on dcfs carry uid 0 and the pid of a caller that may be root
without some capability, or not root at all. A uid-0 request's backing
call therefore follows three rules.

1. A check the kernel's FUSE side makes before it sends the request runs
   against the credentials whose fsuid fills the request's uid, so the
   request's arrival is the proof: for those the call keeps the daemon's
   capabilities, as for every uid-0 call. These are `trusted.*` xattr
   sets, gets and removals (`CAP_SYS_ADMIN`), a chown (`CAP_CHOWN`), a
   device mknod (`CAP_MKNOD`), the immutable and append-only flags
   (`CAP_LINUX_IMMUTABLE`), and DAC and ownership (`default_permissions`;
   `CAP_DAC_OVERRIDE`, `CAP_FOWNER`), pinned by `kernel_facts_test`'s
   `FuseCheckedCapabilityFactsTest`. This is what lets overlayfs's
   requests go as on the disk (`overlay_over_dcfs_test`'s
   `OverlayOverDcfsTest`). It grants nothing to a caller other than root.

   One such request proves nothing of `CAP_FOWNER` (F3198). A chown that
   clears setuid or setgid changes the mode, which natively needs the
   owner or a holder; `fuse_setattr` takes that change out before the
   kernel asks (`FuseSetattrFactsTest`'s
   `AChownThatClearsSetuidIsNotAskedOfTheCaller`). So the backing's chown
   runs without `CAP_FOWNER` where `/proc` shows a task of fsuid 0 that
   does not hold it over the inode, in dcfs's user namespace or its own
   (`FuseRequest::CallerIsShownWithout`), and the backing refuses what it
   refuses natively (`caller_capabilities_test`'s
   `ARootWithoutCapFownerChownsAsNatively`,
   `ANamespacesRootChownsAsNatively`). Unknown means held here, unlike in
   rule 2: a dcfs that runs in a pid namespace of its own sees no caller
   outside it, so taking the capability as absent would refuse the
   machine's own root such a chown, and taking it as held lets a root
   without `CAP_FOWNER` make one that natively it may not (F3193). overlayfs
   asks the calling task itself first, with that mode still in
   (fs/overlayfs/inode.c:ovl_setattr (Linux v7.3-rc7)), and its own
   chowns, of files it just made, clear no bit
   (`AnUpperOnDcfsTakesChownsAsOnTheDisk`). An overlayfs that is mounted
   with an id map (Linux 7.3) asks the task about the owner that it has
   mapped, though, and dcfs sees the same task and another owner. The
   request does not say that it came through one, so where the task's
   mount table lists such an overlayfs the capability counts as held too
   (`FuseRequest::CallerIsShownWithout`, `ProcDir::SeesAnIdmappedOverlay`;
   `AnIdmappedOverlayTakesChownsAsOnTheDisk`). The table is read only for
   a root shown to lack the capability. Two differences from the backing
   are left, which russ allowed until kernel patch 4 (2026-12-26: "Yes"):
   that root's chown on dcfs itself passes meanwhile, and one through an
   overlayfs that its table does not list is refused, however the root
   holds it: by a descriptor from another container, by one from outside
   its root directory after a `chroot`, or by one of an overlayfs that is
   mounted nowhere.
2. At three sites whose check only the backing makes, the call gets the
   caller's own capability as `/proc` shows it
   (`FuseRequest::CallerWithItsCapabilities`), uid 0 included: FITRIM and
   a label set (`CAP_SYS_ADMIN`; `FilesystemIoctlFd`;
   `ARootWithoutCapSysAdminIsRefusedATrimAsNatively`,
   `ARootWithoutCapSysAdminIsRefusedALabelSetAsNatively`), and ext4's
   journal-data flag on `FS_IOC_SETFLAGS` (`CAP_SYS_RESOURCE`,
   fs/ext4/ioctl.c:ext4_ioctl_setflags (Linux v7.3-rc7);
   `ARootSetsJournalDataOnlyWithCapSysResourceAsNatively`,
   `dir_cache_fs_ioctl_test`'s `AFlagsSetCarriesTheCallersOwnCapSysResource`).
   Unknown means absent here too, a known limit: a root `/proc` cannot
   vouch for (a caller outside dcfs's pid namespace, which comes with pid
   0, as a privileged container's; one that exited; one in another user
   namespace) trims, relabels and sets the journal-data flag with none,
   and is refused where the disk lets it
   (`ARootOutsideDcfsPidNamespaceTrimsWithoutCapSysAdmin`,
   `ARootOutsideDcfsPidNamespaceSetsFlagsWithoutCapSysResource`). For the
   flags, `FlagsSetFd` takes out `CAP_SYS_RESOURCE` alone and
   keeps the daemon's other capabilities: the backing's own
   `vfs_fileattr_set` repeats the ownership and immutable checks, which
   must pass for what overlayfs forwards with its mounter's credentials
   (a copy-up's `FS_NOATIME_FL`, a chattr through it), whatever the
   caller's `/proc` shows (`AnUpperOnDcfsTakesFileFlagsAsOnTheDisk`).
   overlayfs takes `CAP_SYS_RESOURCE` out of its mounter's credentials
   (fs/overlayfs/super.c:ovl_fill_super_creds (Linux v7.3-rc7)), so a chattr
   +j through an overlayfs is refused on the disk; through dcfs too,
   except for a caller that holds `CAP_SYS_RESOURCE` itself, which
   `/proc` shows. Undecided (F1471): xfs's `FS_IOC_FSSETXATTR` clears
   setuid and setgid unless the caller holds `CAP_FSETID`
   (fs/xfs/xfs_ioctl.c:xfs_fileattr_set (Linux v7.3-rc7)), and root keeps
   the daemon's there, so a root without it keeps them through dcfs
   (`ARootWithoutCapFsetidKeepsSetIdOnXfsThroughDcfs`); the caller's own
   would make an overlayfs with its upper on dcfs over xfs clear them
   where on xfs itself it keeps them, since `ovl_fileattr_set` forwards
   that ioctl with its mounter's credentials.

   Every other call made for a root goes without `CAP_SYS_RESOURCE` where
   `/proc` shows that its effective set lacks it, or that it holds it in
   another user namespace only (`Credentials::lacks_cap_sys_resource`,
   which `FuseRequest::Caller` sets). Only the backing asks for it: a
   quota's hard limit does not hold its holder
   (fs/quota/dquot.c:ignore_hardlimit), nor do btrfs's qgroup limits under
   `quota_override` (fs/btrfs/qgroup.c:qgroup_reserve, not tested), nor
   ext4's reserve (fs/ext4/balloc.c:ext4_has_free_clusters), which is also
   the reserved uid's, root by default
   (`ARootGoesPastAQuotaWithCapSysResourceAlone`,
   `ANamespacesRootIsHeldByAQuotaAsNatively`,
   `ARootWithoutCapSysResourceGetsTheReserveAsNatively`). Unknown means
   held here: a dcfs in a pid namespace of its own would otherwise hold the
   machine's root to limits that natively do not hold it. So two callers
   still get another answer than on the disk. A write through an overlayfs
   whose upper is on dcfs comes with its mounter's uid 0 from a task that
   shows a user's: it passes a quota that natively holds it, as overlayfs
   takes the capability out of its mounter's credentials. And a request of
   io_uring made with a registered personality comes from a task that shows
   its own credentials, not the personality's: a root without the
   capability that names a personality with it is held, and natively is
   not. One check still sees the daemon's capability on a
   uid-0 call: xfs's `CAP_FSETID` on `FS_IOC_FSSETXATTR`, undecided above
   (F1471; all Linux v7.3-rc7).
3. The exception (russ, 2026-12-12): `trusted.*` names are listed to
   every uid-0 request, whatever its capabilities
   (`DirCacheFS::ListsTrustedXattrs`), though ext4 and xfs list them only
   to a holder of `CAP_SYS_ADMIN`. A copy-up lists the lower file's
   xattrs with the mounter's credentials inside the calling task
   (fs/overlayfs/copy_up.c:ovl_copy_xattr (Linux v7.3-rc7)), and
   filtering by that caller's capabilities would leave `trusted.*`
   xattrs behind for every caller that is not full root
   (`ALowerOnDcfsTrustedXattrIsCopiedUpAsOnTheDisk`). Only names are
   exposed: a get of a `trusted.*` value without `CAP_SYS_ADMIN` is
   refused by the kernel before dcfs is asked (fs/xattr.c:xattr_permission
   (Linux v7.3-rc7)). `ARootWithoutCapSysAdminListsTrustedOnlyThroughDcfs`
   pins this decided limit.

Kernel threads and io_uring workers (`PF_KTHREAD`, `PF_IO_WORKER` in
`/proc/<pid>/stat`; `ProcFactsTest`'s
`AKernelThreadIsMarkedAndAUserThreadIsNot`) show their own credentials
in `/proc`, a kernel thread root's full set, while the request they make
may carry any. Rule 2 needs no guard for them: its calls are ioctls, and
io_uring has no ioctl operation (io_uring/opdef.c:io_issue_defs), a FUSE
file has no `uring_cmd` (only `/dev/fuse` has one,
fs/fuse/dev.c:fuse_dev_operations), and the one kernel-thread caller of a
file attribute set, ksmbd, changes `FS_COMPR_FL` alone
(fs/smb/server/vfs.c:__ksmbd_vfs_set_compression; all Linux v7.3-rc7),
never the journal-data flag. Nor does `CAP_SYS_RESOURCE` on the other calls
need one: a kernel thread shows it held, and an io_uring worker shows what the
task that made it had then, which is the request's own unless that task
changed it since or named a personality.
No request without a caller reaches a rule-2 call either: an ioctl
always has one, and dcfs asks for no writeback cache (below), so no
`WRITE` without a caller reaches the reserve.

The cost, per backing call made as a caller other than root under a
daemon that holds a capability the caller lacks (any root daemon): one
`capget` and two `capset`s (`backing_fault_test`'s
`ACallerCallsWithItsOwnCapabilitiesAlone` counts them), where before it made none, or a `capget` and
a `capset` for a caller with a filesystem capability; a write,
fallocate, `copy_file_range` or truncate added a `capget` and a `capset`
of its own for `CAP_FSETID`, which now goes into the same `capset` (three
where there were two or four). Where the effective set would not change,
one `capget` alone. A root caller's calls make none, except those four,
which make a `capget` (and a `capset` only where `CAP_FSETID` is out of
the effective set), one `capset` fewer than before. A root shown without
`CAP_SYS_RESOURCE` costs what another user does, and each request for a
root whose credentials dcfs reads one `stat` of its user namespace.

Passthrough writes are outside all of this. The kernel makes them itself
with the credentials of the thread that registered the backing file
(fs/fuse/backing.c:fuse_backing_open's `get_current_cred()`, kept by
fs/fuse/passthrough.c:fuse_passthrough_open, put on by
fs/backing-file.c:backing_file_write_iter and backing_file_splice_write
(Linux v7.3-rc7)), and dcfs registers it as root, once per inode for every
opener (the kernel takes one backing file per inode:
fs/fuse/iomode.c:fuse_inode_uncached_io_start). They run at fsuid 0,
ext4's default `resuid`, and with `CAP_SYS_RESOURCE`: they may use the
reserve and skip quota hard limits and, under `quota_override`, btrfs
qgroup limits (`APassthroughWriteUsesRootsReserve` pins the reserve,
`WhoMayExceedAQuotaThroughPassthrough` the quota on ext4). That stays,
documented, until the kernel judges them by the writer's rights (row 14 of
`docs/plan/notes/kernel-patches.md`; russ, 2026-12-26).
Stores through a passthrough mapping are the faulting task's own
(`backing_file_mmap` puts the credentials on around the mmap alone), as
natively. dcfs asks for no writeback cache (`DirCacheFS::Init`), and no
option turns it on: dcfs answers the `INIT` itself and never asks for
`FUSE_WRITEBACK_CACHE`, and no libfuse option reaches the mount (there is no
`fuse_opt`).

**Run as the caller:** `mkdirat`, `mknodat`, `symlinkat`,
`openat(O_CREAT)`, `linkat` (below), `unlinkat`, `renameat2`, the chown
(including the
otherwise empty `chown(path, -1, -1)` the kernel forwards, which still
updates ctime), a chmod the caller asked for (below), utimes, the truncate,
`setxattr`, `removexattr`,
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
`CAP_FSETID` included, and removes nothing either. A truncate that is to
clear the bits goes without `CAP_FSETID` instead (`TruncateAsCaller`; "Setuid
and setgid on writes" says when). A chown by a caller
that holds `CAP_FSETID` keeps it the same way (`AsCallerWithCapFsetidOf`
calls `AsCallerKeepingCapFsetid`), so that the backing filesystem decides
setgid as natively (below). A daemon without `CAP_FSETID` in its permitted
set would fail those four calls, and such a chown, with `EPERM` (the
`capset`'s), so `mount.dcfs` refuses to start without it (`RequireCapFsetid`, beside the root and user
namespace checks; `caller_capabilities_test`'s
`MountDcfsRefusesADaemonWithoutCapFsetid`); a thread that dropped it later
fails them so (`ATruncateFailsWhereTheDaemonLacksCapFsetid`). Phase 1 marks
the attributes unknown and phase 3
reads the mode back from the backing filesystem.

A chmod is the caller's when the SETATTR has a mode: under
`FUSE_HANDLE_KILLPRIV_V2` the kernel takes the mode out of a removal of its own
(`fuse_setattr`, fs/fuse/dir.c (Linux v7.3-rc7)). Pinned:
`FuseSetattrFactsTest.OnlyAChmodSendsAMode`. The kernel has judged it
(`setattr_prepare`), but by the owner and group it holds, without asking dcfs
again. Those are the old ones after a chown that dcfs could not read back, or a
SETATTR of several changes that failed after its chown: the old owner could
change the mode, and the owner set setgid for a group it is not in. Pinned:
`FuseSetattrFactsTest.AChmodIsJudgedByTheOwnerHeldAndNothingIsAsked`. So the
backing filesystem judges again, by its own. A caller in a user namespace
that maps the file's owner may change the mode by that namespace's `CAP_FOWNER`
(`inode_owner_or_capable`, fs/inode.c (Linux v7.3-rc7)), and where it maps the
group too, keep setgid by its `CAP_FSETID`. Pinned, each by its native half:
`CallerCapabilitiesTest.ANamespacedCapFownerHolderChangesTheModeOfItsIds`,
`CallerCapabilitiesTest.ANamespacedCapFsetidHolderKeepsSetgidThroughDcfs`. Those
two are raised for the
chmod (`FuseRequest::CallerModeCapabilitiesOver`, by the owner and
group just read), as the init namespace's are. `/proc` is asked for them only if
its status, read for every caller, shows one. Uid 0 keeps the daemon's.

The backing filesystem cannot judge setgid by groups that dcfs does not know
(`Credentials::groups_unknown`): `/proc` shows an nfsd thread's own credentials
and not its client's, and says nothing of a caller in another pid namespace. For
those a chmod with setgid runs with `CAP_FSETID`, and the bit stays as the
kernel left it, which has judged by the true groups; the owner is still judged
by the backing filesystem. What `/proc` shows of nfsd is read, not pinned: were
it the client's uid with the thread's own groups, a client's `chmod g+s` would
lose the bit. What that leaves open: while the kernel holds an old group, as
above, such a caller can set setgid for the new one without being in it.

The tests: `dir_cache_fs_privileges_test`'s
`ChmodAfterAnUnrecordedChownTest` and `ACallerOfUnknownGroupsSetsSetgid`,
`caller_capabilities_test`'s
`ANamespacedCapFownerHolderChangesTheModeOfItsIds`.

A `linkat` creates no new owner or group, but its name can take a block, which
ext4 gives out of root's reserve to root alone, and a quota charges. The call
has three capabilities, whoever the caller is. Two are for checks that the
kernel has made on the FUSE side with the caller's true credentials:
`CAP_DAC_OVERRIDE` for the right to change the directory, and `CAP_FOWNER` for
`protected_hardlinks` (fs/namei.c's `may_linkat`, Linux v6.18), to which an
nfsd's `LINK` is not subject. The backing filesystem could not repeat them: not
by a capability of the caller's user namespace, nor by groups that dcfs does not
know. The third, `CAP_DAC_READ_SEARCH`, is for `AT_EMPTY_PATH`, which else takes
a descriptor only from the credentials that opened it (`RelinkFactsTest`'s
`AUserLinksWhatRootOpenedByItsProcLinkAlone`). None lets the caller into the
reserve or past a quota, which ask for `CAP_SYS_RESOURCE`
(`PassthroughRightsFactsTest`'s `ALinkMadePastTheChecksKeepsToTheQuota`). The
tests: `caller_capabilities_test`'s `ALinkUsesRootsReserveAsNatively`,
`ANamespacedCapFownerHolderLinksTheFilesOfItsIds` and
`AUserLinksEachKindOfObjectAsNatively`, and
`dir_cache_fs_privileges_test`'s
`ACallerOfUnknownGroupsLinksByTheRightOfAGroup`.

A `truncate(2)` is made as one, by the object's path, and not as an
`ftruncate(2)`: xfs and btrfs leave the times where the file has that size
already, and set them at an `ftruncate(2)`. The kernel has checked that the
caller may write, so `CAP_DAC_OVERRIDE` is kept too, but on NFS
(`TruncateByPath`). A SETATTR with a handle is an `ftruncate(2)`'s. One of size
0 without a handle, of a file that is open, may be an `open(2)`'s with
`O_TRUNC`, which sets the times: it is made as an `ftruncate(2)`
(`IsTruncateByPath`; `per_open_flags_test`'s
`ASizeSetAgainMovesTheTimesAsNatively`). So is one of a size with the mtime of
now, which nfsd sends: an `ftruncate(2)` sets both in one change, where a
`utimensat(2)` after a truncate would need the owner and leave the file cut. It
goes through a descriptor that root opens, as nfsd has asked whether its client
may write and need have no file open.

A time set to now alone runs with `CAP_FOWNER` (`ChangeTimes`). The FUSE side
lets a `utimensat(2)` of it through for the owner alone. nfsd may send it for
anyone who may write, which natively needs no owner: for its client's `SETATTR`,
and where it learns that a client which holds the file's delegation wrote to it
(`fs/nfsd/nfs4state.c:cb_getattr_update_times`, Linux v6.18). An explicit time
needs the owner always, and both times to now need the owner or the right to
write, which the backing filesystem asks for itself: those run as the caller. So
does all of it where the filesystem judges the caller. An idmapped `SOURCE`
changes none of this: the capability counts for the ids that its mount shows,
and not over an owner that has none there. The test of both is
`nfs_test`'s `AWriterWhoIsNotTheOwnerChangesAFileAsNatively`, and that of what
nfsd does over the disk itself is `kernel_facts_nfs_test`'s
`AWriterWhoIsNotTheOwnerTruncatesAndSetsTheMtimeToNow`.

**Stay root:**

- reaching objects: `open_by_handle_at` needs `CAP_DAC_READ_SEARCH`, which
  the kernel drops while fsuid is not 0 (together with every other
  filesystem capability), and the `/proc/self/fd` reopens, the one a
  truncate's `ftruncate` goes through included (a truncate needs no
  permission beyond the one the kernel checked on the FUSE side, and an
  `ftruncate` of a descriptor the caller opened for writing must work
  even where the file's mode no longer grants it). There is no reopen where
  dcfs holds a write descriptor (`BackingFile::write_fd`): the `ftruncate`
  goes through that, which writes even to a file that became immutable since;
- the setuid and setgid removal for a write (below): a mode change that a
  non-owner's own chmod would be refused;
- opening an existing file, and every probe, read and refresh.

On NFS the server is asked as the caller before the open and the `linkat`, and
a `chmod` runs as the caller ("Who gets in").

**Setuid and setgid on writes** (steps 17.2b, 17.2e). A write, fallocate,
copy_file_range, truncate or chown by a caller without `CAP_FSETID`
clears setuid, and setgid where the file is group-executable or the
caller is outside its group (`setattr_should_drop_suidgid`, fs/attr.c:63-77
(Linux v7.3-rc7)); a chown clears setuid from anyone (`chown_common`,
fs/open.c:816-818 (Linux v7.3-rc7)). dcfs negotiates
`FUSE_HANDLE_KILLPRIV_V2`, which leaves that to the filesystem, and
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
  fs/attr.c:42, asks `capable_wrt_inode_uidgid`, which is `ns_capable` in the
  caller's namespace with the inode's ids mapped there,
  kernel/capability.c:490-497 (Linux v7.3-rc7)). The flag cannot say so,
  so dcfs asks /proc itself when it applies the removal
  (`FuseRequest::CallerHasNamespacedCapFsetidOver`): the caller's `CapEff` is
  its capability in its own user namespace, and that namespace's `uid_map` and
  `gid_map` must map the inode's owner and group. Then setgid stays, as
  natively, on a truncate and on a write whose removal the kernel sends for
  setuid (`Credentials::cap_fsetid_over_inode`, read by
  `SuidgidClearedByWrite`; `caller_capabilities_test`'s
  `ANamespacedCapFsetidHolderKeepsSetgidThroughDcfs` and `setid_diff`'s
  `usernsmapped` cases; F846, russ, 2026-11-10: "Fix dcfs to match"). The
  setuid bit still goes: it needs `CAP_FSETID` in the init namespace. An
  unreadable or unverifiable answer is "no capability", the safe side. An
  `O_TRUNC` open is covered too: dcfs leaves `FUSE_ATOMIC_O_TRUNC`
  off, so the open arrives as the truncate's SETATTR, with the flag
  (`ANamespacedCapFsetidHolderKeepsSetgidOnAnOTruncOpen`), and so is a
  truncate of a removed object
  (`ANamespacedHolderKeepsSetgidOnATruncateOfARemovedObject`). dcfs
  obeys the flag both ways, whatever the uid: without it the truncate keeps
  `CAP_FSETID` and clears nothing, and with it the truncate runs without, so
  that the backing filesystem clears what it clears natively, in the one
  change. A chmod after it would set the ctime where a `truncate(2)` to the
  size that the file has does not, and would fail on a file that became
  immutable since the open, once the file was cut
  (`tools/parser_proof/proof_only/harness_attribute_change.cc` proves both).
  For a caller with `CAP_FSETID` in its own namespace alone, which the backing
  filesystem cannot see, the truncate runs with the file's group as its fsgid:
  that keeps setgid and not setuid, by the same rule. A chown of a
  non-directory that changes its owner or group arrives with
  `FATTR_KILL_SUIDGID` always (fs/fuse/dir.c:fuse_do_setattr
  (Linux v7.3-rc7)), a `chown(path, -1, -1)` without it; neither says
  anything of the caller's capabilities. The chown runs as the caller, so
  the backing filesystem clears the bits by its own rule, and with
  `CAP_FSETID` in its effective set exactly when the caller holds it over
  the file, in the init user namespace or in its own one that maps the
  file's owner and group (`FuseRequest::CallerHasCapFsetid` or
  `CallerHasNamespacedCapFsetidOver`, read into
  `Credentials::cap_fsetid_wrt_inode` for a chown and an access ACL's set
  alone; backing.cc's
  `AsCallerWithCapFsetidOf` raises a holder's for a nonzero fsuid and
  lowers a non-holder's for fsuid 0 alone, as no other fsuid has it), so
  `setattr_should_drop_sgid` decides as natively. Without
  that, the chown would keep the capabilities `AsCaller` leaves,
  `CAP_FSETID` for fsuid 0 and none for any other: root without it, or
  root of a user namespace that does not map the file's group, would keep
  setgid on a chown of a file without group execute whose group it is not
  in (F1047), and a non-root holder's `chown(path, -1, -1)` of another's
  such file would fail with `EPERM` (F1048). In `setid_diff` these chown
  cases answer as natively: every `2666-nofsetid-chown*`,
  `2666-userns-chown*`, `6666-nofsetid-chown*`, `6666-userns-chown*`,
  `sgid2b-sgid-nofsetid-chown*` and `sgid2b-sgid-fsetid-chown*` case, a
  writable hold and file capabilities included (those callers are uid 0,
  the owner of the file, so their native chown succeeds), and every
  `2666-fsetid-chown*` case.
  `AChownKeepsSetgidExactlyWhereTheCallerHoldsCapFsetid` pins, on a
  setgid file without group execute and with no open for writing: root
  keeps setgid with `CAP_FSETID`, and loses it without, by
  `chown(path, -1, -1)` and by a chown to the file's group alike, unless
  it is in the file's group (pinned by `chown(path, -1, -1)` alone); a
  non-root caller outside the group keeps it by
  `chown(path, -1, -1)` of root's file with `CAP_FSETID` and fails with
  `EPERM` without; and a holder still fails with `EPERM` on a file that
  is setuid too. An
  unverifiable caller is taken as lacking it, the safe side. A write that
  does not go through passthrough is served by `WriteFile`, which keeps
  `CAP_FSETID` as the fallocate does:
  the kernel sent its removal first (below), and the
  `FUSE_WRITE_KILL_SUIDGID` it carries, which the pinned libfuse 3.18.2
  does not hand over, is not needed. A CREATE with `O_TRUNC` carries `FUSE_OPEN_KILL_SUIDGID`. It
  makes a new file, which no open truncates; but where something behind dcfs
  made one at the name, and dcfs opens that (`OpenFileAt`), the open goes
  without `CAP_FSETID` if the flag is there, and so clears the bits.
  A caller that holds `CAP_FSETID` in a user namespace of its own natively
  keeps setgid there, and loses it here: dcfs opens the file only for a
  caller of which `/proc` shows no program (`CallerIsShownAProgram`), so it
  cannot know that.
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
  (`DirCacheFS::Setattr`), unless the caller's system call is such a chown
  (the next item). If no
  REMOVEXATTR of `security.capability` came right before it
  (`BackingFile::capability_removed`), the writer lacks `CAP_FSETID`
  whatever `/proc` says, and dcfs clears, as root, what that writer's own
  write clears (`FUSE_SET_ATTR_KILL_PRIV`, `SuidgidClearedByWrite`: setuid,
  and setgid with group execute or for a writer outside the group), with
  no `/proc` read of its capabilities. After one, the writer may hold
  `CAP_FSETID`, and the bits stay where `/proc` vouches for it (above);
  otherwise they go as for a writer without it. dcfs runs no chown for it:
  run as the caller's chown, it failed a non-owner's write with `EPERM`
  (clearing the bits is a mode change only the owner may make; the native
  filesystem allows the write and clears them).

  The prices. A writer of a file with
  `security.capability` whose `CAP_FSETID` `/proc` cannot vouch for loses
  the bits where the native filesystem might keep
  them: a kernel caller with overridden credentials that keeps
  `CAP_FSETID`, and a caller outside dcfs's pid namespace; and one whose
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
- Nothing in the request tells a `chown(path, -1, -1)` of a file that is open
  for writing from a write's removal (F1045), and they are not the same: the
  native filesystem refuses a non-owner's chown and keeps the bits, and takes
  setuid and the capability from root's. So dcfs asks what system call the
  caller waits in, `/proc/TID/syscall` (`ProcDir::IsInAChownOfNobodyNew`),
  for a SETATTR that sets nothing on a file open for writing, and for a
  REMOVEXATTR of `security.capability` whose caller holds `CAP_SETFCAP`. A
  chown whose owner and group are both -1 goes to the backing as the
  caller's, as it does with no writable open; anything else is a write's
  removal. The chown calls of x86-64 and of i386 programs make one set
  (`fusewire/chown_calls.h`): the file does not say which ABI a number is of,
  and a call of the other one with such a number is no write.

  The file says "running" of a caller that has sent its request and not gone
  to sleep yet. dcfs then waits for its next context switch, by a software
  perf event (`ContextSwitches`), and looks again: the caller is on its way to
  sleep until the reply, so this ends, and no time is in it. A kernel without
  that event (`CONFIG_PERF_EVENTS`) is refused at the start.

  Some callers' files say nothing of the request. A kernel thread, as nfsd's
  are, and a worker of an io_uring, which shows its creator's registers for
  life, are told by their flags (`/proc/TID/stat`) and make no chown. A caller
  outside dcfs's pid namespace, or one that a security module hides (Yama's
  `ptrace_scope` 3), can't be looked at. It is taken for a writer, so that no
  write is ever refused, and its chown then pays: a non-owner's succeeds and
  clears the bits; root's clears setgid without group execute in a group root
  is not in; and of a file with `security.capability` root's keeps the setuid
  or setgid bit, where the native filesystem clears it, the unsafe direction.

  This rests on kernel behaviour that no documented API promises
  ([the rule](/docs/rules/design/undocumented-kernel-behaviour.md); russ,
  2026-12-25: "Yes, but let's keep the plans to do kernel patches to fix this
  properly, then drop the syscall inspection in proc."). proc(5) documents the
  file, but not that a FUSE caller waits in the call that made the request. No
  documented API tells the two apart; a design that did without would refuse
  writes or keep the differences above. The facts are pinned by
  `CallerSyscallFactsTest.TheCallerOfASetattrIsShownInItsCall` and the others
  of `test/qemu/guest/kernel_facts_caller_syscall_test.cc`. It goes when FUSE
  forwards the kill bits (row 4 of `docs/plan/notes/kernel-patches.md`).
- The kernel asks for the removal of `security.capability` before the
  change that it is for, and that change may yet be refused: under
  `FUSE_HANDLE_KILLPRIV_V2` `fuse_setattr` drops the mode change that
  setuid's removal makes (fs/fuse/dir.c (Linux v7.3-rc7)) before
  `setattr_prepare`'s owner check (fs/attr.c (Linux v7.3-rc7)) could refuse
  a non-owner's `chown(path, -1, -1)`, so the REMOVEXATTR comes, and only
  the SETATTR after it gets the backing's `EPERM`. So where `/proc` shows
  that the caller holds no `CAP_SETFCAP`, in whatever user namespace, which
  a `removexattr(2)` of the capability takes, or that it is in a
  `chown(path, -1, -1)` (the item before), dcfs removes nothing and
  answers `EOPNOTSUPP` (`DirCacheFS::Removexattr`). The kernel takes that
  for a success (security/commoncap.c:cap_inode_killpriv (Linux v7.3-rc7))
  and sends the SETATTR next, which takes the capability away: a chown or a
  truncate of the backing does so itself, and for a write dcfs removes it as
  root once the bits are cleared (`AttrUpdate::remove_capability`), so a
  removal that an NFS server refuses leaves both. What it relies on is pinned
  by `kernel_facts_capability_removal_test`. Of a caller that `/proc` does not
  show the REMOVEXATTR is done when it comes, and its chown that then fails
  with `EPERM` has lost the file its capability.
- An append-only file (`chattr +a`) takes no chmod and no removexattr, and a
  write takes the bits and the capability from it all the same (but ext4
  refuses the setuid bit). There dcfs has the backing filesystem do a write's
  removal, by an `fallocate(2)` with `FALLOC_FL_KEEP_SIZE` of one byte that has
  data, as the writer (`ClearPrivilegeOfAppendOnly`): the file never stops being
  append-only, and nothing is allocated but the block that an empty file's first
  write fills. That an fallocate does so is pinned by
  `SetidFactsTest.AFallocateInAnAppendOnlyFileTakesPrivilegeAsAWrite`.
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
whose options lack it (`SessionLoop` then refuses the `INIT` with `EPROTO`
and the daemon exits non-zero). Under it the kernel never sends `ACCESS`;
`Access` stays as a fail-closed path: it replies `EACCES` and logs "ACCESS
received:
default_permissions is not in effect". `ENOSYS` would be wrong there: the
kernel takes it to mean "allow every `access(2)` from now on"
(`fc->no_access`).

**POSIX ACLs** are enforced by the kernel: dcfs requests
`FUSE_POSIX_ACL`, and the kernel then fetches
`system.posix_acl_access` and `system.posix_acl_default` through
`GETXATTR` (answered from the cache like any xattr; see below) and uses
them in its permission checks. Without it the kernel would check the mode
bits alone, and on a file with an ACL the group bits are the ACL mask, so
named-user and named-group entries would be ignored. The kernel leaves the
rest to the filesystem, and dcfs leaves it to the backing filesystem:
setting an ACL updates the mode, a chmod rewrites the ACL (read back as a
side effect), and a create inherits the parent's default ACL. dcfs refuses
to mount if the kernel does not offer `FUSE_POSIX_ACL`. Where the source's
mount has no ACLs (btrfs with `noacl`) dcfs does not turn the flag on: the
kernel then asks for no ACL to check permissions, and passes on dcfs's
`EOPNOTSUPP` to a program that asks for one, where with the flag it would say
`ENODATA` itself. On NFS, where dcfs makes the ACLs, the flag is on.

Setting the access ACL also clears setgid for a caller outside the file's
group that lacks `CAP_FSETID` over it, root included
(fs/posix_acl.c:posix_acl_update_mode, fs/inode.c:in_group_or_capable
(Linux v7.3-rc7)). The kernel's FUSE side decides the same and says so
with `FUSE_SETXATTR_ACL_KILL_SGID` (fs/fuse/acl.c:fuse_set_acl), but only
to a server that granted `FUSE_SETXATTR_EXT` (fs/fuse/xattr.c:fuse_setxattr;
`kernel_facts_test`'s `FuseAclFactsTest`), and libfuse 3.18.2 does not
hand the flag to the filesystem (lib/fuse_lowlevel.c:_do_setxattr), so dcfs
does not ask for it. The backing setxattr decides instead, run as the
caller (its fsgid and groups) and with `CAP_FSETID` exactly where the
caller holds it over the file, as for a chown
(`Credentials::cap_fsetid_wrt_inode`, `DirCacheFS::Setxattr`'s
`SetCapFsetidForAcl`, as_caller.h's `AsCallerWithCapFsetidOf`): a root
without it, or the root of a user namespace that does not map the file's
owner and group, loses setgid as natively (`caller_capabilities_test`'s
`AnAccessAclClearsSetgidAsNativelyForRoot`,
`AnAccessAclClearsSetgidAsNativelyInAUserNamespace` and
`AnAccessAclOnARemovedObjectClearsSetgidAsNatively`). Before, root's set
kept the daemon's `CAP_FSETID` and setgid stayed. A set of any other xattr
changes no mode and keeps the daemon's for root. A known case where this
errs, toward clearing: overlayfs sets an ACL on its upper layer with its
mounter's credentials (fs/overlayfs/inode.c:ovl_set_or_remove_acl (Linux
v7.3-rc7)), so with a root mounter and its upper on dcfs the request
carries uid 0 and the caller's pid; a caller other than root that holds
`CAP_FSETID` and is outside the file's group, whose `/proc` shows its own
fsuid, is not vouched for (above), and setgid goes where on the disk the
mounter's `CAP_FSETID` keeps it. overlayfs clears setgid itself first for
a caller that has neither (`ovl_set_or_remove_acl`'s `ATTR_KILL_SGID`), so
the other cases agree with the disk.

**The umask.** Default ACL inheritance means the caller's umask must not
be applied where the parent has a default ACL, so it cannot be applied
before the request reaches dcfs. dcfs requests `FUSE_DONT_MASK`: the
kernel sends `CREATE`, `MKDIR` and `MKNOD` with the requested mode unmasked
and the caller's umask alongside (`fuse_ctx::umask`), and `AsCaller` makes
that the process umask around the backing syscall, so the backing
filesystem applies it, or the default ACL instead, exactly as for a local
create. The umask is per process, not per thread, which is fine while dcfs
serves requests on one thread and starts no other; worker threads will need
`unshare(CLONE_FS)`, as virtiofsd does. Outside a switch dcfs's umask is
0 (set at startup), so the
umask it inherited never alters a mode on the backing filesystem.

## Extended attributes

xattr names and values are cached like everything else; only file
contents bypass the cache.

- **Per-name states.** Each name is present (with a value), absent or
  unknown, as described in [the schema](#the-schema). `getxattr` of an
  unknown name resolves just that name with a sizing `getxattr` and a read;
  `listxattr` needs the whole set known and refreshes it with one
  `listxattr` plus a `getxattr` per name otherwise. A refresh sizes each
  value and the list once and reads it once, and answers the client from
  the cache with the client's size (size 0 gives the size, a size too small
  gives `ERANGE`, as natively). If the backing changed between the sizing
  and the read of a refresh, the read is `ERANGE`: nothing is recorded, the
  name or the set stays unknown, and the client's own request is passed
  through to the backing once with its size, as the caller, whose answer
  (`ERANGE` included) the client gets; there is no retry. A name that no
  object can have fails before the cache is asked, as natively: `foo.bar`,
  for which the backing filesystem has no handler, with `EOPNOTSUPP`, and
  the prefix `user.` alone with `EINVAL`. The VFS decides both from memory
  (`fs/xattr.c:xattr_resolve_name`), so dcfs asks it on the source's root,
  by the prefix first, and opens nothing (`ErrnoWithoutXattrHandler`). For
  `user.*`, `trusted.*`, `security.*` and the ACLs it asks once, at the start
  (`UnsupportedXattrs`). A lookup, create
  or link whose read of the new object's xattrs gets `ERANGE` succeeds and
  leaves that object's xattrs unknown, for a client's own request to
  resolve.
- **Who may see `trusted.*` names.** The cache holds the whole set as root
  reads it. ext4 (and ext2 and ext3, which share its magic), xfs and tmpfs
  list `trusted.*` names only to a caller holding `CAP_SYS_ADMIN`
  (`fs/ext4/xattr_trusted.c:ext4_xattr_trusted_list`,
  `fs/ext2/xattr_trusted.c:ext2_xattr_trusted_list`,
  `fs/xfs/xfs_xattr.c:xfs_xattr_put_listent`,
  `fs/xattr.c:simple_xattr_list`), btrfs to anyone
  (`fs/btrfs/xattr.c:btrfs_listxattr`), and the VFS filters nothing in a
  listing (`fs/xattr.c:vfs_listxattr`; all Linux v7.3-rc7), so the
  `LISTXATTR` comes whoever asks. Where the set holds a `trusted.*` name
  and the caller is neither root nor shown holding `CAP_SYS_ADMIN`
  ([Caller credentials](#caller-credentials)), `DirCacheFS::Listxattr`
  applies the rule of the backing filesystem's type itself
  (`BackingFilesystem::trusted_names`, made at the start from the source's
  `f_type`: no syscall and no cache read per request): for a type
  that hides them it leaves the `trusted.*` names out of the cached list
  and out of the size a size-0 request gets, so a buffer that fits the
  shorter list is enough and a smaller one is `ERANGE`, as natively; for
  btrfs it answers with the whole cached list. A cached listing is
  therefore answered from the cache for every caller (`formal/spinup.tla`'s
  `CachedServe`). For a type not in the table dcfs does not know the rule,
  so such a caller's listing is the backing's own, made as the caller with
  the client's size, and recorded nowhere: its sizing and its read each
  cost one backing `listxattr` (and an `O_PATH` open by handle), and are
  not cache-only. A removed object's names are listed as the caller,
  through its descriptor. A `getxattr` of a
  `trusted.*` name without `CAP_SYS_ADMIN` never reaches dcfs: the VFS
  answers `ENODATA` (`fs/xattr.c:xattr_permission`). A caller of uid 0
  without `CAP_SYS_ADMIN` (in a container that drops it) is listed the
  `trusted.*` names, as root's backing calls keep the daemon's
  capabilities.
- **Setxattr and removexattr** mark only their own name unknown in phase 1
  (and the attributes, since ctime changes). After a successful
  `setxattr`, phase 3 reads the value back through the same object and
  records **what the backing filesystem stored**, not what the caller sent.
  The two differ: ext4, xfs and btrfs store a `system.posix_acl_access`
  that is exactly equivalent to the mode as no xattr at all, and update the
  mode instead.
- **Two names of one xattr**: XFS shows root the xattr that it keeps an ACL
  in, `trusted.SGI_ACL_FILE` or `trusted.SGI_ACL_DEFAULT`, beside
  `system.posix_acl_access` or `system.posix_acl_default`
  (`BackingFilesystem::two_named_xattrs`). A change that forgets the one
  forgets the other, and its phase 3 reads both back.
- **Xattrs that cannot be read** (XFS takes any bytes as
  `trusted.SGI_ACL_FILE`, and the ACL then has an error for a value) fail no
  lookup, listing or create, as natively: they stay unknown, and a
  `listxattr` goes to the backing filesystem, as the caller. What an NFS
  server keeps from root is still refused.
- **Side-effect names** (the list in `dir_cache_fs_internal.h`): some operations
  other than setxattr change xattrs on the backing filesystem. Their phase
  1 marks the affected names unknown and their phase 3 reads them back:
  - `system.posix_acl_access` on a chmod the caller asked for, which
    rewrites the ACL to match the mode (not on the chmod dcfs makes to
    clear setuid or setgid, which leaves the ACL as it was: the ACL holds
    none of those bits, `__posix_acl_chmod_masq`, fs/posix_acl.c:516-559
    (Linux v7.3-rc7));
  - `btrfs.compression` on a `FS_IOC_SETFLAGS`, on btrfs, which sets or
    removes it (`btrfs_compression_test`);
  - `security.capability` on chown or chgrp (even `chown(-1, -1)`),
    truncate, and any write, fallocate or copy_file_range, which remove it.

  None of those ever adds `security.capability`
  (`kernel_facts_test.cc`: `SetidFactsTest.NoChangeGivesAFileACapability`),
  so a record of it held absent stays absent across them: phase 1 keeps it
  and phase 3 reads nothing back (`SideEffectXattrs`'s `removed`;
  `formal/dcfs_atime.tla`, "The capability xattr"). A present or unknown
  one is forgotten and read back. The kernel removes it through the mount
  before its own syscalls (`setattr_prepare`'s REMOVEXATTR, with
  `FUSE_HANDLE_KILLPRIV_V2` too;
  `FuseRequestFactsTest.AChangeRemovesTheCapabilityThroughTheMountFirst`,
  `PassthroughCapabilityFactsTest.AWriteRemovesItThroughTheMount`), but an
  nfsd truncate is a SETATTR of the size with no `ATTR_KILL_PRIV`
  (fs/nfsd/vfs.c:`__nfsd_setattr` (Linux v7.3-rc7)), and dcfs's ftruncate
  of the backing file then removes it there alone (fs/open.c:`do_truncate`),
  so the read-back stays for what the backing filesystem does on its own
  (`formal/known_bugs/cap_kept_present_over_truncate`). Russ chose, on
  2026-12-14, to drop the read-back "after checking passthrough paths";
  the check found the nfsd path, and Product ruled the same day to keep it
  for a present or unknown capability and drop it for an absent one.
  LSM relabeling and EVM/IMA rewrites are not covered, among them IMA
  appraisal's rewrite of `security.ima` at a written file's last writer
  close, which comes after its last release's read of the set (see "mmap
  after close"): the recorded value would be stale.

## File names are bytes

<!-- rules: design-names-are-bytes -->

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
unit tests). dcfs's own options are `cache_db`, `context`, `foreground`,
`mountpoints` and the settable
Abseil logging flags (`kSettableFlags`: `stderrthreshold`, `minloglevel`, `v`
and `vmodule`; dcfs defines none of its own). They have plain names. Up to
0.3.0 each began with `dcfs.`, which told them from the options of the
filesystem below, that `mount.dcfs` mounted itself in its first design; it
makes no such mount now, so there is nothing to tell apart (russ, 2026-12-26:
"Let's drop it", and of the old names, "No need to make the old names special
cases. Just drop it and document it in the release notes"). `context` is the
name that SELinux users know, and `mount(8)` treats it as it does for every
filesystem: with SELinux off it takes the option out without a word, and with
it on it hands the option to the helper, the label in double quotes
(libmount's `hook_selinux.c`, 2.41; `mount_libmount_options_test` has the
first, and the second was seen on 2026-12-26 on Debian 13 with its SELinux
policy loaded, where the dcfs mount got the label). Any other
option is an error that lists the known ones: a mistyped name, or a native
option, which dcfs has no underlying mount to give to. `flags_consistency_test`
keeps the settable flags and the manual's tables equal.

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

**Opening the backing tree.** dcfs opens SOURCE in the caller's mount
namespace (`openat`, the one use of a path), refuses a forced-read-only
superblock (`RefuseIfForcedReadOnly`), and serves a private, non-recursive
clone of SOURCE's mount (`CloneSource`, `dcfs/clone_source.h`): a mount
below SOURCE is not in the clone and is not refused, and the directory it
covers is served as itself. The clone's root is reopened as a real
directory descriptor, not `O_PATH`: `open_by_handle_at`
resolves its mount descriptor as a regular file, which rejects `O_PATH` (see
"File descriptors and handles, never paths"). dcfs walks and decodes handles
through that descriptor; root has `CAP_DAC_READ_SEARCH`, which is what
`open_by_handle_at` asks for (`may_decode_fh`).

**Paths** (SOURCE, MOUNTPOINT, `cache_db`) are made
absolute against the working directory before the fork
(`MakePathsAbsolute`), since the daemon has none. The mount point
must be a directory; a file mount point is refused (decision 9, russ
2026-10-04).

**The FUSE mount's source** is SOURCE as written (decision 11): the wrapper
passes `fsname=<spec>` (with libfuse's escaping of `\` and `,`) and
`subtype=dcfs`, so mountinfo, `df` and `findmnt` show `fuse.dcfs` and
SOURCE as written, not a path of a namespace nobody sees.

**A mount attached last** (row F1453). While a start can still fail, its mount
is attached nowhere, so a failure leaves nothing. The daemon makes it with the
mount(2) it always made, on `"/"` in a mount namespace of its own
(`InPrivateMountNamespace`, `dcfs/clone_namespace.h`), takes a clone of it
(`open_tree` of `"/.."` with `OPEN_TREE_CLONE`) and leaves that namespace,
which goes with its own copy. The clone is the mount, held by one descriptor.
The namespace's mounts are made private before anything is mounted there, so
nothing reaches the caller's namespace. Because `mount(2)` now targets `"/"` of
that private namespace, a security module that judges the target of `mount(2)`
sees `"/"` there and sees the real mount point at `move_mount`. Not `fsopen`
and `fsmount`: `fsconfig(2)` takes no string of 256 bytes or more
(`fs/fsopen.c`), and SOURCE may be longer.

On the detached mount the daemon puts its lock file in place ("Unmount"),
records its connection in the cache database and answers the kernel's FUSE_INIT.
Then it sends the descriptor to the wrapper with its "ready"
("Daemonization") and keeps none, and the wrapper attaches the mount
(`move_mount`) on the mount point it opened before the fork, or on what was
mounted over it since. So mount(8)'s exit status is the attach's. Before the
fork, while still in the caller's process group, the wrapper opens the mount
point with `O_PATH` alone (`O_DIRECTORY` would trigger an automount there) and
resolves its canonical path (`CanonicalMountpoint`) for shutdown's mountinfo
lookup: autofs (`x-systemd.automount`) lets only that process group walk over
a pending automount point (row F3239), and has everybody else wait for the
mount. The daemon leaves that group (`setsid`) only once `PrepareDaemon` has
resolved SOURCE and `cache_db`: where one of them lies at or under MOUNTPOINT,
it then finds the empty automount point and the mount fails, and does not wait
for itself (row F3292, `autofs_mount_test`). A foreground
dcfs, which has no wrapper and stays in the caller's process group, attaches
its mount itself once it has answered FUSE_INIT; the attach asks the daemon
nothing.

- **The start fails:** the daemon removes its lock file and closes the
  descriptor, and the mount and its connection go.
- **The attach fails** (the mount point was removed meanwhile): the wrapper
  closes the descriptor, waits for the daemon, whose device is gone, to exit,
  and reports the failure, so that the next start finds the cache free.
- **The wrapper is killed before the attach:** nothing was mounted, and the
  mount goes with the last descriptor. The daemon finds its device gone and
  shuts down in order.
- **The wrapper is killed after the attach:** the daemon goes on serving.
- **The daemon dies between its "ready" and the attach:** the wrapper attaches
  a dead mount and mount(8) succeeds, as if the daemon had died just after. The
  administrator unmounts it.

The kernel's side is `kernel_facts_detached_mount_test`; the start's is
`startup_window_test`.

**Unmount** (step 15.6b; russ, 2026-10-09). The kernel does not wait for the
daemon of a plain FUSE mount: `fuse_conn_destroy` sends FUSE_DESTROY and waits
for its answer only when `fc->destroy` is set, which is for `fuseblk` and
virtiofs, so `umount(2)` returns once the connection is aborted, and the
daemon, which sees ENODEV, then records the clean shutdown (no sync of the
backing filesystems), closes the cache database and exits. systemd calls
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

What it waits for: **the flock of the daemon's lock file** (russ, 2026-12-12:
"Change the main path to the simpler flock version"). The daemon holds an
exclusive `flock` on its lock file in `/run/dcfs`, named by its mount's device
number, from the moment the file is at that name until the kernel tears the
process down: no code of its own ever closes that descriptor
(`PublishDaemonFiles` leaks it). Before the unmount the helper opens the lock
file at the device's name; after it, if the unmount ended the mount's
superblock, it takes a blocking shared `flock` of that file, which is granted
once no process holds the file's lock, and lets go at once. No file at the
name: no daemon to wait for (it has shut down: a mount is attached only once
its daemon's file is there), and the
helper says so and returns. The wait is one system call that only a fatal
signal ends (Ctrl-C, or systemd killing the helper: it installs no handler,
and the kernel restarts the call after a signal that has none). No timer, no
poll (docs/style.md, "No timers"). The flock wrapper is a target of its own,
`//dcfs:syscalls_flock`, whose direct dependents are a golden list
(`dcfs/flock_users.txt`, `//tools:flock_users_test`): in production code only
`instance_lock` (`dcfs/instance_lock.h`, the cache database's instance lock,
which the daemon and fsck.dcfs take through `TryAcquire`) and the helper's
lock files in `/run/dcfs` take a flock.

What the helper's return means, by how the daemon ended
(`formal/instance.tla`):

- **Always, a kill included: the daemon runs no more code** (`MakerStopped`).
  The flock is free only once the kernel has torn the daemon down, so it will
  never touch its database again (russ, 2026-12-12: "I still think flock is
  safe. Even if the prior process still has the database open in an fd, if
  the lock has been released because the kernel is tearing down the process,
  it's guaranteed to not do anything with the database, which is the real
  thing it's protecting"). A daemon that closed the descriptor in its own
  code while it still ran would break this (the known bug
  `instance_release_lock_file_in_user_code`).
- **After an orderly exit, the instance lock is free too**
  (`HelperReturnedMeansFree`, `OwnerReleased`, `RestartSucceeds` and
  `RestartHappens`, checked with every exit orderly): a shutdown after the
  mount is gone, a dead mount's exit, a start that failed after its mount.
  Each lets go of the database and the instance lock in its own code before
  the process exits (`RunDaemon` closes the database, removes the lock file's
  name, then calls `InstanceLock::Release`; on an earlier return the
  database's connection, declared after the instance lock, is destroyed
  first, then the instance lock), and the lock file's flock goes only as the
  kernel tears the process down, after that. So `umount X && mount X` and a
  systemd stop-then-start succeed (`crashed_daemon_test`,
  `AfterAnOrderlyStopTheHelpersReturnFindsTheCacheFree`). A daemon that left
  its instance lock to the kernel's teardown would break this (the known bug
  `instance_exit_holding_instance_lock`).
- **After a kill (SIGKILL, a crash), only the first** (a stated limit, the
  configuration `instance_kill_limit` of `formal/instance.tla`): a killed process's
  files are released one at a time (Linux v7.3-rc7: `close_files`,
  `fs/file.c:474-500`, queues each last `fput` as task work,
  `__fput_deferred`, `fs/file_table.c:563-574`, and `task_work_run`,
  `kernel/task_work.c:231-236`, runs them newest first with a `cond_resched()`
  after each), so for an instant after the lock file's flock is free the
  instance lock may still be held, and a mount started in that instant is
  refused as locked ("Cache database ... is in use by another dcfs process";
  measured 2026-10-21: 1 cycle in 20 at 77% host CPU pressure, none in 1400
  idle; step 26.46). The next attempt succeeds. Step 26.46 had the helper wait
  for the instance lock itself, with two links naming the database and its
  daemon and a check of `/proc/locks` against the daemon's start time; russ
  chose the simpler wait at this price (2026-12-12, above).

How the daemon puts its lock file in place. Its files in `/run/dcfs` are named
by the device number of its FUSE mount, `<major>_<minor>`, which exists only
once the mount is made, and a start that fails leaves nothing (russ,
2026-12-11, "Option 1"; `docs/rules/design/dcfs-never-unmounts.md`). So before
its mount (`MountFuse`), after its instance lock, the daemon makes its lock
file under a name of its own (`PrepareDaemonFiles`): `pending-TOKEN.lock`,
empty, made with `O_EXCL` and locked with `flock(LOCK_EX|LOCK_NB)`. TOKEN is
128 random bits, so that a start never touches a file it did not make (a pid
would name a killed start's leftovers to the next process that has the pid). A
name that is there already is another process's and is never removed. Any
failure removes what was made, and the start fails with nothing mounted. A
start killed before it published its file leaves it until `/run` is emptied at
boot; nothing reads a pending name.

The mount is made detached (`MountFuse`; "The wrapper", "A mount attached
last"), and its device number is asked of its descriptor. The daemon then
renames its lock file to `<major>_<minor>.lock` (`PublishDaemonFiles`; below,
"Which lock key"), through a held descriptor, so that it appears there already
locked. It attaches nothing before that, so an `umount` of the mount, whenever
it comes, finds the lock file of the daemon to wait for. What can fail with the
mount made (the rename out of memory on tmpfs, a signal ending the wait for an
earlier daemon of the device number, the cache's record of the connection, a
FUSE_INIT the kernel refuses) removes the daemon's lock file and closes the
mount, which goes. As it shuts down, once its mount is gone, it removes its
lock file's name, then closes its database and lets go of the instance lock. A
daemon whose mount is left dead (a signal), that exited at once after a failed
credential restore, or that cannot tell, leaves the file, as a killed daemon
does: removed first, an unmount of the dead mount while the daemon still ran
would find no lock file and return at once (`formal/instance.tla`, the known
bug `instance_dead_mount_removes_files`). The next daemon of the device number
replaces it.

Until the start is done there is nothing to unmount at the mount point
(`startup_window_test`).

The helper waits only for its own mount's daemon: a killed daemon's lock file
outlives it, and a daemon of the same database started by hand at another
mount point has its lock file at its own mount's device name, so the helper
of the dead mount finds the killed daemon's file, whose flock is free, and
returns (`formal/instance.tla`, `WaitsOnlyOnOwn`; `crashed_daemon_test`). The
mount, its daemon and its unmount helper run in one pid namespace (russ,
2026-12-12: "You can assume mounting and unmounting all happen within the
same pid namespace").

The limits of the wait:

- After a kill, the instance lock may outlive the lock file's flock for an
  instant (above).
- The helper's own shared lock is held until it lets go, at once after it is
  granted: a start of the device number that finds the file at the name in
  that moment waits for it.

**`-v`.** umount(8) passes `-v` to a `umount.<type>` helper under `umount -v`
(util-linux v2.41, `libmount/src/context_umount.c`, `exec_helper`). With it the
helper's log threshold is INFO and Abseil's prefix is off, so it says, in lines
that start with `umount.fuse.dcfs:` beside umount(8)'s own, which mount it
unmounts and on which device, where its FUSE connection is, that it waits for
the daemon its lock file names to exit, and that it has.
Without `-v` the threshold is WARNING, as the daemon's: a healthy unmount writes
nothing, as umount(8) does (`crashed_daemon_test`), which xfstests' golden
output needs too. `-v` also goes on to the inner `umount -i`.

**A cache database under the mount being unmounted** (the manual advises against
it, but nothing refuses it) does not keep the mount busy: the helper holds
only the lock file, in `/run/dcfs`, and fusectl's directories.

**Which lock key** (decision for step 15.6b round 2). The device number can be
reused: anonymous device numbers are freed during the unmount, so a mount made
right after may get the same one while the old daemon is still exiting. A start
that finds a file at `<major>_<minor>.lock` therefore takes its lock by
*blocking* `LOCK_EX` (it first tries without blocking and logs one INFO line,
"still shutting down", only if it must wait), and then renames its own lock
file over whatever is at the name, letting go of the old one after. The old
daemon removes the file by its name before it exits, so the wait for its lock
is what keeps that from removing the new one's. No other start is at the name:
the daemon holds a descriptor of its mount until the rename is done, and the
kernel gives a device number to no other mount while one is open
(`get_anon_bdev` and `free_anon_bdev`, `fs/super.c`: the number is freed as the
superblock is shut down; `kernel_facts_detached_mount_test`,
`TheDeviceNumberIsKeptUntilTheLastClose`). So the file at the name is replaced
only once its lock's holder is gone, and a daemon's lock file stays at the name
for as long as it lives (`formal/instance.tla`: `LockHeldWhileNamed`,
`NamedToOwn`; the known bug `instance_sends_early` is a start that lets go of
its mount too soon). A signal ends the daemon's wait with an error. The
alternative, keying the file by the mount's *unique* mount id
(`STATX_MNT_ID_UNIQUE`, which is never reused), was rejected: it names one
mount, and a bind mount of the filesystem or its copy in another namespace has
another, while the daemon is the superblock's. The device number plus the
blocking lock is correct without it.

**Did this unmount end the superblock?** A bind mount of the filesystem, an
rbind, a copy in another mount namespace and `umount -r` on a busy mount all
make `umount` succeed without stopping the daemon: the superblock lives, so a
helper that waited would wait for something the unmount did not do (until the
last copy goes, which may be never). The kernel says which: while the FUSE
connection lives, `/sys/fs/fuse/connections/<minor>` (fusectl) exists, and
`fuse_ctl_remove_conn` unnames it in `fuse_conn_destroy`, during the unmount
that drops the last reference (it invalidates the dentry, so a lookup of the
name finds nothing; Linux 6.12 and newer alike, pinned by
`kernel_facts_passthrough_test`).

The helper opens fusectl's root and, through it, the connection's directory
(`O_PATH`) before the unmount, as it opens the lock file. Afterwards it waits
only if the directory's name no longer leads to the directory held (no such
name, or another directory under it, as a connection made again under the device
number is) and fusectl's own name still leads to the root held. The directory's
link count is no signal: Linux 6.18 clears it when a connection is removed
(`fs/libfs.c:621`) and 6.12 does not (`fs/fuse/control.c:287-304`; read from the
source, not pinned by a test). If fusectl was unmounted during the unmount, the
connection's name gives the same answer (no such name) while the daemon still
serves; the helper says "fusectl went away: cannot tell" and does not wait.
Mounted again, fusectl is the same filesystem while the helper's descriptor
holds it (it has one superblock, shared by its mounts), so the names stay as
they were. A lookup that fails otherwise (not "no such name") is an error of the
helper, not a guess. If fusectl is not mounted at all it cannot tell, and does
not wait (the old race, documented;
`CrashedDaemonTest.WithoutFusectlTheHelperDoesNotWait`). This was measured in
the busybox guests (`crashed_daemon_test` has the bind copies, `mount_dcfs_test`
the rest, with fusectl mounted): unmounting one of two copies (a bind mount)
returns at once with the daemon alive; the entry exists before the unmount of
the last copy and is gone after it, and that unmount waits until the daemon has
finished; the copy in another mount namespace and `umount -r` on a busy mount
return at once with the daemon alive.

`umount -l` (lazy) does not wait: it detaches at once as it promises, and the
daemon exits when the last user of the mount lets go, which may be never for a
busy mount. `umount -N ns` unmounts in another mount namespace, where this
process's mountinfo and the lock directory are not those of the mount: it is
forwarded and does not wait. An unmount that does not go through the helper
(`umount -i`, `fusermount -u`, a program calling `umount2`, a plain
`umount PATH` without the `umount.fuse` link) has the old race.

**Timeouts and cancellation.** Neither side has a timer. The helper's wait ends
with a signal (Ctrl-C; systemd's stop timeout kills it). The daemon that must
wait for an earlier daemon of the same device number has attached nothing yet,
so for that long the mount point is as it was. `mount(8)` has no timeout and
the wrapper waits for the daemon's start. Ctrl-C ends the wrapper, not the
daemon (detached), which holds its cache database until the earlier daemon
exits, and then finds nobody to attach its mount and shuts down. SIGTERM ends
it at once (the lock wait returns on the signal and the start fails; no test
lands a signal there, docs/coverage.md).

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
to remember it. So dcfs always passes it, and an
`allow_other` in a dcfs line is refused with exit status 1: strictly, so that
a stale line is noticed rather than silently meaning something different from
what it says.

**Why dcfs passes no libfuse option and no `max_read`** (russ, 2026-12-21: "Per
the "no knobs" rule, we should determine what the correct max_read setting is
ourselves."; then "We should get rid of the pass-through and just have a
dcfs.context=. That removes all the explicit refusals too."). The kernel's
`max_read` (`fs/fuse/inode.c`, `fuse_fill_super_common`, default unbounded, at
least 4096) only caps the bytes of one `READ` (a direct-I/O request,
`fuse_direct_io`; from v7.3 a readahead request, `fuse_folios_need_send`); it
does not touch the readahead window, which is the `max_readahead` dcfs echoes
from the kernel's offer, nor `READDIR`. Left unset, a `READ` is bounded by the
`max_pages` dcfs grants at `INIT` (256 pages), and a regular file's reads go
through passthrough and never reach the daemon. A smaller value only splits
reads and no larger one has an effect, so nothing dcfs observes selects a value:
dcfs passes none. So no option of libfuse or of the kernel (`blksize`, `fsname`,
`subtype`, the SELinux options but `context=`: russ, 2026-12-21, "Ok to context=
as the one approved setting, and refusing the other three.") reaches the mount
from a user: dcfs names its own mount (`fsname=` the source, `subtype=dcfs`),
mounts type `fuse` (the kernel takes `blksize` only for `fuseblk`), and the
block size applications see is each backing file's.

**Why the dcfs mount has the backing's `nosuid`, `nodev` and `noexec`**
(russ, 2026-12-21: "yes we should mirror the backing's no-suid no-dev and
no-exec"; "the mount helper may apply mount's generic flags to make our mount
stricter, yes."). libfuse forced `nosuid,nodev` on every mount; behave like
the backing says the dcfs mount has the backing mount's flags, read once from
the clone's `fstatvfs` at the start (kernel_facts_clone_test.cc,
`TheCloneHasTheSourcesMountFlagsAtCloneTime`), and `mount.dcfs` takes
`nosuid`, `nodev` and `noexec` of a first mount as a request that can only
make it stricter: each flag is the backing's or the administrator's, and a
`suid`, `dev` or `exec` where the backing has the opposite is refused by name
before anything is made (libmount adds none of them itself:
mount_libmount_options_test pins it). `nosuid` also disables file
capabilities, so over a backing without it the dcfs mount honours set-id
bits, device nodes and file capabilities, as the backing does. The
superblock-level `SB_I_NOEXEC` and `SB_I_NODEV` that statvfs does not show
exist on pseudo file systems and on superblocks owned by a non-initial user
namespace; dcfs refuses a child user namespace and such a backing is not a
realistic SOURCE.

**fsck.dcfs** (step 15.5; russ, 2026-10-09: "add support for the sixth field of
fstab, so you can do fsck via fstab on a filesystem that's set up via dcfs").
`fsck -A` runs `fsck.<type> FLAGS SOURCE` for a line whose passno is not 0, with
the type of the fstab line, `dcfs` (verified for a directory SOURCE in
`mount_dcfs_systemd_test`); systemd's generator makes `systemd-fsck@` units for
device paths only, so it never runs it for a dcfs line (the manual says passno 0
there); dcfs installs `fsck.dcfs` by the argv[0] dispatch like its other
helpers. It receives only the device and fsck's flags, so it finds its line (and
dcfs's options) through `findmnt --fstab` run as a child; `-o OPTIONS`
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
`integrity_check`, is no database, has no readable schema version or one below
1, holds a flag dcfs never writes, or marks a clean shutdown with a writer's row
(a `held_inodes` row with a mutation's row) is deleted (with its `-wal`,
`-shm` and mark), status 1; with `-n`, or no mode flag (nobody to ask), it is
reported,
status 4. Three things are never deleted: a database a running daemon holds (the
daemon's `flock`; status 8, never waited for: no timer), one that could not be
checked, and one a *newer* dcfs wrote (schema version above this build's: not
corrupt, status 4). A dirty set that a stop or a crash left is normal, also with
rows whose inode's row a removal has deleted: the next start carries or recovers
it. Only what says damage is damage (`SaysDamage`): a lock, too little memory or
a disk that does not read says nothing of the database (status 8). SQLite calls
a read that got `EIO` malformed too, or has it among `integrity_check`'s
findings, so before a cache counts as corrupt the helper reads its file and its
`-wal` whole. The database is opened for a look
(`ConnectionFactory::only_look`: its log's index in memory, nothing written, no
space needed), so a check changes nothing, and
a missing file is nothing to check (a check never creates one).

*Against the source* (row F3220, `dcfs/fsck_source.h`). `--with-source` compares
what the next start would serve without asking with what SOURCE has, and says
each difference. It holds the cache's lock, refuses a cache of another source or
schema and one an earlier mount of which still lives, and reads through a clone
of SOURCE's mount that moves no access time, as the daemon does. It walks SOURCE
by its names, each directory's in the order of their inode numbers, and finds
each object's row as a fill does (`RowOfBackingObject`); it enters no other
subvolume or filesystem. What the cache does not know is no difference: a row
with attributes that are not valid, an unknown name or xattr, an object with no
row, all of an object not known to be outside every name of `mountpoints`. Nor
is what the next start makes unknown because of a dirty row (`RecoverDirty`; an
access time's row takes only the attributes), unless it would carry the row
(`StartRun`: a clean stop, the same boot and the same mount of the backing); nor
what it forgets for the names of `mountpoints` that the check was given
(`ForgetForMountpoints`: a name is new, or the start recovers), found by the
same `ListNotShownOutside`; nor, where SOURCE's mount maps ids otherwise than at
the last start, or may (`cache_state.source_id_map`), the attributes and the
values of xattrs, all of which that start forgets
(`ForgetOwnersMappedOtherwise`). It keeps the link count, so one that is too low
is a difference even where the attributes are unknown. A cache whose last start
was 0.3.0's does not have the names of its `mountpoints`, and is refused. Nor
are the access time and the blocks, which change with no change of the object.
An xattr's value is never printed. A difference is a change behind dcfs, which
is not supported, or a bug. After a crash on the same boot and mount the rows
that the crashed run only carried (`dirty.carried`) are compared too, as that
start keeps them.

*Its repair* (`-y`; `-a` and `-p`, a boot's, are refused) writes only "unknown",
never what it read, so a source that changes during the walk costs a read and no
more. The walk notes what is to be forgotten; one transaction, made durable by
its commit, forgets it afterwards, under the lock held since before the check:
after a crash the cache is as it was or repaired. Wrong attributes, xattrs and
names go as a mutation's first phase makes them unknown (`MarkAttrsUnknown`,
`MarkXattrsUnknown`, `ForgetName`). Of an object with more links than its row
says the row is no longer known to be outside the names of `mountpoints`
(`ForgetSide`), as `inodes.nlink` must not be too low even where the attributes
are unknown. An object moved behind dcfs may be below such a name now, with all
that is in it, while its row still says that it is outside; it has lost its old
name, so whenever a name is forgotten, what the names left do not show to be
outside is forgotten too, as a start with another name does
(`ListNotShownOutside`, `ForgetSides`). Where more than a tenth of the rows, and
more than 1000, are to be made unknown, nothing is, and the report advises to
delete the cache: a forgotten name costs a read of its whole directory, so about
as much would be read again. That also bounds the memory of the notes. A
symlink's target cannot be made unknown.

*A row that cannot be decoded.* Where the walk met a value that dcfs never
writes, the check decodes every row and says which cannot be. `-y` empties the
row's attributes (`ForgetValues`) and makes unknown all that depends on them,
its names too if it is a directory's (`ForgetSides`). Its id, generation and
handle stay, and so do the file handles of NFS clients. If it is the generation
or the handle that cannot be decoded, no file handle leads to the object any
more: the row is deleted, and the object gets another at its next lookup. Of a
subvolume's row the name is forgotten, which deletes it. Rows of what is gone
stay until a check finds nothing damaged.

*The rows it deletes.* A row's id is in the file handles of NFS clients, so `-y`
deletes a row only if its object is certainly gone (`formal/gone_rows.tla`,
rules 4 to 7; a crash in the middle of a removal leaves such rows, which no
start can tell from those of objects that the disk cannot read). The walk met no
error and no damaged row, and led to no name of the object. SOURCE is a whole
filesystem, its root being its own parent (both listed with the root's own
number, as a filesystem may list numbers that are none), or a btrfs subvolume,
whose root has the inode number 256: below a directory of one the object may
have a link outside, and a recorded link count of 1 may be that one's. Its
handle, opened after the walk, says `ESTALE`; any other error keeps the row.
SOURCE is not read-only, and is synced after the walk, so that no power loss
brings the object back. The deletions are in the transaction of the repairs; if
the sync fails, only the repairs are made. Nothing asks the directories again
whether they changed during the walk: that nothing else changes SOURCE is dcfs's
assumption at all times (see Assumptions). One that moved an object from a
directory not yet read to one already read would have the walk miss it, and if
the disk could not read the object either, its row would go.

*A cache whose disk fails.* A sync of the repair's transaction that fails leaves
the write-ahead log with what may be a gap, which no later sync mends or tells
(`sqlite3::Connection::StorageFailure`). The daemon leaves such a cache, and
`-y` deletes it, as it deletes a corrupt one. If the sync that fails is the one
before, of the log as it was found (`OpenCacheDatabase`), nothing was taken from
the log or changed: the cache is kept, and the check may be run again.

*Statuses* are fsck(8)'s bits, the backing's and the cache's or'ed as fsck(8)
combines several checkers: 0 ok, 1 corrected, 4 uncorrected, 8 operational,
16 usage.

**Remount** (decision 10). `mount -o remount` reaches the wrapper through
`mount.fuse.dcfs` with `remount` among the options (mount(8) runs it for a
`fuse.dcfs` mount: `ARemountChangesTheMountOfDcfsAlone` of
`mount_dcfs_systemd_test`). It never changes the underlying filesystem's
options, which the administrator owns. `RemountDcfs` finds the topmost mount at
the mount point in `/proc/self/mountinfo`, requires its type to be `fuse.dcfs`,
and calls `mount(2)` with `MS_REMOUNT`, the per-mount flags it already has
(`MS_REMOUNT` resets what it is not given) and `MS_RDONLY` if the last of `ro`
and `rw` is `ro`, as the kernel applies them in order; with neither it is
read-write. libmount merges the options of the fstab line into a remount, so
native options turn up in it: they are ignored with a WARNING naming them,
except `ro` and the ones that are mount(8)'s own (above). dcfs's own options are
validated and not applied: the running daemon's configuration is fixed at its
start.

*A read-only remount syncs* (row F1643; `formal/app_sync.tla`,
`RemountKept`). The kernel's remount of a FUSE mount reaches nothing below
it: `fuse_reconfigure`'s `sync_filesystem` ends at `fuse_sync_fs`, which
sends `FUSE_SYNCFS` only where `fc->sync_fs` is set, never for a `/dev/fuse`
server (`fs/fuse/inode.c`, Linux v7.3-rc7). Natively a read-only remount
makes everything durable: ext4 (`__ext4_remount`) and xfs
(`xfs_remount_ro`) call `sync_filesystem` and fail the remount if it fails;
btrfs (`btrfs_reconfigure`) calls it and ignores its result
(`kernel_facts_remount_test` pins the durability for all three). So when
the remount makes a read-write superblock read-only (`SuperblockReadOnly`
of the mountinfo line says it was read-write; anything else syncs nothing,
as the kernel's `remount_ro`), `RemountDcfs` opens the mount's root, makes
the kernel's remount, then asks the daemon for a sync point with
`DCFS_IOC_SYNC` (`dcfs/dcfs_ioctl.h`) on that root. If the ioctl fails
with `EROFS` (a read-only backing: `SyncfsMadeDurable`), nothing could be
made durable by any remount, and the mount is left read-only, the safe
state (russ, 2026-12-20); on any other failure it puts the mount back as it
was: the superblock alone read-write again (`fspick`, `FSCONFIG_SET_FLAG`
"rw", `FSCONFIG_CMD_RECONFIGURE`, which change no mount's flag), then, only
if the mount was read-write by its own flag before (`MountReadOnly`), that
flag cleared (`mount_setattr`); so no moment is more writable than before,
and a failure of either step leaves the mount read-only indeed
(`kernel_facts_remount_test` pins both calls). It then opens the root: a
failed durable point of the cache ends the daemon's run, and the helper
says so (`ENOTCONN`: unmount it). Either way it returns the sync's error,
naming the step that failed (`RemountSyncFailed`). The flip itself passes
every per-mount flag the mount has (`KeptPerMountFlags`: `nosymfollow` and
the atime mode too, which a remount naming any atime flag would otherwise
reset to relatime: `path_mount`). The order is the native one: the kernel's
remount
refuses with `EBUSY` while any file of the mount is open for writing and
blocks every new writer of the mount (`sb_prepare_remount_readonly`), and
dcfs grants no writeback caching, so everything written through the mount
before it returned has reached the backing's page cache, and the sync
after it covers it (`known_bugs/app_sync_remount_syncs_before_flip` is the
other order, where a write between the sync and the flip is lost). A
writable shared mapping of a passthrough file whose descriptor was closed
holds the backing file (`backing_file_mmap`, `fs/backing-file.c`), which
counts as a writer of the mount too (`file_get_write_access`, `fs/open.c`),
so while it lasts the remount is refused with `EBUSY`, as natively
(`FusePassthroughFactsTest.AMappingRefusesAReadOnlyRemount`). On
Linux before 6.16 without passthrough, a mapping's WRITEs can still be in
FUSE's background queue after their page writeback ended
(`fuse_writepage_locked`'s temporary folio, `fs/fuse/file.c`, v6.12;
0c58a97f919c removed it in v6.16), and the helper's foreground request can
be served first: the daemon writes them after its sync point
(`limitations/app_sync_queued_writes.cfg`). Neither the helper nor the
daemon can see that queue; the kernel's fix is the one already made.
A failed sync fails the remount over btrfs too, a stated difference from
native btrfs: the caller is told what it relies on did not happen. The
cost: an `EBUSY` remount syncs nothing; a failed one leaves the mount
read-only for the moment between the two remounts, where new writers get
`EROFS`, as they do natively during the sync. A dead mount's remount fails
at the open of its root (`ENOTCONN`) and changes nothing: a success would
promise a durability no daemon is there to give. A remount by `mount(2)`
without the helper syncs nothing (`limitations/app_sync_direct_remount.cfg`).

*DCFS_IOC_SYNC* is the daemon's side, and a feature of its own: a program
that needs what `syncfs(2)` of the backing gives, which `syncfs` of the
dcfs mount does not (`limitations/app_sync_syncfs.cfg`), makes it on any
file of the mount. `fuse_dispatch.cc` answers it before any other ioctl, on any
node and from a 32-bit caller too (it has no argument), as a sync point of
its own between requests, as the periodic one (`DirCacheFS::SyncNow`:
`SyncBacking` whatever is due, then `MakeCacheDurable`), and replies 0
only after both succeeded, or the first error. Its failure is reported as a
periodic point's (`WarnFailedSync`, at most a line a minute while it fails
the same way) and its success line is at `VLOG(1)`, so a program that asks
in a loop does not flood the log; it does stall every other request while
its `syncfs` runs (one request at a time), which only threading would end.
It asks for no privilege:
natively any user may `syncfs` a filesystem it has a file of, and `sync(2)`
all of them; what an unprivileged caller gets is backing I/O it could
already cause. Its type byte 0xDC is registered by nothing in Linux
(`Documentation/userspace-api/ioctl/ioctl-number.rst`), so it is none of
the ioctls dcfs forwards ('f', 'X', 0x94), and dcfs matches the whole
number. On NFS it makes two `syncfs`, as a fresh start does, and with the
same gap: after a restart of the server between them it may promise what is
not yet on the server's disk, which a power loss of the server then takes.

### Startup (the daemon)

What the daemon does after the wrapper has parsed, validated and forked
(`RunDaemon`, `main.cc`; a foreground run is the same code without the
fork):

1. Before the fork, in `Main`: `umask(0)`, logging set up (`WARNING` and
   above to standard error until the syslog sink replaces it), the
   open-file limit raised.
2. Open the backing tree (`openat` on SOURCE directly in place in the
   caller's namespace), hold that descriptor on SOURCE's own mount, and make
   the clone of it (`CloneSource`, "Subvolumes and the clone of
   SOURCE"), with the start checks: no superblock that went read-only by
   itself (see "A filesystem that went read-only by itself"), run on the held
   mount. A mount below SOURCE is no check: the clone does not hold it. After
   this the daemon holds the tree by descriptor only: the clone's root.
3. Cache database directory: create it mode 0700 if it does not exist. The
   cache holds metadata as sensitive as SOURCE's -- every cached name,
   attribute, xattr and symlink target, including those of directories a
   reader cannot list -- so what dcfs makes for it is root's alone.
4. Open `cache_db`, creating it mode 0600 (SQLite gives the `-wal` file it
   creates the mode of the database; a `-shm` is an older dcfs's or another
   program's). The mode and the owner of a directory or a file that is there
   already are the administrator's: dcfs neither checks nor changes them, and
   follows a symlink to the database (russ, 2026-10-17: "if the administrator
   opens it up, don't step on their choice"). Then take an exclusive,
   non-blocking `flock`; refuse to start if another process holds it.
5. Open the SQLite connection: `locking_mode=EXCLUSIVE`, WAL,
   `synchronous=NORMAL`, foreign keys on,
   `temp_store=MEMORY`, and no busy timeout or busy handler: one daemon owns
   a cache database (step 4's `flock`), so a lock that is not free is an
   immediate, clear error, never a retry that waits for a timer (docs/style.md,
   "No timers"; step 15.6b removed `busy_timeout=5000`). `EXCLUSIVE`
   keeps the WAL's index in the daemon's memory instead of a `-shm` file, which
   SQLite writes through a mapping: on btrfs a store to a page that was written
   back needs a new block, and with the disk full it is a `SIGBUS` that kills
   the daemon (`btrfs_page_mkwrite`, `fs/btrfs/file.c`, Linux v6.18). It also
   shuts every other program out of the database while dcfs has it open. dcfs
   refuses to start if SQLite cannot put the database in WAL mode: in
   rollback-journal mode a `NORMAL` commit is not durable.
6. Probe the root: its identity (`FS_IOC_GETFSUUID`, or `BTRFS_IOC_FS_INFO`
   on btrfs; "What identifies the backing" above), filesystem type, inode
   number, generation, birth and change times and handle. Read the boot id and
   the unique mount id of SOURCE.
7. `Migrate()`: refuse a database that is damaged, of a newer schema, or
   another source's ("Whose cache it is" above), with nothing in it changed;
   then checkpoint the WAL. Create the schema and seed the `cache_state` row
   and the root row, or start a cache from before v0.3 fresh in the same
   way, or take a later one's schema to this build's.
8. Look up in fusectl (which dcfs mounted for
   itself first thing, before step 2) each FUSE connection `held_mounts`
   records, forgetting the gone ones; `StartRun`: recover the dirty set if
   the last run was not clean or anything is dirty, keep the files open
   when a run ended if a connection lives on the same boot, else close
   each hold late, forget every owner if SOURCE's mount is not known to map
   ids as at the last start, then durably record `clean_shutdown = 0` and the
   boot id (and, after a reboot, drop every `held_mounts` row).
9. `InitRoot`: refresh the root row's handle and attributes and
   make the source descriptor the source's mount fd.
10. The names of `mountpoints`, checked on the backing before step 6, are
    noted in the cache (`dcfs/mountpoints.h`), and the live connections
    are handed to `DirCacheFS::KeepForDeadConnections` ("The dead
    connection", under "Access times").
11. Mount FUSE with `default_permissions` and `allow_other` (always: "Why
    `allow_other` is always on"), plus `context`, `fsname`,
    `subtype=dcfs`, `ro` if asked for, and the backing mount's `nosuid`,
    `nodev` and `noexec` ("Why the dcfs mount has the backing's flags");
    install dcfs's signal handlers (`bedrock/termination_signals.h`); run the
    session loop. `Init` requests
    export support, readdirplus, symlink caching, directory ioctls and
    passthrough; requires
    POSIX ACLs (unless the source's mount has none), `FUSE_DONT_MASK` and
    `FUSE_HANDLE_KILLPRIV_V2`
    (refusing the mount without them);
    turns off atomic `O_TRUNC`, splice reads and FUSE-over-io_uring; and
    logs whether the kernel offered passthrough (whether it took dcfs's
    reply shows only at
    the first backing registration, "The stack depth dcfs declares"). The
    first answered `FUSE_INIT` is the
    "ready" the wrapper waits for (below).

### Shutdown

`SIGTERM`, `SIGINT` or `SIGHUP` stop the session loop (dcfs's handlers,
`bedrock/termination_signals.h`, which follow the rules libfuse's handlers
had: no `SA_RESTART`, a
signal the daemon inherited as ignored stays ignored for the whole run,
and `SIGPIPE` gets a handler that does nothing), as do an external
unmount and a failed fsync of the cache's WAL. While the loop runs
(`SessionLoop::Run`) the ones given a handler are blocked on its thread,
as on every other, and read from a signalfd that its every poll watches;
an ignored one is not blocked, since the kernel never ignores a blocked
signal. The handlers serve only the start (a signal ends the wait for an
earlier daemon's lock) and the instant after the loop. From there to the
exit `RunDaemon` blocks them again: a signal in the stop (a second
`SIGTERM`, the reboot's after an `umount(2)`) stays pending, interrupts no
call and cannot end dcfs before the clean-shutdown mark. `SIGKILL` ends
a stop that hangs (on a log write to a full pipe, say). `SIGPIPE`'s
handler, which does nothing, stays too: a log line written after the
reader of the log is gone does not kill the stop.
A signal during a request interrupts none of its syscalls: the request is
answered, and the next poll reports the signal. The loop then reads no
further request, even one that poll reported with it; a request already
read ahead at an interruption point has left the kernel, so it is answered
first. The requests still queued in the kernel stay unread: ending the
connection (step 1) fails them (`ECONNABORTED`, fs/fuse/dev.c:
fuse_abort_conn, Linux v7.3-rc7). Then, in order (`RunDaemon`):

1. end the FUSE connection, so that no request can come any more (a
   caller of the mount that needs the daemon gets `ENOTCONN`; what the
   kernel cached still answers, below); if the device said `ENODEV`, ask
   whether the mount's superblock is gone (`SuperblockProbe::Gone`);
   close the device's descriptor (by then a `/dev/null`, which took its
   number so that no file opened meanwhile could).
   dcfs does not unmount (below): the mount stays, dead, until the
   administrator's `umount`, said at INFO, or at ERROR if dcfs never
   served it. Then, as late as it can, run
   `DirCacheFS::Destroy` unless a `DESTROY` already did
   (`SessionLoop::Finish`; it ends the opens that no program has any more,
   all of them if the superblock is gone (`EndOpensNoProgramHas`), and the
   holds of the files nothing can store to (*The stop's proof*), and keeps
   the holds of the others);
2. `FinishRun`, unless the cache's storage failed: no request to the
   backing device (the dirty set stays). Unless a file is still open with a
   mutation's mark (a writer left: such a stop is not clean, "Access times",
   and only syncs the log), `clean_shutdown = 1` committed durably, which
   puts every commit before it on the disk too, and with it, if the
   superblock is gone, the end of this run's `held_mounts` row. A failure is
   logged and leaves the flag at 0, so the next start recovers; a row that
   stays is the next start's to look at;
3. record a poisoned cache (`RecordIfFailed`), and close the
   database, at which SQLite checkpoints the log and removes it. If it cannot
   (another program reads the cache, or the disk fails), the log stays, with
   all of the run's commits, and the next start reads it;
4. if the mount is gone, remove the lock file's name in `/run/dcfs`; then
   let go of the instance lock. The lock file's flock goes with the
   process.

A dead FUSE mount, after a crash or a signal, stays in place and must be
unmounted before dcfs can start again at that mount point. The kernel keeps
answering what it cached (dcfs's timeouts never end): names, missing names,
attributes, and reads of files opened before; what needs the daemon (a new
name, an open, a listing, `statfs`) gets `ENOTCONN`
(`kernel_facts_dead_mount_test`, `DeadMountFactsTest`).

<!-- rules: dcfs-never-unmounts -->

### Daemonization (mount.dcfs)

`mount.dcfs` forks first, before any thread, the database or the mount
exists, so the daemon is a plain child (working directory `/`, stdio
on `/dev/null`, until the log's socket takes stderr) and the wrapper can
wait for it. Not `fuse_daemonize`
(decision 13): it only forks, waits for the child's setsid/chdir/stdio
redirect and always exits 0, so a mount that fails after the fork would
look like a success to mount(8), fstab and systemd. Forking first
also keeps fork out of a threaded process: no thread, SQLite connection or
FUSE session exists yet to be inherited.

The daemon reports once over a socket pair (`dcfs/startup_channel.h`): "ready"
from `SessionLoop` (`SetOnInit`) after the kernel's FUSE_INIT was answered and
the session continues (so ready means serving, and a refused INIT is a failure
whose reason the wrapper prints), with the mount's descriptor (`SCM_RIGHTS`)
for the wrapper to attach ("A mount attached last"), or the failure's text and
exit status (`StartupReport`: `R`, or `E`, the status byte and the message),
after any warnings for mount(8)'s standard error (`EncodeStartupWarning`: that
the daemon's log is lost, for one). A refused INIT ends the loop with `EPROTO`
and no more than that, after `SessionLoop` logged the reason at ERROR, so
`LastErrorSink` (an `absl::LogSink` that lives until the first INIT) keeps the
text of the last ERROR logged, and the report uses it instead of the bare
`EPROTO`. The wrapper prints a failure as one ERROR line on its own standard
error and exits with the status; a daemon that dies without a word is reported
with how it died (`waitpid`'s status). The reporter closes its end after the
one report, so the wrapper sees the end of it, and a failure after "ready" is
the daemon's own to log. The exit statuses are described under "The wrapper".

Readiness is the pipe, not `sd_notify`: systemd mount units do not use
`NOTIFY_SOCKET` for mount helpers; a mount unit is finished when the helper
exits, which the report makes accurate.

**Logging.** A daemon logs to syslog alone, as gocryptfs, s3fs and ntfs-3g
do once they are in the background. `SyslogSink` (`dcfs/syslog_sink.h`) is an
`absl::LogSink` registered after `bedrock::Init`. It does not use
syslog(3), which connects by path at the first message: it connects a
datagram socket to `/dev/log` when it is made, before the mount, and sends
every entry's text message at or above its threshold as
`<PRI>dcfs[PID]: MESSAGE`, `LOG_DAEMON` with the priority from the
severity (`SyslogPriority`), never waiting (`MSG_DONTWAIT`). A line the
logger cannot take is lost. A logger that restarted has a new socket: the
sink holds the directory of the old one (on tmpfs only, where a lookup waits
for nothing), opens the name in it with `openat2` and connects again through
the descriptor's `/proc/self/fd/N`, once for each line that finds no logger.
Abseil's own stderr output is silenced
(`SetStderrThreshold(kInfinity)`), and the daemon's descriptor 2 is the
sink's socket (`O_NONBLOCK`), so that what glibc, libc++ or a library writes
there is a datagram in the log, with the logger's default priority and name,
and no line of Abseil's comes twice; with no logger it stays `/dev/null`. A
crash is told there too, with the stack it came from (`bedrock::Init`). The
sink takes the configured `stderrthreshold` when it is made (after the
options were applied), so the one existing knob governs both
destinations and `--v`'s INFO lines need it lowered, as on a terminal. Its
socket calls go through the `syscalls` wrappers like every other syscall.

A foreground dcfs (`foreground`, for debugging and the tests) does not
register the sink and logs to stderr only. The plan had it use `LOG_PERROR`,
which copies each message to stderr: glibc's syslog opens and closes a socket
for every line when there is no `/dev/log`, so a foreground run in a test
guest would pay that on every message for nothing.

Under systemd, journald owns `/dev/log` and records the identity, so
`journalctl -t dcfs` finds the lines with no systemd-specific code.

### Logging

dcfs uses Abseil logging with Abseil's own flags and semantics
(`docs/style.md` 1.7 has the rules for code). (The flags are
written `--x` here, and set as options `x=...` of the mount.) A line goes to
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
| `INFO` (`--stderrthreshold=0`) | the lifecycle: start, recovery, sync points, shutdown, the first backing access after an idle period | `I... main.cc] dcfs 1.0 starting: source=/srv/media cache_db=/var/lib/dcfs/media.db mountpoint=/mnt/media mount_options=default_permissions foreground=true` |
| `--v=1` | one line per request that reached the backing filesystem (the request, how many backing calls, the first), after the lines for the cache decisions behind it | `I... fuse_dispatch.cc] Lookup(ino=1, name="a") reached the backing: 3 calls, the first getdents64` |
| `--v=2` | every request, with its reply | `I... fuse_dispatch.cc] Lookup(ino=1, name="a") -> OK` |
| `--v=3` | SQL statements and one line per step | `I... sqlite.cc] sqlite3_step: SELECT ...`, then `sqlite3_step: -> row` |

The INFO lines: the start line (source, cache database, mount point and
options); the recovery summary (`recovery: the last run ended cleanly; 0
dirty entries made unknown, 0 rows of unnamed or unlinked files
forgotten`, then `recovery: probed 12 recovered rows, 3 gone, 0 could not
be probed`); each periodic sync point (`sync point: cleared 14 dirty rows in
3.2ms`; an fsync's is shown at `--v=1` only); the shutdown (`shutdown: clean (the clean-shutdown flag is committed;
the backing filesystem was not synced, and the dirty set stays for the
next start)`; one that could not be clean is a
WARNING, `clean shutdown incomplete, the next start will recover the
dirty set: <reason>`, because the next start has work to do); and the
first backing access after an idle period (`first backing access after
1m12s idle (getdents64)`, the first backing call of that request). "Idle"
is a gap of more than 60 seconds (`DirCacheFS::kIdleThreshold`, a constant of
its own: the sync point's period is no good, since a sync point's sync
only runs while the dirty set holds a due row, so a read-only workload
would log a line after every five-second pause) between two requests that
reached the backing filesystem, measured from the clock at each request's
first backing call (`Request::first_backing_at`, read once per such request
through `Context::now`, no syscall). Blind spot: only requests served through
`Serve` (`fuse_dispatch.cc`) count. Reads and writes of an open file go through
FUSE passthrough and never reach dcfs, and FORGET, the sync points and the
start's own reads do not go through `Serve`, so a daemon whose only traffic is
passthrough I/O logs the line at the next request that does reach the backing.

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

## The spin-ups dcfs avoids

`dcfs stats` (`dcfs/stats.h`; the manual, "Statistics") says how many spin-ups
of the source's disks dcfs has avoided since it started. An answer from the
cache is not one: the disks may have been awake, and requests that come close
together would have woken them once.

dcfs therefore keeps two histories of the same disks. With dcfs they are used
when they do I/O. Without it they would also have been used when the cache
answered a request that needs them. In both, disks that are not used for the
spin-down time sleep until they are used again, and that is one spin-up
(`dcfs/spinup_estimate.h`). The spin-ups avoided are the difference. It can be
negative: two answers of the cache that come within the spin-down time would
have kept the disks awake, and dcfs lets them sleep between. So the report has
the sleep gained as well.

- **The spin-down time is not asked for**, because dcfs has no settings that it
  can do without, and a drive's own timer cannot be read everywhere. The report
  has five times, 5 to 60 minutes, and its reader knows which is theirs.
- **I/O is read from the kernel's counters** (`/sys/block/<disk>/stat`,
  `dcfs/disk_counters.h`), which are in memory, so looking wakes nothing. No
  command is sent to a drive. The counters have no times: dcfs looks at them
  before a request or work of its own, unless it did so within the last second,
  and after each that called the source. I/O found after a long quiet is at an
  unknown time in it (another program's, or the kernel's writeback). Such a
  time is left out: both histories have the disks awake in it, and the report
  counts how many there were.
- **Which answers would have needed the disks** (`dcfs/spinup_monitor.h`): each
  lookup, and of each object that the kernel holds, the first listing, the first
  reading of a symbolic link and the first of its extended attributes. The
  kernel would have had the others in memory. A `stat`, an `open` of a
  directory and a `statfs` never do: the kernel has the object. Nor does the
  lookup of a file that the kernel holds, which `mountpoints=` has it repeat.
- **Nothing that dcfs serves depends on it**, and there is no timer. The counts
  live in memory and start again with dcfs.

`guest/avoided_spinups_test.cc` holds the report to the disk's own counters: the
same steps run through dcfs and on the source's filesystem alone, and the
spin-ups of the two runs are the report's two histories.

## Test strategy

### A guest has four virtio devices

<!-- rules: design-virtio-device-limit -->

### Test-first

<!-- rules: design-test-first -->

### Runtime invariant checks

<!-- rules: runtime-invariant-checks -->

### Conformance

`pjdfstest_test_<fs>` (ext4, xfs, btrfs; `pjdfstest_test` is the suite of
all three) runs all of pjdfstest (238 files, 8827 checks) as root inside
the guest, once through a dcfs mount over the filesystem and once directly
on it, and diffs the failure sets. Any dcfs-specific failure not in the
(now empty) baseline fails the test. dcfs and the raw filesystem fail the
same checks (28 on ext4; the counts per filesystem are in
`docs/conformance.md`). It also checks that dcfs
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
| `mount_dcfs_test` | The `mount.dcfs` wrapper, run as mount(8) runs it, on an ext4 disk: the tree is served (the FUSE source is the spec as written, unmount stops dcfs); the option split (`ro`, unknown options mount nothing and say why, native options refused, libmount's own accepted); remount changes only the dcfs mount and ignores native options with a warning; daemonization (returns when dcfs serves, stdin and stdout on `/dev/null`, stderr the syslog socket, session leader, cwd `/`, syslog follows the threshold, a late failure is the exit status 32, `foreground` stays and logs to stderr); a directory opened in place, also over the same path; relative paths; a file mounted below SOURCE served as the file it covers; non-root refused with the reason; `mount.fuse.dcfs`; `umount.fuse.dcfs` and `umount.fuse` (step 15.6b: unmounts as `umount -i`; a copy in another mount namespace and `umount -r` on a busy mount return at once with the daemon alive, `-l` detaches without waiting, a busy mount fails with umount's own status, usage errors are 1, a mount that is not dcfs's is just unmounted), and `fsck.dcfs` (step 15.5: a garbage cache is reported by `-n` and deleted by `-y`, a held database is reported and left, usage errors; a source directory has no device to check, and no backing checker runs). Its `mount` is busybox's; step 15.6 runs util-linux's. |
| `crashed_daemon_test` | The umount helper with real daemons (step 26.46): for a SIGKILLed daemon it returns only once the cache database is free (the moment of a dying daemon with one lock released and the database's still held, made to last with `pidfd_getfd(2)` copies of its descriptors: deterministic, idle or loaded); a healthy unmount writes nothing without `-v`; `-v` says what it does in lines with no log prefix; it does not wait for another daemon of the same database that took it after a kill; a cache database under the mount being unmounted does not keep the mount busy. |
| `subvolume_test` | A btrfs subvolume below the source is a stub directory: listed, a directory with the subvolume root's mode, owner and times, inode number 2^63 plus its tree id (`d_ino` agrees; the native filesystem's differ) and a FUSE generation from its uuid; `ENOTSUP` for everything inside (logged once per stub), `EXDEV` for renaming the stub, `EBUSY` for removing it, nothing reaching either side; the same identity after a restart and after the cache is wiped; a snapshot's placeholder of a nested subvolume is a stub too, its attributes made from its parent's at each lookup as btrfs makes them, field for field, with no backing call, and kept while it is held; handles that decode from the tree id after a restart and a wipe and are stale for a deleted, replaced, moved-out, nested or SOURCE subvolume; a write inside seen at the next stat and a deleted subvolume gone at the next stat (live attributes); subvolumes made and deleted in the host while dcfs runs (one made in a directory already listed is the out-of-band change F1545 covers). Cold and warm. |
| `refused_directories_test` | A case-insensitive and an encrypted directory of an ext4: below `SOURCE` each is a stub with the directory's attributes, `ENOTSUP` inside and one ERROR that names it, also after a restart; the start fails with one as `SOURCE`; one can be bound over its name; one that the cache has as any other is not listed, and `fsck.dcfs` mends the cache; no NFS handle leads into one. `kernel_facts_unkept_names_test` pins on every kernel why no cache of their names can be right. |
| `deployment_test` | An administrator's layout over dcfs: a filesystem mounted below `SOURCE` before the start, or after it, whether or not dcfs has listed the name, is served as the covered directory; its mount bound over that name of the dcfs mount costs no request, nor does anything under it; a walk of the cached tree after the kernel's caches are dropped makes no backing call; `umount` of dcfs under the bind is `EBUSY`, and unmounting the bind and then dcfs ends with status 0 and a clean shutdown. ext4, xfs and btrfs. |
| `kernel_facts_clone_test_<fs>`, `kernel_facts_btrfs_subvol_test` | The kernel's behaviour the clone of SOURCE and the subvolume identity rest on (`docs/plan/notes/clone-of-source-plan-2026-12-15.md`, C1 to C8 and B1 to B9), pinned on a real kernel: what a non-recursive clone shows, that a private namespace keeps host mounts out of it, that a descriptor on SOURCE keeps its mount busy and the clone alone does not, the mount flags the clone takes, `EBUSY` on removing a host mount point, a subvolume's `st_ino`, `d_ino`, handle and `GET_SUBVOL_INFO`, deletion, nesting and a snapshot's placeholder. Manual (`manual` tag), run by the kernel-facts suites of the CI job. |
| `passthrough_test` | File contents go through passthrough: reads match, move the backing read counter, and reach the daemon as no READ request for 64 MiB; opens do not leak descriptors; all of it survives a restart. |
| `lifecycle_test` | Option validation, a bad SOURCE, a database for another filesystem refused, `fuse_opt` refused as unknown, clean `SIGTERM` shutdown (exit 0, unmounted, WAL checkpointed), mounting over the source, restarting against a used database. |
| `handles_test` | NFS-style handles via `name_to_handle_at`/`open_by_handle_at`: generation 0 for the root and nonzero and stable otherwise; handles survive a restart; a doctored generation, a recycled inode number and a wiped database each give `ESTALE`. |
| `setattr_test` | chmod (file, directory, FIFO; `EOPNOTSUPP` on a symlink), chown, truncate and utimes land on the backing filesystem and are then served from the cache with zero sectors, also after a restart. |
| `create_test` | A tree from before the start is served as the backing filesystem has it, inode numbers included; mkdir, create, mknod, symlink and link, including error cases; the whole tree's listing agrees with the backing filesystem; zero sectors for a full metadata pass over both, also after a restart. |
| `rename_test` | unlink (including of an open file, whose row and handle live until the last close), rmdir, and every rename variant (across directories, over an existing file, `RENAME_NOREPLACE`, `RENAME_EXCHANGE`, a directory with its cached subtree); negative entries and completeness are recorded, not re-read. |
| `atime_test` | A `stat` through dcfs reports exactly the access time the backing filesystem has: after an open that reads nothing (unchanged), a read, a read while the file stays open (a stat while held), `chattr +A` and `O_NOATIME` (unchanged), an mmap read, lsattr's private open (unchanged), and from the cache with no backing read once closed; a directory listing and a readlink stamp the relatime "now" in the cache only (the backing filesystem's stays), a second within the day changes nothing, and all of it survives a restart of dcfs. (The power cut after a read: `fault_power_test`'s `atime` scenario.) |
| `copy_test` | `copy_file_range` through dcfs shares extents on btrfs and xfs as natively and leaves the copy's attributes cached; `FICLONE` fails `EOPNOTSUPP` (the VFS's answer); `lsattr`/`chattr` (`FS_IOC_GETFLAGS`/`SETFLAGS`, `FSGETXATTR`) and `FS_IOC_GETVERSION` match the backing file, `chattr +i` is enforced (also for a file already open for writing), other ioctls get `ENOTTY`; `O_TMPFILE` linked by `AT_EMPTY_PATH` and through `/proc/self/fd`, `O_EXCL` and never linked, each as on the backing filesystem; a warm metadata pass reads nothing. |
| `write_test` | Writes, appends, `O_TRUNC`, a 64 MiB passthrough write, concurrent opens of one file (the one-backing-file rule), fsync, fallocate, xattrs on files, directories and symlinks, ACL read-back after setxattr and chmod, `security.capability` removal on chown, truncate and write; a store through a shared mapping after the last close is reconciled at the inode's last `FORGET` (no out-of-band warning); served from the cache after a restart. |
| `xattr_errors_test` | `getxattr`, `setxattr` and `removexattr` of names that no filesystem, or only another one, has a handler for, of bare prefixes, and of names that nothing has set fail as on the backing filesystem: ext4, xfs, btrfs with and without ACLs, and tmpfs. |
| `credentials_test` | As two unprivileged users: ownership of every create, setgid inheritance, supplementary groups, chown and chgrp rules, sticky directories, truncate, utimes, chmod and user xattrs, allowed and denied, agree with the backing filesystem; POSIX ACLs (named entries denying and granting access, default ACL inheritance and the umask) are enforced as on the backing filesystem; the daemon is back to root afterwards. |
| `setid_diff_test_<fs>_<op>` | The setuid and setgid bits an operation leaves (writes, fallocate, copy_file_range, truncate, chown and the rest of the cross product), from owners, non-owners and group members, root with and without `CAP_FSETID` and a non-root holder of it, with native behaviour as the oracle. |
| `caller_capabilities_test` | Where the answer turns on capabilities (a daemon without `CAP_SYS_PTRACE`, a namespaced caller), natively and through dcfs, with the known divergences pinned; `mount.dcfs` refuses a child user namespace. |
| `crash_test` | `SIGKILL` while files are open for writing with unflushed passthrough writes: after a restart, sizes and mtimes match the backing files (this failed before writable opens marked attributes unknown). An out-of-band change is noticed on open and logged exactly once; dcfs's own mutations log no false positive. |
| `power_test` | The state a power loss leaves, produced deterministically: mutate through the mount, `SIGKILL`, undo each mutation directly on the backing filesystem, restart. Recovery logs a warning, every touched entry shows the backing filesystem's truth, untouched entries stay warm. A sync point empties the dirty set, so a crash after it recovers nothing. It cannot produce a real power loss, since a guest's page cache survives anything short of a reboot. |
| `enospc_backing_test`, `enospc_cache_test` | Out of space (step 11.4): the backing filesystem full (create, write, mkdir, setxattr, rename through dcfs fail with `ENOSPC`, as on the backing filesystem, and nothing is served as done; btrfs reserves metadata apart, so only the write must fail there), and the cache database's filesystem full before a create's phase 1, between a create and its close (the release cannot record the attributes; a listing of the directory is right all the same), during a create's phase 3 and a rename's, and before a sync point. Requests fail with `ENOSPC` or are replied as done; the kernel never answers "no such file" for a created file; the dirty set survives; after space is freed (and a restart) everything served matches the backing filesystem. |
| `fault_shutdown_test` | An instant crash of the backing filesystem under a running dcfs (`FS_IOC_SHUTDOWN` in each flavour on ext4 and xfs; a dead disk on btrfs): completed unsynced mutations, a create held in phase 1 and in phase 2, an idle crash, a daemon crash before the backing crash, starts without a remount. Mutations and reads of contents fail, nothing new is served, the dirty set survives the failed clean shutdown, and after the remount everything served matches the backing filesystem. |
| `fault_write_test`, `fault_lookup_test`, `fault_power_test` | Real disk failures through dm-flakey and dm-error (`test/qemu/README.md`, "Fault injection"): read and write errors on the backing disk, write errors on the cache disk, and power cuts (both disks drop writes at one instant) placed in a create's phases and in a sync point with fsfreeze. The error goes back to the caller, the mutation does not reach the backing filesystem when phase 1 failed, the dirty set survives a failed clearing, and after a restart everything served matches the backing filesystem. The power cuts also run as real ones (`fault_power_kill_test`: the host kills QEMU at the cut and a second boot checks), and as bounded sequences of operations with a cut after them (`fault_ace_test`). |
| `release_leak_test` | Failed cache writes at a written file's last close and at its last FORGET, which records its attributes (forced by holding the SQLite write lock across both), leak no descriptor (the backing one, its passthrough registration, the O_PATH one held until the FORGET) and leave the row unknown. |
| `removed_test` | A removed working directory (`stat` reports `nlink` 0, `open(".")` works, listing it fails `ENOENT`) and an `O_PATH` descriptor on an unlinked file behave as on the backing filesystem instead of failing `ESTALE`, also when their rows and attributes were cached, including changing them (truncate, chmod, chown, utimes, xattrs, fsync, through an open descriptor, an `O_PATH` descriptor's magic link or a removed working directory), reopening an unlinked file through `/proc/self/fd`, and linking a removed file or directory back (the backing filesystem's `ENOENT` and `EPERM`) and a closed, unnamed `O_TMPFILE` file (linked, under its own inode); no `FORGET` exceeds dcfs's lookup count after a tree walk and dropping the kernel's caches. |
| `readdir_boundary_test` | A directory too large for one READDIR or READDIRPLUS reply lists every entry exactly once across several replies (6000 entries). That the listing's work is linear is counted in the harness (`dir_cache_fs_test`'s `ReaddirWorkTest`). |
| `names_test`, `names_random_test` | File names are bytes: about 60 names, one per hazard class (format delimiters, control and high-bit bytes, invalid UTF-8, the overlong "fake slash", NFC/NFD and other look-alike sets in the spirit of xfstests generic/453 and generic/454, path-walk specials, ordering and prefixes, 255-byte names), go through create, mkdir, symlink (including a 4095-byte target; 1023 on xfs), link, xattrs with NUL-containing values, a rename chain, handles, listing and removal, both created directly on the backing filesystem (dcfs populates from it) and created through dcfs, and are compared with the backing filesystem byte for byte; after a restart the same checks pass, the handles taken before it still open and a metadata pass reads zero sectors. Errors for `.`, `..` and 256-byte names match the backing filesystem's, a directory chain deeper than `PATH_MAX` works by descriptors and handles, and a newline in a logged name cannot forge a log line. The random test makes 1,000 seeded names of random bytes, half through dcfs and half on the backing filesystem, and compares the trees. |
| `mount_dcfs_systemd_test` | The wrapper through util-linux's `mount(8)`, fstab and systemd in a released Debian cloud image booted with systemd as PID 1, two boots (`test/qemu/README.md`, "The systemd guest"): `mount -t dcfs`, libmount's options, remount by `mount.fuse.dcfs`, the exit statuses `mount` returns, fstab lines of each kind by `mount -a` and by the generated mount units, the daemon's log in the journal under its unit, fstab mounts at boot after a reboot with the cache warm and the previous daemons shut down cleanly, a `nofail` mount of a missing device not holding the boot. `systemctl restart` of a mount (also of one `local-fs.target` requires) and the reboot's clean shutdown of every daemon work through `umount.fuse.dcfs`, which systemd's `umount -c` runs; which helper libmount runs for `umount -c`, plain `umount`, the `umount.fuse` fallback and `-N` is pinned too (step 15.6b); `fsck` runs `fsck.dcfs` for a passno-2 line, with the statuses of fsck(8) (step 15.5), and the boot-time `systemd-fsck@` does not. |
| `nfs_test` | dcfs re-exported over loopback NFSv4 from a Debian chroot: listings match, a metadata pass over NFS reads zero sectors, contents match, a file held open over NFS survives a dcfs restart (after `exportfs -f`), writes over NFS land, and a wiped database gives `ESTALE` for an old handle without touching the backing file; on btrfs, nothing inside a subvolume's stub is reachable even with `crossmnt` (the stub is listed). |
| `pjdfstest_test` | POSIX conformance, as above. |

What is not covered: real concurrency (there is none to test until
coroutines exist). Step 5.2 built the per-filesystem suites the plan
promised: most e2e tests in the table above (and pjdfstest; see
docs/conformance.md) run against ext4, xfs and btrfs, one target each;
`boot_test`, `mount_dcfs_test`, `crashed_daemon_test`, `lifecycle_test`,
`enospc_cache_test`, `release_leak_test` and `readdir_boundary_test` run
on ext4, and `subvolume_test` on btrfs.

### Whose cgroup a write is charged to

The guests have no `CONFIG_MEMCG`, so no cgroup writeback: a bio is charged
to the cgroup of the task that submits it (`bio_associate_blkg`, from
`current`), not to the one that dirtied the page. The COST line's
`dcfs_writes` and `dcfs_write_bytes` (the cgroup's `io.stat`) therefore count
the pages a task of the cgroup writes out itself, with `fsync` or
`fdatasync`, and not the ones a flusher thread, `jbd2`, the xfs log or a
`sync(2)` writes (`sync_inodes_sb` queues the work to the flusher): those are
charged to the root cgroup, and no counter of the cgroup shows them. With
`CONFIG_MEMCG` the inode's owner would be charged, by `wbc_init_bio`, for the
file systems that set `SB_I_CGROUPWB`; the log and journal writes would still
go to root. That is why these numbers are a report, held to nothing (russ,
2026-12-13 and 14): what is held is the disks' own totals (the UML exact
rows, the spin-up ratchet), the daemon's own counters and
`dcfs/transaction_counts.txt`. A tool that attributed bios to files, and
failed when bytes of a counted file were charged elsewhere, was weighed and
dropped with the budget it served (rows F1439 and F2008).

The one place the guests' own writeback matters to a count is Linux 6.12: the
first dirty inode of an idle disk wakes its flusher at once even with
`vm.dirty_writeback_centisecs` at 0 (`wb_wakeup_delayed` in
`fs/fs-writeback.c` queues the work with a timeout of 0), the flusher's
`wb_check_background_flush` writes in background writeback while
`wb_over_bg_thresh` is true, and for a disk that has recorded no writeout the
disk's share of the background threshold is 0 (`__wb_calc_thresh` in
`mm/page-writeback.c`), so one dirty page is over it and the flusher takes the
page before the test's `fsync` does (measured 2026-12-22: 10 of 420 runs of a
loop of 128 `pwrite` and `fsync` pairs of one page came up 1 to 7 writes
short; 6.18.68 and 7.3.9 did not wake the flusher in 400 loops each, since
from 6.18 `__wb_calc_thresh` floors a bdi's share at an eighth of what is left
of the threshold). So on a kernel older than 6.18 (read from `osrelease`; it
goes when 6.12 is dropped) every quiet guest gives each disk that has a size
an equal share of 40 percent of the threshold at boot, as its
`min_ratio_fine` (`quiet_kernel`, `ReserveDiskWriteback` in
`@bedrock//test/qemu:guest/guest.cc`; `quiet_disks_test` tries the choice on
canned trees and reads the files back). `__wb_calc_thresh` adds it to the disk's
share, and `__bdi_set_min_ratio` keeps the sum of all bdis under 100 percent,
so the 40 leaves room for the 50 that `kernel_facts_sync_calls_test` gives the
FUSE mount, and two disks have 20 percent each, 383 of a QEMU guest's 1916
background pages, above the 256 that `quiet_kernel_test` dirties. On the kernels
with the floor no bdi is touched: a share there gives nothing, and every
minimum takes from the proportional part of all the other bdis
(`__wb_calc_thresh` scales it by 100 minus their sum). A bdi that is not a
disk keeps the kernel's share: btrfs's own (`super_setup_bdi` in
`fs/btrfs/super.c`), a loop or device-mapper device, the FUSE mount. A 6.12
variant on btrfs that counts writes can therefore come up short, and its
variants stay out of the gate. A noisy guest keeps the kernel's defaults.

## Known gaps

These are known and accepted for now; `docs/limitations.md`
lists the user-visible ones.

- **Access times of directories and symlinks are the cache's.** See
  [Access times](#access-times): stamped in the database only, lost with
  it; and a power loss after a file was opened or read, before the
  cache's disk has the open's mark, may leave its access time behind until its
  next open and close, whether it was still open or not (`power_cut_pairs_test`,
  `AReadMovesAnAccessTime`).
  `st_blocks` may lag behind delayed allocation until the next attribute
  refresh, when dcfs no longer holds the file.
- **A residual "ahead" window depends on the backing filesystem.** The
  dirty-set argument assumes that a sync really makes earlier changes durable
  on the backing device. A device that acks a flush and drops the write
  (dm-flakey `drop_writes`) defeats the dirty set: a sync point clears rows
  for changes a power cut then loses, and the cache keeps serving them.
  guest/fault_ace_mixed_test.cc runs no sync point while it drops writes, for
  that reason.

## Future work

None of this is built.

- **C++ coroutines over io_uring.** FUSE-over-io_uring for requests
  (libfuse 3.18.2's `fuse_uring.c` served it before dcfs made its own
  mount; dcfs now reads the device itself, and the 6.18 test kernel has
  `CONFIG_FUSE_IO_URING`), io_uring for backing
  I/O (`statx`, `openat2`, `read`/`write`, `fsync`, `fallocate`, get and set
  xattrs, `linkat`, `unlinkat`, `renameat`, `mkdirat`, `symlinkat`), possibly an
  io_uring `sqlite3_vfs` for SQLite's own I/O, and one ring plus one SQLite
  connection per worker thread. Needs a coroutine task type, `co_return`
  status macros, and waiting on in-flight mutations where today's code
  retries.
- **Kernel io_uring operations** for what io_uring lacks today
  (aspirational, not planned work: dcfs builds without them,
  [Where dcfs is going](#where-dcfs-is-going)): `getdents64`,
  `open_by_handle_at`, `name_to_handle_at`, and `ioctl` (for
  `FS_IOC_GETVERSION`). Until they exist these stay synchronous calls on
  worker threads.
- **Kernel FUSE submounts for `/dev/fuse` servers**, an INIT-time opt-in
  to `FUSE_ATTR_SUBMOUNT`, so that btrfs subvolumes below the source can
  be cached with their own `st_dev` (see
  [above](#how-kernel-submount-support-would-plug-in-not-built)).
- **A kernel fix for passthrough shared writable mappings,** so that
  RELEASE is not sent while a writable mapping still exists (FORGET
  reconciliation covers the stores, but only once the kernel lets go of
  the inode; see [mmap after close](#mmap-after-close-held-fd-workaround)).
- **A notifier thread** for kernel cache invalidation, if out-of-band
  detection ever needs to reach the kernel.
- **ZFS**, once OpenZFS ships `FS_IOC_GETFSUUID`. No test covers it: no guest
  has ZFS.

## The protocol model

<!-- rules: design-protocol-model -->

## FUSE-only machinery is a fallback with an expiry (russ, 2026-10-11)

<!-- rules: fuse-only-fallback -->

## Syscall fault injection stays link-time (russ, 2026-10-16)

<!-- rules: link-time-fault-injection -->

## General design guidance

<!-- rules: general-design -->
