---
id: rule-runtime-invariant-checks
kind: local
mechanized: none
audience: [author, protocol, correctness]
strength: rule
section: runtime-invariant-checks
order: 10
layout: block
title: Runtime invariant checks
index: protocol
index_order: 80
index_text: Runtime invariant checks run while tests run.
---

A test-only build of dcfs must check the design invariants. The shipped binary
must not contain an invariant check. When an invariant check fails, the
test-only build must crash.

<!-- background -->

The rules this document states in prose are also checked while tests run
(step 26.2), in a testonly build of the daemon and in the forged-request
harness, never in what ships. Every layer calls hooks through
`Context::events`, the one testonly observer (`dcfs/protocol_events.h`,
step 26.4b: the protocol events, these checks' hooks and the cost
counters, with one no-op in production): `backing.cc` before each
backing syscall it makes from a function holding a `Context` (and before
each call into code without one that makes them: `FileHandle`,
`IdentifySource`, `AsCaller`, its descriptor-only helpers), `DirCacheFS`
before each of those helpers it calls, `fuse_dispatch.cc` around every request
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
`main.cc`'s startup calls on SOURCE (`PrepareDaemon`: its `openat`, its
clone by `CloneSource` and the clone's `fstat`), which run before anything
opens a transaction and outside any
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
`InvariantChecker` (dcfs/testonly), which checks:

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
  its dirty row, `dirty.any` false means no `mutation` row but those of the
  files kept for a dead connection (`Context::dead_held`) and
  `dirty.atime` false no `atime` row (`dirty-set`); an inode with
  an open backing file has its attributes unknown unless it is a removed
  object (`held-unknown`, `formal/dcfs.tla`'s `HeldUnknown`); a copy of
  attributes is only in a `held_inodes` row, of an inode with a row and
  not open for writing (`known-copy-only-when-held`,
  `KnownCopyOnlyWhenHeld`);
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
after writing the same line, as `DCFS-INVARIANT-VIOLATION ...`, to the
console, where `run-qemu.sh` fails the run on it. A check that cannot run is a
violation too, except one whose query failed because the cache database's
storage failed (`sqlite3::IsStorageFailure`: SQLite's `SQLITE_IOERR`,
`SQLITE_READONLY` and `SQLITE_CORRUPT`, which reach the caller as `EIO`),
which is logged at WARNING: it decides nothing, and the daemon's requests get
that `EIO` too (`fault_write_test` on Linux 6.12, whose cache filesystem
refuses every read once an error has shut it down). Every `small` and
`medium` `qemu_test` (the fast and presubmit tiers) boots the checking build,
except `memory_test` and `bench_readdir_test`, which measure what ships
(its memory, a listing's time), and `readdir_boundary_test`, which kept
the plain build its listing was once timed with; `large` and `enormous`
boot the plain one
(`test/qemu/README.md`, "Test tiers").

A time that is no time is a nanosecond field of a second or more. A row whose
access, modification or change time is no time is corrupt, as one whose
storage failed is: the row's readers refuse it with the corrupt status, so the
request gets that `EIO` too, until step 23.20 replaces that `EIO`
with a repair. A statx can report such a time: the kernel copies the field
unchecked (`fs/stat.c:cp_statx`, Linux v6.18), and ext4 decodes 30 bits of
nanoseconds from an inode's extra time field, up to 1,073,741,823
(`fs/ext4/ext4.h:ext4_decode_extra_time`), so a corrupt inode gives one. russ
ruled on that case (2026-11-17): "Log a warning and return the raw value
uncached". What follows is how dcfs reads that ruling, not russ's words. Such
a time is not an error. dcfs logs a WARNING naming the inode, the fields and
the raw values, once per lookup lifetime of the inode (so a backing that always
reports one does not log on every stat; the last `FORGET` frees the record,
and an inode the kernel holds no lookup of is not recorded, so a stat of it
warns every time), and at most one a minute for the whole daemon, the limit
that [an error is worse than a cache
miss](/docs/rules/design/error-worse-than-miss.md) sets
(`backing.h:MayWarnUncached`; an inode's warning that limit held back is
not recorded, so a later stat names it). It replies the statx to the request
exactly as the backing reported it, so dcfs behaves like the backing. It
caches nothing from that
statx: the row keeps its identity and handle, its attributes go unknown, and
nothing is clamped; a row that a statx would insert holds no times, NULL, and
is unknown. And it gives the reply an attribute timeout of 0, so the kernel
asks again. The kernel's own FUSE client clamps such a value instead
(`fs/fuse/inode.c:fuse_change_attributes_common`, Linux v6.18), which is why a
dcfs mount over a FUSE backing would not reproduce it.

A mutation whose reply has no statx of the object to carry and whose row holds
no times (its phase 3 read failed) replies, for now, never a stand-in time:
a SETATTR the error of its failed read, a link `EEXIST`, as not completed
(`LinkNotCompleted`, which logs that error). That is interim: russ
ruled on 2026-12-04 that such a reply carries the raw times, uncached ("Reply
raw, uncached").

A boundary root's statx with such a time updates a stub's row, whose times
cannot be unknown and whose schema stays as it is. russ chose option (a) of
row F1357 on 2026-12-01; his own words are not recorded, only the option he
chose, which dcfs reads as: an existing stub keeps the good times it holds, a
new stub gets the epoch, dcfs warns once at each refusal it records, and the
stub's reply carries the row's times with the normal timeout, with no second
statx (`dcfs/metadata_cache.cc:SetRefused`). A stub so kept can hold the times
of the filesystem mounted at its name before another was mounted there; the
ruling accepts that. The model's case of it went with the model's stubs
(row F1346; russ, 2026-12-10, "I want to get rid of the boundary
stubs."); the code's goes with it.

The same observer counts what operations cost (step 26.4b,
`dcfs/testonly/cost_counter.h`): SQLite statement steps and outermost
transactions (durable ones apart: each is a WAL fsync), from the cache
database's `Connection` (`set_observer`, kept on the `sqlite3` handle),
FUSE requests by opcode, and backing calls; the checker's own statements
are left out. The harness reads the counts directly; the checking daemon
writes them to `$DCFS_COUNTERS_FILE` after every request, for the guest
budgets (`test/qemu/README.md`, "Budgets").
