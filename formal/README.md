# The dcfs protocol model (TLA+)

`dcfs.tla` is a model of dcfs's write-through protocol: three-phase
mutations, fills and their guards, directory completeness, the durable dirty
set and sync points, crashes, and startup recovery. The TLC model checker
explores every behavior the model allows within small bounds and checks
that none breaks the cache's promises (the properties below). Each test in
`BUILD.bazel` is one TLC run.

The model describes what the code does today (`dcfs/backing.cc`,
`dcfs/metadata_cache.cc`, `dcfs/dir_cache_fs.cc`), not what `docs/design.md`
intends. Where the two differ, see [Findings](#findings).

A second, smaller model, `reval.tla`, covers what dcfs reuses across a
change of the backing filesystem's state (shared backing descriptors and
their access mode, cached permission state, cached directory answers): see
[The revalidation model](#the-revalidation-model).

A third, `lifetime.tla`, covers which nodeids the kernel holds and what
dcfs keeps for each (rows, removed records, the written-file set and its
held descriptors, open files), and when each goes: see
[The lifetime model](#the-lifetime-model).

A fourth, `ident.tla`, covers what a nodeid and its generation stand for:
how dcfs mints them, how a request and an NFS client's handle resolve to a
backing object, and what happens when the backing filesystem recycles an
inode number, at a crash, a power loss or a cache wipe, and with changes
behind dcfs's back, for today's identity and Phase 14's: see
[The identity model](#the-identity-model).

A fifth, `durability.tla`, gives the cache database's durability a clock:
how old a cache commit a power loss can take away, given when sync points
make the cache durable: see [The durability model](#the-durability-model).

A sixth, `instance.tla`, splits a crash's release of the daemon's locks into
one step per lock, in any order, and checks what the umount helper's wait for
the daemon's lock file means (the daemon has stopped; after an orderly exit,
the cache database is free too), that it waits for nothing else, with device
numbers reused across mounts, and that a start that fails leaves nothing
behind: see
[The instance model](#the-instance-model).

`subvol_pins.tla` covers the attributes of the btrfs subvolumes dcfs
serves as stubs: every reply carries the current ones, from a descriptor
pinned on the subvolume's root until dcfs stops: see
[The pinned subvolume roots model](#the-pinned-subvolume-roots-model).

`kcache.tla` covers the kernel's caches between a client and dcfs (its
dentries, negative dentries and attributes, field by field): what the kernel
serves with no request is what the backing holds, for any timeout. Today's
code holds it only without six client behaviours, each a red
configuration, and the proposed fixes close all but 26.40b's: see
[The kernel cache model](#the-kernel-cache-model).

A seventh, `gate.tla`, is not about dcfs: it models the Bazel gate
(`tools/agents/bazel_gate.py`), which admits Bazel clients by weight, and
checks that no unit is leaked or held twice, that no waiter holds admission,
and that the gate never deadlocks: see [The gate model](#the-gate-model).

This file assumes no TLA+ background.

Contents:

1. [Running it](#running-it)
2. [Modules](#modules)
3. [TLA+ in five minutes](#tla-in-five-minutes)
4. [What is modelled, and what is not](#what-is-modelled-and-what-is-not)
5. [Variables](#variables)
6. [Actions](#actions)
7. [Properties](#properties)
8. [Configurations](#configurations)
9. [Known bugs: the model's own tests](#known-bugs-the-models-own-tests)
10. [Findings](#findings)
11. [Trace validation](#trace-validation)
12. [Reading a counterexample](#reading-a-counterexample)
13. [Access times of a file (step 23.8)](#access-times-of-a-file-step-238)
14. [Born-dirty create (step 23.11)](#born-dirty-create-step-2311)
15. [Timely interrupts (step 22.5)](#timely-interrupts-step-225)
16. [Changing the model](#changing-the-model)
17. [The revalidation model](#the-revalidation-model)
18. [The lifetime model](#the-lifetime-model)
19. [The identity model](#the-identity-model)
20. [The durability model](#the-durability-model)
21. [The instance model](#the-instance-model)
22. [The pinned subvolume roots model](#the-pinned-subvolume-roots-model)
23. [The kernel cache model](#the-kernel-cache-model)
24. [The foreman model](#the-foreman-model)
25. [The gate model](#the-gate-model)
26. [The merge gate model](#the-merge-gate-model)
    ([the combined merge gate model](#the-combined-merge-gate-model))
27. [The allocator model](README-allocator.md)
28. [The lane-containment model](README-lane-containment.md)
29. [The flight-recorder model](README-flight-recorder.md)
30. [The land-hold model](README-land-hold.md)
31. [The land-lock model](README-land-lock.md)
32. [The admission models: withdrawing a join that gave no
    answer](README-admission-join-withdraw.md)
33. [The gate-order model](README-gate-order.md)
34. [The merge-queue model](README-merge_queue.md)
35. [The deferred-record model](README-deferred-record.md)

## Running it

```sh
bazel test //formal/...                    # everything (about 20 minutes)
bazel test //formal:small_test             # the real model, small bounds (~1 min)
bazel test //formal:known_bug_crash_f1_phase1_not_durable_test
bazel test //formal:reval_test             # the revalidation model (~20 s)
bazel test //formal:lifetime_test          # the lifetime model (~40 s)
bazel test //formal:ident_test             # the identity model (~15 s)
bazel test //formal/spec_check/...         # the mechanical checks (~2 min)
```

(These tests don't need KVM, but the Bazel server does: run plain `bazel` from
the checkout, in a login session that has the `kvm` group.)

Trace validation, which checks recorded runs of the code against the model,
has its own targets next to the guests that record the traces (they do
need KVM): see [Trace validation](#trace-validation).

TLC runs on the host on a pinned JDK (`third_party/tlaplus/`). The test log
(`bazel-testlogs/formal/<test>/test.log`) holds TLC's full output, including
any counterexample.

To run TLC by hand, for example with different bounds:

```sh
bazel build //formal:small_test    # fetches the jar and the JDK
OB="$(bazel info output_base)/external"
JAVA="$OB/rules_java++toolchains+remotejdk21_linux/bin/java"
JAR="$OB/+http_file+tla2tools/file/tla2tools.jar"
mkdir -p /tmp/tlc && cp formal/*.tla formal/*.cfg /tmp/tlc && cd /tmp/tlc
"$JAVA" -XX:+UseParallelGC -jar "$JAR" -workers auto -config MC_small.cfg MC
```

`-coverage 1` adds how often each action fired (an action that never fires
is a sign that part of the model is dead). For a known bug, copy
`known_bugs/*` into the same directory and name its module instead of `MC`.

## Modules

`dcfs.tla` is the head of a ten-module `EXTENDS` chain (step 12.26 item 5;
[`docs/plan/notes/dcfs-tla-split-2026-11-06.md`](../docs/plan/notes/dcfs-tla-split-2026-11-06.md)):

`dcfs_base` -> `dcfs_ns_reads` -> `dcfs_phase1` -> `dcfs_ns_mutations` ->
`dcfs_sync` -> `dcfs_interrupt` -> `dcfs_atime` -> `dcfs_borndirty` ->
`dcfs_steps` -> `dcfs`

`dcfs_base` extends `Naturals`, `FiniteSets`, `Sequences` and `TLC`; each
later module extends only its predecessor, and `MC`, `Trace`, the limitation
modules and the known-bug modules extend `dcfs`.

| Module | Section | Steward |
|---|---|---|
| `dcfs_base.tla` | constants, variables, values, cache reader, request-step primitives | Gray (durability) |
| `dcfs_ns_reads.tla` | readdir, readdirplus, getattr of D | Liskov (namespace) |
| `dcfs_phase1.tla` | mutations, phase 1 | Gray (durability) |
| `dcfs_ns_mutations.tla` | create, D's attributes, unlink, rmdir, rename | Liskov (namespace) |
| `dcfs_sync.tla` | sync point, fsync, write | Gray (durability) |
| `dcfs_interrupt.tla` | FUSE_INTERRUPT | kernel boundary (Brooks until its sub-foreman exists) |
| `dcfs_atime.tla` | access times | file semantics (Brooks until its sub-foreman exists) |
| `dcfs_borndirty.tla` | born-dirty create | file semantics (Brooks until its sub-foreman exists) |
| `dcfs_steps.tla` | arrival, `RequestStep`, crashes, recovery, shutdown, `Init`, `Next`, `Spec` | Gray (durability) |
| `dcfs.tla` | properties (general, born-dirty, effect points, replies, rename, interrupts) | Brooks (product) |

A module's steward keeps the file, not every definition in it: durability
(Gray) owns the write-through protocol's definitions and invariants wherever
they sit in the chain, and a change to one needs Gray's review whoever's
module holds it (Main, 2026-11-05;
[`docs/plan/notes/dcfs-tla-split-2026-11-06.md`](../docs/plan/notes/dcfs-tla-split-2026-11-06.md)).

## TLA+ in five minutes

A TLA+ specification describes a system as a **state machine**:

- **Variables** (`VARIABLES`). A **state** is one value for each variable.
- **`Init`**: a formula saying which states the system may start in.
- **Actions**: formulas relating a state to a next state. Unprimed names
  (`dbCur`) are the current state, primed names (`dbCur'`) the next one.
  `dbCur' = new` means "in the next state, `dbCur` is `new`", and
  `UNCHANGED x` means `x' = x`. An action is **enabled** when some next
  state satisfies it; the guard conjuncts (`ps[p].pc = "C_sys"`) say when.
- **`Next`**: the disjunction (`\/`, "or") of all actions. Each step of a
  **behavior** (a sequence of states) is one action.
- **`Spec == Init /\ [][Next]_vars /\ Fairness`**: behaviors that start in
  `Init` and take `Next` steps. `Fairness` (`WF_vars(A)`, weak fairness)
  says an action that stays enabled is eventually taken; it matters only
  for liveness properties.

Notation used here: `/\` is "and", `\/` is "or", `=>` "implies", `~`
"not", `\A x \in S : P` "for all", `\E x \in S : P` "there exists",
`[r EXCEPT !.f = v]` "record `r` with field `f` set to `v`",
`[x \in S |-> e]` "the function mapping each `x` in `S` to `e`",
`IF ... THEN ... ELSE`, `LET ... IN`, and `\* comment` / `(* comment *)`.

Properties come in two kinds:

- An **invariant** is a formula that must hold in every reachable state.
- A **temporal property** talks about whole behaviors. The only one here,
  `P ~> Q` ("P leads to Q"), says that whenever `P` holds, `Q` holds then
  or later.

**TLC** explores the state graph breadth-first from the initial states,
checking every invariant in every state it reaches. If one fails, it prints
a **counterexample**: the shortest behavior from an initial state to the
bad one, state by state. A `.cfg` file tells TLC which specification to
check, the values of the model's `CONSTANTS` (the bounds), and which
invariants and properties to check. A `VIEW` tells TLC to treat states with
the same view value as one state (see `MC.tla`).

TLC only explores the bounds it is given (here: two names, two concurrent
requests, a few mutations and crashes). It is exhaustive within those bounds,
which is where protocol bugs (a missed interleaving, a crash at an unlucky
moment) usually show up first.

## What is modelled, and what is not

**Modelled**: one directory D (the root, so `ParentOf` needs no syscall)
whose names are the constant `Names`, and:

- the backing filesystem's D: which object each name points at (objects are
  identities, never reused, like an inode number plus generation), and D's
  attributes, abstracted to a stamp that changes with every change to D;
- the cache database's view of D: a dentry row per name (`present` with an
  object, `absent`, `unknown`, or no row), `children_complete` and its
  `epoch`, D's attributes and `attrs_valid`, D's row in the `dirty` table,
  and `clean_shutdown`;
- for both disks, every state a crash may leave: for the database the
  states since its last fsync (`dbOpts`), for the backing filesystem the
  sequence of its states since its last durable point (`bSeq`) and a
  crash-consistency regime that says which states a power loss may make
  of it (step 12.8: [The backing filesystem's crash
  consistency](#the-backing-filesystems-crash-consistency));
- the daemon's memory: the fill guards, `Context::dirty.durable`, and the
  requests in flight, each a small program counter with its local state;
- requests: lookup, readdir, readdirplus, getattr of D, create, linkcreate
  (the link of an unnamed `O_TMPFILE` file into D, step 23.4: a create
  whose phase 3 needs no probe), unlink, rename (within D), attrchange (a
  change of D's own attributes: a setattr, an xattr change or a
  flag-setting ioctl of D, step 12.11), and sync points; crashes at any
  moment; startup (`StartRun`, `RecoverDirty`) and
  clean shutdown (`FinishRun`).

**Concurrency**: requests interleave at every backing syscall, as they will
under the planned coroutines (`docs/design.md`, "Concurrency, today and
with coroutines"), and so does a sync point at its `syncfs`. The code
between two syscalls runs without interruption (one thread, synchronous
SQLite), but a crash can still happen between any two of its transactions.
One switch says how much the environment serializes:

- `KernelDirLock`: the kernel holds D's lock across a lookup that populates, a
  readdir and a namespace mutation of D (the parent's `i_rwsem`, plus FUSE's
  per-directory lock because dcfs does not request `FUSE_CAP_PARALLEL_DIROPS`),
  but not across a getattr or an fsync. TRUE in `MC_rename.cfg` and the other
  lock configurations, because today a first lookup, a readdir and a namespace
  mutation of D hold it; a lookup that revalidates a cached entry without taking
  D's lock does not (below; row F1076). `MC_nolock.cfg` checks the model without
  it. **The FUSE half of the lock is temporary**
  (`docs/design.md:where-dcfs-is-going`: dcfs requests
  `FUSE_CAP_PARALLEL_DIROPS` once it is multi-threaded; no plan step is numbered
  for it yet). What stays: the VFS's `i_rwsem` on D (not FUSE's lock), which a
  namespace mutation of D takes exclusively, and a first lookup of a name
  (`fs/namei.c`, `lookup_slow`) and a readdir (`fs/readdir.c`, `iterate_dir`)
  take shared (an O_CREAT open's first lookup, exclusive: below; all Linux
  v6.18, the release tag, read with `git show v6.18:PATH`). What goes is the
  exclusion of lookups and readdirs by one another. A property that holds only
  with `KernelDirLock` TRUE therefore holds only until dcfs requests
  `FUSE_CAP_PARALLEL_DIROPS`; the no-lock configurations are the ones that keep
  holding (slice S1 of
  `docs/plan/notes/p6-rename-tests-design-2026-10-31.md:33-configurations-size-and-known-bug-cells`
  made `MC_rename_nolock.cfg` the main one for rename). A lookup that
  revalidates a cached entry through `lookup_fast` (the lockless path walk,
  `fs/namei.c`) or through `lookup_one_unlocked` and its variants (`fs/namei.c`;
  callers: knfsd's `nfsd_lookup_dentry` and its READDIRPLUS entries, exportfs's
  `reconnect_one`, overlayfs through `ovl_lookup_positive_unlocked`) reaches
  `fuse_dentry_revalidate` (`fs/fuse/dir.c`, all Linux v6.18) holding neither
  lock even today. It sends FUSE_LOOKUP for a positive entry when its timeout
  has expired or the flags demand it (not in an RCU walk); a negative entry is
  dropped and looked up again under D's lock (through `lookup_slow` in a path
  walk or `lookup_one_unlocked`, through `lookup_open` in `open_last_lookups`
  for an open's last component). So a property that needs `KernelDirLock`
  already misses it, an NFS LOOKUP of an exported dcfs included (row F1076).
  Revalidations under D's VFS lock: `lookup_slow` (shared, around
  `__lookup_slow`), `open_last_lookups` (exclusive for O_CREAT, shared
  otherwise, around `lookup_open`), a mutation's `lookup_one_qstr_excl`
  (exclusive, held by the caller) and the callers of `lookup_dcache` that hold
  it. None takes FUSE's lock (the flag is FUSE_PARALLEL_DIROPS in the kernel,
  FUSE_CAP_PARALLEL_DIROPS in libfuse). Some guard events of D hold no lock of D
  even with it (`UnlockedDKinds`): a rename of D within its parent (`vfs_rename`
  locks a moved directory only when it changes parent) and the prune of the fill
  guards (`Prune`, at `FillGuards::max_touched` entries, by any other inode's
  guard event); `MC_phase1.cfg` adds them. So does a kernel's open, release or
  read of a file, and its setattr (F's requests).

**Abstractions**, each chosen because the protocol property does not depend
on the detail:

- Only D's records are tracked. Child objects' own attributes, xattrs and
  symlink targets, and their rows in the dirty set, are left out: in one
  directory they protect nothing D's records don't. Because every modelled
  mutation names D, `FillGuards::touched[D]` always equals `seq`, so the
  model keeps just `seq` and `inflight[D]`. The `touched` map's pruning
  (`floor`) is not modelled.
- Leaving the children out of the dirty set means the fast path in
  `BeginMutation` (commit at normal durability when every named inode is
  durably dirty) is taken whenever D alone is, more often than in the code.
  That is the less durable choice, so it only allows more crash outcomes.
- An unknown attribute's stale value (kept in the row as a hint, never
  served) is not modelled: `attr` is 0 while `attrValid` is FALSE.
- A fill's snapshot (`BeginFill`) is taken in the same step as its first
  backing read. In the code it comes just before, after `OpenNode`.
  Merging them only drops behaviors in which the guard rejects a fill
  whose read was already fresh.
- `PopulateDirectory` reads the whole listing in one step (getdents64 and
  every probe).
- A crash leaves each disk in a state since its last sync: SQLite's WAL
  recovers a prefix of the commits; the backing filesystem keeps what its
  regime allows (`Reorder`): with `"seq"`, which every configuration but
  those of step 12.8 uses, a prefix of its operations (more than real
  journals allow, which commit whole transactions); with `"metaprefix"` or
  `"ext4"` also reorderings of them. The database half (a normal commit may
  be lost, an acknowledged synced one may not, survivors are a prefix) is
  model-checked against SQLite's WAL on the cache filesystem by
  `cachefs_wal.tla` ([The cache filesystem's
  WAL](#the-cache-filesystems-wal)), and checked against SQLite itself by
  `//test/qemu:sqlite_durability_test` (step
  12.14, `test/qemu/guest/sqlite_durability.sh`) in one regime: one WAL
  generation after a forced restart, frames overwriting old ones in place,
  no checkpoint, restart or growth of the WAL meanwhile; dm-log-writes
  replays of the cache disk (ext4, xfs, btrfs) to every FLUSH after the
  start, write subsets between FLUSHes that keep every FUA write, and torn
  multi-block writes (the WAL's writeback among them). The database's last
  sync is its last kSync commit, the clean shutdown's checkpoint
  (`StopCkpt`), or the cache's durable point (an fsync of the WAL, step
  25.28b): the periodic sync point's (`CacheDurable`), which
  `fault_power_test`'s `lag` scenario checks on real disks (a fill before
  the sync point survives a cut, one after it does not), and an FSYNC's or
  FSYNCDIR's before its reply (`FsyncDurable`). How old a commit
  stays losable needs a clock, which this model has not:
  [The durability model](#the-durability-model).
- One daemon over one database: `Crash` drops everything the daemon holds
  in one step, and `Restart` may follow at once. A killed process's locks
  go one at a time, in any order, and the next start refuses a cache
  database whose instance lock is still held; when the start after the
  umount helper has returned finds it free is
  [The instance model](#the-instance-model)'s (step 12.30).
- `clean_shutdown` is modelled but changes nothing: `StartRun` runs
  `RecoverDirty` whatever it says, and `RecoverDirty` with an empty dirty
  set does nothing.
- Writable opens are modelled for the file F only (`dcfs_atime.tla`,
  "Writable opens"; `MC_atime_writable_none.cfg` and
  `MC_atime_writable_some.cfg`, one run split by where D starts): the
  open's phase 1 (`BeginWriting`), the kernel's passthrough writes
  (`FPWrite`), a getattr that reads the shared descriptor and records
  nothing, every record of F's attributes kept unknown while it is open
  for writing
  (`WritableOpenUnknown`), the last writable release's guard event
  (`EndWrites`) before its held fill, and the sync point keeping the
  row whole. Its known bug is a getattr that records what it read as
  current (`known_bugs/fgetattr_while_writing_records_current`). Not
  modelled: a writable open of an object of D's (D is a directory; the
  rule is the same as for D's mutations) and the writable create (its
  window is `dir_cache_fs_test`'s, with the fill that read before the
  release, and `metadata_cache_test` checks each half of the sync point's
  protection). The model reads `writers` at the sync point's clear where
  the code reads its snapshot (`SyncKeepsWriting` says why that is the
  same rows).
- F's `security.capability` is a record of its own, present, absent or
  unknown (`dcfs_atime.tla`, "The capability xattr"; `MC_cap.cfg`, the
  only configuration that reads it: `CapModelled`). Every fset removes it
  on the backing with no removal through the mount first, as an nfsd
  truncate does; phase 1 forgets it unless held absent, phase 3 reads it
  back only if forgotten, and `CapOK` (in `Correct`) checks the record.
  An fset of F while it is open for writing with it absent records
  nothing (`FSetRecordsNothing`). Its known bug is a phase 1 that keeps a
  present record (`known_bugs/cap_kept_present_over_truncate`). The skip
  itself has none: a phase 3 that skips more only leaves records unknown,
  which is always safe. A phase 3 that commits F's attributes as current
  while F is open for writing is `WritableOpenUnknown`'s
  (`known_bugs/fset_while_writing_records_current`, through `FSetAttrs`).
  Without `CapModelled` the
  capability counts as forgotten by the writable open, as in the code,
  so there the skip never applies. Not
  modelled: the kernel's own REMOVEXATTR before a passthrough write (it
  only adds a request that makes the record absent) and the last writable
  release's read-back of it (a fill, as `fgetcap`'s).
- F1555: the stop may come with F open for writing (`BeginShutdown`'s
  `DestroyWriting`: the writes end, and the capability is forgotten
  unless held absent), and so may a daemon crash; the dead mount keeps
  those opens (`fm.dead`), and the kernel writes F through them at any
  moment, removing the capability on the backing (`DeadWrite`). The next
  start adopts them before it serves (`Adopt`: `FOpenW`'s phase 1, counted
  in `writers`), their close is a release (`FReleaseFrom`), and while they
  last no capability is recorded (`CapFillable`). Until the start adopts
  them, `DirtyBeforeChange`, `ClearOnlyAfterSync` and
  `ClearedMeansSynced` leave F's clauses out, and `DeadRowUnknown` says
  why that is safe: F's row then holds nothing such a write could make
  wrong. `MC_cap_dead.cfg` checks every invariant with them, a crash
  included, and `MC_dead_write_power_loss.cfg` a power loss after a dead
  write the next run read. Known bugs: the stop keeping a present record
  (`known_bugs/destroy_writing_keeps_cap`) and a capability recorded while
  an adopted open lasts (`known_bugs/adopted_cap_recorded`). F1596: the
  rescan's result comes later, from a helper thread, so a holder's last
  close (`DeadClose`, a ghost `live` count) and the open's end
  (`FReleaseFrom`) are two steps with any others between, and the end
  needs a rescan that finds no holder (`ScanSeesNoHolder`). That rescan
  can miss a holder that still has the open (a fork and close during it,
  a descriptor in flight in `SCM_RIGHTS`, a thread-group leader gone
  while its threads live): `limitations/scan_misses_a_holder`
  (`CacheNeverWrong`; row F1605). No adoption,
  F1555's first version, the start without fusectl (row F1561) and the
  start after a poisoned cache (row F1607), is a limitation
  (`limitations/dead_writers_no_fusectl`, `CacheNeverWrong`).
- R13 across directories is not modelled: E's listing is never complete or
  populated (`formal/dcfs_base.tla:ENames`), so E staying complete after a
  rename across D and E, and a negative answer that comes from E being
  complete, are unchecked (P6-S7; follow-up F475).
- Child objects' records and hard links are not modelled, so the model
  cannot find the stale-resolve gap that `RemoveChild` had (review of R4,
  finding 2: a rename onto the name between the unlink's resolve and its
  phase 1 made the unlink mark one object unknown and remove another,
  whose link count stayed cached as current when it had another link).
  The model's unlink records nothing about the object it resolved, so a
  stale resolve leaves every modelled record right. Finding it needs each
  object's attributes (at least `nlink`) and `attrValid`, more than one
  link per object, and the unlink's phase 1 and phase 3 on the resolved
  object, which multiplies the database states (and every crash-state set)
  by the objects' attribute states. Under the kernel's lock that gap is
  closed by the lock: no change of D's entries can come between the
  resolve and phase 1, so the code verifies nothing there
  (`NotRefusedUnderTheLock`); the model keeps the test (`Phase1Verifies`,
  of D's entries clock `eseq`) for the configurations without the lock,
  where the request waits until no change of D's entries is in flight
  and resolves again, without bound (`U_wait`, `R_wait`: `UnlinkWait`,
  `RenameWait`; P6-S1). It never replies `EAGAIN` (`UnlinkNeverRefused`,
  `RenameNeverRefused`; `docs/design.md`, "waiting or ... retrying without
  bound"), and a rename always replies (`RenameReplies`). The code has no
  such path: that wait and retry is a requirement on a multi-threaded
  dcfs, which trace validation cannot check. The code has no refusal to
  make: the test harness's invariant checker (`no-phase-1-refusal`, in
  every test of `dir_cache_fs_test`) fails a test in which D's entries
  changed between an unlink's or a rename's start and its phase 1, or were
  changing then.
- Not modelled: xattr values (an xattr change of D is an attribute change:
  it changes D's ctime), files' attributes (a file's attribute change, a
  write, fallocate or copy_file_range, is no request of D's; see
  [the attribute change](#the-end-of-an-attribute-change)), hard links, links
  across directories, out-of-band changes and `ReconcileAttrs`,
  `InvalidateInode` after `ESTALE`, refused boundaries, `ParentOf` of a
  non-root directory, `RENAME_WHITEOUT` with `RENAME_NOREPLACE`, a whiteout
  across directories (the rename configurations do model `RENAME_NOREPLACE`,
  `RENAME_EXCHANGE` and a lone `RENAME_WHITEOUT`), and the
  periodic sync's timing (any request may be a sync point at any time, and
  `CacheDurable` may run between any two requests' steps; the durability
  model has the clock).
- No step, because they have no effect on dcfs's state: FITRIM,
  `FS_IOC_GETFSLABEL` and `FS_IOC_SETFSLABEL`, which dcfs forwards to the
  backing filesystem as the caller (russ, 2026-12-11: "Behave like the
  backing"; `DirCacheFS::Ioctl`). FITRIM discards free space of the
  backing filesystem the caller's descriptor is on, never of dcfs's own
  cache filesystem, and changes no object. The label is no part of dcfs's
  state, as its two possible readers show: what dcfs serves of the
  filesystem is the backing's `fstatvfs`, read when asked
  (`DirCacheFS::Statfs`), and statfs and statx have no label; and what is
  keyed by the backing's identity is not keyed by its label: the instance
  lock is an `flock` of the cache database, and the database's identity
  record (`cache_state.source_device_id`) holds the filesystem's UUID
  (`FS_IOC_GETFSUUID`, on btrfs `BTRFS_IOC_FS_INFO`'s fsid), which a label
  change leaves alone. Neither changes an inode's attributes (no ctime:
  unlike a flag-setting ioctl, no attrchange) nor a name. The trace
  projection gives an IOCTL of D with these commands no step, as it gives
  `FS_IOC_GETFLAGS` none ([Trace validation](#trace-validation)). A label
  set writes the superblock (xfs synchronously, `xfs_sync_sb_buf`; btrfs
  by committing a transaction; ext4 through its journal): on xfs and
  btrfs a sync dcfs did not make, left out as every other process's sync
  of the backing is (it can only narrow what a power loss may leave).
- A handle that fails to open while its object exists is not modelled:
  xfs and btrfs answer ESTALE for an inode the device cannot read, and
  dcfs took every ESTALE as "gone" (forgetting the row and replying
  ENOENT). That is the class of `known_bugs/reply_unknown_as_negative`
  (a reply of absence the backing filesystem does not support), but the
  model cannot express this instance: D's names are answered from dentry
  rows and lookups, and no step opens an object by handle, so no
  `known_bugs/` variant puts it back. The code guards it (step 11.3b:
  OpenNode asks the parent by name and replies EIO unless the name is
  positively gone or names another handle; `dir_cache_fs_test`'s
  `EstaleWith*` tests and `fault_recover_test` check it).
- Failed cache writes are not modelled: every `Commit` succeeds. A create
  whose syscall succeeded but whose new row cannot be recorded replies
  `EEXIST` (`CreatedButNotCompleted`, step 11.4), which the model's create
  of a name in D never does after a successful syscall; trace validation
  ends such a trace ("failed"). F's create does (step 23.11:
  `FileCreatePhase3Failed`, gated by `Phase3CanFail`, which the born-dirty
  configurations turn on: path B of [Born-dirty
  create](#born-dirty-create-step-2311)). So does a rename (P6-S1:
  `RenamePhase3Failed`, the same gate, on in the rename configurations):
  its names stay unknown and it replies 0 (audit-races F7). D's own create
  and unlink still have no failed-phase-3 step, which is benign: that
  state is the one a daemon crash between the syscall and phase 3 leaves,
  less recovery, and the born-dirty configurations send no requests to D.
- A `syncfs` that succeeds without making anything durable is outside the
  model, whose sync makes the backing filesystem's current state the only one
  a crash may leave. A filesystem that went read-only by itself after an error
  does that (step 11.5), and so does Linux 6.12's ext4 once it is shut down or
  stopped by an error (step 24.4); the code guards these two cases instead, so
  that for them the model's sync stays what a sync point that succeeds did: a
  sync point fails when the source went read-only during the run, or when a
  writable source's root fails the fsync that follows its `syncfs` (made
  before Linux 6.13 only: from 6.13 that `syncfs` fails itself), and dcfs
  refuses to start over a superblock read-only under a read-write mount
  (`docs/design.md`, "A crashed backing filesystem" and "A filesystem that
  went read-only by itself").

## Variables

| Variable | Meaning | In dcfs |
|---|---|---|
| `bCur` | The backing filesystem now: D's `names` (name -> object or `"-"`), `ver` (D's attributes), `f` (F's attributes, step 23.8), `fs` (F's last change that was not a read, a ghost) and `fn` (F exists, under its name in D; step 23.11), and `data` (object -> its contents: 0 empty, else a stamp; only the `write` requests of step 12.8 change it) | the real directory and its files |
| `bSeq` | The backing filesystem's states since its last durable point, in the order the syscalls made them: `bSeq[1]` is durable, the last is `bCur` (step 12.8). Which states a power loss may leave of them is the regime's (`BCrash`, `MetaCrash`) | the backing filesystem's page cache and journal |
| `dbCur` | The cache database now (for D): `dent`, `complete`, `epoch`, `attrValid`, `attr`, `dirty`, `clean`; for F (steps 23.8, 23.11): `fRow` (its row exists), `fDent` (its dentry in D), `fValid`, `fAttr`, `fDirty` | `dentries`, `directories.children_complete`/`epoch`, `inodes.attrs_valid` and attributes, `dirty`, `cache_state.clean_shutdown` |
| `dbOpts` | Database states a crash may leave: the last fsynced commit and every later one | the WAL at `synchronous=NORMAL`, since its last fsync (a kSync commit, a checkpoint or a durable point) |
| `mode` | `"up"` (serving), `"down"`, `"recover"`/`"start"` (startup), `"stop_*"` (shutdown) | `main.cc`'s lifecycle |
| `seq` | The fill guards' logical clock | `FillGuards::seq` |
| `inflight` | Mutations of D between phase 1 and their end | `FillGuards::inflight[D]` |
| `durableD` | D's dirty row is known durable since the last sync point | `Context::dirty.durable` |
| `running` | The request running code between two syscalls (others wait) | the thread itself |
| `ps[p]` | Request slot `p`: program counter `pc`, request `kind` and names `n`/`m`, whether it holds the kernel's lock, and locals (see `IdleProc` in `dcfs.tla`); and the reply ghost (step 12.7b): `eff` (what the backing filesystem answered at the request's syscall), `win` (the answers its queries had at earlier instants since its call), and on an idle slot `rep` (the last request's reply) and `rb` (flipped at every reply); `intr`, whether its FUSE_INTERRUPT has arrived, and the ghost `nsys`, its backing syscalls since (step 22.5) | a FUSE request being served (the ghost fields: checking only) |
| `servedWrong` | History: an answer served from the cache was wrong when served | (checking only) |
| `stamp` | The next fresh object identity / attribute stamp | (checking only) |
| `muts`, `crashes` | How many mutations and crashes so far, for the bounds | (checking only) |

A dentry value is an object (`"o1"`, ...: present), `"absent"`,
`"unknown"`, or `"none"` (no row: absent if `complete`, else unknown;
`ReadState` in `dcfs.tla`).

## Actions

Each request is a chain of steps; the step names are what a counterexample
prints. A request's first step runs inside `Arrive`.

| Action | What it does | `docs/design.md` | dcfs |
|---|---|---|---|
| `Arrive` | A request arrives and runs its first step (taking D's lock if `KernelDirLock` and the request needs it) | Concurrency | `fuse_ops.cc` dispatch |
| `LookupStep` | Cache lookup of a name: serve a known answer, else resolve it alone (listing complete) or list the directory | Population policy | `LookupOrPopulate`, `CachedLookup` |
| `ResolveProbe` | Fill snapshot and probe of one name | Population policy, Concurrency (fill guards) | `ResolveName`, `BeginFill`, `ProbeChild` |
| `ResolveCommit` | Record the name if `CanFill(D)`; answer from the probe either way | same | `ResolveName`, `CanFill`, `SetNegative`/`LinkDentry` |
| `PopulateRead` | Fill snapshot, D's epoch, getdents64 and every probe | Population policy | `PopulateDirectory` phase A, `DirEpoch` |
| `PopulateCommit` | If `CanFill(D)` and the epoch is unchanged: link the listed names, prune the rest, mark complete. Answer from the cache if recorded, else from the listing | Population policy, Concurrency (compare-and-set completeness) | `PopulateDirectory` phase B, `PruneDentriesNotIn`, `MarkDirComplete` |
| `ReaddirStep` | If `IsDirComplete`, serve the listing (the present rows) at once, before any syscall; else populate once and check again (still not, `EAGAIN`). Readdirplus then refreshes D's attributes if unknown | Population policy | `DirCacheFS::ListCached`, `Readdir`, `Readdirplus`, `IsDirComplete`, `ListDir` |
| `ReaddirplusStat`, `ReaddirplusFill` | Readdirplus: statx of D, then fill D's attributes and reply | same | `DirCacheFS::Readdirplus`, `EntryFor` |
| `GetattrStat`, `GetattrFill` | Getattr of D with unknown attributes: statx, fill if `CanFill(D)`; reply what was read (a getattr with valid attributes is served in `Arrive`) | Concurrency (fill guards) | `DirCacheFS::Getattr`, `EntryFor`, `RefreshAttrs`, `FillAttrs` |
| (create, first step) | Phase 1: the name and D's attributes unknown, D dirty, committed kSync unless D is durably dirty (fast path) | The write-through protocol: Phase 1 | `DirCacheFS::CreateChild`, `BeginCreate`, `BeginMutation` |
| `CreateSyscall` | Phase 2: mkdirat/openat(O_CREAT)... (a linkcreate: linkat of the unnamed file, which is new to D, and its phase 3 comes next, knowing it); `EEXIST` if the name exists | Phase 2 | `MkdirAt` etc.; `LinkAt` |
| `CreateProbe` | Probe the new name (not a linkcreate's); nothing found goes straight to `CreatePhase3`'s failure | Phase 3 | `RecordNewChild` phase A |
| `CreateDirStat` | Row F1513: D's statx, with the mutation in flight | Phase 3 | `ReadPhase3Attrs` |
| `CreatePhase3` (`...Owned`, `...NotOwned`) | One transaction: the dentry and D's attributes if `Owns(D)`; `Mutation::End`; the reply | Phase 3, Concurrency (`Owns`) | `RecordNewChild` phase B (a linkcreate: `RecordRelinked`), `RecordPhase3Attrs`, `Mutation::Owns`, `End` |
| `CreatePhase3Failed` | With `Phase3CanFail`: the transaction fails; nothing recorded, `End`, EEXIST (a linkcreate: 0) | Phase 3 | `CreatedButNotCompleted` |
| `CreateFailed` | Failed phase 2: `End`, re-resolve the name, reply the error | Phase 2 | `ReresolveAfterFailure` |
| (attrchange, first step) | Phase 1: D's attributes unknown, D dirty (kSync unless durably dirty) | The write-through protocol: Phase 1 | `DirCacheFS::Setattr`, `Setxattr`, `Removexattr`, `Ioctl` (SETFLAGS, FSSETXATTR); `BeginAttrChange`, `BeginXattrChange` |
| `AttrChangeSyscall` | Phase 2: the syscall changes D's attributes (never fails in the model) | Phase 2 | `SetAttr`, `SetXattr`, `RemoveXattr`, `IoctlFd` |
| `AttrChangeDirStat` | Row F1513: D's statx, with the mutation in flight | Phase 3 | `ReadPhase3Attrs` |
| `AttrChangePhase3` (`...Owned`, `...NotOwned`, `...Failed`) | D's attributes if `Owns(D)`; `Mutation::End` (`AttrChangeEnd`); the reply | Phase 3 | `RecordPhase3Attrs`, `Mutation::End` |
| `UnlinkPhase1` | After resolving the name: `ENOENT`, or phase 1 (name and D's attributes unknown, D dirty). Without the kernel's lock only, if a change of D's entries began or ended since the request arrived (`rsnap`, of `eseq`) or is in flight (`Phase1Verifies` fails), it writes nothing and waits (`U_wait`); the code has no such branch | Phase 1 | `DirCacheFS::RemoveChild`, `BeginRemove` |
| `UnlinkWait`, `RenameWait` | Once no change of D's entries is in flight, resolve the (first) name again with a fresh snapshot, and go on to phase 1 again: the retry without bound a multi-threaded dcfs needs (P6-S1) | Concurrency ("waiting or ... retrying without bound") | none: the code relies on the kernel's lock |
| `UnlinkSyscall` | unlinkat; `ENOENT` if gone | Phase 2 | `UnlinkAt` |
| `UnlinkDirStat` | Row F1513: D's statx, with the mutation in flight | Phase 3 | `ReadPhase3Attrs` |
| `UnlinkPhase3` (`...Owned`, `...NotOwned`, `...Failed`) | One transaction: name absent and D's attributes if `Owns(D)`; `End`; the reply | Phase 3 | `SetNegative`, `RecordPhase3Attrs`, `Mutation::Owns` |
| `UnlinkFailed` | As for create | | `ReresolveAfterFailure` |
| `RenameResolveDst` | After resolving the source: `ENOENT`, or resolve the destination. A rename arrives with flags `fl` (`RenameFlags`: `"none"`, or in the rename configurations also `"noreplace"`, `"exchange"` and `"whiteout"`) | | `DirCacheFS::Rename` |
| `RenamePhase1` | A `RENAME_EXCHANGE` whose destination resolved absent replies `ENOENT`. Else both names and D's attributes unknown, D dirty (`RenameMarks`); an exchange keeps the destination (`dst`). Without the kernel's lock only, where `Phase1Verifies` fails, it waits (`R_wait`), as in `UnlinkPhase1` (`BugRenameStaleSource`: never) | Phase 1 | `BeginRename`, `DirCacheFS::Rename` |
| `RenameSyscall` | renameat2 on what the names hold now (`RenamedNames`): `ENOENT` if the source is gone, or the destination for an exchange; `EEXIST` if the destination exists for `RENAME_NOREPLACE`; with `RenameCanRefuse`, `"EREFUSED"` (every other error, changing nothing). P6-S7: `ENOTDIR` or `EISDIR` if the destination exists and is not of the source's type (not for an exchange); the kernel answers those itself before FUSE (`vfs_rename`'s `may_delete_dentry`), here the backing does after phase 1, which is more than the code does. A rename across D and E changes E's attributes too | Phase 2 | `RenameAt` |
| `RenamePhase3` | If `Owns(D)`: destination -> the resolved (and verified) source, source name absent (an exchange: the resolved destination; a whiteout: left unknown, `WhiteoutEntry`); `End`. P6-S7: each name on its own directory's guard (`R3Owns`: E's name on `OwnsE`), and `End` of E's guard too for a rename across D and E (`EndMutationOf`) | Phase 3 | `Rename`'s phase-3 transaction |
| `RenamePhase3Failed` | With `Phase3CanFail`: phase 3's transaction fails; nothing is recorded, `End`, and the reply is 0 | Phase 3 | `LogPhase3Failure` in `DirCacheFS::Rename` |
| `RenameDirStat`, `RenameDirStatE` | Row F1513: D's statx, then (across D and E) E's, with the mutation in flight; the phase-3 transaction records each directory's attributes on its own guard | Phase 3 | `ReadPhase3Attrs` |
| `RenameFailed`, `RenameFailed2` | As for create (a failure re-resolves both names) | | `ReresolveAfterFailure` |
| (sync, syncfs, ffsync, first step) | The periodic sync point, or (step 25.28f) a client's `FUSE_SYNCFS` or `FSYNC` of F: snapshot of the fill guards' clock, then the backing steps (`SyncSteps`): syncfs, every backing write so far durable (`SyncBarrier`), or step 25.28f's arm A or C, each step able to fail (`SyncCanFail`), what succeeded persisted (`StepsPersist`) | Sync points | `SyncBacking`, `BeginSync` |
| `SyncClearDirty` | Clear D's dirty row (normal durability) unless no step that persists it succeeded (`CoversD`, `DoneSteps`), or a mutation of D began or ended since the snapshot or is in flight; likewise E's and F's rows; forget `dirty.durable`; a client's request commits as the durable point and replies; a failed step's sync point replies `EIO` | Sync points | `ClearDirty` |
| `CacheDurable` | Step 25.28b: the periodic sync point's durable point of the cache (an fsync of its WAL): every commit so far is durable (`dbOpts` becomes `{dbCur}`). At any moment no request is between two syscalls, which covers where the code runs it: after the reply of the request whose start ran the sync point, before the next request is read | Sync points (the cache's durable point) | `DirCacheFS::MakeCacheDurable`, `FinishSyncPoint`, `sqlite3::Connection::MakeDurable` |
| (fsync, fsyncdir, first step), `FsyncReply` | Step 25.28b: the kernel's FSYNC of the file a name holds (`fsync`, step 12.8) or its FSYNCDIR of D (`fsyncdir`): the fsync passed through (`FsyncOnly`: what the regime's fsync makes durable, nothing more), then the cache's durable point (`CacheDurable`'s effect; `FsyncedCacheDurable` checks it, `known_bugs/fsync_skips_durable_point` leaves it out) and the reply. A sync point of a file, with no syncfs, the dirty set stays (`FsyncSyncPoint` is FALSE; `known_bugs/sync_by_file_fsync` sets it) | Sync points (fsync) | `DirCacheFS::Fsync`, `Fsyncdir`, `FsyncFd`, `FsyncDir` |
| (write, first step), `WriteSyscall`, `WriteReply` | Step 12.8: a write of new contents to the file a name holds, through its writable open (passthrough; `ENOENT` if the name holds none), then the reply. It changes the file's data only, which no record of D's covers (the open's phase 1 and release are the file's, not modelled); it gives the crash regimes data to reorder | | `fuse_ops.cc` WRITE through passthrough |
| `InterruptArrives` | With `Interrupts` (step 22.5): the kernel's FUSE_INTERRUPT for a request in flight arrives, at any step, once (in the safety configurations, only where its next step reads it: `CanArriveWhereItMatters`). Nothing changes but the request's `intr`; it goes on to its next interruption point | Cancellation | libfuse's `do_interrupt` (`SessionLoop::Drain`) |
| `Interrupt` | An interruption point, just before a backing syscall (`RN_probe`, `PD_read`, `PD_commit`: the population's reads abandoned, `PD_commit` standing for the checks between probe batches only; `GA_stat`: the refresh not taken; `C_sys`, `U_sys`, `R_sys`, `A_sys`; F's `FC_sys`, `FS_sys`, `FG_stat`, `FG_rstat`, a write's `W_sys`), finds the request's interrupt arrived: the request replies `EINTR`; a mutation past phase 1 `End`s (D's, or F's for F's setattr) without phase 3, its names and attributes left unknown and dirty, the backing unchanged. An obligation (step 22.5): at an interruption point an interrupted request has no other step (`Proceeds`, in `At`). Never between a syscall and its phase 3 | Cancellation | `CheckInterrupted` (`dcfs/interruption_point.h`), `SessionLoop` |
| `Crash` | A kernel crash or power loss (`PowerLoss`: each disk keeps any of its possible states, the backing filesystem's from `BCrash` under its regime, and that is now all there is) or a daemon crash (`DaemonCrash`: the disks keep everything, but nothing more is durable than before, step 12.6b); memory is lost. `Next` takes it as `CrashServing`, `CrashRecovering` (from `Restart` to `ProbesDone`) and `CrashStopping`, so that coverage shows each fires. On `MC_small.cfg` (one crash, starting up) `CrashRecovering` can only follow a clean shutdown, an empty recovery; `MC_recovery.cfg` (two crashes) has a crash during the recovery of a dirty database (step 12.6). The locks a crashed daemon held go in this one step; `instance.tla` releases them one at a time ([The instance model](#the-instance-model)) | Crashes, power loss and recovery | |
| `Restart`, `Recover`, `StartRun`, `ProbesDone` | Start again: `RecoverDirty` (one transaction; it may also make unknown any present dentry, standing for those that point at dirty children, which the model does not track: `RecoverForgetting`; it keeps the dirty set, which only a sync point clears: step 12.6b), then `clean_shutdown = 0` with kSync, then (after `InitRoot`'s fill) the probe of the recovered rows ends | Recovery; Startup | `StartRun`, `RecoverDirty`, `Startup` |
| `BeginShutdown`, `StopSync`, `StopClear`, `StopCkpt`, `StopFlag` | Unmount, sync point, TRUNCATE checkpoint, `clean_shutdown = 1` with kSync, exit | Shutdown; What the clean-shutdown flag adds | `FinishRun` |

## Properties

| Property | Kind | Says |
|---|---|---|
| `CacheNeverWrong` | invariant | While serving, everything the cache could serve about D (each name, D's attributes) is unknown or agrees with the backing filesystem now. This is "no cache ahead" (and behind), including after any crash and recovery |
| `CompleteNeverHides` | invariant | A complete listing never makes a name absent that the backing filesystem has (part of the above, stated alone as in the plan) |
| `ServedFromCacheIsCurrent` | invariant (over the history variable `servedWrong`) | Every answer served from the cache (lookup, listing, attributes) matched the backing filesystem at the moment it was served |
| `TriState` | invariant | From a mutation's phase 1 until its phase 3 records the outcome (or it fails), its names read unknown and D's attributes are not valid (an attribute change's: D's attributes, until its End) |
| `CrashSafe` | invariant | In every state, every combination of states the two disks could be left in recovers to a correct cache (of the backing filesystem, every state of D's metadata its regime lets a power loss leave: `MetaCrash`). It is checked without taking the crash, so it finds crash bugs early |
| `CrashRefines` | invariant (step 12.8) | Yggdrasil's crash refinement: whatever a power loss leaves of the two disks, what dcfs serves of D once recovery has run (`Observed` of the recovered cache over the backing state) is a state the backing filesystem itself may be left in: dcfs adds no crash outcome. It follows from `CrashSafe` (redundant, not vacuous: a dcfs that served a wrong state would fail it), and is weaker: it would accept dcfs serving a different admissible state than the one the backing filesystem was actually left in, which `CrashSafe` rules out; stated for what it says. Checked by `MC_recovery.cfg`, `MC_crash_*.cfg` and the litmus configurations |
| `DurableSetSound` | invariant | If `Context::dirty.durable` has D, every database state a crash may leave has D dirty (the fast path's premise); for F, its mark or no row of F (step 23.11: a born-dirty row) |
| `BornDirty`, `LostRowProbed`, `DirtyBeforeChange`, `ClearOnlyAfterSync`, `RecoveryForgetsDirty` | invariants and action properties (step 23.11) | See [Born-dirty create](#born-dirty-create-step-2311) |
| `CleanMeansNoDirty` | invariant | `clean_shutdown = 1` is never durable together with a dirty row |
| `GuardsBalanced` | invariant | `FillGuards::inflight` is the number of requests between their phase 1 and their `End` (an interrupted mutation releases its guard) |
| `RecoveryIdempotent` | invariant | Recovery may crash and start again (FSCQ's crash condition for recovery, step 12.6): while it runs (from a crash to `ProbesDone`), every database state a crash may leave recovers to a correct cache whatever a crash left of the backing filesystem. It is `CrashSafe` restricted to the recovery modes, named for what a crash during recovery relies on (recovery's own commits never leave a state it cannot start from again: `known_bugs/recover_clears_dirty_first`). Checked by `MC_small.cfg` and `MC_recovery.cfg` (in the large configurations `CrashSafe` already covers it) |
| `TypeOK` | invariant | Every variable has the expected shape |
| `EffectAtSyscall` | action property (`[][A]_vars`, step 12.7) | SibylFS's call, effect, return: what another request would see of D (`Observed`: each name and D's attributes from the cache where it knows them, else from the backing filesystem) changes only at a step that is a mutation's backing syscall, the actions `CreateSyscall`, `UnlinkSyscall` and `RenameSyscall` themselves (not merely a step from their pc: an interrupt there would be no effect point); never at a phase 1, a phase 3, a fill, or a step of a request with no syscall. A request takes its syscall at most once, so it has at most one effect point (a failed syscall has none). Checked on every transition: the observer reads D between any two steps. It follows from `CacheNeverWrong` and `BackingAtSyscall` (where the cache is correct, `Observed` is the backing filesystem); stated for what it says about requests, and for a change that breaks the cache's correctness at the wrong step |
| `BackingAtSyscall` | action property | While serving, the backing filesystem changes only at a mutation's syscall (a crash may undo unsynced changes: no request's effect). It holds by construction (only the syscall actions write `bCur`); it is the statement the other two rest on |
| `CacheLearnsAtCommit` | action property | The cache learns (a name it did not know, D's attributes) only at a commit of what a request read: a resolve's, a population's, an attribute fill's, a mutation's phase 3 (the actions), or, in trace validation, the fills the code makes outside a request slot (`OutOfSlotFill`, `Trace.cfg`: `GetattrWhole`). With `EffectAtSyscall`, a fill's effect is on the cache only and changes nothing anyone sees |
| `ReplyObservable` | action property (step 12.7b) | SibylFS's observation: every reply is one the backing filesystem gave. A mutation that reached its syscall replies that syscall's result (success, `EEXIST`, `ENOENT`); an answer (a lookup's entry or negative entry, a listing, D's attributes, an unlink's or rename's `ENOENT` from its resolve) is what the backing filesystem answered at some instant between the request's call and its reply; `EAGAIN` and `EINTR` come only from a request that had no effect. See [Replies](#replies-what-replyobservable-quantifies-over) for the exact quantifier and the errno classes |
| `RefusedOnlyForAnOverlap`, `NotRefusedUnderTheLock` | action properties | An unlink's or rename's phase 1 does not verify (`Refused`: it waits to resolve again, or replies `EAGAIN` in the known bugs) only where a change of D's entries overlapped its resolve; with the kernel's lock, never |
| `UnlinkNeverRefused`, `RenameNeverRefused` | action properties (P6-S1) | No unlink, no rename replies `EAGAIN`, with the kernel's lock or without it (`docs/design.md`, "waiting or ... retrying without bound"). On the reply step: the VIEW forgets an idle slot's reply |
| `RenameObservedAtomic` | action property (P6-S1) | At a rename's syscall, what other requests see of D's names (`Observed`) changes exactly as the backing's renameat2 changes them (`RenamedNames`: the swap for an exchange, a new object at the source name for a whiteout; nothing on failure); at any other step of an in-flight rename, its two names change only at another request's syscall. No partial rename is ever visible |
| `RenameErrorAtomic` | action property (P6-S1) | From a rename's failed syscall to its reply, what other requests see of its two names is the backing's, and the reply is the syscall's error (`EINTR` if its re-resolve is interrupted) |
| `RenameCrashAtomic` | invariant (P6-S1) | `CrashRefines` with equality on the names: whatever a power loss leaves, what dcfs serves of D's names after recovery is exactly what the backing was left with |
| `DotDotFollows` | invariant (P6-S7) | The `..` of a moved directory: for every directory object the backing names, the cache holds at most one present row of it, and that row is in the directory (D or E) the backing has it in; while serving, and after any recovery of any state a crash may leave. It follows from `CacheNeverWrong` and `CrashSafe`; stated for what it says (`known_bugs/rename_recover_keeps_e` breaks it) |
| `RenameReplies` | temporal (P6-S1; `MC_rename_liveness.cfg`) | `\A p \in Procs : ps[p].kind = "rename" ~> ps[p].pc = "idle"`: every rename replies, under `RequestFairness` (`MaxMutations` bounds the renames that can make it wait) |
| `RecoveryTerminates` | temporal | `(mode # "up") ~> (mode = "up")`: after any crash or shutdown, the daemon gets back to serving (recovery always terminates) |
| `InterruptBound` | invariant (over the ghost `nsys`, step 22.5) | After its interrupt arrives, a request takes at most `Run(kind)` more backing syscalls before it replies (2 for a create, 1 for another mutation past its syscall, a release and a readdirplus, 0 for the rest): `\A p \in Procs : ps[p].nsys <= Run(ps[p].kind)`. See [Timely interrupts](#timely-interrupts-step-225) |
| `InterruptPrompt` | invariant (step 22.5, round 3) | `\A p \in Procs : ps[p].intr /\ ps[p].pc \in InterruptPcs => ps[p].nsys = 0`: a request at an interruption point with its interrupt arrived has taken no backing syscall since |
| `QuietStepsUncounted` | action property (step 22.5, round 3; `MC_interrupt_liveness.cfg`) | no step from a pc of `QuietPcs` counts a backing syscall, which `CanArriveWhereItMatters` relies on (`<=`: a reply or a crash resets the slot) |
| `InterruptedReplies` | temporal (step 22.5) | `\A p \in Procs : ps[p].intr ~> ps[p].pc = "idle"`: an interrupted request eventually replies (or goes with a crash), under `RequestFairness` |
| `InterruptActedOn` | temporal (step 22.5) | `\A p \in Procs : (ps[p].intr /\ ps[p].pc \in InterruptPcs) ~> (ps[p].pc = "idle" /\ (ps[p].rep.e = "EINTR" \/ mode # "up"))`: one at an interruption point replies `EINTR` (the interruption point acts, rather than going on to its syscall), under `RequestFairness`; at `PD_commit`, which stands for the code's checks between probe batches only |

### Replies: what `ReplyObservable` quantifies over

Each reply step records what the request replied (`Reply(p, v)` in
`dcfs.tla`): `v.e`, an errno class, and `v.a`, the set of answers the reply
carries (`FoundOrNeg`, `ListRes`, `AttrRes`: a lookup carries its entry or
negative entry, a readdir its listing, a getattr D's attributes, a
readdirplus its listing and D's attributes; a mutation, a sync or an error
carries none). The idle slot keeps `v` in `rep` until its next request
arrives, and flips `rb`, so that a reply is always a step that changes the
state (two equal replies in a row would otherwise be a stutter, which an
action property cannot see).

The errno classes are the errnos the model's requests reply: `ok` (a
negative entry is a successful reply, as `ReplyNegativeEntry` makes it),
`ENOENT`, `EEXIST`, `EAGAIN`, `EINTR` and `EREFUSED`. `EREFUSED` (P6-S1)
is every other error of a rename's syscall (`ENOTEMPTY`, `EACCES`,
`EXDEV`, ...), which changes nothing and which the model does not tell
apart (`RenameCanRefuse`). Every other errno (`ENOTEMPTY`, `EACCES`,
`EIO`, ...) of another request is one the model never replies: the
model's other syscalls fail only with create's `EEXIST`, unlink's
`ENOENT` and a rename's `ENOENT` or `EEXIST` (`RENAME_NOREPLACE`), and a
trace whose request fails otherwise is cut there (`failed`, below).
Adding `ENOTEMPTY` would need children of children.

The instants of a request are the backing states from its call to its
reply: the one at its call and each one a syscall made since (the backing
filesystem changes at nothing else: `BackingAtSyscall`). Rather than keep
those states, each request keeps only the answers its own queries had at
them (`BAns`: a lookup's name, an unlink's or a rename's source name until
its phase 1, and a `RENAME_EXCHANGE`'s destination too, D's attributes for
a getattr, the listing for a readdir, both for a readdirplus): when a
syscall changes D, every other request in flight adds to `win` the answers
it had before and no longer has (`Remember`), so
`Window(r) = r.win ∪ BAns(r, bCur)` is every answer the backing filesystem
gave that request's queries since its call. With the
kernel's lock no syscall comes during a lookup or a listing, so their `win`
stays empty; a getattr, which does not take the lock, is the one request
whose window can hold more than one instant there.

The property is checked on every step at which a slot replies (it becomes
idle, or an idle slot flips `rb`: a request that arrived and replied at
once):

```tla
QK(x) == IF x.k \in {"found", "neg"} THEN "entry" ELSE x.k
QueryKinds(k) ==
    CASE k \in {"lookup", "unlink", "rename"} -> {"entry"}
      [] k = "getattr" -> {"attr"}
      [] k = "readdir" -> {"list"}
      [] k = "readdirplus" -> {"list", "attr"}
      [] OTHER -> {}

ReplyWitnessed(r, v) ==
    CASE v.e \in {"EAGAIN", "EINTR"} -> r.eff # "ok" /\ v.a = {}
      [] r.eff # None -> v.e = r.eff /\ v.a = {}
      [] r.kind \in SyncKinds -> v.e = "ok" /\ v.a = {}
      [] OTHER ->
           /\ v.a # {} /\ v.a \subseteq Window(r)
           /\ {QK(x) : x \in v.a} = QueryKinds(r.kind)
           /\ IF r.kind \in {"unlink", "rename"}
              THEN v.e = "ENOENT" /\ \A x \in v.a : x.k = "neg"
              ELSE v.e = "ok"

ImmediateWitnessed(v) ==
    /\ v.e = "ok" /\ v.a # {} /\ \A x \in v.a : AnswerOK(x, bCur)
    /\ {QK(x) : x \in v.a} = QueryKinds(v.k)
```

where `r` is the slot's state before the reply step, and `v.k` the kind of
the request that replied (`Reply` records it). A request that arrived and
replied in the same step (an answer served from the cache at once,
`ImmediateWitnessed`) has one instant, the current one. A reply carries
every kind of answer its request replies and no other (`QueryKinds`): a
readdirplus that replied only D's attributes is rejected. In words:

- **A mutation that reached its syscall** replies what the backing
  filesystem answered there (`eff`, recorded by `CreateSyscall`,
  `UnlinkSyscall`, `RenameSyscall`): its effect point, the only instant
  that counts for it (`EffectAtSyscall`). A failed create replies `EEXIST`
  even though its re-resolve then finds the name. A create whose phase 3
  finds its new name gone replies `ENOENT`, which the property rejects (the
  syscall succeeded); the fill guards make that unreachable in the model
  (nothing can remove the name while the create is in flight), and in the
  code only an out-of-band change can, which the model does not have.
- **An answer** is in the request's window: the backing filesystem gave it
  at some instant between the call and the reply. For an answer served
  from the cache the quantifier is over the backing filesystem's states,
  not over what the cache says: the protocol lets the cache know an answer
  only while it is the backing's (`CacheNeverWrong`), so a served answer is
  the backing's answer at the instant it is served, and a cache that is
  wrong fails this property as well as `ServedFromCacheIsCurrent`. An
  answer read from the backing filesystem (a probe, a listing, a statx) is
  the backing's at the instant of the read, which is inside the window; a
  reply built from something read before the call, or from the cache's
  unknown row taken for an answer, is not
  (`known_bugs/reply_unknown_as_negative`).
- **A readdirplus's** listing and D's attributes are two answers, each
  checked on its own: the listing is taken from the cache before the statx
  of D, so without the kernel's lock they can come from different
  instants, as from two requests. That weakening costs nothing a caller
  sees: the kernel ignores the attributes of "." and ".." in a READDIRPLUS
  reply (`fuse_direntplus_link` in `fs/fuse/readdir.c` returns before
  linking either), so D's attributes there reach no cache, and the listing
  is checked as strictly as a readdir's.
- **`EAGAIN` and `EINTR`** report that nothing happened: they are allowed
  only from a request that had no effect point, that is no syscall that
  succeeded (a mutation interrupted before its syscall; a readdir that
  gave up, and no unlink or rename since P6-S1, whose phase 1 waits
  instead; a failed mutation interrupted in its re-resolve,
  which replies `EINTR` rather than its syscall's error:
  `ReresolveAfterFailure`, and the model's `Interrupt` at the re-resolve's
  `RN_probe` or `PD_read`). An interrupt after a syscall that succeeded
  (`BugInterruptAfterSyscall`) breaks this too. The first version of the
  property allowed them only with no syscall at all; `MC_interrupt.cfg`
  found the interrupted re-resolve, which is the code's intended reply (a
  failed syscall changes nothing, and a failed syscall has no effect point
  under `EffectAtSyscall` either).

What the reply leaves out: the create's entry (its object and attributes;
the model's reply to a create is its errno class). Trace validation
compares, for every request, the errno the code sent with the model's
reply's class, and for a lookup the answer `LookupOrPopulate` returned
with the model's reply's entry (below). Still uncompared there: the entry
a lookup sends (its nodeid and attributes, built from that answer by
`EntryFor`), the listing a readdir or readdirplus sends (the model's comes
from the cache rows the trace checks at its `list_check`, the code's
entries are not recorded), attribute values (traces compare none, as for
fills), and an unlink's or rename's resolve answer beyond its `ENOENT`. The
idle slots' `rep` and `rb` are merged by the `View` (`IdleView` in
`MC.tla`): only the property, at the step that writes them, and trace
validation (which has no `VIEW`) read them, so they cost no states where a
`VIEW` is used.

### The end of an attribute change

Step 12.11 (from 8.2's mutation testing, where deleting a
`Mutation::End()` after an attribute change went unseen): a change of D's
own attributes is a request of the model, attrchange: phase 1 (D's
attributes unknown, D dirty), its syscall, `Mutation::End`
(`AttrChangePhase3`, an `end` line), then the refresh as a fill. An End
the code skips leaves D's fill guard raised: `GuardsBalanced` fails in
the model (`known_bugs/attr_change_end_skipped`), which `Trace.cfg` now
checks too, and a trace without the `end` line is rejected at the
refresh's `stat` (`trace_tests/attr_change_end_skipped.log`). The code's
attribute changes of D are `Setattr`, `Setxattr`, `Removexattr` and a
flag-setting `Ioctl`; the medium configurations (`WithAttrChanges` in
`MC.tla`) and trace validation include it, the large ones and the known
bugs keep their request sets.

What it does not reach: a file's attribute change. `dcfs.tla` has one
inode, D, and the 8.2 survivors themselves (`CopyFileRange`, `Fallocate`,
a file's `Setattr`) change a file, which no directory's trace sees; their
missing End stays visible only to the harness tests 8.2 added
(`CopyFileRangeReadsItsAttributesInFlightThenEnds`,
`FallocateReadsItsAttributesInFlightThenEnds`). Reaching them needs a
trace of each file's attributes against this model (a file as an inode
with no names), not only of each directory's.

### The backing filesystem's crash consistency

Step 12.8 (Ferrite: Bornholt et al., "Specifying and checking file system
crash-consistency models", ASPLOS 2016; DFSCQ: Chen et al., SOSP 2017).
Until then the backing filesystem's crash states were a set, the state at
the last `syncfs` and every one after it: a power loss kept a prefix of
its writes, in order. Now `bSeq` is the sequence of those states, in the
order the syscalls made them (DFSCQ's tree sequence: `bSeq[1]` is
durable, each later state is one syscall's change more, the last is
`bCur`), and a constant, `Reorder`, says which states a power loss may
make of them (`BCrash`; `MetaCrash` is their part that D's records
describe, its entries and attributes):

| `Reorder` | A power loss leaves | After |
|---|---|---|
| `"seq"` | one state of the sequence: a prefix of the writes, in order | Ferrite's sequential crash consistency (SCC); what the model had before |
| `"metaprefix"` | the metadata (D's entries and attributes, F's attributes) as in one state of the sequence; each file's contents any value they had in it (data writes reorder freely with metadata) | DFSCQ's metadata-prefix specification (a data write applies to every tree) |
| `"ext4"` | each name of D with its changes up to some point, a rename kept for both its names or neither; D's attributes, and F's, each as in any state of the sequence; each file's contents any value they had | an over-approximation of Ferrite's ext4 model, its Definition 7 (data=ordered): exact for D's entries and files' data, looser for D's attributes |
| `"xfs"`, `"btrfs"` | as `"metaprefix"` (step 25.28f): xfs's log is ordered, and a btrfs transaction commits whole; what differs is what each sync step persists (below) | `dcfs_sync.tla`'s table, from Linux v6.18 |

Ferrite's Definition 7 keeps two writes in program order only if (1)
both change the same file's metadata, (2) both write the same block of a
file, (3) both change the directory at overlapping names (`link`,
`unlink`, `rename` with a common argument), or (4) a write comes before an
extend of the same file. In the model, by (3) the changes of one name
persist in order, and a create or unlink of `n` touches `{n}`, a rename
of `n` over `m` touches `{n, m}`: D's entries follow the definition
exactly. A file's contents are one block, written whole, so by (2) and
(4) its writes persist in order, exactly too. D's attributes (its mtime,
ctime and link count, the stamp `ver`) may come from any state of the
sequence, independently of its entries: more than the definition allows
(a create can persist without its own change of D's mtime, or D's
attributes ahead of its entries), so the regime over-approximates it.
F's attributes (its access time and setattrs, step 23.8) persist in order
among themselves by (1), and F's name in D (step 23.11) by (3); F's
create changes both, so it is kept for both or neither (items `F#` and
`F@D`; before step 23.11 F had no name, and its attributes came from any
state of the sequence).
Everything else may persist in either order: changes of different names,
any file's data against any entry. The changes are read off the sequence
(`Touched(i)`: the names that differ between `bSeq[i-1]` and `bSeq[i]`).
The paper's specification is itself weaker than ext4 as built, which
journals all metadata in one stream of transactions, so that its
directory changes persist in order as under `"metaprefix"`.

**Barriers.** A completed barrier makes durable what it orders. Every
sync point of dcfs (the periodic one) runs `syncfs` (`SyncBarrier` =
`Syncfs`: the sequence becomes `<<bCur>>`, in every regime), unless a
configuration picks one of step 25.28f's arms (below). The kernel's
`FSYNC` and `FSYNCDIR` are sync points that run no `syncfs` (step 25.28b): dcfs passes the
fsync through, and `FsyncOnly` is what it makes durable, what a program
running on the backing filesystem directly gets from its own fsync. (A
configuration that puts it in as a sync point's barrier,
`SyncBarrier <- FsyncOnly`, is a sync point relying on it to clear the
dirty set: `known_bugs/sync_by_file_fsync`.) Under `"seq"` any completed
barrier makes everything before it durable (a crash that keeps it keeps
every earlier write). Otherwise:

- an fsync of D (`fsyncdir`) makes durable D's entries and attributes (DFSCQ:
  an fsync of a directory flushes all pending metadata; Ferrite: every
  update of D is ordered before it), and the files' data only with the
  switch **`DirFsyncPersistsFiles`** (does an fsync of the directory
  persist the files its entries name). FALSE is ext4 as step 11.2's ACE
  tests found it: `fault_ace.sh`'s `direct` kind first used an fsync of
  the directory as its persistence point and lost a file's appended
  bytes;
- an fsync of a file (`fsync`) makes durable its data, and under
  `"metaprefix"` all metadata too (DFSCQ's fsync ends the tree sequence);
  under `"ext4"` not D's entry for it (Definition 7 orders before an
  fsync of f only the updates of f, and creating f is an update of D).

**Why the protocol does not depend on the regime.** A database state
that is not dirty for D can survive a power loss only together with a
backing filesystem that has been synced since D's last change: dirty rows
are cleared only by a sync point's `ClearDirty` after its `syncfs`, and
only if no mutation of D began or ended since its snapshot, and every
mutation's phase 1 makes D durably dirty before its syscall. So whatever a
power loss may make of the unsynced writes, the database that could come
with them is dirty, and recovery forgets D. `CrashSafe` holds under every
regime and either value of the switch (`MC_crash_ext4.cfg`,
`MC_crash_metaprefix.cfg`), and no regime exposes a reply or a cleared
dirty row that depends on an ordering the backing filesystem does not
promise. It does depend on the barrier being `syncfs`, and on that `syncfs`
persisting (`limitations/idle_journal_abort`):
`known_bugs/sync_by_file_fsync` clears the dirty set after a file's fsync
alone, under `"ext4"`, and violates `CrashSafe` (the create of the file
may still be lost while the database, no longer dirty, records it). Under
`"seq"` and `"metaprefix"` the same sync point would be safe (there an
fsync of a file makes all metadata before it durable), which is why the
regimes are needed to see it.

**The sync arms (step 25.28f).** Modelled ahead of the code. `SyncArm`
picks the periodic sync point's backing steps: `"syncfs"` (the code
today), `"A"` (an fsync of each directory whose row is dirty, under
`"ext4"`, `"xfs"` or `"btrfs"`) or `"C"` (a btrfs transaction commit,
`BTRFS_IOC_START_SYNC` then `BTRFS_IOC_WAIT_SYNC`). A client's
`FUSE_SYNCFS` (`syncfs`) runs `syncfs` on every arm, its `FSYNC` of F
(`ffsync`) an fsync of F; both reply after the cache's durable point
(`ClientSyncCacheDurable`). `StepsPersist` gives what the steps that
succeeded persist, per regime, with its Linux v6.18 citations in
`dcfs_sync.tla`; `ForceKinds` in `dcfs_base.tla` applies it. The
code's claim of what they persist is separate (`CoversD`, `CoversE`,
`CoversF`): `ClearDirty` takes a row out only if a step that persists
its kind succeeded (`DoneSteps`) and no mutation of its object began or
ended since `BeginSync` nor is in flight. A failed step (`SyncCanFail`)
persists nothing and keeps every mark; the sync point replies `EIO`.

What a row of F stands for matters: each fset is a write (size and data,
through delayed allocation) or a setattr, as `FSetWrites` allows, and
`BeginWriting` sets the row's written bit (`fWritten`) at every write,
on its fast path too; a sync point clears the bit with the row. An
fsync of a directory persists no part of a row of F under any regime;
the btrfs commit persists F's metadata, and its size and data only with
`FlushOnCommit`. The backing's side is a ghost, `fw` (the stamp of F's
last write), so `FWritePending` holds while a write is not yet written
back and the commit then persists no part of F; the code's side reads
the bit snapshotted at `BeginSync` (`CommitCoversF`, `CoversF`), and
`known_bugs/sync_written_bit_slow_path` sets the bit only on the slow
path and violates `CrashSafe`. `MC_sync_btrfs_c_keep_mixed.cfg` lets an
fset be either. `WrittenFileSync` is russ's open choice: `"fsync"`
fsyncs F at the periodic point when the arm's own step does not persist
it, `"keep"` keeps F's row dirty until a client's `FSYNC` of F or
`FUSE_SYNCFS`, and `"aged"` (russ's ruling of 2026-11-15) fsyncs F only
once F's change is older than the kernel's writeback horizon, keeping a
younger row dirty for a later point. The model leaves `"aged"`'s test
free (`FsyncChoices`): each periodic point may fsync F or keep its row,
whatever the clock says, so that no safety property rests on when the
code takes F's change to be old. All three are safe (`MC_sync_*.cfg`;
`MC_sync_*_aged_free.cfg` with D's create, so that D's row drives
points that keep F's row, under each arm and filesystem, btrfs's
included). Their difference is the dirty set's bound,
`SyncPointEmpties`: a periodic point whose steps all succeeded, with
nothing in flight or since, leaves no row but an access-time row of F,
and under `"aged"` a row of F whose change was young at `BeginSync`. It
holds under `"fsync"`, under `"aged"` when its test is the clock's
(`AgedByClock`, `MC_sync_*_aged.cfg`: the bound rests on the test), and
on arm C when the commit persists F's kind; under `"keep"` on arm A, and
on arm C with a write and no flushoncommit, it does not
(`MC_sync_*_bound.cfg`, reach witnesses: D's create and F's setattr, or,
on arm C without flushoncommit, F's write, then a sync point that leaves
F's row dirty). Such a row drives no periodic point of its own
(`SyncDriven`: a point's choices for F are only those whose steps have a
row to clear, `PointSteps` and `HasWork`): a point run for it alone
would clear nothing, and an `"aged"` point F's row alone drives fsyncs
F. `PeriodicPointHasWork` checks it: a periodic point starts
for D's or E's row, for no row at all, or for F's row of a mutation or
F's expired access-time row that the steps it takes cover. The known
bugs `sync_file_row_on_dir_fsync`, `sync_written_row_on_commit`,
`sync_straddles_attach` and `sync_clears_without_step` are what each
condition is for.

A row of F for a mutation (`"mut"`) may stand for F's create (born
dirty, step 23.11), and an fsync of F persists F's attributes but need
not persist D's entry naming F: fsync(2) promises the entry only with
D's fsync, and the model takes no such promise from any regime (btrfs's
fsync of F does keep it: a new inode is set to full sync,
`btrfs_set_inode_full_sync` in `btrfs_create_new_inode`,
`fs/btrfs/inode.c:6533`, so its fsync copies F's `INODE_REF` items into
the log, `copy_inode_items_to_log`, `fs/btrfs/tree-log.c:6321`, and
replay's `add_inode_ref`, `:1566`, restores the entry; Linux v6.18). So
`ClearDirty` takes F's `"mut"` row out (or makes it atime-only) only
when F's name is durable too (`FNameDurable`): a step that persists D's
entries succeeded at this point, or D's row was not in `BeginSync`'s
snapshot (`ddirty`), so D's entries were durable before.
`ClearOnlyAfterSync` and `ClearedMeansSynced` check F's name
(`FNamePartF`) with F's attributes. `known_bugs/sync_born_row_on_file_fsync`
clears the row on F's fsync alone and violates `CrashSafe`: after F's
create, a client's `FSYNC` of F, or (its second configuration) a
periodic point on arm A whose fsync of D fails while its fsync of F
succeeds. Conversely, a step that persists D's entry naming F persists F
no older than its create left it (`ForceKinds`: ext4's, xfs's and
btrfs's create is one transaction, and btrfs's fsync of D logs the inode
each new entry of D's names, so arm C's commit and btrfs's fsync of D
keep F no older than that too; the premise covers every regime but
`"seq"`, where a barrier persists all before it), so a fill after D's
fsync records attributes that are durable. btrfs's F may mix the
create's size with later attributes; `ForceKinds` keeps every state from
`born` to `bCur` as a crash result, so `FileOK` rejects such a mixed F
only where it rejects `born` or `bCur`, and the model's crash results
cover btrfs's. `MC_sync_ext4_a_keep_born.cfg`, `MC_sync_ext4_a_fsync_born.cfg`
and `MC_sync_btrfs_c_keep_born.cfg` check born-dirty create with the
arms.

**The kernel's writeback clock (step 25.28f).** `"aged"` needs it
(`WritebackClock`). A write or setattr of F (`FSSys`, `FCSys`) makes F's change
`young` (`fm.young`); `KernelWriteback`, a step of the kernel's and not of dcfs,
persists F's attributes (its size and data with them) and ends `young`. It
stands for three steps taken as one: the inode's expiry after
`vm.dirty_expire_centisecs`, the flusher's wakeup every
`vm.dirty_writeback_centisecs`, and the backing filesystem's periodic commit
(jbd2's, xfs's log worker's, btrfs's `transaction_kthread`'s), with their Linux
v6.18 citations in `dcfs_sync.tla`. Those are the kernel's settings, not dcfs's;
dcfs's periodic sync point follows the same two (row F1062: `durability.tla`'s
`PointDue` and `RowDue`). The clock only makes writeback happen: `BCrash` may
still keep any part of F earlier, and a power loss may land after
`KernelWriteback` and before the sync point's fsync of F and its `ClearDirty`,
when the backing has F's change and the cache database may lose the clear. A
power loss or a daemon crash ends `young` (a new run does not know the change's
age, so `"aged"` fsyncs F at its first point). Nothing safe depends on the
clock: `"aged"` still fsyncs F before it clears the row. `Trace.tla` has no
action for it: it is the kernel's step, like `FRead` and `AtimeExpiry`, and the
code emits no event for it. Nothing orders it with dcfs's points either; three
reach witnesses per regime show the model does not (`MC_sync_*_clock_*.cfg`):
`KernelWriteback` lands between a point's steps and its `ClearDirty` and a power
loss follows (`WritebackInPointLossUnreached`), two points begin while F's
change stays young (`YoungPointsUnreached`), and two `KernelWriteback`s come
with no point between (`WritebackTwiceUnreached`). The last two read a ghost,
`fm.clk`, that only their configurations keep (`ClockWitness`), so no other
configuration's states change.

`ClearDirty`'s transaction is a normal commit (`Commit(.., FALSE)`): a
power loss before the cache's next durable point may drop it, and the
state it leaves then has the row dirty, which is safe (`CrashSafe`;
`MC_sync_*_aged_window.cfg` are reach witnesses of that state per
regime: F's write, `KernelWriteback`, the point's fsync of F and its
clear, with `ClearDropUnreached` violated). `ClearedMeansSynced` says no
database state a crash may leave holds a row clean while a part of its
object that the row's mark covers is unsynced on the backing: no clear
is durable before its backing step has returned.
`known_bugs/sync_clears_before_return` commits the clear before the
step returns and violates it.

`CleanNotBehind` is the property the ruling asks for: whatever a power
loss leaves of the two disks, no row the recovered cache holds as clean
is behind what the backing kept (`FBehind` of `RecoverDirty`), except
where `AtimeMarkDropped` names it. D's and E's rows, F's name and F's
size are exact or unknown already (`CrashSafe`); its one exception is
F's access time: a commit at normal durability that would bring F's row
up to the access time a read stamped, which a power loss may drop while
the backing keeps the stamp. It is a mark (an open's `OpenMark`, a held
fill's, `FillF`'s and `FLCommit`'s on a held F, born-dirty create's
`FCRec` and `FCMark`), or a fill after an earlier power loss dropped the
mark (`fm.lost`, which that fill resets at its commit, not its durable
point). Its window runs from the mark's commit to the cache's next
durable point after the commit that brings the row up to date; `"aged"`
moves when a row is cleared, not when the cache is durable, so it does
not widen it. `MC_sync_*_aged_atime_window.cfg` are reach witnesses of
the window at its widest per regime: a getattr records F's attributes, a
cold open marks the row, a read stamps the access time and the sync
point fsyncs F, so every power loss keeps the stamp while the database
may drop the mark (`AtimeLossUnreached` violated).
`CleanNotBehind` and `ClearedMeansSynced` are checked in every
`MC_sync_*`, `MC_atime*` and `MC_borndirty*` safety configuration.
`known_bugs/sync_mark_no_allowance` takes the exception away and
violates `CleanNotBehind`; `known_bugs/sync_aged_clears_young` clears a
young written row without the fsync and violates `CrashSafe`.

**Litmus tests** (`MClitmus.tla`): Ferrite's tests (section 3.4) and the
directory fsync of step 11.2 as fixed programs run through dcfs (one
request slot, `ArriveAllowed <- ScriptAllows`, the starting directory
`InitPresent <- ...`), each with its surprising outcome (`LitmusBad`).
`LitmusOK` asks whether a power loss now could leave dcfs serving it once
recovery has run (D's names from the recovered cache where it knows them,
else from the backing filesystem; contents from the backing file, which
dcfs reaches by passthrough); `LitmusBackingOK` whether the backing
filesystem itself could be left with it. By `CrashSafe` the first fails
only where the second does: once recovery has run, what dcfs serves of D
is the backing filesystem's own state (`CrashRefines` alone would not
give it under `"seq"`, where names and data come from one state). A test that holds checks every invariant of
dcfs besides. One that does not is a [limitation](#known-bugs-the-models-own-tests)
(`limitations/crash_litmus.tla`) when no fsync is involved, and a pinned
non-guarantee (`no_stronger/`, step 25.28b; [Changing the
model](#changing-the-model)) when the outcome is one the regime allows
after an fsync: dcfs is no stronger than the backing filesystem there.
Either test expects the counterexample. The last row is not a litmus test:
it is dcfs's own sync point over a `syncfs` that persists nothing
(`limitations/idle_journal_abort.tla`, `CrashSafe`).

| Test | Program | Surprising outcome | Regime | Barrier | Expected |
|---|---|---|---|---|---|
| `MC_litmus_replace_seq` | f has contents; create t, write t, rename t over f | f holds neither the old contents nor the new | seq | | holds |
| `limitations/litmus_replace_metaprefix`, `_ext4` | same (Ferrite's atomic replace via rename) | same | metaprefix, ext4 | | `LitmusOK` violated: the rename persists, t's data not; dcfs serves f empty, as the backing has it |
| `MC_litmus_create_seq` | create t, write t, rename t to f (new) | f exists without the data | seq | | holds |
| `limitations/litmus_create_metaprefix`, `_ext4` | same (atomic create via rename) | same | metaprefix, ext4 | | `LitmusOK` violated |
| `MC_litmus_fsync_file_ext4` | create f, write f, FSYNC f (implied directory fsync) | the fsync returned and f is there, empty | ext4 | f's fsync | holds: f's write is ordered before f's fsync |
| `no_stronger/ext4_fsync_file_loses_entry` | same | the fsync returned and f is absent | ext4 | f's fsync | `LitmusOK` violated: the create of f is not ordered before f's fsync |
| `MC_litmus_fsync_file_metaprefix` | same | the fsync returned and f is absent or empty | metaprefix | f's fsync | holds (an fsync ends the tree sequence) |
| `MC_litmus_fsync_dir_ext4`, `_metaprefix` | create f, write f, FSYNCDIR (step 11.2's directory fsync) | the fsync returned and f is absent | ext4, metaprefix, switch FALSE | D's fsync | holds: D's updates are ordered before D's fsync |
| `no_stronger/ext4_fsync_dir_loses_data`, `metaprefix_fsync_dir_loses_data` | same | the fsync returned and f is there, empty | ext4, metaprefix, switch FALSE | D's fsync | `LitmusOK` violated |
| `MC_litmus_fsync_dir_files_ext4` | same | the fsync returned and f is absent or empty | ext4, switch TRUE | D's fsync | holds |
| `limitations/idle_journal_abort` (`limitation_idle_journal_abort_test`, small; 137 states, host TLC, 2026-11-16) | create f; a sync point; power loss | the sync point's `syncfs` returned and cleared the dirty set, yet the create is lost | ext4 | a `syncfs` that persists nothing (`SyncBarrier <- AbortedSyncfs`) | `CrashSafe` violated: the case is an ext4 whose journal aborted while idle and no journal handle started since. In Linux v6.18, a journal's own abort sets no emergency state until the next handle starts (`ext4_journal_check_start`), and `ext4_sync_fs` looks at that state; taking every `syncfs` so over-approximates, soundly for a limitation. By reading, the sync point has no signal to act on; whether `sync_blockdev`, the writeback error or the root's fsync reports the abort is open (d3-audit.md, item 2) |

So through dcfs: an fsync (of a file or of a directory) gives the caller
exactly what the backing filesystem's own fsync gives (step 25.28b: dcfs
passes it through, with no `syncfs` behind it; before, it followed every
fsync with a sync point, which gave more where the backing's fsync is
weak); an atomic replace or create by rename without an fsync before the
rename is as atomic as the backing filesystem makes it, no more (dcfs
adds no atomicity, and no crash outcome either).

**What the tests exercise of this** (Phase 11, "Status as built"): step
11.2's power cuts and ACE-style sequences (one and two operations, with
and without an fsync through dcfs or a `syncfs` behind it, over ext4, xfs
and btrfs) check that after a real power cut what dcfs serves equals what
the backing filesystem kept, and that a persistence point's state is
kept. They exercise the orderings each filesystem actually produces when
a disk drops every write after the cut; neither drop-writes nor a kill
loses a write the disk acknowledged, so they cannot produce the
reorderings these regimes allow (FLUSH/FUA ordering stays untested, as
11.2 says). The model covers those instead.

**Trace validation** needs nothing from the recorder: a trace records
no backing state beyond what each request read, and a power cut
(`trace_power_test`, `trace_crash_test`) is a `crash` line, which
`T_Crash` explains with `Crash` and `Trace.cfg`'s `Reorder = "seq"`; a
weaker regime only allows more crash outcomes, so a trace valid under
`"seq"` stays valid under it. The recorder writes no `write`, `fsync` or
`fsyncdir` request (`Requests <- AllKinds` leaves them out): they reach
no record of D's (an fsync's durable point is a `cache_durable` line,
`CacheDurable`).

**State counts.** With `Reorder = "seq"` the sequence holds the same
states as the set did, one-to-one (every change takes a fresh stamp, so
the states since the last `syncfs` are distinct and ordered by `ver`), the
files' data is a constant without the `write` requests, and
`ArriveAllowed`/`InitPresent` default to everything: every configuration
explores exactly the states it explored before (counts in the table
below, unchanged). The regime configurations, against the same bounds
under `"seq"` (runs of 2026-10-08 and 09):

| Bounds (2 names, 1 slot, 3 mutations, 1 crash) | `"seq"` | `"metaprefix"` | `"ext4"` |
|---|---|---|---|
| lookup, getattr, create, unlink, rename, attrchange, sync (`MC_crash_*.cfg`) | 292,044 | 292,044 | 356,954 (2.7 min) |
| lookup, create, unlink, rename, sync | 113,742 | 113,742 | 140,664 |
| the same with write and FSYNC | 334,100 | 338,405 | 420,897 |
| the same with getattr and readdir too | 743,553 | 756,047 | 1,052,064 |

Without writes `"metaprefix"` leaves the states `"seq"` does (D's metadata
is a prefix in both). `"ext4"` costs more per state than its count says:
every state computes the name orders a power loss may leave
(`NamePos`). The test configurations are the first row, with D's
attribute changes and getattrs so that the regime's looser attributes are
exercised; the others were run once by hand, every invariant holding.

## Configurations

`MC.tla` is the root module every configuration checks: it extends `dcfs`
and defines the request sets and the `View` the configurations use. Times
are from russ's machine (4 cores, loaded); the state counts are what TLC
reports as distinct states (since step 12.7b's reply ghost, run of
2026-10-08; before it, from step 23.4's `linkcreate` on: small 871,017,
recovery 25,861, liveness 101,898, large 9,164,576, nolock 6,365,804,
interrupt 226,438, interrupt_muts2 840,476, interrupt_nolock 966,942;
12.2b's `RecoverForgetting` had small at 687,731). The reply ghost's
windows (`win`) add the states where a request spans another's syscall:
with the kernel's lock only a getattr can. Step 12.11's attribute change
(in the four medium configurations below, `WithAttrChanges`) took small
from 935,825 to 1,479,307, recovery from 25,861 to 39,635, liveness from
101,898 to 146,504 and interrupt from 230,662 to 280,869 (run of
2026-10-08); the large configurations leave it out and are unchanged.
Step 25.28b's `CacheDurable` (every configuration but `MC_large.cfg`,
`MC_nolock.cfg`, `MC_interrupt_nolock.cfg` and `MC_interrupt_muts2.cfg`,
which leave it out: `MC.tla`'s `NoCacheDurable` says why it cannot hide
a violation) took small from 1,479,307 to 1,869,733, recovery from
39,635 to 42,479 and liveness from 146,504 to 244,552. The counts and
times in the tables below are from the full run of `bazel test
//formal/...` on 2026-10-18, at load 19 (all 250 tests passed); the
earlier values some rows quote ("on the earlier base") date from before
steps 22.5 and 25.28b and the rebase onto 25.34.

`LongNames` (step 12.24) is the set of names longer than the backing's
`f_namelen` (`Context::name_max`). A lookup of one never reads the cache:
it is resolved alone (`RN_probe`) whatever the listing, and nothing is
populated. Every configuration but `MC_long_names.cfg` sets it to `{}`.

| Configuration | Test (tier) | Bounds | States | Time |
|---|---|---|---|---|
| `MC_small.cfg` | `small_test` (medium) | 2 names, 2 slots, 2 mutations, 1 crash, kernel lock, all request kinds (the attribute change included, step 12.11), all invariants, the three effect-point properties (step 12.7; also in `MC_recovery.cfg`, `MC_liveness.cfg` and `MC_interrupt.cfg`, and in `Trace.cfg`: every recorded trace is checked for them) and `ReplyObservable` (step 12.7b; also in `MC_recovery.cfg`, `MC_large.cfg`, `MC_nolock.cfg`, every `MC_interrupt*.cfg` and `Trace.cfg`), and `NotRefusedUnderTheLock` | 1,942,244 (1,869,733 before D's entries clock `eseq`) | 7 min at load 14 (2026-10-25; 6.1 min at load 19 for 1,869,733; 12 min at load 13 for 1,479,307, 2026-10-08) |
| `MC_phase1.cfg` | `phase1_test` (medium) | 2 names, 2 slots, 2 mutations, no crash, kernel lock; unlinks and renames with the guard events that hold no lock of D (`UnlockedDKinds`, F's opens, releases and setattrs); `NotRefusedUnderTheLock` (also in `MC_small.cfg`, with every kind that holds the lock), all invariants of D and F and the four action properties | 730,599 | ~3 min at load 7 (2026-10-25) |
| `MC_recovery.cfg` | `recovery_test` (medium) | 1 name, 1 slot, 2 mutations, 2 crashes (one can come during the recovery of a dirty database: steps 12.6, 12.6b), all request kinds, all invariants and properties | 42,479 | ~12 s |
| `MC_liveness.cfg` | `liveness_test` (medium) | as small with 1 slot, no VIEW; plus `RecoveryTerminates`. It checks the invariants, the three effect-point properties and `RecoveryTerminates` (TLC reads both of its `PROPERTIES` sections), but not `ReplyObservable`: the reply ghost is off (`RecordReply <- ForgetReply`), since without a VIEW the idle slot's last reply tripled the states (338,790) | 244,552 | ~2 min |
| `MC_large.cfg` | `large_test` (large) | 3 mutations, 2 crashes; `ReplyObservable` | 10,239,570 | ~20 min unloaded (CI 634 s on 2026-10-08 before step 12.6b's daemon crash; 27 min alone at load 11 without `ReplyObservable`, 64 min with it at load 9-12, 2026-10-08) |
| `MC_nolock.cfg` | `nolock_test` (large) | as small without the kernel lock; the three effect-point properties (since step 12.12a) and `ReplyObservable` (lookups and listings overlap mutations here) | 5,135,486 (8,224,822 while phase 1 retried) | 24 min at load 20-40 (2026-10-25); ~6 min unloaded (CI 506 s before step 12.6b's daemon crash, for 6.37M states; 19 min alone at load 11, 2026-10-08) |
| `MC_nolock_small.cfg` | `nolock_small_test` (medium) | step 12.12a (the audit's G4): as nolock with no crash and only `NolockGuardRequests` (lookups, listings, creates, unlinks, renames), so that `Mutation::Owns`, the phase-1 test and the fill guards meeting a mutation bite before the large tier (`known_bug_rename_stale_source_nolock_small_test` finds R4 in these bounds); all invariants, the four action properties, `RefusedOnlyForAnOverlap` and `UnlinkNeverRefused` (P6-S1: an unlink or rename whose phase 1 does not verify waits, `U_wait`, `R_wait`) | 223,970 (212,726 when phase 1 replied `EAGAIN`; 350,330 while phase 1 retried; 343,294 on the earlier base) | 79 s (2026-10-31; 58 s at load 7-14, 2026-10-25; 51 s at load 19, 2026-10-18); with every kind but readdirplus 1,990,812 (6 min), with sync points added 1,185,567 (both while phase 1 retried) |
| `MC_rename_nolock.cfg` | `rename_nolock_test` (medium) | P6-S1, the main rename configuration: 2 names, 2 slots, 2 mutations, no crash, no kernel lock; renames with every flag but whiteout, lookups and listings (`RenameNolockRequests`); a rename's phase 1 may not verify and wait (`R_wait`), its syscall may fail (`EREFUSED` included) and its phase 3 may fail; `RenameCrashAtomic`, `RenameObservedAtomic`, `RenameErrorAtomic`, `RenameNeverRefused`, `RefusedOnlyForAnOverlap`, the effect-point properties and `ReplyObservable` | 347,583 (3 slots passed 3.9 million, its queue growing, at the 900 s timeout) | 88 s alone (2026-10-31) |
| `MC_rename.cfg` | `rename_test` (medium) | P6-S1: the bounds of `MC_rename_nolock.cfg` with the kernel lock, sync points and 1 crash (`RenameRequests`); `CacheNeverWrong`, `CrashSafe`, `RenameCrashAtomic`, `RenameObservedAtomic`, `RenameErrorAtomic`, `RenameNeverRefused` and `NotRefusedUnderTheLock` | 208,736 | 44 s alone (2026-10-31) |
| `MC_rename_whiteout.cfg` | `rename_whiteout_test` (medium) | F321: the bounds of `MC_rename.cfg` with the flags `"none"` and `"whiteout"` (`PlainOrWhiteout`); `CacheNeverWrong`, `CrashSafe`, `RenameCrashAtomic`, `RenameObservedAtomic`, `RenameErrorAtomic`, `RenameNeverRefused` and `NotRefusedUnderTheLock` | 278,238 | 1 min 35 s alone (2026-11-08) |
| `MC_rename_liveness.cfg` | `rename_liveness_test` (small) | P6-S1: `FairSpec`, no VIEW; 2 names, 2 slots, 2 mutations, no crash, no kernel lock, renames without flags and lookups (`RenameLivenessRequests`), a syscall and phase 3 that do not fail, no periodic durable point (`CacheDurable <- NoCacheDurable`); `RenameReplies` | 15,556 (1,113,149 in 12 min with every flag, both failures and the durable point) | 15 s alone (2026-10-31) |
| `MC_rename_fail_liveness.cfg` | `rename_fail_liveness_test` (medium) | P6-S1's mutation run: the bounds of `MC_rename_liveness.cfg` with creates (`RenameFailLivenessRequests`) and `RENAME_NOREPLACE` only (`NoReplaceOnly`), so that two names exist and a renameat2 fails with `EEXIST` (alone, renames never fail it: a phase 1 that verifies excludes every other change of D's names, and one object gives one name); `RenameReplies`. With every flag it timed out at the small tier's 60 s | 121,215 | 44 s alone (2026-11-01) |
| `MC_rename2_nolock.cfg` | `rename2_nolock_test` (large, eternal) | P6-S7, the main two-directory configuration (followups row F331): D's names `a` and `b`, E's name `c` (`TwoDirENames`), `o1` a directory (`TwoDirDirObjs`); 2 slots, 2 mutations, no crash, no kernel lock; renames with every flag within D and across D and E, lookups and listings (`RenameNolockRequests`); the invariants and properties of `MC_rename_nolock.cfg` plus `GuardsBalanced` and `DotDotFollows`, without `EREFUSED` (with it, 3.0 million at the 900 s timeout) | 8,510,627, depth 56 | 31 min 30 s alone at load 12-17 (2026-11-02) |
| `MC_rename2.cfg` | `rename2_test` (large, eternal) | P6-S7: the bounds of `MC_rename2_nolock.cfg` with the kernel lock, 1 crash, lookups and sync points but no listing (`RenameSyncRequests`: with `RenameRequests` it passed 2,976,038 at the 900 s timeout); `CrashSafe`, `RenameCrashAtomic`, `DotDotFollows`, the dirty-set invariants and properties (E's dirty row) and `NotRefusedUnderTheLock` | 5,488,887, depth 54 | 30 min 14 s alone (2026-11-02) |
| `MC_rename2_small_nolock.cfg` | `rename2_small_nolock_test` (medium) | P6-S7: `MC_rename2_nolock.cfg` with 1 mutation, lookups and renames (`RenameLivenessRequests`), so that E's guards bite before the large tier; the mutation run's middle phase | 291,738, depth 39 (1.49 million at 9 min, growing, with 2 mutations) | 2 min 00 s (2026-11-02) |
| `MC_rename2_small.cfg` | `rename2_small_test` (medium) | P6-S7: `MC_rename2.cfg` with 1 mutation, renames and sync points (`RenameSyncOnly`): E's dirty row, its sync point and its recovery (not the fast path, which needs a first mutation); the mutation run's middle phase | 48,981, depth 37 | 27 s (2026-11-02) |
| `MC_rename2_twice.cfg` | `rename2_twice_test` (medium) | P6-S7: `MC_rename2.cfg` with one slot, renames and sync points (`RenameSyncOnly`) and 2 plain renames (`PlainRenameOnly`): phase 1's fast path across D and E, after a first rename makes D durably dirty; from the mutation run (`Phase1Known`) | 35,382, depth 50 | 7 s (2026-11-03) |
| `MC_rename2_twice_nolock.cfg` | `rename2_twice_nolock_test` (medium, long) | P6-S7: `MC_rename2_nolock.cfg` with lookups and renames (`RenameLivenessRequests`) and 2 plain renames (`PlainRenameOnly`): a lookup of E's name overlapping a rename across D and E after a first rename moved D's guard clock ahead of E's; from the mutation run (`RNProbe`'s snapshot) | 587,254, depth 51 | 3 min 28 s (2026-11-03) |
| `MC_interrupt.cfg` | `interrupt_test` (medium) | as small with `Interrupts`, 1 mutation; plus `GuardsBalanced` and `InterruptBound` (step 22.5) | 757,278 (547,645 before step 25.28b; 280,869 before step 22.5; 1,134,929 with arrival anywhere and round 1's interruption points) | ~2 min at load 2, 3.4 min at load 60 (2026-10-18) |
| `MC_long_names.cfg` | `long_names_test` (medium) | as small with `LongNames = {"b"}`, 1 mutation | 535,805 (429,426 on the earlier base) | 1.8 min at load 19 (2026-10-18) |
| `MC_bad_time.cfg` | `bad_time_test` (small) | a statx of D may report a time that is no time (`BadTimeMayBeChosen <- BadTimeCanBeChosen`, the slot's `rdBad`) next to a create, two getattrs, no kernel lock; the fill takes D's attributes to unknown and the reply is the raw value; `NoBadTimeRow` | 3,592 | a few seconds (2026-11-18) |
| `MC_bad_time_file.cfg` | `bad_time_file_test` (small) | as `MC_bad_time.cfg` for the file F: a statx of F may report a time that is no time (`rdBad`): the held fill and the refresh record nothing of it and take F's row to unknown; opens, releases, getattrs and a create (of D's name), 2 changes, no crash; `FileExact` among the invariants, and `NoBadTimeRow` over D's, E's and F's rows | 13,120 | 1 s (2026-12-10) |
| `MC_bad_time_borndirty.cfg` | `bad_time_borndirty_test` (small) | as `MC_bad_time_file.cfg` for F's create (`RecordNewChild`) and lookup (`RecordChild`) fills: F not yet there, its create, lookups and getattrs, the kernel's lock, 2 changes, no crash; `BornDirty` and `NoBadTimeRow` among the invariants | 792 | under 1 s (2026-12-10) |
| `MC_probe_fail.cfg` | `probe_fail_test` (small) | a lookup's probe may fail with EIO (`ProbeMayFail <- ProbeCanFail`) next to a create, no kernel lock; the lookup records nothing and replies EIO | 3,151 | about 7 s (2026-11-08) |
| `MC_interrupt_muts2.cfg` | `interrupt_muts2_test` (large) | as small with `Interrupts`, no crash (a mutation after an interrupted one); `ReplyObservable`, `InterruptBound` | 1,755,235 (892,708; 3,908,815 with arrival anywhere) | 18.9 min at load 65 (2026-10-18) |
| `MC_interrupt_nolock.cfg` | `interrupt_nolock_test` (large) | as nolock with `Interrupts`, 1 mutation; `ReplyObservable`, `InterruptBound` | 2,622,519 (1,036,982; 4,207,066 with arrival anywhere) | 33.7 min at load 65 (2026-10-18) |
| `MC_interrupt_liveness.cfg` | `interrupt_liveness_test` (medium) | step 22.5: `FairSpec`, no VIEW; 2 names, 1 slot, every kind, 1 mutation, 1 crash; `InterruptBound`, `InterruptedReplies`, `InterruptActedOn` (the reply ghost keeps only `EINTR`: `RecordReply <- RecordEintr`) | 93,959 (65,261 on the earlier base) | 1.6 min at load 19 (2026-10-18; ~1.3 min at load 2, 2 min at load 60 before) |
| `MC_interrupt_liveness_slots.cfg` | `interrupt_liveness_slots_test` (large) | as `MC_interrupt_liveness.cfg` with 2 slots (another request can hold the thread), 1 name (so no rename), no crash | 196,629 (110,435 on the earlier base) | 6.1 min at load 19 (2026-10-18; 14.5 min at load 55) |
| `MC_interrupt_files.cfg`, `MC_interrupt_borndirty.cfg` | `interrupt_files_test`, `interrupt_borndirty_test` (medium) | step 22.5: as `MC_atime.cfg` (with writes and FSYNCs) and `MC_borndirty.cfg` with `Interrupts`, 2 changes, no crash: F's interruption points (`FC_sys`, `FS_sys`) and a write's (`W_sys`), with `InterruptBound` and every invariant of the two | 69,840; 14,114 (55,625 and 9,678 on the earlier base; 78,402 and 13,642 with arrival anywhere) | 14 s; 6 s (load 19, 2026-10-18) |
| `MC_atime.cfg`, `MC_atime_concurrent.cfg`, `MC_atime_crash.cfg` | `atime_test`, `atime_concurrent_test`, `atime_crash_test` (medium) | the file F (step 23.8; [Access times of a file](#access-times-of-a-file-step-238)) | 334,826; 373,534; 29,322 (step 23.11: F's setattrs also move the ghost `fs`; 260,871, 292,824, 29,322 at step 23.8b's corrected `View`; before it 263,848, 297,308, 29,950, the first two depending on TLC's workers) | ~2.5 min; ~3.5 min; ~15 s (load 10-17, 2026-10-09) |
| `MC_borndirty.cfg`, `_ext4`; `MC_borndirty_nolock.cfg`, `_nolock_ext4`; `MC_borndirty_recovery.cfg` | `borndirty_*_test` (medium) | step 23.11 ([Born-dirty create](#born-dirty-create-step-2311)) | 326,482; 444,106; 116,224; 138,762; 3,288 (275,962; 382,710; 89,998; 108,724; 3,054 on the earlier base) | 39 s; 1.4 min; 32 s; 44 s; 7 s (load 19, 2026-10-18) |
| `MC_crash_ext4.cfg`, `MC_crash_metaprefix.cfg` | `crash_ext4_test`, `crash_metaprefix_test` (medium) | step 12.8: the two weaker backing regimes; 2 names, 1 slot, 3 mutations, 1 crash, lookups, getattrs, creates, unlinks, renames, attribute changes of D and syncs (the litmus configurations have the writes and FSYNCs); all invariants, `CrashRefines`, the effect-point properties and `ReplyObservable` | 402,796 (ext4), 335,050 (metaprefix) (356,954 and 292,044 on the earlier base) | 1.1 min, 41 s (load 19, 2026-10-18) |
| `MC_sync_ext4_a_keep.cfg`, `MC_sync_ext4_a_fsync.cfg`, `MC_sync_xfs_a_keep.cfg`, `MC_sync_xfs_a_fsync.cfg` | `sync_ext4_a_keep_test` and the others by name (medium) | step 25.28f's arm A under ext4 and xfs, `WrittenFileSync` `"keep"` and `"fsync"`, every backing step able to fail; 1 name, 2 slots, 2 mutations, 1 crash, D's creates, F's setattrs, sync points, the client's FSYNC of F (and `FUSE_SYNCFS` in ext4's `"keep"`); every safety invariant and property, `ClientSyncCacheDurable`, `CleanNotBehind` and `ClearedMeansSynced` (step 25.28f's clock), `PeriodicPointHasWork`, and `SyncPointEmpties` under `"fsync"` | 164,227, 151,633, 74,244, 137,549 | 2.1 min, 1.6 min, 1.6 min, 2.6 min (ten at once, 2026-11-16) |
| `MC_sync_btrfs_c_keep.cfg`, `MC_sync_btrfs_c_fsync.cfg`, `MC_sync_btrfs_c_flush.cfg`, `MC_sync_btrfs_c_setattr.cfg` | `sync_btrfs_c_keep_test` and the others by name (medium) | arm C under btrfs: every fset a write without flushoncommit (`"keep"`, `"fsync"`), with it, and a setattr; otherwise as arm A's; `WrittenBitSound` in `"keep"` and with flushoncommit; `SyncPointEmpties` but in `"keep"` | 83,631, 88,624, 46,864, 46,864 | 2.6 min, 1.8 min (ten at once), 43 s, 58 s (thirty at once, 2026-11-16) |
| `MC_sync_btrfs_c_keep_mixed.cfg` | `sync_btrfs_c_keep_mixed_test` (medium) | arm C under btrfs, `"keep"`, each fset a write or a setattr (`FSetWrites <- WriteOrSetattr`: the row's written bit decides what the commit covers); 1 name, 2 slots, 2 mutations, 1 crash, F's fsets, sync points, the client's FSYNC of F, every backing step able to fail; every safety invariant and property, `WrittenBitSound` | 34,938 | 44 s (thirty at once, 2026-11-16) |
| `MC_sync_ext4_a_keep_born.cfg`, `MC_sync_ext4_a_fsync_born.cfg`, `MC_sync_btrfs_c_keep_born.cfg` | `sync_ext4_a_keep_born_test` and the others by name (medium) | step 25.28f with born-dirty create: F not yet created (`FInitExists <- NotYet`); 1 name, 1 slot, 2 mutations, 1 crash, F's create, lookups, setattrs, getattrs, a cold open, reads, its release, sync points, the client's FSYNC of F, every backing step able to fail; arm A under ext4 `"keep"` and `"fsync"`, arm C under btrfs `"keep"`; every safety invariant and property, `BornDirty`, `LostRowProbed`, `CleanNotBehind`, `ClearedMeansSynced`, `PeriodicPointHasWork` (and `SyncPointEmpties` under `"fsync"`) | 62,282, 179,156, 80,360 | 1 min, 1.1 min, 1 min (ten at once, 2026-11-16) |
| `MC_sync_ext4_a_keep_bound.cfg`, `MC_sync_xfs_a_keep_bound.cfg`, `MC_sync_btrfs_c_keep_bound.cfg` | `sync_ext4_a_keep_bound_test` and the others (small) | reach witnesses: 1 slot, D's create (its row drives the point: F's row alone drives none), F's setattr (on arm C, F's write: `FSetWrites`, no flushoncommit), sync points, no crash; expected: `SyncPointEmpties` is violated (F's row left dirty by a sync point with nothing in flight) | 158 each | 3-4 s (thirty at once, 2026-11-16) |
| `MC_sync_ext4_a_aged.cfg`, `MC_sync_xfs_a_aged.cfg`, `MC_sync_btrfs_c_aged.cfg` | `sync_ext4_a_aged_test` and the others by name (medium) | step 25.28f: `WrittenFileSync` `"aged"` with the kernel's writeback clock (`WritebackClock`), its test the clock's (`AgedByClock`), F's row a write (arm C without flushoncommit), every backing step able to fail; 1 name, 2 slots, 2 mutations, 1 crash, F's writes, sync points, the client's FSYNC of F; no create of D's (with it and 2 slots, 328,615 states under btrfs in 5 min 09 s on one worker, load 18, 2026-11-16: the `aged_free` ones have it with 1 slot); every safety invariant and property, `CleanNotBehind`, `ClearedMeansSynced`, `SyncPointEmpties` and `PeriodicPointHasWork` | 21,454, 21,454, 32,026 | 25 s, 27 s, 32 s (twenty-six at once, 2026-11-16) |
| `MC_sync_ext4_a_aged_free.cfg`, `MC_sync_xfs_a_aged_free.cfg`, `MC_sync_btrfs_c_aged_free.cfg` | `sync_ext4_a_aged_free_test` and the others by name (medium) | `"aged"` with its test free (`FsyncChoices`: each periodic point may fsync F or keep its row, whatever the clock says), every fset a write (arm C without flushoncommit), every backing step able to fail; 1 name, 1 slot, 2 mutations, 1 crash, D's create (its row drives points that keep F's row), F's writes, sync points, the client's FSYNC of F; every safety invariant and property, `CleanNotBehind`, `ClearedMeansSynced`, `WrittenBitSound` and `PeriodicPointHasWork` (with `SyncPointEmpties` added, ext4's is violated at 1,926 states: the choice bites) | 9,650, 8,366, 9,411 | 11 s, 7 s, 10 s (fifteen at once, 2026-11-16) |
| `MC_sync_ext4_a_aged_atime.cfg`, `MC_sync_xfs_a_aged_atime.cfg`, `MC_sync_btrfs_c_aged_atime.cfg` | `sync_ext4_a_aged_atime_test` and the others by name (medium) | as the `aged` ones with 1 slot and F's access time: getattrs, opens, reads, releases, writes, sync points, the client's FSYNC of F; the exception of `CleanNotBehind` is taken | 30,930, 30,930, 32,684 | 32 s, 30 s, 23 s (thirty at once, 2026-11-16) |
| `MC_sync_ext4_a_aged_window.cfg`, `MC_sync_xfs_a_aged_window.cfg`, `MC_sync_btrfs_c_aged_window.cfg` | `sync_ext4_a_aged_window_test` and the others (small) | reach witnesses: 1 slot, F's write, sync points; expected: `ClearDropUnreached` is violated (F's write durable through `KernelWriteback`, the point's fsync of F and its `ClearDirty`, which a power loss may still drop) | 91 each | 2-4 s (twenty-six at once, 2026-11-16) |
| `MC_sync_ext4_a_aged_atime_window.cfg`, `MC_sync_xfs_a_aged_atime_window.cfg`, `MC_sync_btrfs_c_aged_atime_window.cfg` | `sync_ext4_a_aged_atime_window_test` and the others (small) | reach witnesses: 1 slot, a getattr, a cold open, reads, sync points; expected: `AtimeLossUnreached` is violated (every power loss keeps an access time the database may drop the mark of) | 460 each | 3 s (load 14-18, 2026-11-16) |
| `MC_sync_ext4_a_clock_*.cfg`, `MC_sync_xfs_a_clock_*.cfg`, `MC_sync_btrfs_c_clock_*.cfg` | `sync_ext4_a_clock_wb_loss_test` and the others by name (small) | reach witnesses of the kernel's clock, `"aged"` with its test free: 1 slot, F's writes, sync points; expected, one each: `WritebackInPointLossUnreached` (`KernelWriteback` between a young point's steps and its `ClearDirty`, then a power loss), `YoungPointsUnreached` (two points while F's change stays young; `ClockWitness`), `WritebackTwiceUnreached` (two `KernelWriteback`s with no point between; `ClockWitness`) is violated | 137, 155, 251 each | 3-7 s (nine at once, 2026-11-16) |
| `MC_litmus_*.cfg` | `litmus_*_test` (small) | step 12.8: the litmus tests that must hold (`MClitmus.tla`; [the table](#the-backing-filesystems-crash-consistency)); 1 slot, 1-2 names, a fixed program of 2-3 mutations and an fsync or FSYNCDIR, 1 crash; every invariant and property besides | 761-1,874 each | seconds |
| `no_stronger/*.cfg` | `no_stronger_than_*_test` (small) | step 25.28b: what those fsyncs do not guarantee, pinned ([Changing the model](#changing-the-model)); the same bounds, `LitmusOK` alone, the counterexample expected | 761-1,037 each | seconds |
| `MC_durability.cfg` | `durability_test` (small) | step 25.28b: [The durability model](#the-durability-model) | 18580 (578 before row F1062's writeback settings, 2026-12-18; 472 before the owed sync, 558 before step 25.28d's poison, 2026-12-18; 764 before row F1581's `stuck`, 2026-12-17; 440 before the sticky `failed` and `fsynced`, 2026-10-18) | seconds |
| `MC_durability_zero.cfg` | `durability_zero_test` (small) | row F1062: the same with the kernel's periodic writeback off and on | 18635 | seconds |
| `MC_cachefs_wal_ext4.cfg`, `MC_cachefs_wal_xfs.cfg`, `MC_cachefs_wal_btrfs.cfg`, `MC_cachefs_wal_btrfs_nocow.cfg` | `cachefs_wal_ext4_test` and the others by name (small) | [The cache filesystem's WAL](#the-cache-filesystems-wal): 2 database pages, 3 frame slots, 3 commits, 2 power losses, repeated commits, the start's checkpoint | 58,103, 58,103, 38,398, 58,103 | 4-5 s (remote, 2026-12-17) |
| `limitations/cachefs_wal_ext4_writeback.cfg`, `limitations/cachefs_wal_ext4_nojournal.cfg` | `limitation_cachefs_wal_ext4_writeback_test`, `limitation_cachefs_wal_ext4_nojournal_test` (small) | [The cache filesystem's WAL](#the-cache-filesystems-wal), regimes the contract does not name: 1 database page, 2 frame slots, 3 commits, 1 power loss; `CrashSound` expected violated | see the tests | seconds |
| `MC_cachefs_wal_ext4_larger.cfg` | `cachefs_wal_ext4_larger_test` (medium) | the same on ext4 with 4 slots and 4 commits | 1,142,506 | 58 s (remote, 2026-12-17) |
| `MC_instance*.cfg` | `instance_test`, `instance_kill_test`, `instance_hand_test`, `instance_start_test` (small) | step 12.30: [The instance model](#the-instance-model) | see there | see there |

`small_coverage_test` and `nolock_small_coverage_test` (large, step
12.12a) run `MC_small.cfg` and `MC_nolock_small.cfg` with TLC's
`-coverage` and fail if an action that the committed report in
`coverage/` shows taken is taken by no step any more (`tlc_test`'s
`coverage` attribute); `rename_nolock_coverage_test` (P6-S1, 2 min 56 s
alone) does it for `MC_rename_nolock.cfg`, where a rename's syscall fails
(`RenameFailed`, `RenameFailed2`), its phase 3 fails
(`RenamePhase3Failed`) and its phase 1 waits (`RenameWait`; `UnlinkWait`
is in `nolock_small`'s report). `rename2_small_nolock_coverage_test` and
`rename2_small_coverage_test` (P6-S7, 3 min 08 s and 1 min 07 s alone)
do it for the two small two-directory configurations: the refresh of E
in a rename's phase 3 across D and E (`RenameDirStatE`) and a
rename's failures, with lookups overlapping it in the first and E's sync
point and recovery in the second. The reports list the actions taken by
no step and why: F's actions, interrupts and crashes where the
configuration has none, and `RenameFailed`, `RenameFailed2` and
`UnlinkFailed`, dead in every configuration (the first two but the rename
ones, P6-S1).

`Interrupts` (Phase 22) is off in the first five: with it, `MC_small.cfg`
grows to 2,154,085 states (6 min), so the interrupts have configurations
of their own. All of them check `GuardsBalanced`. Step 22.5's arrival
(`InterruptArrives`, at any step of a request in flight, with the `nsys`
it counts) took each by about four. The safety configurations then take
it only where it can matter (`CanArrive <- CanArriveWhereItMatters`): at
a pc whose step reads `intr` (an interruption point, or a backing syscall
step that `Counted` counts), with the slot free to step and the daemon
up. An arrival anywhere else changes nothing until the request gets
there and commutes with the other slots' steps, so the reduction merges
only behaviors that differ in when an arrival nothing has read yet came:
`MC_interrupt.cfg` 1,134,929 to 677,637, `_muts2` 3,908,815 to 2,252,176,
`_nolock` 4,207,066 to 2,774,256, `_files` 78,402 to 59,680, `_borndirty`
13,642 to 10,266 (before round 2's interruption points; round 3's are in
the table above). With it, the safety known bugs of the interrupts still
find their counterexamples (`known_bug_<bug>_reduced_test`). The set it
excludes is `QuietPcs`, the pcs whose step neither syscalls nor checks, so
a new step's pc left out of it only costs states; one wrongly put in would
hide its arrivals, which `QuietStepsUncounted` (checked where the arrival
is anywhere, `MC_interrupt_liveness.cfg`) finds for the steps that
configuration reaches. The liveness configurations keep arrival
anywhere: fairness can tell the two apart. With `Interrupts` off, `intr`
and `nsys` stay `FALSE` and 0, and the other configurations' state counts
are unchanged.

The `View` (in `MC.tla`) merges database states a crash may leave when
recovery would make the same cache of them: a dirty state's rows are
forgotten by `RecoverDirty` anyway. When it was introduced it cut the small
configuration from 409,410 states to 241,381. Liveness is checked without it, because
merging states can hide or invent cycles.

## Known bugs: the model's own tests

A model that cannot find the bugs the audits found by reading the code is
too coarse. Each constant `Bug*` in `dcfs.tla` puts one historical bug back;
`known_bugs/<bug>.tla` (which explains the bug) and `.cfg` turn it on, and
the test passes only if TLC reports the expected violation. All of them are
FALSE in the real configurations.

| Variant | Bug (audit) | Expected | The counterexample |
|---|---|---|---|
| `crash_f1_phase1_not_durable` | phase 1 not durable before the backing syscall (crash F1) | `CacheNeverWrong` | populate records `a` absent; create `a` (phase 1 not fsynced); the create syscall; a crash keeps the created file but rolls the database back past phase 1 (D not dirty); recovery has nothing to forget; `a` is served absent |
| `crash_f3_create_keeps_parent_attrs` | the parent not marked unknown on create (crash F3) | `TriState` | getattr records D's attributes; a create's phase 1 leaves them valid while it is in flight |
| `tristate_f1_unguarded_fills` | unguarded fills (tri-state F1) | `TriState` | a getattr reads D's attributes, a create's phase 1 runs, the getattr commits what it read anyway (with only `CacheNeverWrong` checked: one step later, once the create's syscall changed D, the stale attributes are served) |
| `tristate_f4_restore_complete` | the restore-completeness lost update (tri-state F4); needs two mutations of D in flight, so without the kernel lock | `TriState` | an unlink's phase 1 deletes `a`'s row and clears completeness; its syscall; a create of `a` begins (phase 1); the unlink's phase 3 restores completeness, so `a` reads absent while its create is in flight |
| `effect_before_syscall` | a phase 1 that records a removal's outcome (the names absent) instead of marking them unknown (step 12.7; `MarkUnknown <- MarkAbsentEarly`) | `EffectAtSyscall` | a lookup populates D (a present); an unlink of a runs phase 1: a reads absent while the backing filesystem still has it |
| `effect_after_syscall` | crash F3 again (`BugCreateKeepsParentAttrs`), checked for its effect point (step 12.7) | `EffectAtSyscall` | a getattr records D's attributes; a create of a: phase 1 leaves them valid, so its syscall changes nothing others see; the refresh's fill does, after the syscall |
| `reply_after_failed_syscall` | not historical (step 12.7b): a failed mutation that replies success after re-resolving its name (`FailedReply <- FailedReplyOK`) | `ReplyObservable` | a exists (o1); a create of a: phase 1, its syscall fails with `EEXIST`; it ends and re-resolves a (a listing); it replies success, while the backing filesystem answered `EEXIST` at its only effect point. Every record stays right, so no invariant sees it |
| `bad_time_recorded` | not historical (F799): a fill records the attributes of a statx whose time is no time, as valid ones (`BadTimeRecorded <- BadTimeIsRecorded`, with `BadTimeMayBeChosen <- BadTimeCanBeChosen`) | `NoBadTimeRow` | a getattr's statx reports a bad time (`rdBad`) and its fill commits the row with those attributes and the ghost `attrBad`; `CacheNeverWrong` cannot say it, the value being the backing's own. Every fill commits a row's attributes through `DAttrs`, `EAttrs` or `FAttrs`, which set the ghost from what was committed and the read's `rdBad`, whatever chose to commit; `BadTimeRecorded` only selects the recording |
| `bad_time_recorded_file` | not historical (F799): `bad_time_recorded` with only F's requests (opens, releases, getattrs) | `NoBadTimeRow` | an fgetattr's refresh (or a release's held fill) reads a bad time and commits F's row with those attributes and the ghost `fattrBad` |
| `probe_error_as_absent` | not historical (step 24.10, D2): a lookup whose probe of the name fails with EIO records the name absent and answers ENOENT (`ProbeErrorSurfaces <- ErrorAsAbsent`, with `ProbeMayFail <- ProbeCanFail`); without the kernel lock | `CacheNeverWrong` | a lookup lists D (a absent); a create of a makes a; a second lookup of a probes it, the probe fails, and the lookup records a absent while a exists |
| `reply_unknown_as_negative` | not historical (step 12.7b): a lookup whose population the guard refuses answers from the cache, its unknown row taken for a negative entry (the `kUnknown` that `LookupOrPopulate` must never return; `UnrecordedAnswer <- UnknownAsNegative`); without the kernel lock | `ReplyObservable` | a exists (o1); a lookup of a lists D (reads o1); a create of a runs phase 1 (a unknown); the listing cannot be recorded (a mutation in flight), and the lookup replies a negative entry: a existed at every instant between its call and its reply. The answer is not served from a known record and changes none, so no invariant sees it |
| `recovery_clears_dirty` | the start takes the recovered rows out of the dirty set when its probe ends, with no syncfs since the crashed run's backing syscalls (step 12.6b's first version; `ProbesDone <- ProbesDoneClearing`) | `CrashSafe` | a lookup populates D; an unlink of a: phase 1, syscall; a daemon crash (the unlink not yet durable); the start, whose probe clears D's dirty row; a lookup records a absent: a power loss may now bring a back while D is not dirty |
| `recover_clears_dirty_first` | `RecoverDirty` in two transactions, the first emptying the dirty set (step 12.6; put in by overriding `Recover` with `RecoverClearsDirtyFirst` from the configuration, no `VIEW`) | `RecoveryIdempotent` | a create of a: syscall, probe, phase 3 (a recorded present); a crash keeps that database and the backing filesystem before the create; the start's first transaction empties the dirty set: a crash may now keep a database that says a is present, with nothing left to make recovery forget it |
| `sync_during_mutation` | a sync point cleared the dirty rows of mutations in flight (a [finding](#findings) of this model, fixed in plan step R4) | `CrashSafe` | a create of `b`: phase 1 (D dirty, kSync); a sync point: syncfs; the create's syscall, probe and phase 3 (`b` recorded), and its end; the sync point clears D's row. A crash may now keep that database and lose the unsynced create, and recovery has nothing to forget. (Keeping only the inodes in flight at `ClearDirty` would not help: the create had ended.) |
| `readdirplus_unlocked` | Readdirplus listed after a suspension point without checking completeness again (a finding, fixed in R4); without the kernel lock | `ServedFromCacheIsCurrent` | a lookup populates D (`a` present, complete); a readdirplus finds D complete with its attributes unknown and goes to statx D; a create of `a` begins (phase 1: `a` unknown); the readdirplus fills D's attributes and lists the present rows: none, while `a` exists |
| `rename_stale_source` | Rename's phase 3 linked a source resolved before phase 1 without verifying it (a finding, fixed in R4); without the kernel lock | `CacheNeverWrong` | a rename of `b` over `a` resolves `o2` and runs phase 1; a rename of `a` over `b` probes `a` (`o1`); the first rename's renameat2 and phase 3 (`a` -> `o2`); the second's probe cannot be recorded but answers `o1`; it resolves `b` (absent), runs phase 1 and renameat2 (which moves `o2`), and phase 3 records `b` -> `o1`. Found in `MC_nolock_small.cfg`'s bounds and, since P6-S1, in `MC_rename_nolock.cfg`'s (`known_bug_rename_stale_source_rename_nolock_test`, 99,496 states, 16 s) |
| `interrupt_after_syscall` | not historical (Phase 22): interruptible between the backing syscall and phase 3, cancelling by putting the resolved name back | `CacheNeverWrong` | a rename of `a` over `b` resolves `a`, runs phase 1 and renameat2; interrupted before phase 3, it puts `a` back, which the backing filesystem no longer has |
| `interrupt_undo` | not historical: an interrupt before the syscall puts the resolved name back instead of leaving it unknown; without the kernel lock | `TriState` | a rename of `a` runs phase 1; a create of `a` runs phase 1 (in flight); the rename, interrupted before its syscall, puts `a` back while the create is in flight |
| `interrupt_leaks_guard` | not historical: an interrupted mutation that never `End`s | `GuardsBalanced` | a create's phase 1; interrupted before its syscall, it replies without `End` |
| `interruption_point_removed_create` | not historical (step 22.5): the interruption point before a create's syscall deleted (`InterruptPcs <- InterruptPcsWithoutCreate`) | `InterruptBound` | a create's phase 1; its interrupt arrives; it takes its syscall, the probe of its new name and the refresh of D's attributes: 3 backing syscalls after the arrival, a create's `Run` being 2 |
| `interruption_point_removed_unlink` | not historical (step 22.5): the interruption point before an unlink's syscall deleted (`InterruptPcs <- InterruptPcsWithoutUnlink`); unseen while the bound was 2 for every kind | `InterruptBound` | an unlink resolves its name, phase 1; its interrupt arrives; it takes its syscall and the refresh of D's attributes: 2, an unlink's `Run` being 1 |
| `interrupt_ignored` | not historical (step 22.5): interruption points that never see the interrupt (`Sees <- SeesNothing`): Phase 22's model, whose `Interrupt` was a step that may happen; no `VIEW` | `InterruptActedOn` (temporal) | a lookup lists D; its interrupt arrives before the listing's commit (`PD_commit`, an interruption point); it commits and replies its answer, never `EINTR` |
| `interrupt_not_replied` | not historical (step 22.5): an interruption point that stops the request, which never replies (`InterruptReplies <- InterruptNeverReplies`; the kernel waits for a reply even for a SIGKILLed caller); deadlock checking off (`CHECK_DEADLOCK FALSE`): every request can end up stuck, getattrs included since 22.5 made their refreshes interruption points; no `VIEW` | `InterruptedReplies` (temporal) | a create's phase 1; its interrupt arrives; at its interruption point it has no step left, while getattrs go on in the other slot |
| `phase1_reads_every_guard_event` | The phase-1 verification an unlink and a rename had (every guard event of D since the resolve, none in flight; `ResolveSnapshot <- GuardSnapshot`, `Phase1Verifies <- Phase1VerifiesGuards`); with the kernel lock | `NotRefusedUnderTheLock` | an unlink of `a` resolves it; a rename of D within its parent begins (no lock of D); the unlink's phase 1 does not verify and waits to resolve again (`U_wait`) though `a` holds what it resolved |
| `rename_drops_dst_early` | not historical (P6-S1): a rename's phase 1 records the destination absent instead of unknown (`RenameMarks <- DropDstEarly`); without the kernel lock | `RenameObservedAtomic` | a rename of `a` over an existing `b`: its phase 1 makes `b` missing in a step that is no syscall, while the backing filesystem has `b` until the renameat2 |
| `rename_keeps_src_known` | not historical (P6-S1): a rename's phase 1 marks only the destination unknown (`RenameMarks <- KeepSrcKnown`); without the kernel lock | `RenameObservedAtomic` | a rename of `a` to `b`: at its renameat2 the backing filesystem moves `a`, but the cache still answers `a` with the object it resolved, so `a` is seen in both places |
| `rename_whiteout_records_absent` | not historical (F321): a RENAME_WHITEOUT's phase 3 records the source's name absent as for a plain move (`WhiteoutEntry <- AbsentWhiteout`); one crash-free run | `CacheNeverWrong` | a whiteout rename of `a` to `b`: the backing filesystem leaves a whiteout at `a`, the cache answers `a` missing |
| `rename_phase3_before_syscall` | not historical (P6-S1): phase 3's outcome written at phase 1, never undone when the renameat2 fails (`RenameMarks <- Phase3AtPhase1`); without the kernel lock | `RenameErrorAtomic` | a rename with `RENAME_NOREPLACE` over an existing name (or one that fails with `EREFUSED`): phase 1 writes the renamed names, the renameat2 fails, the backing filesystem keeps both names and the cache serves the rename that did not happen |
| `rename_stale_source_observed` | `rename_stale_source` again, in `MC_rename_nolock.cfg`'s bounds, checked for `RenameObservedAtomic` alone (P6-S1's mutation run: the property's second conjunct had no cell of its own; `known_bug_rename_stale_source_observed_test`) | `RenameObservedAtomic` | phase 3 of a rename links the source another rename moved: the rename's name changes in a step that is no syscall, though its syscall step, and so the first conjunct, was right |
| `rename_reply_ok_after_failure` | `reply_after_failed_syscall` (`FailedReply <- FailedReplyOK`) in `MC_rename_nolock.cfg`'s bounds, checked for `RenameErrorAtomic` alone (P6-S1's mutation run: the second conjunct had no cell of its own; `known_bug_rename_reply_ok_after_failure_test`) | `RenameErrorAtomic` | a rename with `RENAME_NOREPLACE` over an existing name: its renameat2 fails with `EEXIST`, it re-resolves and replies success |
| `phase1_reads_every_guard_event_eagain` | the same bug with the refusal as the model had it before P6-S1 (`Phase1Refusal <- ReplyEagain`; P6-S1's mutation run: `Refused`'s EAGAIN disjunct had no cell; `known_bug_phase1_reads_every_guard_event_eagain_test`), with the kernel lock | `NotRefusedUnderTheLock` | as above, but the unlink's phase 1 replies `EAGAIN` instead of waiting |
| `rename_reply_eagain` | the model before P6-S1: a rename whose phase 1 does not verify replies `EAGAIN` (`Phase1Refusal <- ReplyEagain`); without the kernel lock | `RenameNeverRefused` | two renames of `a` and `b` overlap; the second one's phase 1 does not verify and replies `EAGAIN` |
| `unlink_reply_eagain` | the model before P6-S1, for an unlink (Main's ruling Q3; `Phase1Refusal <- ReplyEagain`), in `MC_nolock_small.cfg`'s bounds | `UnlinkNeverRefused` | a create or another unlink changes D's entries while an unlink resolves its name; the unlink's phase 1 replies `EAGAIN` |
| `rename_no_retry_progress` | not historical (P6-S1): a rename that waits resolves again but keeps the snapshot it took at its arrival (`RetrySnapshot <- StaleRetrySnapshot`), in `MC_rename_liveness.cfg`'s bounds | `RenameReplies` (temporal) | two renames overlap; the one whose phase 1 did not verify resolves again forever, its stale snapshot never verifying |
| `rename_phase1_not_durable` | crash F1 for a rename (`BugPhase1NotDurable`), in `MC_rename.cfg`'s bounds | `RenameCrashAtomic` | a rename's phase 1 commits at normal durability; after its renameat2 a power loss keeps the backing's new names and loses the marks, and recovery serves the old names |
| `rename_sync_clears_dirty` | `sync_during_mutation` for a rename (`BugSyncIgnoresMutations`), in `MC_rename.cfg`'s bounds | `RenameCrashAtomic` | a sync point clears D's dirty mark while a rename of D is in flight before its renameat2; the renameat2 changes the backing filesystem under a clean cache, and after a power loss recovery serves the old names |
| `rename_cross_fast_path` | not historical (P6-S7): phase 1 of a rename across D and E takes the fast path when D alone is durably dirty (`Phase1Known <- Phase1KnownD`), in `MC_rename2.cfg`'s bounds with listings (`RenameRequests`) | `RenameCrashAtomic` | a rename of `a` to `b` within D makes D durably dirty; a rename of `b` to E's `c` commits its phase 1 at normal durability and runs its renameat2: a power loss keeps the backing's rename and loses the phase 1, and recovery keeps E's clean rows |
| `rename_keeps_e_attrs` | not historical (P6-S7): phase 1 of a rename across D and E marks E dirty but leaves its attributes known (`MarkUnknownE <- MarkDirtyOnlyE`), in `MC_rename2_nolock.cfg`'s bounds with renames alone and one slot | `CacheNeverWrong` | a rename of `a` to E's `c` ends with the refresh of E's attributes; a rename of `c` back to `a`: phase 1 leaves them known, and its renameat2 changes E |
| `rename_e_not_dirty` | not historical (P6-S7): phase 1 of a rename across D and E makes E's attributes unknown but does not mark E dirty (`MarkUnknownE <- MarkUnknownNotDirtyE`), in `MC_rename2.cfg`'s bounds with listings (`RenameRequests`) | `CrashSafe` | a rename of `a` to E's `c`: phase 1, renameat2, phase 3 (`c` -> `o1` in E); a power loss may keep phase 3 and lose the renameat2, and recovery keeps E's clean row |
| `rename_end_keeps_e` | not historical (P6-S7): `Mutation::End` of a rename across D and E releases D's guard and not E's (`EndMutationOf <- EndKeepsE`), in `MC_rename2_nolock.cfg`'s bounds | `GuardsBalanced` | a rename of `a` to E's `c` runs phase 3 and ends; E's guard still counts it in flight |
| `rename_end_releases_e` | not historical (P6-S7, from the mutation run): `Mutation::End` releases E's guard after every mutation, also a rename within D that never raised it (`EndMutationOf <- EndReleasesE`), in `MC_rename2_nolock.cfg`'s bounds with renames alone, one slot and one rename | `TypeOK` | a rename of `a` to `b` within D runs phase 1, renameat2 and phase 3; its end leaves E's guard at -1 in flight (`FillGuards::inflight[E]` would wrap) |
| `phase3_e_attrs_unowned`, `phase3_e_attrs_seq_only` | not historical (row F1513; they replace P6-S7's `rename_e_fill_unguarded`, the refresh after a rename recording E's attributes unguarded): a rename's phase 3 records E's attributes without `EAttrsOwned`, or with its `ge.seq = emseq` half alone, in `MC_rename2_erename.cfg`'s bounds | `CacheNeverWrong` | a rename of `a` to E's `c` stats E; a rename of E within its parent (`erename`) runs phase 1 and its syscall; the first records what it read |
| `rename_sync_clears_e` | `sync_during_mutation` for E (`SyncClearsE <- AlwaysClearsE`), in `MC_rename2.cfg`'s bounds with listings (`RenameRequests`) | `ClearOnlyAfterSync` | a rename of `a` to E's `c` runs phase 1 (E dirty); a sync point clears E's row while the rename is in flight |
| `rename_recover_keeps_e` | not historical (P6-S7): recovery forgets a dirty D's rows and keeps a dirty E's (`RecoverE <- RecoverKeepsE`), in `MC_rename2.cfg`'s bounds with listings (`RenameRequests`) | `DotDotFollows` | a rename moves the directory `o1` from `a` to E's `c`: phase 1, renameat2, phase 3; a power loss may keep phase 3 and lose the renameat2 (`o1` stays in D), and recovery keeps `c` -> `o1` in E: `o1`'s `..` would answer E |
| `attr_change_end_skipped` | 8.2's mutation survivors (step 12.11): a deleted `Mutation::End` after an attribute change (`AttrChangeEnd <- AttrChangeEndSkipped`) | `GuardsBalanced` | an attribute change of D: phase 1, its syscall; its end leaves `FillGuards::inflight` raised with no request in flight (its refresh, and every later fill of D, is then refused) |
| `borndirty_*` | step 23.11 | `CrashSafe` | see [Born-dirty create](#born-dirty-create-step-2311) |
| `sync_by_file_fsync` | not historical (step 12.8): a sync point after FSYNC (`FsyncSyncPoint <- Yes`; since step 25.28b an FSYNC runs no `syncfs`) whose only barrier is the file's fsync (`SyncBarrier <- FsyncOnly`), under the `"ext4"` regime (`MClitmus.tla`'s implied-directory-fsync program) | `CrashSafe` | create f: phase 1, its syscall, phase 3 (f recorded present); write f; FSYNC of f: its fsync makes f's data durable, not its entry in D (Ferrite's Definition 7), and `ClearDirty` takes D out of the dirty set: a power loss may now lose the create while the database says f is present and recovery has nothing to forget. Under `"seq"` the same configuration finds nothing |
| `fsync_skips_durable_point` | not historical (the 25.28b Opus review's S3): an FSYNC that replies without the cache's durable point (`FsyncSkipsDurablePoint <- Yes`), in `MClitmus.tla`'s implied-directory-fsync program under `"ext4"`. Every invariant still holds (a lost normal commit costs only a re-read); the reply's promise does not | `FsyncedCacheDurable` | create f (phase 3 a normal commit), write f, FSYNC of f replies with phase 3's commit still losable |
| `sync_file_row_on_dir_fsync` | not the code (step 25.28f): arm A under `"ext4"` takes its fsync of D to cover F's row (`CoversF <- CoversFOnDir`) | `CrashSafe` | create a (D dirty), F's setattr (F's row `"mut"`), the sync point: its fsync of D persists D alone, `ClearDirty` takes F's row out; a power loss loses F's change |
| `sync_written_row_on_commit` | not the code (step 25.28f): arm C under `"btrfs"`, F's row a write, no flushoncommit, the commit taken to cover it (`CoversF <- CoversFOnAnyCommit`) | `CrashSafe` | F's write, the sync point: the commit persists no part of F (no delalloc flush), `ClearDirty` takes F's row out; a power loss loses the write |
| `sync_written_bit_slow_path` | not the code (step 25.28f): arm C under `"btrfs"`, each fset a write or a setattr, the row's written bit set only on the slow path, when the fset commits the mark (`FSetMarksWritten <- MarksWrittenSlowOnly`) | `CrashSafe` | F's setattr (the slow path: row `"mut"`, bit clear), F's write (the fast path: the bit stays clear), the sync point: the commit is taken to cover the row, `ClearDirty` takes it out; a power loss loses the write |
| `sync_straddles_attach` | not the code (step 25.28f): arm C's snapshot of D's guard taken when `BTRFS_IOC_WAIT_SYNC` returns (`SyncClearsD <- ClearsIfNoneInFlight`) | `CrashSafe` | a create's phase 1, the sync point (attach and commit of T), the create's syscall (in T + 1) and phase 3, `ClearDirty` takes D out; a power loss loses the create |
| `sync_clears_without_step` | not the code (step 25.28f): arm A under `"ext4"` clears the rows of the steps it took, failed or not (`DoneSteps <- AllTaken`) | `CrashSafe` | create a, the sync point: its fsync of D fails, `ClearDirty` takes D out; a power loss loses the create |
| `sync_born_row_on_file_fsync` | not the code (step 25.28f): F's born-dirty row cleared on F's fsync alone, while F's name in D may still be lost (`FNameDurable <- FNameDurableAlways`); a second configuration on arm A, `"fsync"`, with failing steps (`_dir_failed`) | `CrashSafe` | F's create, a client's FSYNC of F (or a periodic point whose fsync of D fails and fsync of F succeeds): F's row goes; a power loss keeps the database and loses F's name |
| `sync_aged_clears_young` | not the code (step 25.28f): `"aged"` under `"ext4"`, arm A, F's row a write, the sync point clearing it without the fsync while F's write is younger than the writeback horizon (`SyncTrustsClock <- SyncTrustsClockWhenYoung`) | `CrashSafe` | F's write (young), a create in D, the sync point (D's row drives it): it skips F's fsync and `ClearDirty` takes F's row out; a power loss before `KernelWriteback` may keep that database and lose the write |
| `sync_clears_before_return` | not the code (step 25.28f): arm A under `"ext4"` commits `ClearDirty` before its backing steps return; the steps have persisted nothing when the clear commits (`StepsPersist <- NotYetReturned`) | `ClearedMeansSynced` | create a in D, the sync point: its fsync of D has not returned and `ClearDirty` commits D's row clean while D's entry naming a is unsynced |
| `sync_mark_no_allowance` | not the code (step 25.28f): `CleanNotBehind` without its exception (`AtimeMarkDropped <- NoMarkAllowance`), `"aged"` under `"ext4"`, arm A | `CleanNotBehind` | F's getattr (its row clean), a cold open marks the row at normal durability, a read stamps the access time; a power loss may keep the stamp and the database before the mark, clean and behind |

### Premises: every property bites (step 12.12a)

A property that nothing shows can fail may be vacuous or mis-stated (the
audit's G8). Each `premise_*_test` (small) runs a configuration of a
module that breaks the property, checking that property alone, and
expects its violation. Most reuse a known bug or a limitation, whose own
test checks another property first; seven needed a new variant.

| Property | Module | Bites on |
|---|---|---|
| `CompleteNeverHides` | dcfs | `tristate_f4_restore_complete` |
| `CrashRefines` | dcfs | `crash_f1_phase1_not_durable` (two names, two mutations): it is not redundant by construction, as the audit feared it might be in one-name configurations |
| `DurableSetSound` | dcfs | `borndirty_sync_keeps_durable` (F's clause) |
| `CleanMeansNoDirty` | dcfs | new `stop_clear_skipped` (the clean shutdown's ClearDirty skipped) |
| `CacheLearnsAtCommit` | dcfs | `interrupt_undo` |
| `RecoveryTerminates` | dcfs | new `probes_wait_for_clean` (the start's probe waits, as a stutter, for an empty dirty set; no `VIEW`) |
| `OpenExact`, `HeldFlagsLegit` | reval | `reval_no_recheck` |
| `OpenModeExact`, `HeldModeLegit`, `CachedModeCurrent`, `KernelModeCurrent` | reval | `limitations/out_of_band_mode` |
| `WritesUseAWritableFd` | reval | `reval_no_write_fd` |
| `NotRetiredWhileReferenced` | lifetime | `lifetime_nonfinal_forget_drops_rec` |
| `HeldOnlyWhileWritten`, `NothingLeaks` | lifetime | `lifetime_forget_multi_counted_as_one` |
| `ForgetKnown` | lifetime | new `lifetime_lookup_uncounted` (an entry reply dcfs does not count; no existing bug breaks it) |
| `RecoveryIdempotent` | lifetime | `lifetime_probe_list_in_memory` |
| `HandlesResolveToTheirObject`, `GoneIsStale` | ident | `ident_skip_identity_statx` |
| `OwnerReleased`, `RestartSucceeds`, `RestartHappens` | instance | `instance_kill_limit` (step 12.30; the stated limit of a kill) |
| `TriState` (a complete listing's "absent") | dcfs | `tristate_f4_restore_complete` with one name, a listing, an unlink and a create, no crash (P6-S7's mutation run: with `ReadState` answering unknown for a name with no row in a complete listing, the cell's own bounds ran past its timeout with no error; `premise_tristate_absent_from_complete_test`, 945 states, 2 s) |
| `TriState` (its clause for E) | dcfs | `rename_keeps_e_attrs` (P6-S7's mutation run: with the clause dropped every cell still failed first on another property; `premise_tristate_e_test`, 7,320 states, 6 s) |
| `DurableSetSound` (its clause for E) | dcfs | `rename_e_not_dirty` with one plain rename and no crash, so that with the clause dropped the run ends with no error (P6-S7's mutation run, likewise: the cell stops at `CrashSafe`; `premise_durable_set_sound_e_test`, 689 states, 2 s) |
| `RecoveryForgetsDirty` (its clause for E's names) | dcfs | new `rename_recover_keeps_e_names`, recovery forgets a dirty E's attributes and keeps its rows (`RecoverE <- RecoverKeepsENames`; P6-S7's mutation run: `rename_recover_keeps_e` keeps both, so with either half of the clause dropped, or the two joined by `\/`, its cell still stopped first at `DotDotFollows`; one plain rename across D and E, no crash; `premise_recovery_forgets_dirty_e_names_test`, 850 states, 4 s) |
| `RecoveryForgetsDirty` (its clause for E's attributes) | dcfs | new `rename_recover_keeps_e_attrs`, recovery forgets a dirty E's rows and keeps its attributes (`RecoverE <- RecoverKeepsEAttrs`); the same bounds (`premise_recovery_forgets_dirty_e_attrs_test`, 1,065 states, 4 s) |
| `CacheLearnsAtCommit` (its clause for E's attributes) | dcfs | new `rename_phase1_learns_e_attrs` (P6-S7's mutation run: phase 1 of a rename across D and E records E's attributes as the backing has them instead of making them unknown, `MarkUnknownE <- MarkLearnsE`; no bug of E learns outside a commit; `premise_cache_learns_at_commit_e_test`, 1,733 states, 2 s) |
| `DotDotFollows` (its clause of the count) | dcfs | `rename_stale_source` within D alone, where every row is in the directory the backing has it in (P6-S7's mutation run: with the clauses joined by `\/`, or the count dropped or weakened, no test failed; an exchange of `a` and `b` ends, then a rename of `a` to `c` that resolved `a` before it links `c` to `o1`, which `b` still names; renames alone, plain and exchange; `premise_dot_dot_follows_d_test`, 126,121 states, 12 s) |
| `DotDotFollows` (its clause of recovery) | dcfs | `rename_recover_keeps_e` with no crash, where the clause of serving always holds (P6-S7's mutation run: with the clause of recovery dropped, or the two joined by `\/`, the cell still stopped at the clause of serving after its crash; its one row, E's `c`, where a crash may leave `o1` as D's `a`, also kills the clause of the directory dropped; plain renames alone; `premise_dot_dot_follows_recovery_test`, 1,623 states, 2 s) |
| `DirtyBeforeChange` (its cover of D's attributes) | dcfs | `crash_f1_phase1_not_durable` with attribute changes alone, which change D's attributes and no name (P6-S7's mutation run: with `ver` dropped from `CoverPartD`, no test failed, since every other change of D's attributes also changes a name; `premise_dirty_before_change_attrs_test`, 11 states, 2 s) |
| `GuardsBalanced` (its clause for E) | dcfs | `rename_end_keeps_e` with one plain rename and no crash (P6-S7's mutation run: with E's clause dropped, or the clauses joined by `\/`, the cell's own bounds ran past its timeout with no error; `premise_guards_balanced_e_test`, 850 states, 1 s) |

Step 22.5's properties bite on their own known bugs or premises, each of
which checks that property alone (`InterruptPrompt` on `interrupt_ignored`,
`QuietStepsUncounted` on `quiet_pc_counted`, `QuietPcs` with a syscall
step's pc; and `known_bug_<bug>_reduced_test` finds
`interruption_point_removed_create`, `_unlink` and `interrupt_after_syscall`
under `CanArriveWhereItMatters` too): `InterruptBound` on
`interruption_point_removed_create` and `interruption_point_removed_unlink`,
`InterruptActedOn` on `interrupt_ignored`, `InterruptedReplies` on
`interrupt_not_replied`.

The step 23.11 premises (`BornDirty`, `LostRowProbed`, `DirtyBeforeChange`,
`ClearOnlyAfterSync`, `RecoveryForgetsDirty`, `GuardsBalanced`'s F clause)
are in [Born-dirty create](#born-dirty-create-step-2311). Still without a
variant that breaks them, by construction: `BackingAtSyscall` (only the
syscall actions, `FRead` and F's setattr syscall write `bCur` while
serving; a variant would have to add a backing write elsewhere) and
`KernelForgotAfterCrash` (the crash step itself empties the kernel's and
dcfs's memory). Each is stated for what it documents.

## Findings

Writing and checking the model exposed three places where the code did not
deliver what `docs/design.md` says the concurrency rules are for ("Rules
that hold now so that coroutines need no redesign"). None was reachable
today, since dcfs is single-threaded and the kernel serializes each
directory; each would have become a real bug under coroutines. Each was
kept as `findings/<name>.tla`/`.cfg`, with a test that expected its
counterexample, until the code was fixed (plan step R4). Then its
configuration became part of the real model, and the old behavior a
`Bug*` constant and a [known bug](#known-bugs-the-models-own-tests). A
new finding goes the same way.

- `sync_during_mutation`: a sync point cleared the dirty rows of mutations
  in flight. The real configurations used to set a `SyncExclusive`
  constant (no sync point overlaps a mutation); the constant is gone, and
  every configuration lets sync points interleave. Fixed by
  `BeginSync`/`ClearDirty` (see `docs/design.md`, "Sync points").
- `readdirplus_unlocked`: Readdirplus (and Readdir of a non-root
  directory) checked completeness, ran syscalls ("."'s refresh,
  `ParentOf`), then listed without checking again, so a name made unknown
  in between was left out. `DirCacheFS::ListCached` now takes the listing
  right after the check, before any syscall. `MC_nolock.cfg` includes
  readdirplus (the finding's configuration).
- `rename_stale_source`: `Rename` resolved the source before phase 1 and
  phase 3 linked the destination to it if it `Owns` the parent, but `Owns`
  only sees overlaps from phase 1 on. A source answered from a probe that
  was not recorded (a concurrent rename was in flight) was stale once that
  rename ended, and phase 3 recorded the old object under the new name (in
  the code, `LinkDentry` then failed if the old object's row was gone, but
  not if it had another link). R4 made `BeginRename` verify, in
  phase 1's transaction, that no mutation of the inodes the rename names
  began or ended since a snapshot taken before the resolve, or is in
  flight, and `Rename` resolve again if one did. Only a change of the
  names' bindings can make the resolve stale, a change of D's entries,
  and the kernel's lock on D excludes those while the rename is
  outstanding; the verification refused for any other guard event of the
  inodes (a writable open's release, a rename of D within its parent, a
  prune), which no backing filesystem refuses an unlink or a rename for.
  So the code verifies nothing now (`NotRefusedUnderTheLock`,
  `known_bug_phase1_reads_every_guard_event_test`); the model keeps a
  test of D's entries alone for the configurations without the lock (`R1`,
  `Phase1Verifies`). `MC_nolock.cfg` includes rename (the finding's
  configuration).

In `instance.tla` (step 12.30), against step 26.46's design:

- `instance_stale_link` (found by the 26.46 Opus review and by the model):
  a killed daemon leaves its link `/run/dcfs/<major>_<minor>.cache`. If a
  daemon of the same database starts at another mount point before the
  dead mount is unmounted, the helper opened the database through the
  stale link and waited on the new daemon, which the unmount did not stop,
  so the unit's stop hung until that daemon exited (`WaitsOnlyOnOwn`). No
  removal of stale links at startup closes it: the start's flock(2) and
  its unlink(2) are two system calls, and a helper's open can always land
  between them. `instance_stale_link_holder_pid` showed that the review's
  candidate, a pidfd of the lock's holder, did not either: the holder is
  the new daemon. Fixed in step 26.46: the daemon names itself in an owner
  link (its pid and start time), and the helper waits only while that
  process holds the lock (`Probe`, then `Identify`). On 2026-12-12 russ
  chose the simpler wait for the daemon's lock file instead ("Change the
  main path to the simpler flock version"): a killed daemon's lock file is
  at its own mount's device name, so the helper of the dead mount waits for
  no other daemon, and the links, the owner check and these two known bugs
  are gone.

## Trace validation

Model checking shows that the model keeps its promises; it says nothing
about whether the code does what the model says. Trace validation closes
that gap: the code records its protocol steps while tests run, and TLC
checks that each recorded run is a behavior of the model (the method of
Cirstea, Kuppe and Merz, "Validating traces of distributed programs against
TLA+ specifications", 2024). A trace the model cannot explain fails its
test and names the first event it cannot explain.

```sh
bazel test //dcfs:dir_cache_fs_trace_test     # the forged-request harness (~3 min)
bazel test //dcfs:all --test_tag_filters=e2e      # with the fault builds (test first)
bazel test //test/qemu:trace_crash_test //test/qemu:trace_power_test \
           //test/qemu:trace_rename_test //test/qemu:trace_create_test
```

The pieces:

- `dcfs/protocol_events.h`: one call (`ProtocolEvents`, reached through
  `Context::events`) for each step of the protocol, plus request frames
  that say which steps belong to one request. Production binaries call a
  no-op (`NoProtocolEvents()`; `main.cc` gets it from
  `MainProtocolEvents()`, defined in `dcfs/protocol_events_main.cc`). The
  call sites are the only change to production code, with
  `FuseRequest::errno_sent` (the errno a reply carried, for `Replied`).
- `dcfs/testonly/trace_recorder.cc`: the recorder. The daemon's recording
  build, `//dcfs:main_static_traced` (testonly), links
  `dcfs/testonly/main_recorder.cc` instead of `protocol_events_main.cc`
  (link-time selection), and writes to the serial console
  (`/dev/console`), which outlives a killed daemon; the harness installs a
  recorder itself (`StartTrace()` in `dcfs/dir_cache_fs_test.cc`) and
  writes to stdout, which in a unit-test guest is the serial console too.
- `formal/Trace.tla` and `Trace.cfg`: the trace-validation spec. It extends
  `dcfs.tla` and takes one step per event (`TraceNext`'s actions are named
  `T_<model action>`), reading the trace with the CommunityModules `Json`
  module (`ndJsonDeserialize`).
- `tools/trace_validate_main.cc` and `formal/trace.bzl` (`tla_trace_test`):
  boot the recording guest, split the serial log into traces, run TLC on
  each, and summarize (valid, invalid, where each trace was cut, action
  coverage).

### What a trace is

The model describes one directory. A run touches many, so the recorder
projects it onto every directory at once: each directory has its own
trace, and each trace is checked on its own. A line of the serial log is

```
DCFS-TRACE <trace> <dir> {"i":7,"c":"LookupDecided","ev":"lookup","p":"p1","req":{"k":"unlink","n":"a","m":""},"n":"a","out":"found","key":"k:15.1791271592.42903629","db":{...}}
```

`<trace>` names the run (a harness test, or `e2e` for a guest boot: every
daemon process of the boot appends to one trace), `<dir>` the directory's
inode id. `ev` is the event in the model's terms, `p` the request slot,
`req` the request's kind and names on its first line, `c` the C++ call it
came from (for people). `db` is the directory's cached state after the
event: its dentries (each `unknown`, `absent`, or the object it points at,
named by backing inode number and birth time), `complete`, `epoch`,
`valid` (its attributes), `dirty`, the clean-shutdown flag, `durable` (in
`Context::dirty.durable`) and `inflight` (`FillGuards::inflight`); a line
whose state equals its trace's previous line's leaves `db` out (the serial
console is slow) and `trace_validate` puts it back. Every step compares
the model's state with it: an action that matches the event
but leaves the cache differently is no match. A trace starts with a
`begin` line (the state the directory starts in) and ends at the end of
the run, or at a `cut` line (below), or at `gone` (the directory's row was
deleted, e.g. by an rmdir).

Names are bytes: a trace spells each one as `EscapeBytes` does
(`dcfs/escape.h`), as a JSON string.

### Events

Each event, the model action it stands for (in its directory's trace), and
where `docs/design.md` describes the step. The call sites are commented
with the model step they mark; the rule they follow is that a call comes
right after the code the model's step stands for, with no backing syscall
(under coroutines: no suspension point) in between.

| Event (`ProtocolEvents::`) | Call site | Line | Model action (`Trace.tla`) | `docs/design.md` |
|---|---|---|---|---|
| `RequestBegin` / `RequestEnd` | `fuse_ops.cc` (`Serve`): dispatch, reply | `reply` (`errno`, and a lookup's `ans`) | which steps are one request; `T_Reply`: the model's request has replied, with the same errno class and answer (step 12.7b) | Concurrency |
| `Replied` | `fuse_ops.cc` (`Serve`), after the reply: the errno sent (`FuseRequest::errno_sent`) | the `reply` line's `errno` | the class of the model's reply | Concurrency |
| `LookupAnswered` | `LookupOrPopulate`, before it returns | the `reply` line's `ans` (a lookup's) | the entry the model's lookup replied | Population policy |
| `GetattrBegin` / `GetattrEnd` | `DirCacheFS::FreshAttr` | `attr_check`, `rdp_attr_check` | `Arrive` of a getattr (`GAFrom`); for Readdirplus's ".", part of its `RDFrom` (`T_ReaddirplusAttrCheck`) | Population policy; Concurrency (fill guards) |
| `LookupBegin` / `LookupEnd` | `LookupOrPopulate` | | a LookupOrPopulate of a lookup, an unlink's or rename's resolve, or a failed mutation's re-resolve | Population policy |
| `RefreshBegin` / `RefreshEnd` | `RefreshAttrs`, `RefreshAttrsFromFd` (also the refresh that ends `DirCacheFS::ReconcileWritten`, step 23.1: a file's, never a directory's, so no directory's trace has a line for it) | `attr_check` (a refresh of unknown attributes that no request of the directory expects) | the statx and fill that end a getattr, readdirplus or mutation; otherwise a getattr of its own | The write-through protocol: Phase 3 |
| `SyncBegin` / `SyncEnd` | `SyncBacking` | | a sync request (or, in `FinishRun`, `StopSync`/`StopClear`) | Sync points |
| `LookupDecided` | `LookupOrPopulate`, after the cache read | `lookup` | `LookupStep`, or the `Arrive` of a lookup, unlink or rename (`LKFrom`): served, `RN_probe` next, or `PD_read` next | Population policy |
| `ResolveProbed` | `ProbeChild` (for `ResolveName`), after its openat and statx | `probe` | `ResolveProbe` | Population policy; Concurrency |
| `ResolveCommitted` | `ResolveName`, after its transaction | `resolve_commit`; then the `child_fill` lines of its `ChildRowRecorded` | `ResolveCommit`; `T_GetattrWhole` (below) | Population policy |
| `ChildRowRecorded` | `RecordChild` (in a listing's or resolve's transaction), with the code's decision `filled` | `child_fill` (written once the transaction committed), or `unexplained` if it filled against the guard's rule | `T_GetattrWhole` | Population policy |
| `PopulateStarted`, `PopulateRead` | `PopulateDirectory`: after its snapshot and epoch; after phase A | `populate_read` (placed at `PopulateStarted`) | `PopulateRead` | Population policy |
| `PopulateCommitted` | `PopulateDirectory`, after phase B | `populate_commit`; then its `child_fill` lines | `PopulateCommit` | Population policy; Concurrency (completeness epoch) |
| `ListChecked` | `DirCacheFS::ListCached`, after `IsDirComplete` | `list_check` | `ReaddirStep`, or the `Arrive` of a readdir (`RDFrom`) | Population policy (Readdir) |
| `AttrsStatted` | `RefreshAttrs*` and `ReadPhase3Attrs`, after the statx; `bad` says the statx has a time that is no time | `stat` (`bad`) | `GetattrStat`, `ReaddirplusStat`, `CreateDirStat`, `UnlinkDirStat`, `RenameDirStat`, `AttrChangeDirStat` | Phase 3 |
| `AttrsFilled` | `FillAttrs`, after its transaction | `fill` | `GetattrFill`, `ReaddirplusFill` | Concurrency (fill guards) |
| `ParentLookupStarted` | `ParentOf`, after its fill snapshot | | (where `T_GetattrWhole`'s snapshot is) | Population policy |
| `ParentRecorded` | `ParentOf`, after recording the parent row, with the code's decision `filled` | `child_fill`, or `unexplained` if it filled against the guard's rule | `T_GetattrWhole` | Population policy |
| `RootRecorded` | `InitRoot`, with the code's decision `filled` (false for a statx time that is no time) | `child_fill` | `T_GetattrWhole` | Startup |
| `MutationBegun` | `BeginMutation`, after the commit and `RegisterMutation` (also `BeginAttrChange` in `DirCacheFS::ReconcileWritten` at a written file's last FORGET, step 23.1, outside any request: a file's, so no directory's trace has a line for it, and the recorder's check that no other directory changed covers it) | `phase1` (`begun`, `synced`) | the create's `Arrive` (`C1From`), `UnlinkPhase1`, `RenamePhase1`, the attribute change's `Arrive` (`A1From`) | Phase 1 |
| `NameResolved` | `RemoveChild`, `Rename`, after the (source) resolve | `resolved` | `UnlinkPhase1`'s ENOENT case; `RenameResolveDst` | Phase 1 |
| `MutationSyscallStarting` | `CreateChild`, `RemoveChild`, `Rename`, `Link`, `Setattr`, `Setxattr`, `Removexattr`, `Ioctl` (a set), before the syscall | (`unexplained` if phase 1 has not begun) | none: the recorder requires the request's phase 1 to have begun | Phase 2 |
| `MutationSyscall` | `CreateChild`, `RemoveChild`, `Rename`, `Link`, `Setattr`, `Setxattr`, `Removexattr`, `Ioctl` (a set), after the syscall | `syscall` (an attribute change's names no name) | `CreateSyscall`, `UnlinkSyscall`, `RenameSyscall`, `AttrChangeSyscall` | Phase 2 |
| `NewChildProbed` | `RecordNewChild`, after its openat and statx | `probe` | `CreateProbe` | Phase 3 |
| `MutationEnding`, `MutationEnded` | `Mutation::End`: before and after it changes the guards | `end` (`owned`: what `Owns` said) | `CreatePhase3`, `UnlinkPhase3`, `RenamePhase3`, `AttrChangePhase3` (step 12.11: the end of an attribute change); `CreateFailed`, `UnlinkFailed`, `RenameFailed` | Phase 3; Concurrency (`Owns`) |
| `Reresolve` | `ReresolveAfterFailure`, per name | `reresolve` | `RenameFailed2` for a rename's second name | Phase 2 |
| `WritesEnded` | `EndWrites` | | not modelled (a file's; the model has no writable opens) | Writable opens |
| `FileOpened`, `FileReleased` | the end of `DirCacheFS::Open`, `Release`, and of a successful `Create` or `Tmpfile` | (a file's trace: `open`, `release`) | none in `dcfs.tla`; `reval.tla`'s `OpenF`, `ReleaseF` ([below](#trace-validation-of-files)) | Writable opens and the flags |
| `SyncSnapshotTaken` | `SyncBacking`, after `BeginSync` | `sync_begin`, `stop_sync` | a sync's `Arrive` (`S1From`); `StopSync` | Sync points |
| `SyncfsStarting` | `SyncBacking`, before the syncfs calls | (`unexplained` unless the snapshot came right before) | none: the recorder requires `SyncSnapshotTaken` to be the callback right before it | Sync points |
| `SyncfsDone` | `SyncBacking`, after the syncfs calls | `syncfs` | nothing (the model's syncfs takes effect at S1) | Sync points |
| `SyncCleared` | `SyncBacking`, after `ClearDirty` | `sync_clear`, `stop_clear` | `SyncClearDirty`; `StopClear` | Sync points |
| `CacheMadeDurable` | `DirCacheFS::MakeCacheDurable`, after the cache's durable point: the periodic sync point's, or an FSYNC's or FSYNCDIR's (step 25.28b) | `cache_durable`, in every directory's trace | `CacheDurable` | Sync points (the cache's durable point) |
| `RunStarting` | `StartRun`, first | `crash` (if the clean-shutdown flag is 0), `restart` | `Crash`, `Restart` (`instance.tla`'s steps, a dying daemon's releases and the umount helper's wait, have no event: the code records none, and `StartRun` comes after the start's instance lock check) | Crashes, power loss and recovery |
| `Recovered` | `StartRun`, after `RecoverDirty` | `recover`, with the keys of the inodes that were dirty (read at `RunStarting`) | `Recover`, a dentry made unknown in a clean D only if its object's key is among them | Recovery |
| `RunStarted` | `StartRun`, after its kSync commit | `start_run` | `StartRun` | Startup |
| `RecoveryDone` | `Startup`, after the probe of the recovered rows (step 12.6b) | `recovery_done` | `ProbesDone` | Startup |
| `ShutdownBegin`, `Checkpointed`, `CleanShutdownRecorded` | `FinishRun` | `shutdown`, `checkpoint`, `clean` | `BeginShutdown`, `StopCkpt`, `StopFlag` | Shutdown |
| `LifetimeChanged` | after every `++lookups_` (`ReplyEntry`, `Readdirplus`'s entries, `Create`, `Tmpfile`), a successful `Open`, the end of `Release`, each `Forget` and `ForgetMulti` entry, phase 3 of `RemoveChild` and of a rename over an object (`RefreshAfterRename`), and `Startup`'s probe of a recovered row | (a nodeid's trace: `lookup`, `create`, `tmpfile`, `open`, `release`, `forget`, `removed`) | none in `dcfs.tla`; `lifetime.tla`'s ([below](#trace-validation-of-nodeids)) | Row lifetime; mmap after close |
| `Destroyed` | the end of `DirCacheFS::Destroy` | (every nodeid's trace: `destroy`) | `lifetime.tla`'s `Destroy` | mmap after close |
| `Interrupted` | `CheckInterrupted` (`dcfs/interruption_point.h`), when the request being served was interrupted | `interrupt` (a mutation's with its `End`, after an `interrupt_arrives` line at the interruption point, step 22.5; a population's where it started, its reads abandoned; none for a request whose model request has replied, a listing's later entries: the code replies a short listing), the request's `EINTR` reply is its `reply` | `T_Interrupt` (the arrival and the act, unless an `interrupt_arrives` line came first); `T_InterruptArrives`: from then on the interruption point's only step is `Interrupt`, so a syscall line there is rejected (`trace_fault_interruption_point_ignored_test`) | Cancellation |
| `OutOfBandChange` | `ReconcileAttrs`, when it adopts a change | `cut` | none (no out-of-band changes in the model) | Out-of-band change detection |
| `InodeForgetting`, `InodeForgotten` | `InvalidateInode` (and `DeleteInode`), before and after its DELETE | `gone`; `cut` (`invalidated`) | none. The recorder notes the present rows that point at the inode; once the (outermost) transaction has committed, a directory whose state changed by exactly those names becoming unknown is cut, any other change is `unexplained` | Identity model |

### The projection, and why it is sound

The model is one directory D; its `seq` is `FillGuards::touched[D]`, its
`inflight` `FillGuards::inflight[D]` (`dcfs.tla`'s comment on `CanFill`).
The code's clock is global, but a fill or sync snapshot's test of D,
`touched[D] <= snapshot`, is the same as the model's `seq <= snapshot`
measured in D's own touches: `touched[D]` only grows, and a touch of D
after the snapshot is at a global seq above it. The guards' pruning
(`floor`) is not modelled; no test comes near `FillGuards::max_touched`.

Which requests are which model request, in D's trace:

- LOOKUP(D, n) is a lookup of n; LOOKUP(D, ".") and GETATTR(D) and
  OPENDIR(D) a getattr; READDIR(D) a readdir; READDIRPLUS(D) at offset 0
  a readdirplus, at a later offset a readdir (a continuation has no "."
  entry, so it never refreshes D's attributes); MKNOD/MKDIR/SYMLINK/CREATE
  in D a create; a LINK into D of an unnamed `O_TMPFILE` file a linkcreate
  (`Op::kLinkTmpfile`, which `fuse_ops.cc` picks when
  `DirCacheFS::IsUnnamedTmpfile`; step 23.4); UNLINK/RMDIR in D an unlink;
  RENAME within D with no flags a rename. TMPFILE in D is no request of
  D's (it changes nothing cached about D), nor are COPY_FILE_RANGE and
  IOCTL of a file (a file's attributes are outside the model);
  SETATTR, SETXATTR and REMOVEXATTR of D and an IOCTL of D that sets its
  flags are an attrchange (step 12.11; before it a `dir-attrs` cut), one
  that reads them (`lsattr`) nothing, and so is a FITRIM or a label
  ioctl of D (no effect on dcfs's state: [What is modelled, and what is
  not](#what-is-modelled-and-what-is-not)); the ioctl's command travels in
  the request's `flags`.
- A getattr of D inside another request (an `EntryFor(D)` replying D's
  entry from its parent's lookup, readdirplus or ".." lookup) is a getattr
  request of its own. A refresh of D's unknown attributes that no request
  of D expects (e.g. a rename's refresh of a directory it moved) is a
  getattr that found them unknown; one of valid attributes is no step at
  all (the model would serve them, and refreshing a correct value changes
  nothing it can see), but the recorder checks its fill: recording
  (`AttrsFilled`'s `recorded`) after a `phase1` or `end` line of D since
  the refresh began, or with a mutation of D in flight, is `unexplained`.
- A sync point is a sync request in every directory's trace.
- A LookupOrPopulate outside any request of D (a test resolving a name
  directly) is a lookup request.
- Each request holds the smallest slot `p1`, `p2`, ... no open request of
  D holds, until the C++ request ends (at which point the model's request
  must have replied: `T_Reply`). `p0` is never used by the code: it is the
  free slot `T_GetattrWhole` needs.

Steps that are more than one model action, each a sequence of model steps
with nothing in between, which the model allows since it allows every
interleaving:

- `ArriveAs`: the case of `Arrive` an event names (the request's kind and
  names), conjoined with `Arrive(p)` itself as a check.
- `T_GetattrWhole` (`child_fill` lines): a fill of D's attributes that is
  not one of D's own requests' (its parent's listing recording D's row,
  `ParentOf`, `InitRoot`): a whole getattr (`GAFrom`, `GetattrStat`,
  `GetattrFill`) taken at once, whose snapshot is therefore taken in the
  same step as its fill. The line carries the code's own decision
  (`filled`); the recorder makes one that filled against the guard's rule
  an `unexplained` line instead, judged from its own record: a phase 1 or
  end line of D since the fill's snapshot event (`PopulateStarted`,
  `LookupDecided` `resolve`, `ParentLookupStarted`), or a mutation of D in
  flight, and not `CanFill` with the snapshot the code reports (a
  snapshot taken late would agree with itself). A fill whose snapshot
  event was not seen is unexplained too. Valid
  attributes stay valid (the value is not compared, as for the silent
  refresh above); a fill that did not record leaves unknown ones unknown.

Where the code's step is spread over syscalls and the model's is one:

- `PopulateRead` reads the listing and probes every name in one step; the
  code reads them over many syscalls, at which (in the harness, under
  coroutines) other requests run. The recorder puts the `populate_read`
  line where the population took its snapshot (`PopulateStarted`), before
  the lines of whatever ran during its reads (held until then). If the
  trace ends while lines are held (a cut, an `unexplained` line, the
  directory gone), the held lines are dropped and the end line is written
  at once: the trace ends where the population began. If something that ran then
  changed a name the reads saw, no behavior matches (the model's earlier
  read returns the old value) and validation fails: the reordering can
  only reject, never accept a run the model does not allow.
- When a syscall starts is checked by the recorder, not the model: a
  mutation's phase-2 syscall must start after its phase 1 began
  (`MutationSyscallStarting`), a sync point's syncfs calls right after its
  snapshot (`SyncfsStarting`). Otherwise a syscall issued before the step
  that must precede it, but returning after, would match the model's
  order.
- A resolve's snapshot (`ResolveName`'s `BeginFill`) and its probe are one
  step in the model (`ResolveProbe`) and two places in the code with one
  statx between them, at which no request runs today or in the harness.

What a trace observes and what it leaves free:

- Objects. The model names objects by identity (`o1`, `o2`, ...), the code
  by backing inode number and birth time. `Trace.tla`'s `okey` maps model
  objects to the code's keys as the trace reveals them, and every
  observation must agree with it. It is a function from model objects to
  keys, not a bijection: two names hard-linked to one file (which the
  model does not have) are two model objects with one key. It starts over
  at every restart, because a test may rearrange the backing filesystem
  while dcfs is down (`power.sh` recreates an unlinked file to stand for a
  power loss that lost the unlink; the model's power loss restores the
  original object). Within a run it is checked.
- The initial state is the model's `Init` except that the directory's
  cached state is the one its trace begins with (a directory's trace
  begins when the cache first has it, or when the harness starts
  recording), and that a name whose backing state the trace observes (a
  probe, a listing) before any syscall could have changed it starts in
  that state. The second only removes initial states. The first is the
  code's own state, so it is checked against how the row came to be (the
  begin line's `origin`): a directory created by a mkdir starts with an
  empty backing directory, no cached entries, its dirty row and epoch 0;
  one first seen in its parent's listing or by `ParentOf` with no entries,
  an incomplete listing and epoch 0, and (step 23.11, born dirty) for a
  listing's row a dirty row iff its parent had a mutation's mark (the
  begin line's `parent_marked`, which the recorder reads from the parent's
  row: both ways), for `ParentOf`'s always; a row that appears at any other
  step is `unexplained`. Only a directory already in the cache
  when the trace began (`existing`: at the harness's `StartTrace`, or a
  guest's first start) is assumed correct (and durable).
- Attribute values (the model's stamp), the guards' absolute clock, and
  which answer a listing served are not compared. Their effects are: the
  attributes' validity, the dentries a listing was built from, and the
  guard decisions, each the code's own: a fill's `recorded`, phase 3's
  `owned`, compared with the model's guard for
  every fill that is a model step; and for the fills over valid attributes
  that are no model step (a silent refresh, a `child_fill` over valid
  attributes), the recorder checks the decision against the mutations of
  D the trace saw. Before the review of 2026-10-06 those were dropped (a
  silent refresh had no check, and `child_fill`'s decision was the
  recorder's own computation, not the code's).
- Phase 1's durability: the code commits with a WAL fsync unless every
  inode it names is durably dirty, the model unless D is. Where the model
  takes the fast path the code may still fsync; that leaves fewer crash
  outcomes than the model allows, so the trace accepts either there
  (`SyncedOK`). Where the model fsyncs, the code must.

Soundness. Each trace step is a model step (or a sequence of them), so a
valid trace is a behavior of the model restricted to what the trace
observes. Nothing outside a directory's events may change its cached
state: after every event the recorder compares every other directory's
state with its last line, and a change gets an `unexplained` line, which
no action matches (an uninstrumented write fails validation where it
happened). It looks only outside transactions: a callback inside one (an
invalidation inside an upsert) leaves the check to the next callback after
the commit, so a half-written transaction is never compared. A step the model does not have ends the trace with a `cut`
line, `"why":"<category>: <detail>"`; what came before is still checked.
Only steps the model *lacks* are cuts, and each test lists the categories
its traces may end at (`allow_cuts` of `tla_trace_test`): any other cut
fails it. A step the model *forbids* is never a cut: it is written as a
line for the model to reject (a syscall before phase 1, a phase 1 before
the resolve, a second phase 1, a step of the wrong kind of request), or,
where no line can stand for it, as an `unexplained` line (a resolve,
listing, probe or refresh outside any request). Where whether a step is
lacking or forbidden depends on how its request ends (a mutation that ends
before its syscall, a syscall error the model does not have, a listing
whose reads never report), the trace ends there and the request's end
decides: a `failed` cut if it failed, `unexplained` if it replied OK. A
frame (request, getattr, lookup, refresh, sync point) that returns an error
ends the trace with a `failed` cut, unless the error is one the model's
request replies (create's `EEXIST`, unlink's `ENOENT` from its syscall, a
rename's errno from its syscall and its `ENOENT` before phase 1, `EAGAIN`,
`EINTR`); otherwise it replies, and `T_Reply`
requires its model request to have replied, so a frame that skipped a step
is rejected there. The reply line carries the errno the request sent
(`errno`: `FuseRequest::ReplyErrno` keeps it and `fuse_ops.cc`'s `Serve`
reports it, `Replied`; 0 for a reply that is not an error, so also for a
negative entry; a frame inside a request, such as a getattr of its own,
gives its status's errno instead; a request whose handler returned OK
without replying, for which `~FuseRequest` sends `ECOMM`, is `unexplained`
there, step 12.7c), and a lookup's also LookupOrPopulate's
answer (`ans`: `"neg"`, or the found object's key; `LookupAnswered`).
`T_Reply` requires the model's reply (`rep`, see
[Replies](#replies-what-replyobservable-quantifies-over)) to have that
errno's class (`ReplyErrnoOK`, Linux's numbers: 0, 2, 4, 11, 17, and for
a rename's `EREFUSED` any but 0 and 2) and a
lookup's to carry that answer (`ReplyAnswerOK`, the key checked against
the object map). So an unlink whose resolve found nothing must send
`ENOENT` (`RemoveChild` replies it itself, returning OK), and a lookup
that answers a negative entry after its resolve or listing read the name
present is rejected at its reply. `Trace.cfg` also checks
`ReplyObservable` on every recorded behavior, and (step 12.12a, the
audit's G11) the model's state invariants `TriState`, `CacheNeverWrong`,
`CrashSafe` and `DurableSetSound` with `GuardsBalanced`: a trace goes past
the model-checking bounds (dozens of names, many mutations, several
crashes in one guest run), so a violation there is a real finding. It
made each trace's TLC run two to four times longer (the harness's three
shards: 101, 97 and 184 s of TLC time in all before, 302, 164 and 299 s
after; the hand logs 57 s before, 213 s after; the longest trace 9 s
before, 21 s after; one run each at load 8-14, 2026-10-10). Not
`CleanMeansNoDirty`: the harness's database never has `StartRun`'s
`clean_shutdown = 0` (DirCacheFSTest starts with `Migrate` and
`InitRoot`), so every harness trace begins with the flag set and goes on
to make dirty rows; the flag is decorative in `dcfs.tla` anyway (the
audit's G19). The
guest tests also name the root directory's trace (`root`), which must have
events and reach the end of the run, its last line the run's final event
(`clean` or `stop_clear`, with no later line of the run but that step's
for other directories), or end at one of the cuts listed for it
(`root_cuts`; a `gone` line or a cut whose category does not parse never
qualifies). `formal/trace_tests/root_*.log` test these rules. The
categories:

| Category | Why the model cannot follow | Allowed in |
|---|---|---|
| `cross-directory-rename` | the model has a rename between D and E since P6-S7 (`MC_rename2*.cfg`), but `Trace.tla` follows one directory's trace, and the recorder writes each directory's trace alone: a rename across two needs the two traces merged into one, with E's attributes, which neither does yet | crash, rename |
| `rename-flags` | the model's rename has flags 0, `RENAME_NOREPLACE` and `RENAME_EXCHANGE` (`RenameFlags`, P6-S1) and, in `MC_rename_whiteout.cfg`, `RENAME_WHITEOUT` (F321: not with `RENAME_NOREPLACE`, not across directories, and the old name stays unknown, as in the code), but the trace has not the last (the recorder cuts it), and it never renames a name onto itself | none |
| `link` | the model's objects never get a second name (an unnamed `O_TMPFILE` file's first one is a linkcreate, not a cut); P6-S7's rename moves or swaps names and gives none a second | crash, rename, create |
| `dir-itself` | D named as an object (removed, moved) by a request that resolved one of its names to D (else `unexplained`). P6-S7's directory objects (`DirObjs`) are D's and E's children, never D itself. (`dir-attrs`, a change of D's own attributes, was a category until step 12.11 made it the model's attrchange) | crash, rename, create |
| `boundary` | a refused mount or subvolume boundary is not modelled: a rename never meets a stub in the model (P6-S7 reconsidered it: a stub is a refused name, not a directory a rename moves) | rename, create |
| `out-of-band` | not modelled (`ReconcileAttrs`); also a create whose new name was gone before its probe (it replies `ENOENT` after its syscall succeeded, which the model's guards make unreachable and `ReplyObservable` rejects; only an out-of-band change can do it) | create |
| `invalidated` | a forgotten inode's dentries became unknown (`InvalidateInode` after `ESTALE`) | none |
| `failed` | a syscall error other than create's `EEXIST`, unlink's `ENOENT` and any of a rename's (`EREFUSED`, P6-S1), or a frame that returned an error: the model's syscalls fail only that way, and its requests always finish | crash, power, create |
| `overlapping-listings` | a listing of D during another listing's reads (the reordering of `populate_read` cannot place both) | none |

The root traces: `power.sh`'s reaches the end of the run; `crash.sh`'s ends
at its first cross-directory rename, `rename.sh`'s and `create.sh`'s at
their first link. Following them further needs the model (or the
projection) to have links and cross-directory renames (renames with flags
and syscall failures it has since P6-S1; the model checks a rename between
two directories since P6-S7, but the trace does not follow one yet).

### The traces

- `//dcfs:dir_cache_fs_trace_test` runs `dcfs/dir_cache_fs_test.cc` and
  validates every test that records (`StartTrace()`): a release and a
  MKDIR during a sync point's syncfs
  (`ReleaseDuringASyncPointKeepsTheDirtyRow`,
  `MkdirDuringASyncPointKeepsItsDirtyRows`), a writable create with a sync
  point inside it (`WritableCreateIsDirtyWhenReplied`), and scenarios
  written for trace validation: a readdir whose one population a mkdir
  keeps from being recorded
  (`ReaddirGivesUpWhenItsListingCannotBeRecorded`: its EAGAIN), the common
  requests in a row (`CommonRequestsMatchTheModel`), renames with
  `RENAME_NOREPLACE` and `RENAME_EXCHANGE` and one refused by renameat2
  (`RenameFlagsAndRefusalsMatchTheModel`, P6-S1), refreshes of unknown
  attributes (`UnknownAttributesAreRefreshed`), an `O_TMPFILE` file linked
  into a name, after a link onto an existing one failed
  (`TmpfileLinkedIntoANameIsACreate`: linkcreate's begin, `EEXIST` and
  success), a written file's reconciliation at its last FORGET
  (`LastForgetOfAWrittenFileReconcilesItsAttributes`: a file's mutation
  outside any request, which no directory's trace may show), and the
  scenarios the
  fault builds break (`CreateMarksItsNameUnknown`, `TraceScenarioUnlink`,
  `TraceScenarioRename`, `TraceScenarioMkdirDuringSync`,
  `TraceScenarioInterruptedUnlink`), whose
  traces must validate here.
  `CreateThatCannotBeRecordedEndsItsTraceFailed` checks, on a recorder
  of its own (the shards allow no cut), that a create whose syscall
  succeeded but whose object could not be recorded (step 11.4's `EEXIST`)
  ends its trace with a `failed` cut, not a reply `T_Reply` would reject.
  `//dcfs/testonly:trace_recorder_test` tests the recorder's own decisions
  (invalidations, fills over valid attributes) on an in-memory cache. The harness runs requests inside
  other requests' syscalls, so it is validated without the kernel's lock
  (`KernelDirLock` FALSE).
- `//test/qemu:trace_{crash,power,rename,create}_test` run those guest
  scripts, unchanged, on the traced initramfs (`//test/qemu:initramfs_traced`),
  with the kernel's lock (`KernelDirLock` TRUE). `crash.sh` and `power.sh`
  cover crashes (a SIGKILLed daemon), recovery and clean shutdown.
- Test first: fault builds. Each `//dcfs:trace_fault_<fault>_test` runs one
  scenario of the harness in a build with a fault (a link-time `--wrap`
  fake in `dcfs/testonly/`, listed in `dcfs/BUILD.bazel`'s
  `DIR_CACHE_FS_FAULTS`) and passes only if validation rejects that
  scenario's trace at an event, and with a state, that show the fault:

  | Fault | Scenario | Rejected at |
  |---|---|---|
  | `skip_mark_unknown`: phase 1 does not mark names unknown | `CreateMarksItsNameUnknown` | the create's `phase1`, whose state has no row for `new` (the model's has it unknown) |
  | `syscall_before_phase1`: an unlink's unlinkat before its phase 1 | `TraceScenarioUnlink` | `unexplained` at `MutationSyscallStarting`, with nothing in flight and `a` still present (without that event: the `syscall` line, which the model rejects at `U1`) |
  | `phase3_before_syscall`: an unlink's phase 3 and End before its unlinkat; `rename_phase3_before_syscall` (P6-S1): a rename's before its renameat2 | `TraceScenarioUnlink`; `TraceScenarioRename` | `unexplained` at the request's reply: the mutation ended before its syscall and the request replied OK (`a` absent; for the rename, `b` the source) |
  | `snapshot_after_syncfs`: a sync point's snapshot taken after its syncfs calls | `TraceScenarioMkdirDuringSync` | `unexplained` at `SyncfsStarting`: no snapshot right before |
  | `swallow_syscall_error`: an unlink's syscall reports EBUSY, which the request ignores, replying OK | `TraceScenarioUnlink` | `unexplained` at the request's reply: a syscall error the model does not have, and its request replied OK |
  | `create_syscall_before_phase1`: a create's syscall started before its phase 1, inside a readdir's population of the same directory | `TraceScenarioMkdirDuringListing` | `unexplained` at `MutationSyscallStarting`, written although the directory's lines were held for the listing |
  | `interruption_point_ignored` (step 22.5): an interruption point sees the request's interrupt, and its caller carries on to the syscall | `TraceScenarioInterruptedUnlink` | the unlink's `syscall` line, after its `interrupt_arrives` line: at an interruption point the model's interrupted request may only take `Interrupt`. Before step 22.5 the recorder wrote nothing at that interruption point (the interrupt's line waited for the `End`), and the trace was valid |
  | `interruption_point_ignored_population` (step 22.5): the same in a readdir's population, which carries on to its reads | `TraceScenarioInterruptedListing` | the population's `populate_read` line, after its `interrupt` line made the readdir idle |

  For example:

  ```
  trace_validate: rejected: DirCacheFSTest.CreateMarksItsNameUnknown@1: the model explains 0 of 5 events; the first it cannot (event 1):
    {"i":2,"c":"MutationBegun","ev":"phase1","p":"p1","req":{"k":"create","n":"new","m":""},"outcome":"begun","synced":true,"db":{"dent":[["a","k:14.1791271400.915708585"]],"complete":true,"epoch":0,"valid":false,"dirty":true,"clean":true,"durable":true,"inflight":1}}
  ```

  Before the review of 2026-10-06 (`docs/plan/audits/`), the two unlink
  faults validated (the syscall before phase 1 wrote no line, and the End
  before the syscall was a cut), and so did the sync fault (no event said
  when a syscall started).

- `//formal:trace_*_test` check `Trace.tla` itself on hand-written traces
  (`formal/trace_tests/`, no guest): the begin-line origins, how
  recovery may forget a clean directory's dentries, and the reply's errno
  (step 12.7b: a failed create's `EEXIST` is valid, a reply of success
  after it is rejected at the reply line; an unlink's `ENOENT` from its
  resolve is valid, success there is rejected; a lookup's answer is the
  object its resolve probed, and a negative entry after that probe is
  rejected), and the end of an attribute change (step 12.11: an
  attrchange with its `end` line is valid, one without it is rejected at
  the refresh's `stat` that follows), and the cache's durable point (step
  25.28b: a power loss may lose a fill's normal commit, but not once a
  `cache_durable` line has followed it: kept is valid, lost is rejected
  at the `crash` line).

A crash during recovery (steps 12.6, 12.6b):
`//dcfs:trace_crash_during_recovery_test` runs the harness built so that
the first `RecoverDirty` fails before it writes anything, as if the daemon
died there (`dcfs/testonly/recover_dirty_fails_once.cc`), and the first
probe of a recovered row fails, leaving it as a crash before that probe
would (`probe_fails_once.cc`, both by `-Wl,--wrap`; the target defines
`DCFS_CRASH_DURING_RECOVERY`, under which the test checks that both faults
fired), on the scenario written for it, `CrashDuringRecoveryRecoversAgain`:
a crash between an unlink's syscall and its phase 3; a start that dies in
recovery; a start whose probe of the file's row fails (the row stays,
unprobed and dirty); a start that probes it (the row goes); lookups
answered from the backing filesystem while the recovered rows are still
dirty; the first sync point, which takes them out. Its traces must be
valid (the root's: crash, restart, crash, restart, recover, start_run,
child_fill, recovery_done, crash, restart, recover, start_run, child_fill,
recovery_done, two lookups, a sync point). Before step 12.6b the second
start emptied the dirty set and the third probed nothing ("Value of:
cache::GetAttr(ctx_, f).status() ... Actual: OK"); in its first version
the start took the probed rows out of the dirty set with no syncfs
("Value of: cache::ListDirty(ctx_) Expected: ... an element is equal to
1"). `trace_tests/recover_crash.log` keeps the root's trace:
`//formal:trace_recover_crash_test` checks it against the real model
(valid) and `//formal:trace_recover_crash_split_test` against
`known_bugs/recover_clears_dirty_first` as the model (`--trace-cfg`,
`trace_tests/recover_clears_dirty_first.cfg`, a definition override), which
must reject it at the first `recover` line, a recovery the code does in one
transaction.

### Action coverage

Which model actions the valid traces took, and in which tests (the test
logs print the counts: states that matched an event; this table is from
the run of 2026-10-06). `Arrive` is split by request kind.

| Model action | Traces that take it |
|---|---|
| `Arrive`: lookup, unlink, rename (`T_ArriveLookup`) | harness, crash, power, rename, create |
| `Arrive`: readdir, readdirplus (`T_ArriveReaddir`) | harness, crash, power, rename, create |
| `Arrive`: getattr (`T_ArriveGetattr`) | harness, crash, power, rename, create |
| `Arrive`: create (`T_ArriveCreate`; linkcreate in the harness) | harness, crash, power, create |
| `Arrive`: sync (`T_ArriveSync`) | harness, power, rename |
| `LookupStep` | harness, power |
| `ResolveProbe`, `ResolveCommit` | harness, power |
| `PopulateRead`, `PopulateCommit` | harness, crash, power, rename, create |
| `ReaddirStep` (including the EAGAIN case) | harness, crash, power, rename, create |
| `ReaddirplusStat`, `ReaddirplusFill` | harness |
| `GetattrStat`, `GetattrFill` | harness, crash |
| `CreateSyscall`, `CreateProbe`, `CreateDirStat`, `CreatePhase3` | harness, crash, power, create |
| `CreateFailed` | harness |
| `UnlinkPhase1` (begin, retry, EAGAIN, ENOENT), `UnlinkSyscall`, `UnlinkDirStat`, `UnlinkPhase3` | harness, power, rename |
| `RenameResolveDst`, `RenamePhase1` (begin, retry, EAGAIN), `RenameSyscall`, `RenameDirStat`, `RenamePhase3` | harness, power |
| `SyncClearDirty` | harness, power, rename |
| `CacheDurable` (step 25.28b; run of 2026-10-17) | harness, power, rename |
| `Crash`, `Restart`, `Recover`, `StartRun` | crash, power (`Restart`, `Recover`, `StartRun` also rename, create) |
| `BeginShutdown`, `StopSync` | crash, power, rename, create |
| `StopClear`, `StopCkpt`, `StopFlag` | power, rename, create |
| composite `T_GetattrWhole` | harness, crash, power, rename, create |
| `Arrive`: attrchange (`T_ArriveAttrChange`), `AttrChangeSyscall`, `AttrChangePhase3`, `AttrChangeStat`, `AttrChangeFill` (step 12.11) | harness (a chmod and an xattr set of a directory in `CommonRequestsMatchTheModel`), crash |
| `Interrupt` (`T_Interrupt`) | harness (the cancellation tests: a lookup before its population, a population at its first probe batch, a readdir's population of an empty directory, a getattr before its refresh, a readdirplus before "."'s refresh, an unlink and a mkdir before their syscalls) |

Never taken: **`UnlinkFailed`, `RenameFailed`, `RenameFailed2`**. They need
the name to vanish between the resolve and the syscall, which nothing in
the model can do (see [Changing the model](#changing-the-model): they
report 0 in every configuration too but the rename ones, P6-S1, whose
syscall can fail otherwise), and in the code only an out-of-band
change can, which the model does not have either. The code's failure path
for other errors (`ENOTEMPTY`, `EACCES`, ...) ends the trace with a cut
instead (a finding below).

### Findings of trace validation

Instrumenting the code and validating its traces exposed these places where
the code takes a step the model does not have. None is a safety problem
(each makes the cache know less, never more); each is a gap in the model,
reported here rather than fitted silently.

- **Recovery forgets more than the model's did** (now in the model).
  `RecoverDirty` marks unknown every dentry that points at a dirty
  inode, wherever it is (the inode may have been renamed or unlinked); the
  model had no child objects in the dirty set, so its recovery never
  touched a clean D's dentries. `power.sh`'s root trace hit it (the root
  was clean; `a`, `b` and `f` were dirty, so the root's dentries for them
  became unknown). The model's `Recover` now may also make any of D's
  present dentries unknown (`RecoverForgetting`: those whose objects were
  dirty, which the model does not track), and `Trace.tla`'s `T_Recover` is
  that action, restricted by the `recover` line's `dirty_keys` (the keys of
  every inode that was dirty) to dentries pointing at one of them
  (`formal:trace_recover_forgets_*_test`). The new behaviours are a
  superset of the old (`RecoverForgetting(d, {}) = RecoverDirty(d)`), so
  more states are reachable (`small.cfg` now reaches 687,731 distinct
  states, more than before) and no invariant or `Bug*` configuration is
  weakened: every old behaviour is still checked. Forgetting more is
  always safe (unknown is), and `CrashSafe` still checks the least
  recovery forgets (`RecoverDirty`). No known-bug variant: the old
  recovery is not a bug of the model's, only narrower than the code's.
- **Syscall failures.** The model's create fails only with `EEXIST` and
  its unlink and rename only with `ENOENT`, each when the name says so; the
  code handles any error the same way (End, re-resolve, reply the error),
  e.g. an rmdir's `ENOTEMPTY` or a create's `EACCES`. Traces with such a
  failure are cut there (none of the four guest scripts' validated
  directories hit one in the run recorded above). A failure that changes
  nothing, at any syscall, would cover them.
- **Verification of other inodes.** `BeginRemove` and `BeginRename` verify
  the child (and the rename's other parent, source and destination) as
  well as D; the model verifies only D. A verification that failed only
  because of another inode would be a step the model does not allow
  (`UnlinkPhase1`/`RenamePhase1` would begin the mutation). No trace hit
  it: it needs a mutation of that inode alone between the resolve and
  phase 1.
- **A child row recorded while a mutation of it overlaps.** A parent's
  listing that records a directory's row (`RecordChild`) or `ParentOf`
  marks that directory's attributes unknown when it may not fill them,
  even if they were valid (a mutation of it ended since the listing's
  snapshot and its refresh made them valid). The model's fill would leave
  them valid. No trace hit it; `T_GetattrWhole` would reject it.
- **Phase 1's fast path** is taken by the model whenever D is durably
  dirty, by the code only when every inode it names is (see the
  projection). The code is the more durable one; validation accepts it.

### When trace validation fails

The log names the first event no behavior of the model explains, with the
line before it. Either the code took a step the model does not allow (a
bug, or a gap in the model to fix in `dcfs.tla` as the model's own tests
require), or a protocol change moved a step without moving its event, or
added a step without one (an `unexplained` line: the write that caused it
happened during the C++ call named in its `c` field). A change to the
protocol keeps its events next to the steps they mark, and the event
table above up to date.

## Reading a counterexample

When an invariant fails, the test log has:

```
Error: Invariant CacheNeverWrong is violated.
Error: The behavior up to this point is:
State 1: <Initial predicate>
/\ seq = 0
/\ bCur = [names |-> [a |-> "-", b |-> "-"], ver |-> 0]
/\ dbCur = [ dirty |-> FALSE, epoch |-> 0, dent |-> [a |-> "none", b |-> "none"], ... ]
...
State 2: <Arrive line 31, col 5 to line 150, col 34 of module dcfs_steps>
...
```

Each `State n` lists every variable, and its heading names the action that
produced it (`<Arrive ...>`, `<CreateSyscall ...>`, `<Crash ...>`). The
last state is the one that breaks the property. To follow it, track a few
variables from state to state: usually `bCur.names`, `dbCur.dent`,
`dbCur.complete`, `dbCur.dirty`, each slot's `pc`, `kind` and `n`, and
`mode`. The crash F1 variant's counterexample, condensed to those:

| State | Action | Slots | `bCur.names` | `dbCur` |
|---|---|---|---|---|
| 1 | initial | idle | a: -, b: - | nothing cached, not dirty |
| 2 | `Arrive` (lookup a: miss, list D) | lookup(a): `PD_read` | | |
| 3 | `PopulateRead` | `PD_commit` | | |
| 4 | `PopulateCommit` | idle | | a: none, b: none, complete (both absent) |
| 5 | `Arrive` (create a: phase 1, not fsynced) | create(a): `C_sys` | | a: unknown, dirty |
| 6 | `CreateSyscall` | `C_probe` | **a: o3** | |
| 7 | `Crash` (keeps the backing change, loses phase 1) | idle | a: o3 | a: none, complete, **not dirty** |
| 8-10 | `Restart`, `Recover` (nothing dirty), `StartRun` | | | unchanged |
| | violated: `a` reads absent, the backing filesystem has `o3` | | | |

In the real model the phase-1 commit in state 5 is fsynced, so the crash
in state 7 cannot drop it: D stays dirty and recovery forgets `a`.

TLC also writes a trace-explorer module (`*_TTrace_*.tla`) next to the
specification. The TLA+ Toolbox or the VS Code TLA+ extension can load it
to step through the counterexample, but the log is enough.

## Access times of a file (step 23.8)

`dcfs.tla` also has one regular file F, for the access times of files
(`docs/design.md`, "Access times"). Its requests (`FileKinds`: `fopen`,
`frelease`, `fgetattr`, `fset`) are not in `AllKinds`, so the
configurations that leave them out keep F's state constant and their state
counts unchanged; `MC_atime.cfg`, `MC_atime_concurrent.cfg` and
`MC_atime_crash.cfg` put them in
(with a create in D and sync points).

| Variable or field | Meaning | In dcfs |
|---|---|---|
| `bCur.f` | F's attributes on the backing filesystem, a stamp that changes with each read through passthrough (its access time) and each setattr | the backing inode |
| `dbCur.fValid`, `fAttr` | F's cached attributes | `inodes.attrs_valid` and the attribute columns |
| `dbCur.fDirty` | F's dirty row: `"no"`, `"atime"` (`atime_only` = 1), `"mut"` (a mutation's) | `dirty.atime_only` (schema v6) |
| `fm.opens` | the kernel's open files of F (a read needs one) | the kernel |
| `fm.held` | dcfs's opens of F: it holds F's backing descriptor while above 0 | `BackingFile::refs`, `Context::open_files` |
| `fm.seq`, `fm.inflight` | F's fill guard | `FillGuards::touched[F]`, `inflight[F]` |
| `fm.durable` | F in `Context::dirty.durable` | |
| `fm.lost` | history: a power loss left F's cached attributes behind the backing filesystem's, until the next record | (checking only) |
| `fm.young` | step 25.28f: F's write or setattr is younger than the kernel's writeback horizon (`WritebackClock`; ended by `KernelWriteback`, a power loss or a daemon crash) | the kernel's dirty inode, `inode->dirtied_when` (include/linux/fs.h:850, Linux v6.18) |
| `fm.clk` | step 25.28f, a ghost of the reach witnesses (`ClockWitness`; `"none"` without it): the last of `KernelWriteback` (`"kw"`) and the periodic points (`"point"`, or `"ypoint"` if it found F's change young) since the run began | (checking only) |

| Action | What it does | dcfs |
|---|---|---|
| `fopen` (in `Arrive`) | A cold open marks F's row dirty, atime only, at normal durability, without touching F's guard (it records nothing: `GuardTouch::kNone`) (`OpenMark`); a shared one only counts | `DirCacheFS::OpenInode`, `MarkAtimeDirty` |
| `FRead` | The kernel reads F through an open file: the backing filesystem stamps a new access time, in memory (durable only after a `syncfs`) | passthrough |
| `frelease` (`Arrive`), `FileReleaseStat`, `FileReleaseFill` | The kernel's file is gone; the held fill: `statx` of the held descriptor, then nothing if the row has that, else in one transaction the attributes (if F's guard allows; else unknown) and the row dirty, atime only, and F's guard touched (`HeldFillMark`); the hold ends | `DirCacheFS::Release`, `FillHeldAttrs` |
| `fgetattr` (`Arrive`), `FileGetattrStat`, `FileGetattrFill`, `FileRefreshStat`, `FileRefreshFill` | While held, the held fill, answered from its `statx`; else served from the cache if valid, else a refresh by handle (a fill, which, if F is held by then, also marks the row dirty and touches the guard) | `DirCacheFS::FreshAttr`, `UpdateAttr`'s `MarkIfOpen` |
| `fset` (`Arrive`), `FileSetSyscall`, `FileSetEnd`, `FileSetStat`, `FileSetFill` | A setattr of F: phase 1 (unknown, a mutation's row, kSync unless durable), the syscall, `End`, the refresh as a fill | `DirCacheFS::Setattr` |
| `SyncClearDirty` | Also clears F's row if it was in the snapshot (`fdirty`: a cold open's mark moves no clock), on the same terms as D's, and only if F was held neither at the snapshot nor now (`SyncKeepsHeld`); a covered row of a held F stays, as atime-only (the syncfs covered the mutation it stood for) | `ClearDirty`, `SyncSnapshot::open_files` |
| `AtimeExpiry` | Time passes: F's atime-only row reaches the kernel's dirtytime expiry (`fm.expired`), after which it drives a sync point too | `Context::dirty.atime_since`, `atime_expiry`, `DirCacheFS::SyncDue` |
| `KernelWriteback` | Step 25.28f, with `WritebackClock`: F's young change reaches the kernel's writeback horizon, and the inode's writeback and the backing's periodic commit make F's attributes durable (`fm.young` ends) | the kernel (`wb_check_old_data_flush`, then jbd2's commit, xfs's log worker or btrfs's `transaction_kthread`) |
| (sync, first step) | Enabled only if D's or E's row or a mutation row of F may exist, or F's atime-only row has expired (`SyncDriven`): an atime-only row does not drive a sync point before that; step 25.28f: F's row drives one only if the point's steps cover it (`PointSteps`, `HasWork`) | `Context::dirty.any`, `MaybeSyncNow` |

Properties: `Correct` (so `CacheNeverWrong` and `CrashSafe`) also says
F's cached attributes are never ahead of the backing filesystem's
(`FileOK`: stamps only grow, and a power loss takes the backing filesystem
back to an earlier one); `FileExact` that while F is not held they are
exact, unless a power loss left them behind (`fm.lost`), which a daemon
crash never does; `ServedFromCacheIsCurrent` checks F's cached answers the
same way; `DurableSetSound` and `CleanMeansNoDirty` cover F's row.

The `View` (in `MC.tla`) keeps of F's guard clock only which slots'
snapshots of it are still current: concurrent held fills can touch it
without bound (one that finds another's touch marks the attributes unknown
and touches in turn: wasted work, never a wrong record), and its raw value
made the state space infinite.

Step 23.8b corrected that normalization (`FSnapView`). A `VIEW` that
merges only equivalent states gives the same number of distinct states
whatever the number of TLC's workers; the first `FSnapView` did not
(`MC_atime.cfg`: 263,723 with one worker, 263,890, 263,796 and 263,848 with
four, 2026-10-09). It normalized every slot's snapshot, including the 0 of
a slot that has taken none, which read as current exactly while the clock
was 0; with the clock zeroed in the view, a state at clock 0 and one at
clock k were one state, but a request arriving in either got a different
view, so the view was not a congruence and the states TLC reached depended
on which one it kept. Nothing an invariant or property reads tells those
states apart (only the guards read the clock or a snapshot, and only by
comparing them), so no violation could hide there: the run of `MC_atime.cfg`
with no `VIEW` (1,457,405 states) finds none. Now a snapshot is current or
stale only at the steps that read it (`FSnapPcs`), and 0 elsewhere. The
bisection is in `MCview.tla` and `view_bisect/` (manual targets
`atime_view_*_test`, at 1 and 4 workers through `tlc_test`'s `workers`
attribute): only the views with the first `FSnapView` varied; without it,
or with the corrected one, every count was the same at 1 and 4 workers
over three runs each.

Abstractions: F has no names; reads and setattrs both count against
`MaxMutations` and take their stamps from `stamp`; writable opens of F are
still not modelled (see above); a shutdown with F open is not modelled
(`BeginShutdown` waits for F's release). In the code, DESTROY makes a last
held fill of each file still open for reading and stops counting it as
open, so the shutdown is clean; a read the kernel makes through it after
the daemon is gone (passthrough reads go on) is not seen, and after the
restart that file's access time can be behind with no power loss (README
"Limitations"). The model's `FileExact` would have to allow that too.

| Configuration or variant | Test | Expected | |
|---|---|---|---|
| `MC_atime.cfg` | `atime_test` (medium) | no error | 1 name, 1 slot, 3 changes (reads, setattrs, D's create), 1 crash; every invariant, `FileExact`, `ReplyObservable`, and step 23.11's three conditions per inode. 373,304 distinct states at step 25.28b, 37 s at load 19, 2026-10-18 (334,826 on the earlier base; 260,871 at step 23.8b, before the ghost `fs`; 1,457,405 with no `VIEW` then), ~2.5 min at load 15 (2026-10-09) |
| `MC_atime_concurrent.cfg` | `atime_concurrent_test` (medium) | no error | 2 slots, 2 changes, no crash: F's requests and sync points interleaving. 488,270 distinct states at step 25.28b, 1.6 min at load 19, 2026-10-18 (373,534 on the earlier base; 292,824 at step 23.8b). (2 slots with the crash and D's create passed a million states without finishing) |
| `MC_atime_crash.cfg` | `atime_crash_test` (medium) | no error | `atime_held_fill_no_touch`'s bounds: 2 slots, opens, releases and sync points, 1 read, 1 crash. 35,362 distinct states at step 25.28b, 15 s at load 19, 2026-10-18 (29,322 on the earlier base, step 23.8b) |
| `known_bugs/atime_held_fill_no_touch` | `known_bug_atime_held_fill_no_touch_test` | `CrashSafe` | the held fill records and marks the row dirty, but does not touch F's guard (`HeldFillMark <- HeldFillMarkNoTouch`): a sync point that took its snapshot before the release clears the row |
| `known_bugs/atime_fill_no_touch` | `known_bug_atime_fill_no_touch_test` (large: 634,354 states, ~7 min) | `CrashSafe` | a refresh that records an open F's attributes marks the row but does not touch the guard (`FillF <- FillFNoTouch`): open, a read, the refresh, a release with nothing new to record, and the sync point clears the row |
| `known_bugs/atime_sync_clears_held` | `known_bug_atime_sync_clears_held_test` | `FileExact` | a sync point clears a held file's row (`SyncKeepsHeld <- SyncKeepsNotHeld`): a read, then a daemon crash before any held fill, and the restart serves the old access time |
| `known_bugs/atime_open_not_dirty` | `known_bug_atime_open_not_dirty_test` | `FileExact` | a cold open marks nothing (`OpenMark <- OpenMarkNotDirty`): the same with no sync point at all |
| `limitations/atime_power_loss_while_open` | `limitation_atime_power_loss_while_open_test` (small) | `FileExactStrict` | a power loss that loses the open's commit and keeps a read's access time: the residue the README states |
| `limitations/dir_atime_cache_only` | `limitation_dir_atime_cache_only_test` (small) | `CacheNeverWrong` | with a readdir that stamps D's cached attributes (`RDFrom <- RDFromStampingAtime`): directories' and symlinks' access times are the cache's own, which is why D's attributes leave the access time out and the fault tests' comparisons leave those two out |

Trace validation is unchanged: the recorder traces directories, and a
held fill is only ever of a file (it reuses the refresh events, which
`Trace.tla` reads for the traced directory only).

## Born-dirty create (step 23.11)

russ's decision (2026-10-09): "mirror the way a real filesystem works
(files are created dirty until fsync or dirty_writeback)". A create's phase
3 inserts the new row and its dirty mark in one transaction at normal
durability, so every state a crash may leave holds the row with its mark,
or no row (and with no row the cache claims nothing about the file; its
name is covered by the parent's mark, durable since phase 1). The row then
counts as durably dirty, and `BeginWriting` on it needs no fsync. The code
already puts the row and its mark in one transaction (`RecordNewChild`);
what the model adds is the rule that this makes the row durably dirty, and
what that rule needs. (`docs/design.md`, "Born-dirty create".)

**What the model has.** F may not exist yet (`FInitExists`: the
configurations of step 23.8 start with F and its row, those of step 23.11
without). `bCur.fn` says whether F exists, under its name in D (a name
apart from `Names`, as step 23.10's); `bCur.fs` is the stamp of F's last
change that was not a read (step 23.10's ghost), so that F's cached
attributes can be checked for being behind too. The database has F's row
(`fRow`) as a field a crash's prefix may drop, and F's dentry in D
(`fDent`). Requests:

| Action | What it does | dcfs |
|---|---|---|
| `fcreate` (`Arrive`) | Phase 1 on D (F's name and D's attributes unknown, D dirty, kSync unless D is durably dirty), under D's lock | `DirCacheFS::CreateChild`, `BeginCreate` |
| `FileCreateSyscall` | The create: F exists, with new attributes; D changes; `EEXIST` if F exists | `MkdirAt`, ... |
| `FileCreateProbe` | `RecordNewChild`'s snapshot and probe | `RecordNewChild` phase A |
| `FileCreatePhase3` | One transaction: F's row (attributes if F's guard allows), its dentry if `Owns(D)`, its mark; `Mutation::End`; F durably dirty if this transaction inserted the row (`BornHere`) | `RecordNewChild` phase B |
| `FileCreateMark` | Only with `Phase3Split` (a known bug): the mark as a second transaction | |
| `FileCreateFailed` | `EEXIST`: `End`, the reply | |
| `flookup` (`Arrive`), `FileLookupCommit` | A lookup of F's name (it stands for a listing of D too): the snapshots and the probe, then the record: a negative dentry, or F's row upserted with its attributes (`ChildFilled`), born dirty if new and `FillMarks` says so, and the dentry if D's guard allows | `ResolveName`, `RecordChild` |
| `ProbesDone` | Also deletes F's row if it is in the dirty set for a mutation and F is gone (and drops its mark, which covers nothing then) | `ProbeRecoveredRows` |

`fset` (a setattr, or a writable open with its writes and its last
release, as in step 23.10) commits its phase 1 at normal durability when F
is durably dirty (`FSetSync`): right after a born-dirty create it needs no
fsync.

**Properties.** Besides the existing ones (`FileOK` now says that F's
attributes are recorded valid only while F exists, and are behind it only
in the access time; `FDentOK` checks F's dentry; `DurableSetSound` for F
reads "F's mark, or no row of F"; `GuardsBalanced` counts F's guard too,
the audit's G17):

| Property | Kind | Says |
|---|---|---|
| `BornDirty` | invariant | While F's create may still be lost (some state of `bSeq` has no F), no database state a crash may leave holds F's row without its mark |
| `LostRowProbed` | invariant | Its consequence: whatever a crash leaves, a row of F whose object the crash may have lost is in the dirty set for a mutation, so the start's probe (`ListDirty`'s mutations only) finds it and deletes it |
| `DirtyBeforeChange` | action property | The dirty set's condition (i) per inode (step 23.10's, re-expressed): every change of the backing filesystem that D's records (its names, its attributes, F's name) or F's (its attributes but the access time) cover comes when every database state a crash may leave has that inode dirty for a mutation, or (for F) no row; an access time when F's mark is committed |
| `ClearOnlyAfterSync` | action property | Condition (ii): a mark goes (or F's becomes atime-only) only when nothing it covers is unsynced and nothing of the inode is in flight; F's whole mark only when F is not open either |
| `RecoveryForgetsDirty` | invariant | Condition (iii): recovery forgets D's names, F's name and D's attributes for a dirty D, F's attributes and dentry for a dirty F |

**G5: a fill that inserts the row first.** The created object's row is
outside the create's mutation (`BeginCreate` names the parent only), so a
lookup or a listing of D can insert it before phase 3, and
`RecordChild` records it with valid attributes and no mark (its guard was
never touched). The model shows three ways this leaves a clean row with
valid attributes while a power loss may still erase the object:

- without the kernel's lock (the audit's case): the lookup between the
  create's syscall and its phase 3 (`known_bugs/borndirty_fill_unmarked`,
  5 states);
- with the lock, after a daemon crash between the create's syscall and its
  phase 3: the restart keeps D dirty, nothing is in flight, and the first
  lookup of the name records the row clean, while the create is still not
  durable (`borndirty_fill_unmarked_after_crash`, 10 states);
- with the lock and no crash, after a phase 3 that fails after the create's
  syscall (the review's path B: `RecordNewChild`'s transaction fails, the
  reply is `EEXIST`, `CreatedButNotCompleted`, and the kernel drops its
  negative dentry; the name stays unknown and D dirty): the next lookup
  records the row clean exactly as after a daemon crash
  (`borndirty_fill_unmarked_after_failed_phase3`, 7 states;
  `FileCreatePhase3Failed`, enabled by `Phase3CanFail`).

The last two are reachable in today's code, with today's locking (the
review confirmed both in the C++). The exposure: by nodeid only (an NFS
client's or a saved handle: `LOOKUP(".")` and `GETATTR` serve the valid
attributes of an object that is gone, until an open or a readdir of it
gets `ESTALE`); lookups by path and listings stay correct, because D's
mark is durable and recovery forgets D's names; the row is never swept
(`ForgetUnnamedRows` takes rows with `nlink` 0) nor probed (it is not
dirty); the window is a power loss before the backing filesystem commits
the create and before the next sync point. The model checks the exposure
as a state property only (`CrashSafe`'s `FileOK`: valid attributes of a
row require F to exist): no request is ever sent to a lost F (its
requests need F's row and F), so no step serves those attributes.

The audit's two candidate rules miss the last two cases: recording the
child's attributes only when the parent's fill is allowed
(`borndirty_fill_rule_a`, and `_failed_phase3`; without a crash it keeps
`CrashSafe` but not `BornDirty`: the row exists clean, its attributes
unknown), and marking the row only when the parent's fill is refused
(`borndirty_fill_rule_b`, and `_failed_phase3`): after the restart, or
after the failed phase 3's End, the parent is neither in flight nor
touched since the fill's snapshot. The rule the
model takes (`FillMarks` in `dcfs.tla`): **a row that a fill inserts while
its parent is in the dirty set is born dirty**, in the fill's transaction.
A parent with a create in it that a crash may still lose is always dirty
(its phase 1 marks it durably, and only a sync point whose `syncfs`
covered the create clears it), so every such row is marked. Cost: one
dirty row, and at a crash's start one probe, per child first recorded by a
lookup or listing of a directory changed since the last sync point; the
next sync point clears them.

**A row a fill inserted is not born at phase 3.** If a fill inserted F's
row (born dirty) between the create's syscall and its phase 3, and a sync
point then cleared that mark (its `syncfs` covered the create), a crash may
still leave the row clean; phase 3 must not then take F as durably dirty
(`known_bugs/borndirty_not_born_here`: the fast path that follows loses a
write's phase 1, 11 states). So F is durably dirty only if phase 3's
transaction inserted the row (`BornHere`; in the code, `UpsertInode`
reports it).

**Known bugs** (each `CrashSafe`; counterexample length in states):

| Variant | What it does | States |
|---|---|---|
| `borndirty_two_commits` | phase 3's row and mark in two transactions (`Phase3Split`): the lost mark | 5 |
| `borndirty_parent_not_durable` | the create's phase 1 not durable (crash F1 for F's create): a negative dentry of F survives a create that a power loss keeps | 5 |
| `borndirty_fill_unmarked` | G5, today's rule, without the lock | 5 |
| `borndirty_fill_unmarked_after_crash` | G5, today's rule, with the lock, after a daemon crash | 10 |
| `borndirty_fill_unmarked_after_failed_phase3` | G5, today's rule, with the lock, no crash, after a failed phase 3 (path B) | 7 |
| `borndirty_fill_rule_a`, `_rule_b` | the audit's candidate rules, after a daemon crash; `_failed_phase3`: after a failed phase 3 | 10 each; 7 each |
| `borndirty_trusts_any_row` | `BeginWriting`'s fast path for any existing row (`FSetSync`): a write's phase 1 lost, the cache behind | 6 |
| `borndirty_sync_keeps_durable` | a sync point clears the born-dirty mark but keeps F durably dirty (the audit's fourth) | 9 |
| `borndirty_not_born_here` | phase 3 takes F as durably dirty although a fill inserted the row before (without the lock) | 11 |
| `borndirty_recover_keeps_file` | recovery keeps a dirty file's attributes (for the premise test of `RecoveryForgetsDirty`; no `VIEW`) | 5 |
| `file_setattr_end_skipped` | the audit's G17: F's setattr skips its `End` (`GuardsBalanced`) | 4 |

`premise_*_test` (small) checks that each new property bites:
`BornDirty` and `LostRowProbed` on `borndirty_two_commits`, and
`BornDirty` on `borndirty_fill_unmarked_after_crash` (a fill's row);
`DirtyBeforeChange` on crash F1 (D's clause) and on
`borndirty_trusts_any_row` (F's); `ClearOnlyAfterSync` on
`sync_during_mutation` (D's) and on `atime_sync_clears_held` (F's);
`RecoveryForgetsDirty` on `borndirty_recover_keeps_file`. Not modelled: the audit's G15
(`RecordTmpfile`'s mark, and now a fill's born-dirty mark, against
`ClearDirty`'s fast path; the model has no `O_TMPFILE` and only the per-row
clear). The code closes it: every insert into the dirty table counts in
`Context::dirty.inserts`, which the fast path compares
(`metadata_cache_test`'s `ClearDirtyKeepsARowMarkedAfterTheSnapshot`).

**Configurations** (counts and times in
[Configurations](#configurations)). Every one lets a phase 3 fail after
its syscall (`Phase3CanFail`). There is no `"metaprefix"` configuration:
without data writes (the `write` requests, which touch only D's names'
objects) that regime leaves exactly the states `"seq"` does, as
`MC_crash_metaprefix.cfg` already shows for D (a first version had one:
the same 261,688 states as `"seq"`).

| Configuration | Test (tier) | Bounds |
|---|---|---|
| `MC_borndirty.cfg`, `_ext4` | `borndirty_seq_test`, `borndirty_ext4_test` (medium) | F not yet created; its create, lookups, setattrs and writes, getattrs, opens, releases and reads, sync points; 1 slot, the kernel's lock, 3 changes, 1 crash |
| `MC_borndirty_nolock.cfg`, `_nolock_ext4` | `borndirty_nolock_test`, `borndirty_nolock_ext4_test` (medium) | the same without opens, 2 slots, no kernel lock, 2 changes, 1 crash |
| `MC_borndirty_recovery.cfg` | `borndirty_recovery_test` (medium) | create, lookups, getattrs, sync points; 1 slot, the lock, 1 change, 2 crashes (a fill after a daemon crash, then a power loss and the start's probe; a crash during recovery) |

**Abstractions.** F's create is a plain create (a writable create is that
create and then `fset`); F's name is never renamed or unlinked; a create of
F after a power loss lost it reuses F's identity (in the code, a new row
id), so the probe's deletion drops F's mark with the row. The fill is one
lookup; a listing of D records F's row the same way (`RecordChild`).

**Trace validation.** Directory traces are unchanged: the create's events
in D's trace are a create's (`phase1`, `syscall`, `probe`, `end`), and F's
row and its mark are no directory's state. What the code half emits: a row
born dirty at phase 3 needs no new event for D's trace (`MutationEnded`
already marks phase 3); for a directory created by a mkdir its trace
already begins with `origin` `mkdir` and its dirty row (Trace.tla's
`OriginOK` requires it). A row a fill inserts born dirty is new for a
directory child: its trace begins with `origin` `listing` or `parent`. The
recorder's begin line of a `listing` row carries `parent_marked` (whether
the parent has a mutation's mark, read from the parent's row after the
fill's commit), and `OriginOK` requires the row dirty iff it is set
(`trace_tests/origin_listing_clean_under_dirty_parent` is the rejected
case); a `parent` row (`ParentOf`, which marks every row it inserts) must
be dirty. No new action. A row born durably dirty while a sync point is
past its snapshot (a mkdir during its syncfs) begins its trace with that
sync point in flight at `S2` (the begin line's `sync_p`; `TraceInit` puts
the clock past the sync point's snapshot), so that the clear, which keeps
the row's mark and empties `Context::dirty.durable`, is its `sync_clear`
step (`trace_tests/origin_mkdir_during_sync`, and `..._cleared`, a clear
that drops the mark, rejected). File rows' marks wait for 12.11b's file traces;
the harness's invariant checker checks them at `ChildRowRecorded`.

## Timely interrupts (step 22.5)

russ (2026-10-17): "Let's use the formal model to additionally provide
some guarantees around 'interrupt in a timely manner'. Not necessarily
wall clock, but maybe 'interrupt between every step' or something like
that." Phase 22's `Interrupt` was a step that may happen at an
interruption point: the model showed that an interrupt is safe, not that
one is acted on, and a dcfs that ignored every interrupt passed
(`known_bugs/interrupt_ignored` is that model).

**Arrival, apart from acting on it.** `InterruptArrives(p)` marks the
request in slot `p` interrupted (`intr`), at any step while it is in flight:
before or after any of its backing syscalls, while another request holds
the thread, during its own phase 3. A request interrupted before its
dispatch is the same as one interrupted right after its first step, which
makes no backing syscall for any request but a sync point and a lookup of
F (their syncfs and probe are in the first step in the model; the code has
an interruption point before the sync point). At an interruption point
(`InterruptPcs`: `RN_probe`, `PD_read`, `PD_commit`, `GA_stat`,
`C_sys`, `U_sys`, `R_sys`, `A_sys`, and F's `FC_sys`, `FS_sys`, `FG_stat`,
`FG_rstat` and a write's `W_sys`) an interrupted request's only step is
`Interrupt`: `At`, which every request step takes, requires `Proceeds(p)`,
false there. That is what `CheckInterrupted` does: it asks
`Interrupts::Interrupted` and, if so, returns `EINTR`, which the caller
returns. Anywhere else the request goes on: between a syscall and its
phase 3, in a fill's commit, in a refresh after a mutation. The safety
configurations take the arrival only where it can matter
(`CanArriveWhereItMatters`, above under the configurations); the liveness
ones anywhere.

**The bound, counted in work, per kind of request.** `InterruptBound`:
after its interrupt arrives, a request takes at most `Run(kind)` more
backing syscalls before it replies. The ghost `nsys` counts them
(`Counted`, in `AfterSyscall` and `MutSyscall`, through which every backing
syscall step of a slot goes; a request's first step is never after its
arrival). `Run(kind)` is the longest run of backing syscall steps with no
interruption point between them that a request of that kind can take
(round 1 had one bound, 2, for every kind, which saw only the create's
interruption point removed: the review's B1):

| Kind | `Run` | The run, from where the interrupt arrives |
|---|---|---|
| create | 2 | at `C_probe` (its syscall done): `C_probe` (`RecordNewChild`'s probe of the new name), then, after phase 3 and `End`, `C_stat` (`RefreshAttrsFromFd` of D) |
| linkcreate, unlink, rename, attribute change | 1 | after the syscall: `C_stat`, `U_stat`, `R_stat`, `A_stat` (the refresh after phase 3) |
| F's create, F's setattr | 1 | after the syscall: `FC_probe`; `FS_stat` |
| F's release | 1 | `FR_stat`, its held fill, which has no interruption point (the kernel's file is gone either way) |
| readdirplus | 1 | `RDP_stat`, the refresh of ".", its first entry, which a listing builds whatever comes (round 3: the kernel's getdents does) |
| lookup, readdir, getattr (of D or F), F's open and lookup, write, sync point, FSYNC | 0 | its next interruption point replies `EINTR`, or it replies with no further syscall |

The bound bites: `known_bugs/interruption_point_removed_create` deletes the
interruption point before a create's syscall, and the create takes 3;
`known_bugs/interruption_point_removed_unlink` deletes an unlink's, which
then takes 2 (its syscall and its refresh), past an unlink's 1, where the
single bound of 2 found nothing. `PD_commit` stands for the code's
interruption points between a population's probe batches only (the review of
round 2 decided it): no count of the model's syscalls can see it removed,
since nothing follows it
but a commit and the reply, or the next `PD_read`; in the code it bounds
the probes after an interrupt to the rest of a batch, which
`InterruptSweepTest` counts. `InterruptPrompt` adds that a request at an
interruption point with its interrupt arrived has taken no backing
syscall since (`premise_interrupt_prompt_test`: it bites on
`interrupt_ignored`). `interrupt_reach_<pc>_test`
(`InterruptReach.tla`) shows that every interruption point is reached by
an interrupted request, so that neither property is vacuous at any.

**What the bound does not count.** Work with no backing syscall: cache
queries and commits (on the cache's own disk). The syscall the request is
in when the interrupt arrives: a model step is atomic, so an arrival comes
before or after it; in the code a syscall blocked in the kernel (a disk
spinning up, a hung network mount, `syncfs`) runs to its end first, until
the coroutine and io_uring rewrite (`README.md`, future work). How many of
the code's syscalls a step stands for: a few on one object for every step
(`OpenNode`'s open by handle and identity statx; a statx; a probe's
openat, statx, name_to_handle_at, generation ioctl, a symlink's readlink,
listxattr and a getxattr for each xattr, so not a fixed number), but
`PopulateRead`, which in the code is a getdents64 call per 64 KiB of
entries, each with an interruption point before it, and a probe per name,
with an interruption point before each batch of 16 (so at most 15 probes
follow an interrupt). And what the code does after the model's request
has replied, on objects other than D (the review's S1), under one rule
(the re-review's S3): such a backing read has an interruption point only
where a short reply is possible, a listing with entries already built (a
`READDIR`'s or `READDIRPLUS`'s "..", a `READDIRPLUS`'s entries after its
first). A `LOOKUP` has one answer and cannot reply short, so its reply
entry's refresh (an `OpenNode` and a statx, when its attributes are
unknown) has none.

`InterruptSweepTest` (`dcfs/dir_cache_fs_test.cc`, its own target) is the
bound in the code's own calls: each scenario's request (a lookup, its reply
entry refreshed, a readdir of an uncached directory, an empty one and one of
more than 64 KiB of names, a readdirplus with "."'s and an entry's
attributes unknown, with ".." unknown, a getattr, a held getattr, an
OPENDIR, a create of a directory and of a file, an unlink, a rename, a
setattr, a write, a release, a sync point), on a fresh tree and cache,
interrupted from each of its backing calls on (`ProtocolEvents::
BackingCall`), must reply `EINTR` or its answer after no getdents64, at
most 15 probes, and at most its case's run of other calls, each case's run
written out in the calls of the model's run.

**Findings of round 1, now fixed in the code (round 2).** Both were in
`PopulateRead`, one step of the model, so the model could not show them,
and the review found a third:

- The listing's reads had no interruption point between them:
  `ReadDirNames`, a loop of getdents64 calls (64 KiB of entries each), now
  has one before each call (the population abandoned, as between probe
  batches). `ListingIsInterruptedBetweenItsReads` stops one after its first.
- A readdir's population had no interruption point before its reads (only
  a lookup's had one, in `LookupOrPopulate`), and an empty directory's none
  at all. `PopulateDirectory` now has one at its start, in place of
  `LookupOrPopulate`'s for a population: the model's `PD_read` for every
  population. `ReaddirOfAnUncachedEmptyDirectoryIsInterruptible`.
- After a listing was served, `READDIR` and `READDIRPLUS` made backing
  calls with no interruption point (`ParentOf`'s open and probe of "..",
  each entry's refresh), and so did a `GETATTR`'s refresh. `ParentOf` and
  `FreshAttr` (for `GETATTR`, `OPENDIR`, a `LOOKUP` of "." or "..", each
  `READDIRPLUS` entry after the first) now have one, and the model's
  `GA_stat` (and F's `FG_stat`, `FG_rstat`) are interruption points. A
  listing builds its first entry whatever comes (round 3: the kernel's
  getdents checks for a signal only after its first entry,
  `fs/readdir.c:366`), so `RDP_stat` is not one; stopped later, it replies
  the entries it has, a short listing (russ: the most useful result,
  `docs/style.md` 1.12). The recorder writes no interrupt for a request
  whose model request has replied, so the trace's reply is the model's.

**Liveness.** `InterruptedReplies`: an interrupted request eventually
replies (`intr ~> idle`; a crash empties the slots, which counts).
`InterruptActedOn`: one at an interruption point replies `EINTR`, unless the
daemon goes down first: read from the reply ghost, whose EINTR alone
`MC_interrupt_liveness*.cfg` keep (`RecordReply <- RecordEintr`). Both under
`FairSpec`: `Spec` and `RequestFairness`, the weak fairness of each slot's
own steps (`RequestStep(p)`): a request that can step is not postponed
forever by the others. The code gives more: today one thread serves a
request to its reply before it reads the next; under coroutines the loop
resumes every ready one. `known_bugs/interrupt_ignored` (interruption
points that never see the arrival, `Sees <- SeesNothing`) violates
`InterruptActedOn`, and `known_bugs/interrupt_not_replied` (an interruption
point that stops the request without its reply, `InterruptReplies <-
InterruptNeverReplies`) `InterruptedReplies`; each override is defined in
its known bug's module. Failing first: with the arrival and the properties
but not yet `Proceeds` in `At`, `MC_interrupt.cfg` found a create
interrupted at `C_sys` that took its syscall, probe and refresh (`nsys` 3),
and `MC_interrupt_liveness.cfg` a lookup interrupted at `PD_commit` that
committed its listing and replied its answer.

**Trace validation.** The code sees an interrupt only at an interruption
point, and acts there. The recorder writes the act as the `interrupt` line
(`T_Interrupt`: the arrival and the act, two model steps with nothing
between). For a mutation interrupted before its syscall it writes the act
with the mutation's `End` (the model's `Interrupt` ends it), and, since
step 22.5, an `interrupt_arrives` line at the interruption point itself
(`T_InterruptArrives`), so that a syscall the code took there instead is a
line the model rejects: `trace_fault_interruption_point_ignored_test` (a
caller that ignores its interruption point's `EINTR`) is rejected at the
unlink's `syscall` line, and was valid before;
`trace_fault_interruption_point_ignored_population_test`, the same in a
readdir's population, at its `populate_read` line.
`trace_tests/interrupt_*.log` check the three cases on hand-written traces.

**A mechanical check, proposed.** Tie every backing call reachable from a
FUSE handler to an interruption point or to the named runs above, in the
style of the matchers under `tools/style_matchers/`. A static matcher (`clang-query`) can
say that a function calling a mutation's backing wrapper
(`MkdirAt`, `UnlinkAt`, `RenameAt`, `SetAttr`, ...) also calls
`CheckInterrupted`, which catches the code's form of
`interruption_point_removed_create`; it cannot follow calls into
`backing.cc` or check order. The complete check is dynamic, on the
harness, where every backing call already passes
`ProtocolEvents::BackingCall` (each with a name): an observer that counts,
per request, the backing calls since its last interruption point passed (a
new event, `InterruptionPointPassed`) and fails when that count exceeds the
run allowed for the call's kind (the table above, in calls of the code).
`InterruptSweepTest` is that check for the scenarios it lists; run under
every harness test, the observer would find a new backing call with no
interruption point before it in any test that reaches it. Not built in
step 22.5: it needs the production event and a classification of the 69
`BackingCall` sites.

## Spin-ups (step 25.28g)

`spinup.tla` extends `MC` with the backing disk's spindle and counts its
spin-ups, to check `docs/design.md`'s "Keep spun-down disks asleep for
metadata work" and "One spin-up per directory" and the README's promise
that cached metadata reads nothing from the backing disk. It came from
russ's question (2026-11-16): an access time a read stamps, written back
later, spins the disk up after only metadata was asked for.

| Variable | Meaning |
|---|---|
| `dev` | the disk: `"spun"` or `"idle"` |
| `spinups`, `causes` | ghosts: the spin-ups so far (at most 4) and what caused them (`"read"` by dcfs, `"content"`: a cold open or the kernel's read of F, `"barrier"`, `"writeback"`) |
| `kc` | the kernel's caches: D's inode `Di`, D's blocks `Dd`, its children's inodes `Ci`, F's inode `Fi`, F's pages `Fd` |
| `kdirty` | a write of the backing (a syscall's, or an access time) waits in the kernel's memory |
| `fresh` | relatime: the objects whose access time needs no update yet |
| `owed`, `postReads`, `lossSeen` | `RecoverySpinBound`'s: the rows the last power loss left dirty or unknown, the read spin-ups since, and whether there was one |

**Scope.** The disk (`dev`) idles by its own timer (`IdleTimeout`)
between any two steps; any I/O while it is idle is a spin-up (`spinups`,
`causes`). I/O is a read that misses the kernel's caches (`kc`:
`SlotReads` for dcfs's syscalls, `KRead` for the kernel's passthrough
read of F's pages), a barrier (a sync point's `syncfs`, `FSYNC`,
`FSYNCDIR`), or the kernel's writeback of what it holds dirty (`kdirty`,
`KWriteback`). A read stamps an access time by the mount's
`AtimeMode` (`StampsAt`, `fresh`); `KRead` under `StampsAt("F")` spends
the mutation budget (`muts < MaxMutations`), so the kernel's reads of F
stop once it is spent.

Every protocol step's backing syscall reads what `SlotReads` says (a miss
of `kc` is I/O); the periodic sync point's `syncfs`, the shutdown's and
an fsync are barriers, which ext4 sends to the disk even when nothing is
dirty (ext4's `ext4_sync_fs`, Linux v6.18). The device's own
steps are `IdleTimeout`, `Evict` (not F's inode while dcfs holds F),
`KWriteback` (the flusher, the dirtytime expiry and the journal's
commit, of anything the kernel holds dirty), `KRead` (the
protocol's `FRead`, with the mount's access-time policy, which
`AtimeMode` chooses) and `RelatimeDay`. Whether a flush wakes a disk in
standby is the disk's choice; the model counts it as a spin-up. The
protocol model lets a sync point run on any row (it then changes
nothing); here one arrives only when `DirCacheFS::SyncDue` would run it
(`SyncRuns`). The cache database is on the SSD and is never I/O of the
disk's. A power loss reboots the machine: the kernel's caches are empty
and the disk is idle.

Step 25.28f's clock, `dcfs_sync.tla`'s `KernelWriteback`, is the same
kernel event seen from F's row, but it is not this module's step:
`spinup.tla` assumes `~WritebackClock`, so the clock never runs here.
`KWriteback` runs whenever the kernel holds anything dirty (`kdirty`: any
backing write, or a stamp of D's or F's access time) and only counts its
spin-up; `KernelWriteback` runs only for F's young write or setattr
(`fm.young`) and makes F's attributes durable (`ForceKinds`). One step
for both would need the two tests reconciled; that merge is a follow-up
of step 25.28g's.

Whether a read stamps an access time is the kernel's `atime_needs_update`'s
(with `relatime_need_update`, Linux v6.18). A request dcfs serves from its
cache makes no backing syscall, so it stamps nothing on the backing (a
readlink stamps only the cache's own access time). The backing's stamps
come from the population (`iterate_dir` calls `file_accessed`; a
readlink's population through `do_readlinkat` calls `touch_atime`) and
from the kernel's reads of a file's pages through passthrough (the page
cache's `filemap_read`).

| Configuration or variant | Test | Expected | |
|---|---|---|---|
| `MC_spinup_meta.cfg` | `spinup_meta_test` | no error | `NoSpinup` under noatime, a full cache, two slots, the kernel's caches starting with any items and evicted between requests, the disk starting spun or idle; lookup, readdir, readdirplus, getattr of D and F, and the code's cache-only readlink, getxattr, listxattr and access (`CachedServe`), with sync points and the kernel's timers: `NoSpinup`, `NothingToWriteBack`. 12,800 distinct states: the view keeps each slot's last reply (`ViewReplies`). A cached request replies in one step, so two slots interleave only between requests; the periodic sync point never arrives, since nothing is dirty (`SyncRuns`; `known_bug_spinup_sync_without_due` shows what one would cost) |
| `MC_spinup_meta_reach.cfg` | `spinup_meta_reach_test` | `ColdMixUnreached` | `spinup_meta_test`'s reach witness: a protocol request's reply on one slot and a cache-only one's on the other, the disk idle and the kernel's caches empty. 2,438 distinct states |
| `MC_spinup_dir.cfg` | `spinup_dir_test` | no error | noatime, D's attributes only, a cold kernel that evicts, 2 slots: `DirSpinOnce`. 70 distinct states |
| `MC_spinup_recovery.cfg` | `spinup_recovery_test` | no error | noatime, a create and opens before a power loss, reads after it: `RecoverySpinBound`. 24,855 distinct states, 27 s |
| `known_bugs/spinup_getattr_reads_backing` | `known_bug_spinup_getattr_reads_backing_test` | `NoSpinup` | a cached getattr of D calls `statx` (`GAFrom <- GAFromAlwaysStat`) |
| `known_bugs/spinup_sync_without_due` | `known_bug_spinup_sync_without_due_test` | `NoSpinup` | a sync point runs with nothing dirty (`SyncRuns <- On`) |
| `known_bugs/spinup_readdir_repopulates` | `known_bug_spinup_readdir_repopulates_test` | `DirSpinOnce` | every readdir populates (`RDFrom <- RDFromAlwaysPopulates`): after an idle timeout and an eviction, a second spin-up |
| `known_bugs/spinup_recover_forgets_clean` | `known_bug_spinup_recover_forgets_clean_test` | `RecoverySpinBound` | the recovery forgets D's clean attributes |
| `limitations/spinup_strictatime_writeback` | `limitation_spinup_strictatime_writeback_test` | `NoWritebackSpinup` | an open and a read from the page cache stamp F's access time; its writeback spins the idle disk up |
| `limitations/spinup_relatime_writeback` | `limitation_spinup_relatime_writeback_test` | `NoWritebackSpinup` | the same under relatime (the first read after a change, or a day) |
| `limitations/spinup_noatime_open_sync` | `limitation_spinup_noatime_open_sync_test` | `NoBarrierSpinup` | under noatime, the cold open's atime-only mark, once past the dirtytime expiry, drives a sync point whose `syncfs` flushes the idle disk |
| `limitations/spinup_shutdown` | `limitation_spinup_shutdown_test` | `NoBarrierSpinup` | the clean shutdown's `syncfs` (`FinishRun`) flushes the idle disk |
| `limitations/spinup_dir_relatime` | `limitation_spinup_dir_relatime_test` | `DirSpinOnce` | under relatime the population stamps D's access time, and its writeback spins the disk up a second time |

The bound of `RecoverySpinBound`: D's row costs at most two read
spin-ups after a power loss (its inode, then its blocks and children),
F's one (its inode), for the rows the crash left dirty (the recovery
re-checks them) or unknown. It assumes the kernel's caches stay (no
eviction after the loss); the start's own reads (the root, `statvfs`)
are not modelled, and the sync point's barrier is not a read.

**The access-time design question** (russ: "maybe we should set
atime as unknown on a read instead?"). `AtimeUnknownOnRead` and
`RecoverForgetsAtimes` are model constants for the choice, not dcfs
settings. Under the other design a cold read-only open makes F's
attributes unknown and marks nothing dirty, nothing records them while F
is open, and the last release records them clean.

| Design | Test | Staleness after a power loss | Spin-ups |
|---|---|---|---|
| the code's | `spinup_choice_code_stale_test` | `FileExactStrict` violated (654 states): the open's mark is lost, the backing keeps the read's access time, the clean row is behind | |
| unknown on read | `spinup_choice_unknown_stale_test` | `FileExactStrict` violated (307): the open's unknown is lost, and the old clean row is behind | |
| the code's, forgetting | `spinup_choice_code_forget_test` (medium) | holds (139,115) | |
| unknown, forgetting | `spinup_choice_unknown_forget_test` | holds (6,097) | |
| the code's | `spinup_choice_code_meta_test` | | `NoMetaSpinup` violated (25): the mark drives a sync point's flush under noatime |
| unknown on read | `spinup_choice_unknown_meta_test` | | holds (468): open, reads, getattrs, sync points and evictions under noatime spin up only for F's contents |
| either, forgetting | `spinup_choice_code_forget_recovery_test`, `spinup_choice_unknown_forget_recovery_test` | | `RecoverySpinBound` violated (259, 200): F's first getattr after the loss reads its inode though its row was clean |

### The access-time matrix

`atime_matrix.tla` puts every access-time design in every backing mount
(russ, 2026-11-16: "Is there a way to get TLC to explore the design
options?"), and records what TLC finds. It chooses no design (russ: "I'm
interested in what TLC says about this option. I'm not endorsing it yet
though."). Its header has the kernel's behaviour it models, by symbol
(Linux v6.18). Every run is two accesses, one mutation and one
power loss.

**Scope.** One backing object X (a file or a directory: `Init`
chooses), its inode in the kernel, the backing disk, and X's row in
dcfs's cache (on the SSD: no I/O of the disk's). The k-th access is at
time k; 0 is X's atime at the start. `spinup.tla` puts the same disk
under the whole protocol; this module abstracts the protocol to X's
row. The module defines the properties and the counters under
"Properties".

Beyond the header's pins, in Linux v6.18 too: dcfs's own `O_NOATIME`
on the file it registers for passthrough does not reach the backing
file (`fuse_backing_open` keeps only the file and its credentials); an
fstat of a held file reads nothing (`generic_fillattr`); the dirtytime
expiry is `dirtytime_expire_interval`, 12 hours; `utimensat` sets
ctime and dirties the inode fully, lazytime or not (`ext4_setattr`,
`xfs_setattr_nonsize`, `btrfs_setattr`), so the next syncfs writes
it; reaching an inode by handle reads the disk unless it is cached
(`__ext4_iget`'s `iget_locked`, `xfs_iget`, `btrfs_iget_locked`).
Nothing tells dcfs when an inode was written back: statx reports no
writeback state (`cp_statx`), and only fsync and syncfs force it. So
"wait for the kernel's writeback, then read the atime" is no design:
dcfs cannot observe the moment.

`AtimeEventuallyKnown` is a state predicate that stands for a liveness
property: only an access, a getattr or dcfs's own work changes the row
or the backing's atime, so under fairness of dcfs's steps a row it
leaves unknown or behind once it has no atime work left stays so until
the application asks.

The design axes (model constants for a choice, not dcfs settings):

- the writer of the backing's atime: `kernel` (a passthrough read stamps
  it: today's code), `dcfs` (dcfs computes the atime by the mount's rules
  and applies it with `utimensat` at the sync point, but reads stay
  passthrough, so the kernel still stamps: `fuse_passthrough_open` gives
  the backing file the application's flags) or `dcfs-direct` (as `dcfs`,
  but dcfs serves reads from its own `O_NOATIME` file: nobody proposed it);
- what a read-only open records: `none`, `mark` (an atime-only dirty row)
  or `unknown`;
- its durability: `normal` or `sync` (one cache fsync before the reply);
- where the row's atime comes from after the open: `none` (a sync point's
  stat of a marked row), `fstat` (an fstat of the held file at release) or
  `computed` (the `dcfs` writers');
- after a power loss: `trust` the rows or `forget` every atime.

`Sensible` keeps 24 designs, each named
`<writer>_<record>_<durability>_<source>_<recovery>` (the `dcfs` writers
as `dcfs[_direct]_<durability>`). Today's code is
`kernel_mark_normal_fstat_trust`, with one difference: the matrix records
a mark only when the mount's rules let the read stamp, where the code
marks every cold read-only open, noatime too
(`limitation_spinup_noatime_open_sync_test`). The 15 environment cells:
noatime, relatime and strictatime on ext4, xfs and btrfs, and relatime and
strictatime with lazytime. A cell's fine environment (a file or a
directory, `FS_NOATIME_FL`, nodiratime, relatime's freshness) is chosen in
`Init`, so each run covers all of it.

The properties, by letter: C `CleanNotBehind`, S `CrashSafe`, O
`NoAtimeOnlySpinup`, E `NoAtimeSpinupBeforeExpiry`, K
`AtimeEventuallyKnown`, B `BackingAgrees`, F `KernelFlagsKept`, W
`NoBackwardAtime` (the module's header defines each). The counters are the
worst case of cache fsyncs, spin-ups and sync periods waited, all for
atimes (held fds were 1 everywhere). A counter saturates at 6 (`SatMax`):
`>=6` marks one that reached it, at least 6 and not counted further, and a
difference against it is a lower bound (`>=+2` is at least two more).
`atime_<design>_<cell>_test` checks that TLC prints exactly the
violations, counters and final states line (states generated, distinct
states found) that `atime_results.bzl` records, and each reach line it
records (360 runs, 832 to 858,009 distinct states, the largest
`atime_kernel_mark_normal_none_forget_relatime_ext4_lazy`; the message of
the commit that added the matrix gives 856,839, that run's count before a
listing stamped a directory's atime).

`//tools:atime_results` writes `atime_results.bzl` from a survey's logs:
set `survey = True` in `BUILD.bazel`'s `atime_matrix` call, run its tests
with their output shown, pass the logs to the tool and set `survey` back
(`atime_matrix.bzl`'s docstring has the commands). Its tests run in a
guest ([tests-in-qemu](../docs/rules/style/tests-in-qemu.md)):
`//tools:atime_survey_test` tests the reader and writer and
`//tools:atime_results_main_test` the command's exit codes.

**Per cell.** A design's results and counters agree in every cell of
one column, so the 15 cells fold into three: noatime (on each filesystem),
and relatime or strictatime, with or without lazytime, on ext4 and on xfs
or btrfs. The violated properties, then (fsyncs, spin-ups, waits):

| Design | noatime | stamping, ext4 | stamping, xfs or btrfs |
|---|---|---|---|
| `dcfs_direct_normal` | none (0,0,0) | OF (4,2,2) | OF (4,2,2) |
| `dcfs_direct_sync` | none (0,0,0) | OF (>=6,2,2) | OF (>=6,2,2) |
| `dcfs_normal` | none (0,0,0) | CSOEKBFW (4,4,2) | CSOEKBFW (4,4,2) |
| `dcfs_sync` | none (0,0,0) | CSOEKBFW (>=6,4,2) | CSOEKBFW (>=6,4,2) |
| `kernel_mark_normal_fstat_forget` | OEKB (0,1,0) | OEKBF (>=6,>=6,2) | OEKBF (>=6,3,2) |
| `kernel_mark_normal_fstat_trust` (the code's) | none (0,0,0) | CSOEKBF (>=6,>=6,2) | CSOEKBF (>=6,2,2) |
| `kernel_mark_normal_none_forget` | OEKB (0,1,0) | OEKBF (>=6,>=6,2) | OEKBF (>=6,5,2) |
| `kernel_mark_normal_none_trust` | none (0,0,0) | CSOEKBF (>=6,>=6,2) | CSOEKBF (>=6,4,2) |
| `kernel_mark_sync_fstat_forget` | OEKB (0,1,0) | OEKBF (>=6,>=6,2) | OEKBF (>=6,3,2) |
| `kernel_mark_sync_fstat_trust` | none (0,0,0) | OEBF (>=6,>=6,2) | OEBF (>=6,2,2) |
| `kernel_mark_sync_none_forget` | OEKB (0,1,0) | OEKBF (>=6,>=6,2) | OEKBF (>=6,5,2) |
| `kernel_mark_sync_none_trust` | none (0,0,0) | OEBF (>=6,>=6,2) | OEBF (>=6,4,2) |
| `kernel_none_normal_fstat_forget` | OEKB (0,1,0) | OEKBF (0,3,0) | OEKBF (0,3,0) |
| `kernel_none_normal_fstat_trust` | none (0,0,0) | CSOEKBF (0,2,0) | CSOEKBF (0,2,0) |
| `kernel_none_normal_none_forget` | OEKB (0,1,0) | COEKBF (0,3,0) | COEKBF (0,3,0) |
| `kernel_none_normal_none_trust` | none (0,0,0) | CSOEKBF (0,2,0) | CSOEKBF (0,2,0) |
| `kernel_unknown_normal_fstat_forget` | OEKB (0,1,0) | OEKBF (0,3,0) | OEKBF (0,3,0) |
| `kernel_unknown_normal_fstat_trust` | none (0,0,0) | CSOEKBF (0,3,0) | CSOEKBF (0,3,0) |
| `kernel_unknown_normal_none_forget` | OEKB (0,1,0) | OEKBF (0,5,0) | OEKBF (0,5,0) |
| `kernel_unknown_normal_none_trust` | none (0,0,0) | CSOEKBF (0,5,0) | CSOEKBF (0,5,0) |
| `kernel_unknown_sync_fstat_forget` | OEKB (0,1,0) | OEKBF (2,3,0) | OEKBF (2,3,0) |
| `kernel_unknown_sync_fstat_trust` | none (0,0,0) | OEKBF (2,3,0) | OEKBF (2,3,0) |
| `kernel_unknown_sync_none_forget` | OEKB (0,1,0) | OEKBF (2,5,0) | OEKBF (2,5,0) |
| `kernel_unknown_sync_none_trust` | none (0,0,0) | OEKBF (2,5,0) | OEKBF (2,5,0) |

The cheapest design in each cell, by fewest violations and then the
lowest counters (a capped counter is above any count under 6, and no
choice below rests on comparing two capped ones):

- noatime: 14 designs tie, with no violation and no cost: every design
  that trusts its rows, and the four `dcfs` ones. Every `forget` design
  violates OEKB, at one spin-up for an atime.
- every stamping cell: `dcfs_direct_normal` alone, OF (4,2,2). No design
  passes all eight there. O needs no spin-up for atimes, and a stamped
  atime must reach the disk some time; F needs dcfs to read
  `FS_NOATIME_FL`, which no design does, so the `dcfs` writers stamp
  where the kernel would not. `dcfs_direct_sync` passes the same six for
  at least two more fsyncs. The designs at the lowest counters
  (`kernel_none_normal_*_trust`, (0,2,0)) violate CSOEKBF.

**Per design.** No design passes every property in every cell. The
gap is the design's extra violations and counters beside the cell's best
(noatime: none at (0,0,0); stamping: `dcfs_direct_normal`'s OF at
(4,2,2)); its worst counters are each counter's largest over its cells,
a `>=6` there a lower bound as in the cells.

| Design | Passes everywhere | Worst | Gap, noatime | Gap, stamping ext4 | Gap, stamping xfs or btrfs |
|---|---|---|---|---|---|
| `dcfs_direct_normal` | all but OF | (4,2,2) | none | none | none |
| `dcfs_direct_sync` | all but OF | (>=6,2,2) | none | >=+2 fsyncs | >=+2 fsyncs |
| `dcfs_normal` | no | (4,4,2) | none | +CSEKBW, +2 spin-ups | +CSEKBW, +2 spin-ups |
| `dcfs_sync` | no | (>=6,4,2) | none | +CSEKBW, (>=+2,+2,0) | +CSEKBW, (>=+2,+2,0) |
| `kernel_mark_normal_fstat_forget` | no | (>=6,>=6,2) | +OEKB, +1 spin-up | +EKB, (>=+2,>=+4,0) | +EKB, (>=+2,+1,0) |
| `kernel_mark_normal_fstat_trust` | no | (>=6,>=6,2) | none | +CSEKB, (>=+2,>=+4,0) | +CSEKB, >=+2 fsyncs |
| `kernel_mark_normal_none_forget` | no | (>=6,>=6,2) | +OEKB, +1 spin-up | +EKB, (>=+2,>=+4,0) | +EKB, (>=+2,+3,0) |
| `kernel_mark_normal_none_trust` | no | (>=6,>=6,2) | none | +CSEKB, (>=+2,>=+4,0) | +CSEKB, (>=+2,+2,0) |
| `kernel_mark_sync_fstat_forget` | no | (>=6,>=6,2) | +OEKB, +1 spin-up | +EKB, (>=+2,>=+4,0) | +EKB, (>=+2,+1,0) |
| `kernel_mark_sync_fstat_trust` | no | (>=6,>=6,2) | none | +EB, (>=+2,>=+4,0) | +EB, >=+2 fsyncs |
| `kernel_mark_sync_none_forget` | no | (>=6,>=6,2) | +OEKB, +1 spin-up | +EKB, (>=+2,>=+4,0) | +EKB, (>=+2,+3,0) |
| `kernel_mark_sync_none_trust` | no | (>=6,>=6,2) | none | +EB, (>=+2,>=+4,0) | +EB, (>=+2,+2,0) |
| `kernel_none_normal_fstat_forget` | no | (0,3,0) | +OEKB, +1 spin-up | +EKB, (-4,+1,-2) | +EKB, (-4,+1,-2) |
| `kernel_none_normal_fstat_trust` | no | (0,2,0) | none | +CSEKB, (-4,0,-2) | +CSEKB, (-4,0,-2) |
| `kernel_none_normal_none_forget` | no | (0,3,0) | +OEKB, +1 spin-up | +CEKB, (-4,+1,-2) | +CEKB, (-4,+1,-2) |
| `kernel_none_normal_none_trust` | no | (0,2,0) | none | +CSEKB, (-4,0,-2) | +CSEKB, (-4,0,-2) |
| `kernel_unknown_normal_fstat_forget` | no | (0,3,0) | +OEKB, +1 spin-up | +EKB, (-4,+1,-2) | +EKB, (-4,+1,-2) |
| `kernel_unknown_normal_fstat_trust` | no | (0,3,0) | none | +CSEKB, (-4,+1,-2) | +CSEKB, (-4,+1,-2) |
| `kernel_unknown_normal_none_forget` | no | (0,5,0) | +OEKB, +1 spin-up | +EKB, (-4,+3,-2) | +EKB, (-4,+3,-2) |
| `kernel_unknown_normal_none_trust` | no | (0,5,0) | none | +CSEKB, (-4,+3,-2) | +CSEKB, (-4,+3,-2) |
| `kernel_unknown_sync_fstat_forget` | no | (2,3,0) | +OEKB, +1 spin-up | +EKB, (-2,+1,-2) | +EKB, (-2,+1,-2) |
| `kernel_unknown_sync_fstat_trust` | no | (2,3,0) | none | +EKB, (-2,+1,-2) | +EKB, (-2,+1,-2) |
| `kernel_unknown_sync_none_forget` | no | (2,5,0) | +OEKB, +1 spin-up | +EKB, (-2,+3,-2) | +EKB, (-2,+3,-2) |
| `kernel_unknown_sync_none_trust` | no | (2,5,0) | none | +EKB, (-2,+3,-2) | +EKB, (-2,+3,-2) |

The "close enough" single algorithm: `dcfs_direct_normal`, the best in
every cell (no gap anywhere). It costs passthrough for reads of files,
which dcfs would serve itself. Of the proposals, the `dcfs` writer fails
every property where the mount stamps: the kernel still stamps through
passthrough, and its sync point can move the atime back (W).

**The policy** (`AtimePolicy`): the code's design under noatime,
`dcfs_direct_normal` elsewhere, switched when dcfs notices a remount.
`atime_policy_from_noatime_{ext4,xfs}_test` start under noatime,
`atime_policy_from_strictatime_{ext4,xfs}_test` under strictatime, and
the mount is remounted once to any other options. Checking the switch
costs 57,653 and 69,506 distinct states, 8 to 16 times one design's run
(`dcfs_direct_normal`: 4,272 to 7,144). It adds violations that neither
design has alone in its cell: C, S, K and B, and E from noatime. Each
run's violations, and its trace:

- from noatime (C, S, O, E, K, B, F): between the remount and dcfs's
  noticing, a read stamps the backing while dcfs, still under the noatime
  design, records nothing; the kernel writes the stamp back, and after a
  power loss the clean row is behind;
- from strictatime (C, S, O, K, B, F): `dcfs-direct` has a computed atime
  pending; after the remount to noatime the code's design records the
  backing's older atime at the release, and the sync point (or the
  recovery) then applies the pending one: the row is behind. A switch
  must apply or carry the old design's pending atimes.

**The sync point's phase** against the kernel's writeback (in the same
quarter of the period, one quarter later, or three: just before the next
writeback) changes nothing, for either `dcfs` writer under
strictatime on ext4 (`atime_phase_*_test`, 17,088 distinct states for
`dcfs_direct_normal`, 33,984 for `dcfs_normal`, each also printing that a
pending atime was applied at its phase): the sync point issues its own
`syncfs`, so it never waits for the kernel's writeback.

**Combinations nobody proposed.** No combination passes every cell. Under
noatime, all 14 that pass include ones nobody proposed (a `none` record,
a `sync` mark). Where the mount stamps:

- `dcfs-direct`, at either durability, is the only writer that passes C,
  S, E, K, B and W.
- `kernel_mark_sync_*_trust` (the code's mark, made durable before the
  open replies) is the kernel writer with the fewest violations, OEBF:
  it passes C, S, K and W, at counters (>=6,>=6,2) on ext4, both
  capped.

Forgetting after a power loss (as `MC_spinup_choice_*_forget.cfg` does
in `spinup.tla`) changes the kernel writers' results both ways. At
normal durability it clears C and S
(`kernel_none_normal_none_forget` clears only S). With a `mark` made
`sync` it adds K. Under noatime it adds OEKB and a spin-up.

`atime_matrix_dir_touch_test` is the witness that dcfs's own stamp of a
listed directory's cached atime (`DirCacheFS::StampAtime`) is reached: it
expects `DirAtimeUnstamped` violated (69 distinct states).

Each property has a known bug: a hook the designs leave `TRUE`, replaced by
`Off`, in a design and a cell where the property holds.

| Test (`known_bug_atime_matrix_..._test`) | Hook | Design, cell | Violated | States |
|---|---|---|---|---|
| `sync_not_durable` | `SyncDurable`: the sync point does not make the rows durable | `dcfs_direct_normal`, strictatime ext4 | `CrashSafe` | 317 |
| `sync_not_durable_backward` | the same | the same | `NoBackwardAtime` | 2,152 |
| `pending_without_row` | `RecordsRow`: a pending atime without its row | the same | `CleanNotBehind` | 111 |
| `sync_drops_pending` | `SyncApplies`: the sync point drops the pending atime | the same | `BackingAgrees` | 504 |
| `sync_clears_held_mark` | `SyncKeepsHeldMark`: the sync point clears a held file's mark (as `known_bugs/atime_sync_clears_held.tla`) | `kernel_mark_sync_none_trust`, strictatime ext4 | `AtimeEventuallyKnown` | 711 |
| `direct_without_onoatime` | `DirectNoatime`: dcfs's own read file lacks `O_NOATIME` | `dcfs_direct_normal`, strictatime ext4 | `NoAtimeSpinupBeforeExpiry` | 120 |
| `ignores_noatime` | `HonoursNoatime`: dcfs stamps under noatime | `dcfs_direct_normal`, noatime ext4 | `NoAtimeOnlySpinup` | 332 |
| `ignores_noatime_flag` | the same | the same | `KernelFlagsKept` | 51 |

No trace spec covers `spinup.tla`: the device and the kernel's caches are
not dcfs's, and dcfs emits no event for them
(`tools/repo_shape_models.txt`, `dcfs_spinup`).

## Mechanical checks of the model

`formal/spec_check/` holds checks of the model itself, as Bazel tests on the
host (step 12.27, items 1 to 3). They read what the pinned SANY (the parser in
`tla2tools.jar`) and TLC's own configuration reader make of the modules and
the `.cfg` files, through `//third_party/tlaplus:sany_dump`: SANY's XML export
of the semantic tree, never the TLA+ text. Every TLC run of this package
(`//formal:tlc_runs_query`: spec, configuration and the other modules of each
`tlc_test`) is checked by `//formal/spec_check:spec_check_test` (about 2
minutes; trace validation's runs are not in it). A finding names the file, the
line and the name at fault:

- **constants**: every `CONSTANT` the root module declares, or a module it
  extends declares, is assigned (`=`) or replaced (`<-`) by the configuration.
  (Step 22.5's configurations lacked `LongNames`; CI run 39138000104.)
- **frame**: every action of the next-state relation (the `Next` of the
  configuration's `NEXT`, or the `[A]_v` of its `SPECIFICATION`) primes or
  lists in `UNCHANGED` every variable, on every branch of its disjunctions,
  `IF`s and `CASE`s, with its operators expanded and the configuration's
  `<-` replacements applied (to `NEXT`, `SPECIFICATION`, `UNCHANGED`
  operands and temporal definitions too). A step a configuration replaces by
  `FALSE` (`NoCacheDurable`) is never taken, so it needs no frame; but
  `FALSE` as a value (`b' = FALSE`, a member of a set, a conjunct inside a
  value) is no step and covers nothing.
- **properties**: every name a configuration uses is defined (and an
  `INVARIANT` takes no arguments), and every invariant and temporal property
  defined is named by some configuration of its module. A definition counts
  as one if it takes no arguments, is a state predicate or a temporal formula
  (SANY's level 1 or 3), is not a tuple, set or record, and no definition
  reachable from a configuration's entries (with its `<-` applied) uses it. A
  name is matched to the module that defines it, so an instantiated module's
  `Inv` is not checked by a configuration naming the root's.

What a check cannot read is a finding that names it, never a pass: a module
SANY rejects, a configuration TLC's reader rejects (a keyword it does not
know), a recursive operator in an action, an action passed as an argument.
`//formal/spec_check:spec_check_self_check_test` runs the checks over the
committed known-bad and known-good modules in `spec_check/testdata/`.

## Changing the model

A change to the write-through protocol (mutation phases, fills and their
guards, completeness, the dirty set, sync points, recovery) updates this
model in the same change (AGENTS.md). In practice:

- Change the step (or add one) in `dcfs.tla` that stands for the code you
  changed; keep its comment naming the dcfs function.
- Run `bazel test //formal/...`. If a property fails, read the
  counterexample: either the code change is wrong, or the model needs
  more care.
- Each action stands for a bounded amount of backing work (a constant
  number of backing syscalls, independent of directory size or file size);
  an action that stands for a loop in the code is split, or the gap is
  recorded as a finding. The abstraction map (step 12.21) checks this.
- Working memory is bounded too (`docs/design.md`, "Bounded memory"): a
  ghost variable counts the items a request has buffered, and an
  invariant like `InterruptBound` (22.5) holds it below a constant
  independent of directory size, so an action that gathers an unbounded
  collection fails it.
- A new request kind: add it to `AllKinds`, an `Arrive` branch for its
  first step, one action per later step (listed in `Next` and in the
  action table above), and, if it mutates, its names in `MutatedNames`.
  Every step that replies calls `Reply(p, v)` with what the code replies
  (step 12.7b), and the request's queries go in `BAns`, so that
  `ReplyObservable` can check the reply.
- A bug fixed in the code that the model can express: add a `Bug*`
  constant that puts it back, and a `known_bugs/` variant whose test
  expects the counterexample.
- A non-guarantee, pinned: an outcome dcfs deliberately does not rule out
  because the backing filesystem does not (dcfs is no stronger than the
  backing there; step 25.28b, for what an fsync leaves possible under a
  regime). Put it in as a configuration whose invariant says that outcome
  never happens, in `no_stronger/`, named to read so
  (`no_stronger_than_ext4_fsync_file_loses_entry_test`), with a test that
  expects TLC's counterexample. It is the converse of `CrashRefines`:
  that one says dcfs allows no outcome the backing does not; this one
  says dcfs allows this outcome the backing allows, so that a barrier,
  sync or ordering added later, which would hide the loss and cost a
  syscall per request, fails the test, and the decision not to have it
  is revisited rather than undone by accident. Pair it with the
  configuration of what the same operation does guarantee (its comment
  and the BUILD rule name the pair), so that the two together state
  exactly what the operation gives.
- Trace validation checks the code against the model: a changed step
  needs its protocol event (`dcfs/protocol_events.h`) at the place the
  model's step now stands for, `Trace.tla`'s action for it, and the event
  table in [Trace validation](#trace-validation) updated. Run
  `bazel test //dcfs:dir_cache_fs_trace_test //dcfs:trace_fault_*` (every
  `trace_fault_*_test`)
  and the `//test/qemu:trace_*_test` targets.
- A change to what dcfs reuses across a change of the backing state (the
  shared backing fd and its access mode, the write fd, the GETFLAGS
  re-check, what the kernel's permission check reads, a cached answer a
  backing change could invalidate) updates `reval.tla` instead, with its
  `FileOpened`/`FileReleased` events and `RevalTrace.tla` (see
  [The revalidation model](#the-revalidation-model)).
- A change to what dcfs keeps for a nodeid and when it goes (lookup
  counting, FORGET and FORGET_MULTI, removed records, the written-file set
  and its held descriptors, row retirement, DESTROY, the start's sweep of
  unnamed rows) updates `lifetime.tla`, with its `LifetimeChanged` events
  and `LifetimeTrace.tla` (see [The lifetime model](#the-lifetime-model)).
- A change to when a sync point runs, or to what makes the cache's commits
  durable (the durable points, the kSync commits), updates
  `durability.tla` too (see [The durability model](#the-durability-model)).
- A change to what dcfs tells the kernel's caches (an entry's or the
  attributes' timeout, an invalidation, what a reply carries) or to a
  kernel step that changes a name or attributes updates `kcache.tla` (see
  [The kernel cache model](#the-kernel-cache-model)).
- A change to which locks a daemon holds, the order a shutdown lets go of
  them, the files in `/run/dcfs` (the lock files whose flock the umount
  helper waits for), what the helper waits on, or what a start checks before
  it serves updates `instance.tla` (see
  [The instance model](#the-instance-model)).
- A stateful or concurrent component of the repository is a row of
  `tools/repo_shape_models.txt`; the rule is
  `docs/rules/process/formal-model-everything.md`.
- Every table or column that mirrors the backing filesystem (a row, a
  dentry, a mark, a completeness flag) has its row lifecycle in the
  model, not only its contents: where the code creates and deletes it,
  the model creates and deletes it in the same steps, and those steps'
  commits are under the crash prefixes (`dbOpts`) like any other write.
  23.11's ghost row is why: the model had F's attributes but not F's
  row, so a fill that inserted the row clean before phase 3 was not a
  state it could reach. 12.13's mutation sweep says whether the
  invariants about such a row bite.
- Keep every action reachable: run TLC with `-coverage 1` and check that
  no action reports 0, except `UnlinkFailed`, which reports 0 in every
  configuration, and `RenameFailed` and `RenameFailed2`, which report 0
  in every configuration but the rename ones (P6-S1: there a rename's
  syscall fails with `EEXIST` for `RENAME_NOREPLACE`, with `ENOENT` for
  an exchange whose destination is gone, or with `EREFUSED`).
  `small_coverage_test`, `nolock_small_coverage_test` and
  `rename_nolock_coverage_test` check it for their configurations against
  `coverage/`; a new action shows up in
  their log, and goes into the report when it is regenerated.
  Nothing in the model can remove a name between a rename's or an
  unlink's resolve and its syscall any more: under the kernel lock nothing
  runs there, and without it the phase-1 verification (`R1`, `U1`) refuses
  to begin while another mutation of D is in flight or has run since the
  resolve, and the model has no out-of-band changes. They stay because the
  code's failure paths do (an out-of-band change can still make the
  syscall fail). `MC_nolock.cfg` reaches a failed phase-1 verification
  and its wait (`UnlinkWait`, `RenameWait`: the request resolves again).

## The revalidation model

`reval.tla` is a second, separate model for one class of bug: dcfs reuses
something it holds across a change of the backing filesystem's state that
should have invalidated it. Phase 23 found two: a writable open reused a
read-write shared backing descriptor opened before `chattr +i` (the open
was granted and wrote), and `chattr +F` through dcfs made a directory
case-insensitive under dcfs's byte-keyed cached entries
(`docs/plan/audits/review-2026-10-07-phase23.md`, M1; L-b in step 23.7).
The invariant: nothing dcfs holds grants more than the backing filesystem
would grant at the moment of use, except where POSIX grandfathers it (an
open descriptor keeps the rights it was opened with).

How it relates to `dcfs.tla`: it shares no module and no state. `dcfs.tla`
is one directory's cached records under the write-through protocol, with
interleaving and crashes; it has no files, no descriptors and no
permission state, and its backing directory changes only through dcfs.
`reval.tla` has no crashes and no interleaving (each request is one step,
at its effect point: a request concurrent with another may be ordered
before or after it, as on a local filesystem), and instead has what the
other leaves out: one file F with its permission state, dcfs's shared
backing fd, write fd and open handles of it, dcfs's cached mode and the
kernel's cached attributes, and one directory D whose lookups can become
case-insensitive. The two never need each other's state: what
`dcfs.tla` checks (that a cached record is unknown or right) is
`reval.tla`'s starting assumption (`Init`: whatever is cached is right).

```sh
bazel test //formal:reval_test //formal:reval_oob_test //formal:reval_liveness_test
bazel test //formal:known_bug_reval_no_recheck_test    # and the other known_bug_reval_*
bazel test //formal:limitation_out_of_band_mode_test   # and the other limitation_*
bazel test //formal:trace_reval_chattr_through_dcfs_test  # and the other trace_reval_*
```

By hand, as above, with `MCreval` (or a variant module) instead of `MC`:
`-config MC_reval.cfg MCreval`.

### What is in it

| Variable | Meaning | In dcfs |
|---|---|---|
| `bF` | F's permission state on the backing filesystem: `w` (its mode bits and ACL let the caller write), `imm`, `app` (`FS_IMMUTABLE_FL`, `FS_APPEND_FL`) | the backing file |
| `cF` | dcfs's cached attributes of F: `valid`, and `w` | `inodes.attrs_valid`, the cached mode and owner |
| `kAttr` | the kernel's cached attributes of F (model-only: no event observes them) | the FUSE inode's attributes, kept until dropped (`kKernelCacheTimeout` is infinite) |
| `sfd` | F's shared backing fd: none, `"rw"` (opened `O_RDWR`) or `"ro"`; `chg` is only for `BugRecheckOnlyIfChanged` | `DirCacheFS::BackingFile::fd`, `writable` |
| `wfd` | the write fd beside a read-only shared fd: none, `"plain"`, `"append"` | `BackingFile::write_fd`, `write_fd_appends` |
| `hs` | dcfs's open handles of F: mode (`"r"`, `"w"`, `"wa"`: with `O_APPEND`), and whether the backing filesystem's flags (`fl`) and mode (`ml`) allowed it when it was granted | `open_files_` |
| `lastOpen`, `writeErr` | history: the last OPEN's outcome (who refused it, if anyone, and what the backing filesystem would have said at that moment), and whether a write through dcfs went wrong | (checking only) |
| `bD`, `cD` | D on the backing filesystem (its casefold flag, the names stored in it: `"a"` and `"A"`, which casefold makes one), and dcfs's cached answer for each name (a complete listing records the names it did not list as absent) | the backing directory; `dentries`, `children_complete` |
| `changes` | changes of the backing state so far (the bound) | (checking only) |

| Action | What it does | dcfs |
|---|---|---|
| `Open(h, m)` | The kernel's `default_permissions` check (its cached attributes, or a GETATTR that dcfs answers from its cache or a fresh statx); then a fresh shared fd (`O_RDWR` as root, `O_RDONLY` if the flags refuse it), or the existing one: if read-write, the GETFLAGS re-check (EPERM on immutable, or append-only without `O_APPEND`); if read-only, a reopen with the open's mode, which becomes the write fd (the first writer's, replaced only by one without `O_APPEND`). A writable open marks F's attributes unknown | `DirCacheFS::Open`, `MakeBackingFile`, `BeginWriting` |
| `Release(h)` | The last writable release records F's attributes from the fd and drops the write fd; the last release closes the shared fd | `DirCacheFS::Release`, `EndWriting`, `RecordWrittenAttrs` |
| `Write(h)` | dcfs writes for an open through `WriteFd()` (EBADF with none; an appending one for an open without `O_APPEND` writes at the end) | `Write` (fallback), `Fallocate`, `CopyFileRange` |
| `Getattr` | A GETATTR when the kernel has nothing cached | `Getattr`, `FreshAttr` |
| `Chmod(v)` | A chmod through dcfs (refused by the backing filesystem on an immutable or append-only file); the reply goes into the kernel's cache | `Setattr` |
| `SetFlags(imm, app)` | `FS_IOC_SETFLAGS` of F through dcfs | `Ioctl` |
| `Expire`, `EvictF`, `EvictD(x)` | The kernel drops F's attributes (an eviction; no timeout ends, and nothing makes it happen: `Spec` has no fairness); dcfs forgets F's attributes or a name's answer | `InvalidateInode` |
| `DirStep(x)`, `ListD` | A lookup of an unknown name (a probe), a create or unlink through dcfs, a complete listing | `ResolveName`, `CreateChild`, `RemoveChild`, `PopulateDirectory` |
| `DirChange(v)` | `FS_IOC_SETFLAGS` of D changing `FS_CASEFOLD_FL`: refused by dcfs (EOPNOTSUPP), so it happens only with `BugCasefoldPassedThrough` | `Ioctl` (step 23.7) |
| `OutOfBandChange` | If `OutOfBand`: any change of F's mode and flags, or `chattr +F`/`-F` of an empty D, behind dcfs's back | |

| Property | Kind | Says |
|---|---|---|
| `OpenExact` | invariant | A dcfs OPEN succeeds exactly when the backing filesystem would let the caller open F in that mode at that moment |
| `OpenFlagsExact` | invariant | Once past the kernel's check, an open is granted exactly when F's flags allow it (what a shared fd could otherwise grant past) |
| `OpenModeExact`, `OpenModeNeverGrantsMore` | invariant | The kernel's check, which reads cached attributes, refuses exactly when F's mode does; never grants what the mode refuses |
| `HeldFlagsLegit`, `HeldModeLegit` | invariant | Every writable open dcfs holds was allowed when it was granted |
| `WriteFdHeld`, `WriteFdKeepsOffsets`, `WritesUseAWritableFd` | invariant | With a writable open, dcfs has a descriptor that can carry its writes, one that does not append if some writable open does not; every write went through one |
| `WriteFdOnlyBesideWriters` | invariant | The write fd exists only beside writable opens over a read-only shared fd (it goes with the last writable release) |
| `DirCacheNeverWrong` | invariant | A cached answer for a name of D agrees with a lookup on the backing directory |
| `CachedModeCurrent`, `KernelModeCurrent` | invariant | dcfs's and the kernel's cached mode agree with F's |
| `NothingGrantsMore` | invariant | `OpenExact`, `HeldFlagsLegit`, `HeldModeLegit`, `WritesUseAWritableFd` and `DirCacheNeverWrong`: the phase's invariant |
| `CachedDecisionsConverge` | temporal | Once the changes stop, the kernel's permission decision and every cached answer agree with the backing filesystem from some point on |

Only write permission is modelled: read and execute go through the same
check of the same cached mode, so they would add states and no new way to
go wrong.

`OutOfBand` is a constant. dcfs requires exclusive access
(`docs/design.md`, "Assumptions"), so the real configuration has it
FALSE; with it TRUE, the model says what breaks without that rule. The
flags part does not break (`MC_reval_oob.cfg`): the GETFLAGS re-check and
the reopen ask the backing file, so they see a `chattr` made by anyone.
The mode part and D's cached answers do (`limitations/`).

### Configurations

Distinct states from TLC's report (run of 2026-10-07 on russ's machine, 2
workers; a violating run's count varies a little with the workers'
order). `MCreval.tla` adds the symmetry of the handles, for safety
checking only.

| Configuration | Test (tier) | Checks | States | Time |
|---|---|---|---|---|
| `MC_reval.cfg` | `reval_test` (medium) | 2 handles, 3 changes, through dcfs only; every invariant | 69,104 | ~15 s |
| `MC_reval_oob.cfg` | `reval_oob_test` (medium) | as above with `OutOfBand`; the flags part: `OpenFlagsExact`, `HeldFlagsLegit`, `WriteFd*`, `WritesUseAWritableFd` | 442,736 | ~45-70 s |
| `MC_reval_liveness.cfg` | `reval_liveness_test` (medium) | 2 changes, no symmetry; `CachedDecisionsConverge` and `NothingGrantsMore`. A smoke check: without `OutOfBand` the safety invariants already force the property in every state, so it holds trivially here; its content is `limitations/out_of_band_stale` | 67,632 | ~20 s |
| `known_bugs/reval_recheck_if_changed_exclusive.cfg` | `reval_recheck_if_changed_exclusive_test` (medium) | `BugRecheckOnlyIfChanged` without `OutOfBand`: no violation | 69,104 | ~15 s |

Coverage (`-coverage 1` on `MC_reval.cfg`): every action fires. `Write`,
`Getattr`, `LookupD` and `ListD` add no distinct state there (a write
changes nothing when it succeeds, and the others reach states `Init`
already has); `DirChange` and `OutOfBandChange` are disabled (they need a
bug constant or `OutOfBand`).

### Known bugs and limitations

Each is a test that passes only if TLC reports the expected violation
(small tier, a few seconds each).

| Variant | Bug | Expected | The counterexample |
|---|---|---|---|
| `known_bugs/reval_no_recheck` | a writable open sharing a read-write fd took the fd's mode (before step 23.7; review L-b) | `OpenFlagsExact` | open `O_WRONLY` (shared fd `O_RDWR`); `chattr +i` through dcfs; open `O_WRONLY` granted |
| `known_bugs/reval_recheck_if_changed` | the declined fix: re-check only after a flag change through dcfs; with `OutOfBand` | `OpenFlagsExact` | open `O_WRONLY`; `chattr +a` (and `chmod a-w`) behind dcfs's back; open `O_WRONLY` granted |
| `known_bugs/reval_casefold_passed_through` | `SETFLAGS` changing `FS_CASEFOLD_FL` forwarded (review M1) | `DirCacheNeverWrong` | `a` cached absent; `chattr +F` of the empty D; create `A`; `a` still absent while the backing finds `A` |
| `known_bugs/reval_no_write_fd` | no write fd beside a read-only shared fd (review L1) | `WriteFdHeld` | open `O_WRONLY \| O_APPEND` of an append-only file: the shared fd falls back to `O_RDONLY`, the open is allowed, nothing can carry its writes |
| `known_bugs/reval_write_fd_last_writer` | each writable open replaced the write fd (review L-a) | `WriteFdKeepsOffsets` | a read-only shared fd; open `O_WRONLY` (write fd plain); open `O_WRONLY \| O_APPEND`: the write fd appends, for both |
| `known_bugs/reval_write_fd_never_dropped` | not historical: the write fd kept past the last writable release (before `WriteFdOnlyBesideWriters`, such a model passed every configuration; only trace validation caught it) | `WriteFdOnlyBesideWriters` | a read-only shared fd; open `O_WRONLY` (a write fd); release it with the read-only open still there: the write fd stays |
| `limitations/out_of_band_mode` | `OutOfBand`: a chmod behind dcfs's back | `OpenModeNeverGrantsMore` | the kernel has F's attributes cached (writable); `chmod a-w` on the backing file; open `O_WRONLY` granted (dcfs's own cached mode does the same once the kernel asks it, and dcfs opens as root) |
| `limitations/out_of_band_casefold` | `OutOfBand`: `chattr +F` behind dcfs's back | `DirCacheNeverWrong` | as the casefold bug, with the flag set directly on the backing directory |
| `limitations/out_of_band_stale` | `OutOfBand`: nothing revalidates a cached record | `CachedDecisionsConverge` (liveness) | a change behind dcfs's back, after which nothing has to happen that invalidates the stale cached mode |

### Trace validation of files

`RevalTrace.tla` validates one file's trace against `reval.tla`, as
`Trace.tla` does a directory's against `dcfs.tla` (same validator, same
depth rule). The recorder writes files' traces only when made with `files`
(the forged-request harness's `StartTrace()` does; the guests' recorder
does not yet), on lines `DCFS-REVAL <trace> <file> <json>`. A file's trace
begins at an open that finds no shared backing fd (the model's `Init` has
none), or at a create; a file first seen shared is not traced. A create's
open is mapped to `OpenF` although the kernel checks a creating open
against the parent directory, not the file's mode; harmless, since a
trace leaves `bF.w` free.

| Line | From | Model step (`RevalTrace.tla`) |
|---|---|---|
| `open` (`mode`, `shared`, `errno`, `fd`) | `FileOpened` | `T_Open`: `OpenF` of some closed handle; `shared` must be whether the model has a shared fd, errno 0 must be a grant and EPERM a refusal by the re-check or the reopen (the kernel's own EACCES never reaches dcfs); any other errno is a `failed` cut |
| `release` (`writable`, `fd`) | `FileReleased` | `T_Release`: `ReleaseF` of an open handle that may write iff `writable` (dcfs's own record of the open: a RELEASE's flags are not the open's) |
| `setflags` (`errno`, `imm`, `app`) | `RequestEnd` of an IOCTL `FS_IOC_SETFLAGS` (its argument: `Request::ioctl_arg`), or `FS_IOC_FSSETXATTR` (values free) | `T_SetFlags`: `SetFlagsF`, or `FailedAttrChangeF` if it failed |
| `getflags` | `RequestEnd` of an IOCTL `FS_IOC_GETFLAGS` | `T_GetFlags`: no change |
| `chmod` (`errno`) | `RequestEnd` of a SETATTR of the mode, uid or gid (`Request::flags` is setattr's `to_set`) | `T_Chmod`: `ChmodF` (its value free: the trace does not know the caller), or `FailedAttrChangeF` |
| `write` (`errno`) | `RequestEnd` of a WRITE, FALLOCATE or COPY_FILE_RANGE into the file | `T_Write`: `WriteF`; errno 0 must find a descriptor that can write, EBADF none; another errno is a `failed` cut |
| `oob` | the test (`TraceRecorder::NoteOutOfBand`), after changing the backing file directly | `T_OutOfBand`: any change of F's mode and flags |

Each `open` and `release` line carries the shared backing fd the code left
(`fd`: none, `rw` or `ro`, the write fd, the outstanding opens and writable
opens), which the model's must equal. What no event observes, and stays
model-only: the kernel's cached attributes and every permission decision
it takes from them, dcfs's cached mode (a file's `attrs_valid` changes at
many steps this projection does not follow), the caller (so the mode's
value), and D (no directory event is mapped onto `reval.tla`; `dcfs.tla`'s
traces cover D's records, but not casefold, which dcfs refuses).

The traces: `//dcfs:dir_cache_fs_trace_test` validates the files' traces
of every recording test, among them
`WritableOpenOfAnImmutableFileIsRefused` (`chattr +i` behind dcfs's back),
`WritableOpenAfterChattrThroughDcfsIsRefused`,
`WritableOpenOfAnAppendOnlyFileNeedsOAppend`,
`WritableOpenAfterChattrMinusIWritesThroughItsFd`,
`AnAppendingWriterKeepsTheFirstWritersFd` and
`ChmodAndChattrOfAnOpenFileMatchTheRevalModel` and
`RefusedAndFsxattrFlagChangesMatchTheRevalModel` (the run of 2026-10-07:
eleven files' traces, all valid). Every `T_*` action is taken, and every
branch of each (a granted and a refused open, a fresh and a shared one; a
SETFLAGS with its flags, an FSSETXATTR with them free, and a refused one;
a chmod that succeeds and one refused), except `T_Write`'s EBADF branch,
which the fixed code cannot reach (`WriteFdHeld`).

One gap in what the events see: an error a handler replies itself
(`req.ReplyErrno`) reaches `RequestEnd` as OK, so a SETFLAGS that dcfs
refuses that way (the casefold refusal, EOPNOTSUPP) is recorded as a
successful `setflags` with the flags it asked for. Where those equal the
file's (as `chattr` sends them) the model's state is still right; where
they do not, validation fails later, never accepts wrongly. No traced test
does it.
`formal/trace_tests/reval_*.log` keep four of them, and the
`//formal:trace_reval_*_test` targets check them against the real model
and against known-bug variants as the model (`--reval-cfg`,
`trace_tests/reval_<bug>.cfg`):

| Test | Log, model | Expected |
|---|---|---|
| `trace_reval_chattr_through_dcfs_test` | `chattr +i` through dcfs, real model | valid |
| `trace_reval_chattr_through_dcfs_no_recheck_test` | the same, `BugNoRecheck` | rejected at the refused `O_WRONLY` open after `setflags` (`imm`) |
| `trace_reval_chattr_through_dcfs_recheck_if_changed_test` | the same, `BugRecheckOnlyIfChanged` | valid (the change went through dcfs) |
| `trace_reval_chattr_out_of_band_test` | `chattr +i` behind dcfs's back, real model | valid |
| `trace_reval_chattr_out_of_band_{no_recheck,recheck_if_changed}_test` | the same, either variant | rejected at the refused open |
| `trace_reval_chmod_and_chattr_test` | chmod, `chattr +a`, a refused chmod, the opens, real model | valid |
| `trace_reval_chmod_of_append_only_test` | the same with the refused chmod edited to succeed | rejected there |
| `trace_reval_appending_writer_test` | two writers beside a read-only fd, real model | valid |
| `trace_reval_appending_writer_write_fd_last_writer_test` | the same, `BugWriteFdLastWriter` | rejected at the `O_APPEND` open (the code kept the write fd plain) |

For example, against `BugNoRecheck`:

```
trace_validate: rejected: reval/t@2: the model explains 3 of 10 events; the first it cannot (event 4):
  {"i":5,"c":"FileOpened","ev":"open","mode":"w","shared":true,"errno":1,"fd":{"sfd":"rw","wfd":"none","refs":1,"wrefs":1}}
```

## The lifetime model

`lifetime.tla` is a third, separate model, of nodeids: which ones the
kernel holds, what dcfs keeps for each, and when each thing goes. The
kernel counts the entry replies that hand a nodeid out and gives them back
with `FORGET` (or a `FORGET_MULTI` batch), the last one when it evicts the
inode; dcfs counts the same replies (`DirCacheFS::lookups_`) and keeps,
besides the row, an in-memory removed record for an object it removed
while the kernel holds its nodeid (`removed_`, step 23.2), and for a file
written in this run an entry in `written_` with a held `O_PATH`
descriptor from its last close to its last `FORGET` (step 23.6,
`docs/design.md` "mmap after close"). The invariant: a nodeid the kernel
holds always resolves to the object it was handed out for (never to
another, and not to `ESTALE` while the kernel's reference keeps the object
alive), and nothing dcfs keeps for a nodeid outlives the kernel's
references or goes before them.

How it relates to the other two: it shares no module and no state.
`dcfs.tla` is one directory's cached entries under the write-through
protocol, with interleaving and crashes that keep any prefix of each
disk's writes; it has no nodeids, no lookup counts, no files and no
descriptors. `reval.tla` is one file's descriptors and permission state.
`lifetime.tla` has what both leave out: the kernel's lookup counts and open
files per nodeid, dcfs's count, row (and the row's nlink column), removed
record, `written_` entry and held descriptor, the backing directory's names
and whether each object is still allocated (freed once nothing names it
and no descriptor of dcfs's holds it). It takes each request as one step,
except an unlink's or rename's removal, which is two (the backing syscall,
then phase 3's settling) so that a crash can fall between them; a crash is
a daemon crash (the database keeps what it committed; a power loss's
rollback is `dcfs.tla`'s).

```sh
bazel test //formal:lifetime_test //formal:lifetime_stubs_test
bazel test //formal:known_bug_lifetime_nonfinal_forget_drops_held_test  # and the other known_bug_lifetime_*
bazel test //formal:trace_life_nonfinal_forget_test                     # and the other trace_life_*
```

By hand, as above, with `MClifetime` (or a variant module) instead of
`MC`: `-config MC_lifetime.cfg MClifetime`.

### What is in it

Per nodeid (`st[i]`, a record; nodeids are rows' ids `1..MaxId`, handed out
in order and never twice, and subvolumes' `SubBase` + tree id):

| Field | Meaning | In dcfs |
|---|---|---|
| `k` | the kernel's lookup count: entry replies minus `FORGET`s | the FUSE inode's `nlookup` (model-only) |
| `ko` | the object (or subvolume) the kernel's lookups were handed out for, since `k` last rose from 0 | (checking only) |
| `op` | open files of it | `open_files_`, `BackingFile::refs` |
| `wo` | ... of which may write | `BackingFile::writable_refs` |
| `wrote` | a writable open since `k` last rose from 0, in this run | (checking only) |
| `lk` | dcfs's count of the kernel's lookups | `lookups_` |
| `row`, `nl0` | its row exists; the row's nlink column is 0 | `inodes` |
| `rec` | a removed record answers for it | `removed_` |
| `wr` | no `written_` entry, one without a held descriptor (`nofd`: the cap, or `EMFILE`), or one with (`held`) | `written_` |

Besides: `obj[i]` (the object row `i` was made for), `nextId`
(`AUTOINCREMENT`), `sv[m]` (the subvolume at a name of `SubNames`, one of
`Subvols`, each its own uuid), `treeOf[s]` (its tree id, 0 until it is
made), `nextTree` (the next tree id btrfs hands out), `bName` (the
backing directory: names `Names` to objects `Objs`), `bState` (each object
`unborn`, `alive` or `dead`), `pend` (a removal between its syscall and its
phase 3, and whether `HoldForRemoval` held the object), `run`, `clean` (the
clean-shutdown flag), `crashes`, `forgetErr` (a `FORGET` forgot more than
dcfs counted).

| Action | What it does | dcfs |
|---|---|---|
| `Lookup(n)` | the row of n's object, found or made (a new id), handed out | `Lookup`, a `READDIRPLUS` entry (`ReplyEntry`) |
| `Create(n, w)`, `Tmpfile` | a new object, its new row (`Tmpfile`'s with nlink 0 and no name), handed out and open | `Create`, `Tmpfile` (`RecordTmpfile`) |
| `Link(i, n)` | a new name for a nodeid the kernel holds (an `O_TMPFILE` file's first: nlink no longer 0), handed out | `Link` |
| `Open(i, w)` | an open of a nodeid the kernel holds, of its row or its removed record; a writable one puts it in `written_` (not for a removed record) | `Open`, `BeginWriting` |
| `Release(i, w)` | the last release of a row with no link left retires it (into a removed record if dcfs counts lookups); that of a written file otherwise takes the held descriptor, or none (the cap) | `Release`, `RetireRemoved` |
| `Remove(n, src)`, `Settle` | an unlink of n (or a rename of src over it): the resolve, `HoldForRemoval` if dcfs counts lookups, the syscall; then phase 3: an open object keeps its row (nlink 0 if no link is left), otherwise the row goes if no link is left, into a removed record if held, and the `written_` entry with it | `RemoveChild`, `RefreshAfterRename`, `SettleUnlinkedFile`, `RetireRemoved` |
| `Forget(i, n)`, `ForgetMulti(f)` | the kernel gives back n lookups (all of them only with no file open); dcfs takes them off, and at its last ends the removed record and the `written_` entry (a batch: each entry's count, in one step) | `Forget`, `ForgetMulti`, `DropLookups`, `ReconcileWritten` |
| `Destroy` | unmount: the kernel holds nothing (no `FORGET`s), dcfs's memory is cleared; the shutdown is clean, a writable open still outstanding included (`Destroy` ends its writes, its attributes left unknown, so `FinishRun`'s sync point clears its row: F1555; `BugWritableOpenUnclean` puts back the code before, which kept that row dirty and the flag unset). With `DestroyWithOpens`, files may still be open | `Destroy`, `FinishRun` |
| `Crash`, `Restart`, `ProbeRow(i)`, `ProbesDone`, `SyncPoint` | the daemon dies (also between a removal's two steps, and during the start's probe): the kernel's and dcfs's memory go, the database stays; the next start sweeps rows with nlink 0 and no name and, after an unclean shutdown, lists the recovered rows (the row of a removal the crash cut), which stay dirty; it probes each listed row by handle (it goes once its object is freed) and serves; a sync point takes the row out of the dirty set (step 12.6b) | `StartRun`, `ProbeRecoveredRows`, `ForgetUnnamedRows`, `SyncBacking` |
| `LookupSub(m)`, `SubDeleted(m)`, `SubMade(m)` | the stub of the subvolume at m, its nodeid derived (`SubBase` + tree id, nothing stored), handed out; with `OutOfBand`, the host deletes a subvolume, or makes one on the next tree id btrfs hands out (with `BugTreeReuseWhileUp`, on any tree id no live subvolume has), running or not; a start (`Restart`) may find the superblock mounted again, which hands tree ids out from past the highest live one (`NewTreeCounter`) | the plan's slices S5a and S5c (`docs/plan/notes/clone-of-source-plan-2026-12-15.md`) |

| Property | Says |
|---|---|
| `NodeidStable` | (1) a nodeid the kernel holds resolves to the object it was handed out for, or to `ESTALE`, never to another (subvolumes' derived nodeids included) |
| `ReferencedServed` | ... and never to `ESTALE`: the kernel's reference keeps a removed object reachable, as on a local filesystem (step 23.2); not for a subvolume the host deleted (`ESTALE` is its answer) |
| `NotRetiredWhileReferenced` | (2) an object's row or removed record goes only when the kernel holds no lookup, no file is open and no held descriptor is left; a removed record never stands beside a row |
| `HeldOnlyWhileWritten` | (3) a `written_` entry (so a held descriptor) exists only for a file with a writable open since `k` last rose from 0, whose last `FORGET` has not come, and which still has its row (dcfs's own removal of its last link drops it) |
| `WrittenUntilLastForget` | ... and such a file keeps it until its last `FORGET`, the only later event at which a store through a mapping after close can be seen |
| `ForgetKnown` | (4) no `FORGET` forgets a lookup dcfs did not count (`DropLookups`'s error path is unreachable) |
| `LookupsExact`, `NothingLeaks` | (5) dcfs's count is the kernel's; a removed record and a `written_` entry exist only while the kernel holds the nodeid |
| `KernelForgotAfterCrash`, `UnnamedRowsSwept` | (6) after a crash the kernel holds nothing and dcfs's memory is empty; once started, no row with nlink 0 and no name is left that nothing has open |
| `RowsNameLiveObjects` | stronger than `UnnamedRowsSwept`: no row of a freed object (since step 12.4b's probe of the recovered rows) |
| `RecoveryIdempotent` | (7) recovery may crash and start again (step 12.6): every row the start still has to probe is still in the dirty set, so a crash during the probe leaves it to the next start (since step 12.6b) |
| `DestroyRecordsClean` | (8) an action property: a run that ends without a crash (`Destroy`) records a clean shutdown, files still open or not (F1555) |

Two of them hold by construction and are there to say so: `NodeidStable`
for rows (ids come from a counter that never goes back, `AUTOINCREMENT`,
and a crash resets the kernel), and `KernelForgotAfterCrash` (`Crash` and
`Destroy` reset every nodeid). Their content is the subvolumes' nodeids,
which stand for one subvolume each only because btrfs does not hand a tree
id out again while dcfs's clone keeps its superblock mounted
(`known_bugs/lifetime_stub_nodeid_reused`), and the variants that break the
counting.

### Configurations

Distinct states from TLC's report (run of 2026-10-07 on russ's machine, 2
workers; a loaded machine takes up to three times as long).

| Configuration | Test (tier) | Checks | States | Time |
|---|---|---|---|---|
| `MC_lifetime.cfg` | `lifetime_test` (medium) | names a, b (o1, o2), o3 to create, 2 row ids, lookups to 2, 2 opens per nodeid, 1 crash; every property | 317,992 | ~70 s |
| `MC_lifetime_destroy_opens.cfg` | `lifetime_destroy_opens_test` (medium) | as above with 1 open per nodeid and `DestroyWithOpens`; every property | 107,281 | ~30 s |
| `MC_lifetime_stubs.cfg` | `lifetime_stubs_test` (medium) | 1 row id; the subvolumes of tree ids 1 and 2 at names 1 and 2, deleted and made again by the host (on tree id 3, with a new uuid) while dcfs runs or not, and a remount between runs that may hand a deleted one's tree id out again (`OutOfBand`; `ReferencedServed` then excludes subvolumes, whose answer once deleted is `ESTALE`). Run of 2026-12-15 on BuildBuddy's remote executors (`--config=remote`), when the stub counter gave way to derived nodeids | 401,602 | 21 s |
| `MC_lifetime_recovery.cfg` | `lifetime_recovery_test` (medium) | as `MC_lifetime.cfg` with 1 lookup and 1 open per nodeid and 2 crashes (one can come during the start's probe: steps 12.6, 12.6b); every property, `RecoveryIdempotent` included (every configuration checks it) | 23,082 | ~10 s |

Coverage (`-coverage 1`): on `MC_lifetime.cfg` every action fires except
the subvolumes' (no `SubNames` there); `MC_lifetime_stubs.cfg` takes
`LookupSub` (its one row id leaves `Create` nothing to make), and
`SubDeleted` and `SubMade`, which need `OutOfBand`.

### Known bugs and findings

Each is a test that passes only if TLC reports the expected violation (small
tier, a few seconds each).

| Variant | Bug | Expected | The counterexample |
|---|---|---|---|
| `known_bugs/lifetime_nonfinal_forget_drops_held` | a `FORGET` that is not the last ends the `written_` entry and its held descriptor (the destroy_test investigation's hypothesis, false in the code) | `WrittenUntilLastForget` | two lookups of a; a writable open; a `FORGET` of one lookup: the entry is gone while the kernel holds the nodeid (a store after it would never be reconciled) |
| `known_bugs/lifetime_nonfinal_forget_drops_rec` | a `FORGET` that is not the last ends the removed record | `ReferencedServed` | two lookups of a; unlink a (held; phase 3 makes the record); a `FORGET` of one: nothing pins the object, and the nodeid the kernel holds resolves to `ESTALE` |
| `known_bugs/lifetime_tmpfile_row_survives_crash` | no sweep of unnamed rows at the start, nor a probe of the recovered rows (before step 23.7, review L5) | `UnnamedRowsSwept` | `TMPFILE`; crash; start: its row stays, nothing open |
| `known_bugs/lifetime_forget_multi_counted_as_one` | each `FORGET_MULTI` entry takes off one lookup, not its nlookup | `LookupsExact` | two lookups of a; a `FORGET_MULTI` of both: dcfs counts one left, the kernel none (and a record or held descriptor would outlive the last `FORGET`) |
| `known_bugs/lifetime_stub_nodeid_reused` | a tree id handed out again while dcfs runs (`BugTreeReuseWhileUp`), so a subvolume's derived nodeid stands for another while the kernel holds it. btrfs does not (`fs/btrfs/disk-io.c:btrfs_get_free_objectid` only counts up while the superblock is mounted, Linux v6.18; `kernel_facts_btrfs_subvol_test`'s B6), and dcfs's clone keeps it mounted. Until the clone-of-SOURCE plan's slice S3 this variant was step 12.4b's bug, found by this model: a stub's nodeid from a counter, `MAX(id) + 1` of the live stubs, which `cache_state.last_stub_id` fixed; the counter and its table go in slice S5a, so that bug can no longer be written here | `NodeidStable` (with `OutOfBand`) | look up the subvolume at 1 (tree id 1); the host deletes it and makes another at 1 on tree id 1, with a new uuid: the nodeid the kernel holds for the first resolves to the second |
| `known_bugs/lifetime_crash_before_settle` | found by this model (formerly a finding), fixed in step 12.4b: a crash between an unlink's (rmdir's, rename's) backing syscall and its phase 3 left the row of an object with no name left, its nlink column still not 0, so the start's sweep kept it. Fixed by `ProbeRecoveredRows` (`backing.cc`), which `Startup` runs after `InitRoot` and `StartupPurge` (the mount fds): at a start after an unclean shutdown, every row recovery found dirty is probed by handle, and goes if its object is gone or has no link left, directories included | `RowsNameLiveObjects` | unlink a (nothing held); crash; start: a's row stays, its object freed |
| `known_bugs/lifetime_probe_list_in_memory` | found by this model (step 12.6, formerly `findings/lifetime_crash_during_probe`), fixed in step 12.6b: the start's probe worked from a list in memory, `RecoverDirty` having emptied the dirty set, so a crash during the probe lost the rows not yet probed (`Restart <- RestartForgetsProbeList`) | `RowsNameLiveObjects` (with two crashes; `RecoveryIdempotent` already at the first unclean start) | unlink a (nothing held); crash before its phase 3; the start lists a's row (no longer dirty); crash before the probe; the next start probes nothing |
| `known_bugs/lifetime_destroy_with_open_files` | found by this model (formerly a finding), fixed in step 12.4b: DESTROY with a file still open (SIGTERM, a lazy unmount) and a clean shutdown (no writable open left: one keeps its row durably dirty); the start swept unnamed rows only after an unclean shutdown, so the row of an unlinked file open only for reading (nlink 0 since its phase 3), or of an `O_TMPFILE` file reopened read-only after its writable descriptor closed, stayed. Fixed by sweeping at every start, through the partial index `inodes_unlinked` (`nlink = 0`) | `UnnamedRowsSwept` (with `DestroyWithOpens`) | look a up; open it read-only; unlink it (phase 3 keeps the row, nlink 0); DESTROY; the start (clean, no sweep) |
| `known_bugs/lifetime_writable_open_unclean` | the code before F1555: `DESTROY` with a file still open for writing (SIGTERM, a lazy unmount) left it in `open_for_write_`, so `FinishRun`'s sync point kept its row dirty and the flag unset, and the next start recovered a run that had not crashed (`BugWritableOpenUnclean`) | `DestroyRecordsClean` (with `DestroyWithOpens`) | `TMPFILE` (open for writing); DESTROY |

### Findings of the lifetime model

The model found three gaps in the code (step 12.4), each first kept as a
configuration in `findings/` whose test expected the violation. Step 12.4b
fixed all three and moved them into the real model; they are the last
three known-bug variants above (`lifetime_stub_nodeid_reused`, which now
stands for a tree id reused, since the counter is gone,
`lifetime_crash_before_settle`, `lifetime_destroy_with_open_files`).

Step 12.6 (recovery idempotence) found a fourth, kept as
`findings/lifetime_crash_during_probe` until step 12.6b fixed it: the
start's probe of the recovered rows worked from a list in memory.
`StartRun` read the dirty set, `RecoverDirty` emptied it and `StartRun`'s
kSync commit made that durable before `Startup` probed the listed
rows, so a crash during the probe lost the rows not yet probed, and the
next start (clean flag unset, dirty set empty) probed nothing: the row of
an object a cut removal freed stayed (identity stayed safe: its handle is
stale). The model takes the probe as its own steps (`Restart` lists the
rows, `ProbeRow(i)` probes one, `ProbesDone` ends the probe, `Crash` may
come between, `SyncPoint` clears the dirty row) and checks
`RecoveryIdempotent` (every row still to be probed is still dirty) in every
configuration; `MC_lifetime_recovery.cfg` has the two crashes that reach a
crash during the probe. The fix: `RecoverDirty` keeps the dirty set, and
only a sync point (syncfs, then `ClearDirty`) removes the rows (a first
version cleared them after the probe, with no syncfs since the crashed
run's backing syscalls: `known_bugs/recovery_clears_dirty`).
`RowsNameLiveObjects` assumes a probe never fails: one that does (an I/O
error) leaves its row, dirty, until an access finds it gone. `known_bugs/lifetime_probe_list_in_memory` puts
the old start back (`Restart <- RestartForgetsProbeList`). `findings/` is
empty again.

### Trace validation of nodeids

`LifetimeTrace.tla` validates one nodeid's trace against `lifetime.tla`, as
`RevalTrace.tla` does a file's against `reval.tla` (same validator, same
depth rule), through the same per-nodeid operators the model's actions
apply (`AfterLookup`, `AfterRelease`, ...), so a `Bug*` constant changes
both. The recorder writes nodeids' traces only when made with `lifetimes`
(the forged-request harness's `StartTrace()` does; the guests' recorder
does not), on lines `DCFS-LIFE <trace> <nodeid> <json>`. A trace begins at
the entry reply dcfs counts first (with what dcfs kept before it), or at the
`CREATE` or `TMPFILE` that made the nodeid; one first seen with lookups
counted is not traced, and neither is a stub's.

| Line | From | Model step (`LifetimeTrace.tla`) |
|---|---|---|
| `lookup` (`via`: `lookup`, `dot`, `link`) | `LifetimeChanged` `kLookup`: an entry reply; `via` from the request it answered (a `LOOKUP` of `.` or `..`, a `LINK`, or by a name) | `T_LifeLookup` (`Lookup`: the object must have a name; its row found or made), `T_LifeLookupDot` (the row must exist), `T_LifeLink` (`Link`) |
| `create` (`w`), `tmpfile` | `kCreated`, `kTmpfile` | `T_LifeCreate`, `T_LifeTmpfile` (a fresh nodeid) |
| `open` (`w`), `release` (`w`) | `kOpened` (a successful `Open`), `kReleased` (the end of `Release`, after a retirement) | `T_LifeOpen`, `T_LifeRelease` (the held descriptor's cap free) |
| `removed` (`held`) | `kRemoved`: phase 3 of `RemoveChild`, or of a rename over the object, ended | `T_LifeRemoved`: `Remove` then `Settle`; `held` must be whether dcfs counted a lookup; whether a name is left is free |
| `forget` (`n`, `batch`) | `kForgot`, `kForgotInBatch` (after the batch's reconciliation) | `T_LifeForget`: `Forget` or a `ForgetMulti` entry; the kernel must hold n lookups |
| `destroy` | `Destroyed` | `T_LifeDestroy` |
| `crash`, `restart`; `start` | `RunStarting` (by the clean-shutdown flag); `RunStarted` (after the sweep) | `T_LifeCrash` (whether the object has a name is free again: a removal the crash cut leaves no line), `T_LifeRestart`; `T_LifeStart` (the sweep, at every start) |
| `probe` (`gone`) | `LifetimeChanged` `kProbed`: `Startup`'s probe of a recovered row, after an unclean shutdown | `T_LifeProbe`: the row goes iff the object has no name (after a crash: is freed) |

Each line carries what dcfs kept after the step (`st`: `lk`, `rec`, `wr`,
`refs` from `DirCacheFS::LifetimeOf`, and `row` and `nl0` from the
database; the run's lines only the row), which the model's state must
equal. Why the two events were added: nothing else observes a lookup count
(no event carried a nodeid's count, and `FORGET`/`FORGET_MULTI` had no event
at all) or a retirement (a row's deletion shows as `InodeForgotten`, but the
removed record, the `written_` entry and its held descriptor are
`DirCacheFS`'s memory). What stays model-only: the kernel's own count and
the object it holds the nodeid for (a trace's `k` is rebuilt from the lookup
lines, so a `FORGET` of more than dcfs counted is rejected), whether the
object still has a name on the backing filesystem, the held descriptor's
cap, the other nodeids, and every request's reply (`Resolve`: no event says
what a request on a nodeid was answered with).

The traces: `//dcfs:dir_cache_fs_trace_test` validates every recording
test's nodeids (the run of 2026-10-07: 32 nodeids' traces, all valid),
among them the scenarios written for this model:
`NonFinalForgetKeepsTheHeldDescriptor`,
`RemovedFileIsServedUntilItsLastForget`,
`ForgetMultiTakesOffEachEntrysCount`,
`RenameOverAnOpenFileRetiresItAtTheLastRelease`,
`DestroyLetsGoOfEveryNodeid` and `TmpfileRowGoesAtTheStartAfterACrash`.
Every `T_Life*` action is taken (`T_LifeRestart` by
`DestroyLetsGoOfEveryNodeid`, which runs `FinishRun` and `StartRun` after
the DESTROY: a clean shutdown, no writable open left). `formal/trace_tests/life_*.log` keep four
of them, and the `//formal:trace_life_*_test` targets check each against the
real model (valid) and against its known-bug variant as the model
(`--life-cfg`, `trace_tests/life_<bug>.cfg`), which must reject it:

| Test | Log, model | Expected |
|---|---|---|
| `trace_life_nonfinal_forget_test` | two lookups, a writable open and release (held), `FORGET` 1, `FORGET` 1; real model | valid |
| `trace_life_nonfinal_forget_drops_held_test` | the same, `BugNonFinalForgetDropsHeld` | rejected at the first `FORGET` (the code still holds the descriptor) |
| `trace_life_removed_test`, `..._drops_rec_test` | two lookups, an unlink (a removed record), `FORGET` 1, `FORGET` 1; real model, `BugNonFinalForgetDropsRec` | valid; rejected at the first `FORGET` |
| `trace_life_forget_multi_test`, `..._counted_as_one_test` | two lookups, an unlink, a `FORGET_MULTI` entry of 2; real model, `BugForgetMultiCountsOne` | valid; rejected at the batch entry |
| `trace_life_tmpfile_crash_test`, `..._no_sweep_test` | `TMPFILE`, crash, start; real model, `BugNoUnnamedSweep` with `BugNoRecoveredProbe` (before step 23.7: neither) | valid; rejected at the start |

For example, against `BugNonFinalForgetDropsHeld`:

```
trace_validate: rejected: life/t@2: the model explains 4 of 6 events; the first it cannot (event 5):
  {"i":6,"c":"LifetimeChanged","ev":"forget","n":1,"batch":false,"st":{"lk":1,"rec":false,"wr":"held","refs":0,"row":true,"nl0":false}}
```

The gaps: the guest recorder writes no nodeids' traces yet, so the real
kernel's `FORGET` counts are not validated (only the harness's forged
ones; `removed_test` checks in a guest that no `FORGET` exceeds dcfs's
count). A new daemon process would also need to know which nodeids' traces
the killed one had begun, as it does for directories.

## The identity model

`ident.tla` is a fourth, separate model, of identity: what a nodeid and its
FUSE generation stand for, how dcfs mints them, what a request and an NFS
client's handle resolve to, and what is left of that after the backing
filesystem recycles an inode number, after a daemon crash, a power loss or
a cache wipe, and after changes behind dcfs's back. The kernel puts
`(nodeid, generation)` in an NFS file handle (`fuse_encode_fh`); decoding
one (`fuse_get_dentry`) uses the kernel's own inode if its generation
matches, and otherwise sends `LOOKUP(nodeid, ".")` and returns `ESTALE`
unless the reply carries the handle's generation (an `ENOENT` reply becomes
`ESTALE` too). An entry reply with another generation than the inode the
kernel holds for that nodeid makes the kernel mark that inode bad
(`fuse_iget`): its users get `EIO`, not `ESTALE`. Requests on an inode
carry only the nodeid, so the generation protects only the decode.

The invariant, from `docs/design.md` ("Safe NFS export", "Identity
model"): a nodeid and generation never stand for two objects; a nodeid the
kernel holds, or a handle it accepts, resolves to the object it was handed
out for or to `ESTALE`, never to another and never to `EIO`; a handle of
an object that still exists is served, one of an object that is gone gets
`ESTALE`; a recycled inode number is caught at every entry point that
resolves identity.

The model has both identities, by a constant:

- **Today** (`Target = FALSE`): a nodeid is a row id (`AUTOINCREMENT`),
  its generation a random draw (`UpsertInode`); the row records the
  object's inode number, generation (`FS_IOC_GETVERSION`, 0 when it cannot
  be read), handle and birth time, read by one probe through one `O_PATH`
  descriptor (`ProbeObject`). A request that reaches the backing
  filesystem reopens the handle (`open_by_handle_at`) and compares the
  result with the row (`VerifyBackingIdentity`): `ESTALE`, and the row
  goes, if the handle is stale or reaches another object. A probe of a
  name invalidates the rows of the old objects of its inode number
  (`UpsertInode`). `LOOKUP(nodeid, ".")` is answered from the row. After an
  unclean shutdown the start probes the dirty set's rows by handle
  (`ProbeRecoveredRows`).
- **Phase 14's target** (`Target = TRUE`, `docs/plan/phases/14-*.md`): the
  nodeid is the backing inode number and the generation the one in the
  backing handle; rows are keyed by inode number; a request for a nodeid
  without a row opens the inode by number (any generation), and
  `LOOKUP(nodeid, ".")` replies with the generation it finds, which the
  kernel compares.

Either identity can sit on a **network backing** (step 14.10,
`docs/design.md` "Backings without a filesystem UUID"; the evidence an NFS
client gives, measured by `//test/qemu:nfs_backing_test`, is `NfsEvidence`:
the server's generation inside the handle, enforced by the server's
decode). Three things only a network backing does are in the model: the
backing replaced by another whose objects have byte-identical handles
(`Swap`, `SwapBName`), which the start refuses when the root's handle
differs, the administrator then deleting the database (`StartRefused`),
and cannot see when it does not (`SameIdentity`: two filesystems exported
under one fsid number, or a replica; the identity of a backing without a
UUID is only `f_type` and the root row's handle); a server outage, during which a
request reaching the backing gets `EIO` or, with `TransientEstale`, an
`ESTALE`, and no row goes for it because the parent check cannot confirm
anything while the server is out (`ServerDown`, `ServerUp`, `Confirmed`:
14.10b's rule; `BugUnconfirmedEstale` is today's depth-two parent check),
and a server that comes back with new handles
(`VolatileHandles`); and, under Phase 14, a nodeid without a row that cannot
be opened by its number (`OpenByIno = FALSE`: the client needs the server's
handle).

How it relates to the others: it shares no module and no state.
`lifetime.tla` owns the kernel's lookup counts, the open files and the
held descriptor, and when rows and removed records go; it takes a row's
handle to reach its object while the object is allocated. `ident.tla`
takes that handle apart: what dcfs can see of an object (`Evidence`), how
the decode and the identity check decide, what a power loss rolls back
and what a wipe loses, and the NFS client's handles, which outlive the
mount and the daemon. It keeps only what it needs of the lifetime: a
kernel inode per nodeid (made by an entry reply, gone at eviction or
with the mount) and a removed record from an unlink until the eviction.
`dcfs.tla` is where a cached dentry is shown to name the object a probe
would find; here every lookup probes.

```sh
bazel test //formal:ident_test //formal:ident_oob_test //formal:ident_power_test \
  //formal:ident_btime_test //formal:ident_subvols_test //formal:ident_target_test \
  //formal:ident_net_test //formal:ident_target_net_test \
  //formal:ident_btime_drop_test //formal:ident_mounts_test \
  //formal:ident_subvol_redrawn_test //formal:ident_files_subvols_test \
  //formal:ident_subvol_rollback_test //formal:ident_decode_test \
  //formal:ident_net_root_btime_test //formal:ident_net_root_btime_drop_test
bazel test //formal:known_bug_ident_skip_identity_statx_test   # and the other known_bug_ident_*
bazel test //formal:limitation_ident_wipe_test                 # and the other limitation_ident_*
```

By hand, as above, with `MCident` (or a variant module) instead of `MC`:
`-config MC_ident.cfg MCident`.

### What is in it

The backing directory: names `Names`, objects `Objs`. Each file has a fixed
inode number (`InoOf`; two files of one backing with one number are a
recycling: `o3` gets `o1`'s once `o1` is freed) and a generation and birth
time no other file on its backing has (`GenOf`); a subvolume's identity is
below. What dcfs can see of an object besides its inode number is
`Evidence`: the generation in the handle (`handle_gen`: ext4, xfs and
btrfs), `FS_IOC_GETVERSION` (`getversion`: their regular files and
directories), the birth time (`btime`); 0 is "unknown", and `ZeroBt` is
the code's known 0, the epoch (row F332,
`docs/plan/notes/btime-design-2026-11-02.md` section 3). With
`BtimeMayDrop`, a probe of an object whose filesystem has `btime` may get
it omitted, or poisoned: `STATX_BTIME` clear with a dummy left in the
field (`Seen`: the field `bt` is what the mask says, `raw` what the field
holds). The backing root is modelled only by its birth time (`rootBt`),
which the start compares with the root row's.

Row F1346's design: dcfs reads the backing through a private, non-recursive
clone of SOURCE's mount (`open_tree` with `OPEN_TREE_CLONE` and no
`AT_RECURSIVE`, then `mount_setattr` to make it private), and a btrfs
subvolume below SOURCE (`Subvols`, with its tree id `TreeOf`) has an identity
derived, not stored: nodeid `SubBase` + tree id (`SubBase` stands for 2^63; a
tree id at or above it is refused with `ENOTSUP`), generation 32 bits of a hash
of its uuid (`GenOf`, never 0; russ, 2026-12-04: "Yes to using the UUID hash"),
and for a subvolume whose uuid is all zero (`ZeroUuid`) the fixed value
`ZeroHash`, which is both the hash of the zeros and what the low 32 bits of
its `otransid`, never 0, give (russ, 2026-12-04, "Yes", to row F1346's first
question; its `otransid` is 0, step (b)(v)), attributes from statx. Mounts
made on directories below SOURCE (`MountRoots`, `mnt`) are the host's; the
clone (`cview`) holds none of them, so dcfs serves each covered directory
as itself. dcfs makes the clone in a mount namespace whose mounts it made
private first (russ, 2026-12-15,
the answer to Q1 of `docs/plan/notes/clone-of-source-plan-2026-12-15.md`),
so no mount the host makes later reaches it on any kernel; with
`open_tree` first and `mount_setattr` after, one made between the two does
on Linux 6.15 (`known_bugs/ident_clone_window`). dcfs's requests stay in the
host's namespace: `RMDIR`, `UNLINK` and `RENAME` of a name the host has a
mount on are refused with `EBUSY` there (`Blocked`;
`fs/namespace.c:__is_local_mountpoint` looks in the caller's namespace),
while from the private namespace one the host made after the start would be
removed, and its mount detached (`known_bugs/ident_requests_in_private_ns`,
`kernel_facts_clone_test`'s
`FromAPrivateNamespaceRmdirDetachesALaterHostMount`). The decode of a
subvolume's handle (the plan's slice S5b) opens it by tree id, which as root
needs no path to it (`fs/fhandle.c:may_decode_fh`), so it walks
`openat(fd, "..")` up from the subvolume's root to the clone's root (whose
`..` is itself), every step on the clone root's `st_dev`: `ENOENT` (a
subvolume outside SOURCE, B5) or another `st_dev` (one nested in a
subvolume below SOURCE, inside the stub dcfs shows for it) is `ESTALE`
(`Below`; `SubParent` says where each subvolume is, and a client may build
the handle of one elsewhere, `Forged`). dcfs also holds a
descriptor on SOURCE's own mount in the caller's namespace (russ,
2026-12-10: "Keep it. Hold a descriptor on the original mount."), so the
host cannot unmount it while dcfs runs (`srcMounted`, `srcHeld`,
`SourceUmount`; modelled where `MountRoots` is not empty). There is no
upgrade path from
the stubs (russ, 2026-12-10: "We haven't shipped dcfs yet, so schema
migrations are not yet necessary."): a cache of the old schema starts
fresh, so no handle of an old stub is modelled. The kernel side, at
Linux v6.18 (the release tag, read with `git show v6.18:PATH`, as every kernel
citation of this model): `fs/fuse/inode.c:fuse_inode_eq` finds an inode by
nodeid alone, `fs/fuse/inode.c:fuse_iget` marks it bad on another generation
(`fs/fuse/fuse_i.h:fuse_stale_inode`), and
`fs/fuse/inode.c:fuse_get_dentry` answers `ESTALE` when a handle's
generation is not the inode's, after `LOOKUP(nodeid, ".")`; so a tree id
reused by a subvolume with another uuid makes an old handle `ESTALE`
(`DotLookup`, `DotAnswer`). btrfs gives every subvolume it makes a random
uuid: `fs/btrfs/ioctl.c:create_subvol`, and for a snapshot a new one, its
source's kept as `parent_uuid`
(`fs/btrfs/transaction.c:create_pending_snapshot`);
`BTRFS_IOC_GET_SUBVOL_INFO` copies the uuid of the root item in memory
(`fs/btrfs/ioctl.c:btrfs_ioctl_get_subvol_info`). btrfs hands a tree id out
once while its superblock is mounted
(`fs/btrfs/disk-io.c:btrfs_get_free_objectid`); dcfs's clone keeps the
superblock mounted while dcfs runs, so the model makes a subvolume only on a
tree id no live subvolume has, and, while dcfs runs, none live at the start or
handed out since (`treeSeen`), unless `Unassume` lifts it.

| Variable | Meaning | In dcfs |
|---|---|---|
| `bName`, `bState` | the object at each name; each object `unborn`, `alive` or `dead` (freed once nothing names it and no removed record holds it) | the backing filesystem |
| `rows[r]` | nodeid `r`'s row: the inode number, handle (inode number and generation), generation and birth time it recorded, its FUSE generation `fgen`, whether it exists; `obj`, the object it was made for, is for checking only. A subvolume has no row | `inodes` |
| `nextId` | the next row id | `AUTOINCREMENT` |
| `dirty`, `dur` | the dirty set; the database as of the last durable commit, which a power loss rolls back to | `dirty`; WAL with `synchronous=NORMAL`, kSync phase 1s |
| `rec[r]` | the object a removed record answers for | `removed_` |
| `kin[r]` | the kernel's inode for nodeid `r` in this mount: its generation, and the object of the reply that made it (checking only) | the kernel (model-only) |
| `nfs` | the NFS client's handles `[id, gen, obj]` (`obj` for checking) | the client (model-only) |
| `mints` | random generations drawn: each is fresh | `Context::rng` |
| `probe` | a probe by name in flight (only with `ProbeByName`, not the code) | |
| `run`, `clean`, `crashes`, `powers`, `wipes`, `badMade` | the run (`up`, `down`, or with `"clone_then_private"` `cloning`: between a start's `open_tree` and its `mount_setattr`); the clean-shutdown flag; the bounds' counts; dcfs made the kernel mark an inode bad (history) | |
| `sid`, `dbSid` | the identity the backing presents (1, or 2 after a swap to a backing with another one): for a network backing `f_type` and the root's handle; the one the database recorded (0 after a wipe, until the next start records it) | `SourceIdentity`, `cache_state` and the root row (step 14.10b) |
| `srv`, `hep`, `swaps`, `outages` | the server answers or is out; the epoch of its handles (bumped when a server with volatile handles comes back); the bounds' counts | the NFS server (model-only) |
| `rootBt`, `dbRootBt`, `dbRootOf` | the backing root's birth time (0 without `btime`; another after a `Swap` with `SwapRootBt = "other"`); the root row's; the `rootBt` the root row was last written from (checking only) | the root, `UpsertRoot`'s row 1 |
| `cmpSplit` | the listing's birth-time compare once disagreed with `BtAgree` (history) | `RecordChild` |
| `mnt`, `cview` | the host's mount on each name below SOURCE; the mounts dcfs's clone shows (none, unless a bug of `SubvolBugs`) | the host; `open_tree`, `mount_setattr` |
| `treeSeen`, `mntServed` | the tree ids live at the last start or handed out since (model-only: the assumption above); dcfs served a mount's root (history) | |
| `redrawn` | the subvolumes of `OldRootItems` whose uuid a start drew again (once at most), so whose generation is another (`SubGen`) | the kernel (model-only) |
| `srcMounted`, `srcHeld` | SOURCE's own mount is there, in the caller's namespace; dcfs holds a descriptor on it (taken by a start, closed with the process) | the host; dcfs's descriptor (row F1346 step (d)) |
| `nsMnt`, `hostMntMoved` | the mounts of the namespace dcfs's requests run in where it is not the host's (only with `"requests_in_private_ns"`: the copy its start made); a request of dcfs's removed or moved a name the host has a mount on (history) | the plan's slice S4a |
| `fsNew`, `rolled` | (row F1416) the subvolumes made behind dcfs's back since the last power loss, whose create btrfs may not have committed; those a power loss took back (history) | btrfs (model-only) |

| Action | What it does | dcfs |
|---|---|---|
| `Lookup(n)` | the probe of n, a file (one step: one descriptor); `UpsertInode`: the row that matches (inode number, generations agreeing, handle bytes, birth times agreeing), else the stale rows of that inode number go and a new row takes the next id and a fresh generation (Phase 14: the row of the inode number); the entry reply | `LookupOrPopulate`, `ResolveName`, `ProbeObject`, `UpsertInode`, `ReplyEntry` |
| `SubLookup(n)` | the lookup of a subvolume: nodeid `SubBase` + its tree id, generation `SubGen` (`GenOf`, until a start draws its uuid again), no row; refused (no reply) for a tree id from `PlaceBase` - `SubBase` (2^62) up | (row F1346, step (c)) |
| `PlaceLookup(n)` | the lookup of a snapshot placeholder (the plan's B9): the nodeid and generation of its row, or a new row: the next nodeid of the counter (`PlaceBase` up) and a random generation (`PlaceGen`) | (slice S5a) |
| `MountLookup(n)` | a lookup that would serve a mount's root: only a bug of `SubvolBugs` lets the clone show one | |
| `Refresh(r)` | a statx of the object a held nodeid's identity-verified descriptor reaches, written into its file row | every `WriteAttrs` of a file row: `RefreshAttrs`, `RefreshAttrsFromFd`, `FillHeldAttrs`, `RecordNewLink`, `ReconcileAttrs` |
| `Relink(r, n)` | LINK of the object a removed record holds to a free name: a new row for it with the nodeid's generation; the removed record goes | `LinkRemoved`, `RecordRelinked`, `ReinstateInode` |
| `RefreshRoot` | a statx of the root written into the root row (no identity check) | `RefreshAttrs` of `kRootInode` through `OpenRoot` |
| `Create(n)` | a new object, maybe on a recycled inode number, recorded and replied | `RecordNewChild` |
| `Unlink(n)`, `Rename(n, m)` | of a name with no mount on it in the namespace the request runs in (`Blocked`: `EBUSY`, `fs/namei.c:vfs_rmdir` and `fs/namei.c:vfs_rename`, Linux v6.18; a host's mount that is not refused goes with the name, `detach_mounts`, or moves with it); phase 1 marks the row dirty (a durable commit unless it already was); an unlink's removed record holds the object if the kernel holds the nodeid, and phase 3 deletes the row; a rename keeps the row and nodeid | `RemoveChild`, `HoldForRemoval`, `Rename` |
| `Access(r)` | a request on a nodeid the kernel or a handle names reaches the backing filesystem and resolves to an `ESTALE` the parent check confirms (`Confirmed`: only while the server answers): the row goes | `OpenNode`, `VerifyBackingIdentity`, `ForgetStale` (and through `OpenNode`: `ParentOf`, refreshes, opens) |
| `DotLookup(h)` | the client presents a handle the kernel has no matching inode for (one it took, or one it built for a subvolume elsewhere, `Forged`): `LOOKUP(id, ".")`, answered from the row (Phase 14 without a row: by inode number; a nodeid at or above `SubBase`: the live subvolume of that tree id if it is `Below` SOURCE, else `ESTALE`); the kernel makes its inode and compares generations | `Lookup` of `"."`, `EntryFor` (the plan's slice S5b) |
| `NfsTake(r)`, `Evict(r)` | the client takes a handle of an inode the kernel holds; the kernel evicts an inode (its removed record goes) | `fuse_encode_fh`; `Forget` |
| `Sync`, `Persist` | a sync point empties the dirty set (not durable by itself); a durable commit (a phase 1 elsewhere, a durable point, a WAL checkpoint) | `SyncBacking`, `ClearDirty` |
| `OobUnlink(n)`, `OobCreate(n)`, `OobRename(n, m)` | with `OutOfBand`, changes behind dcfs's back, running or not (a create may recycle an inode number, or make a subvolume, on a tree id no live subvolume has, and, while dcfs runs, none live at the start or handed out since (`treeSeen`); a subvolume with another nested in it is not deleted, `ENOTEMPTY`) | |
| `OobMount(n)`, `OobUmount(n)` | with `OutOfBand`, the host mounts one of `MountRoots` on the directory at n, or unmounts it; the clone sees it only with `"shared_propagation"` (while dcfs runs) or `"clone_then_private"` (in the window) | |
| `MadePrivate` | with `"clone_then_private"`, the start's `mount_setattr`: the window ends and dcfs serves | |
| `SourceUmount`, `SourceMount` | with `OutOfBand` and `MountRoots`, the host unmounts SOURCE's own mount (`EBUSY` while a mount is below it or dcfs holds its descriptor, the kernel's rule), or mounts it again; dcfs starts only with it mounted, and takes the hold (not with `"no_source_hold"`) | dcfs's descriptor on SOURCE (row F1346 step (d)) |
| `Crash`, `PowerLoss`, `Stop`, `Wipe`, `Start` | the daemon dies (the database keeps its commits) or the power goes (it rolls back to `dur`; the backing filesystem keeps what it did, but btrfs may take back subvolume creates it had not committed, `fsNew`, row F1416); a clean stop; the database deleted while stopped; the start, which after an unclean shutdown probes the dirty rows by handle | `StartRun`, `ProbeRecoveredRows`, `FinishRun` |
| `ProbeStat(n)`, `ProbeRead` | with `ProbeByName` (not the code): the statx, then the handle and the generation in `ProbeOrder`, each read resolving the name again | |
| `Swap` | the backing replaced by another (`SwapBName`), between runs or, with `SwapWhileUp`, while dcfs runs; its objects may have byte-identical handles to this one's, which are out of reach (dead) from then on; it presents another identity (root handle) unless `SameIdentity` | (the administrator, the server) |
| `StartRefused` | the start finds another identity than the database's, or a root birth time that disagrees with the root row's, and refuses; the administrator deletes the database and starts again, cold (`Start` itself requires the identity the database recorded, unless `BugNoSourceCheck`) | `main.cc`'s source-identity and root checks |
| `ServerDown`, `ServerUp` | a server outage: requests that reach the backing get `EIO` (soft mount) or wait (hard), or with `TransientEstale` an `ESTALE` (an export not loaded yet), and requests that probe or mutate it are not taken; `Access` does not forget a row for either (unless `BugForgetOnError` for `EIO`, `BugUnconfirmedEstale` for the `ESTALE`); with `VolatileHandles` every handle changes when it comes back | `StaleOrUnreadable` |

| Property | Says |
|---|---|
| `OneHandleOneObject` | (1) no two references the kernel or the client holds with one `(nodeid, generation)` stand for different objects |
| `HeldResolvesToItsObject` | ... a nodeid the kernel holds resolves to its object or to `ESTALE` |
| `HandlesResolveToTheirObject` | ... and so does a handle the kernel accepts |
| `ServedWhileLive` | (2) a handle of an object that still exists is accepted and reaches it |
| `GoneIsStale` | ... and one of an object that is gone is not served |
| `SubvolServedWhileLive` | (row F1346) a handle of a subvolume that still exists is accepted and reaches it, across a power loss and a wipe |
| `NoMountServed` | (row F1346) dcfs never serves the root of a mount made below SOURCE |
| `NodeidKindsDisjoint` | (row F1416) every nodeid the kernel or the client holds for a subvolume is `SubBase` or above, every one for a file below |
| `SourceBusyWhileServing` | (row F1346 step (d)) SOURCE's own mount is not unmounted while dcfs runs |
| `OnlySourceDecoded` | (the plan's slice S3) the kernel holds no inode of a subvolume outside SOURCE, or nested in one below it: no handle, taken or built, decodes to one |
| `HostMountsKept` | (the plan's slice S3) no request of dcfs's removes or moves a name the host has a mount on |
| `ReuseDetected` | (3) a row whose object is gone resolves to `ESTALE` at every entry point (a reopen by handle, and through it `ParentOf` and the start's probe), and no probe of a live object matches it (`UpsertInode` does not take it over) |
| `NoBadInode` | (4) dcfs never replies with another generation than the kernel's inode for that nodeid has (`fuse_iget` would mark it bad: `EIO`) |
| `LiveRowMatches` | (row F332) a live object's file row matches the object's probe (`FindMatchingRows`); only where nothing else may rightly stop it matching (no `ProbeByName`, `VolatileHandles` or `Swap`) |
| `CompareAgrees` | ... the listing's birth-time compare agrees with `BtAgree` (`RecordChild`) |
| `KnownBtimeKept` | (action property) within a run, a file row that keeps its object keeps a known birth time |
| `RootBtimeIsTheRoots` | the root row's birth time is unknown or the root's it was written from |
| `KnownRootBtimeKept` | (action property) a root row written from the same root keeps a known birth time |
| `RecordedOutcomeAgrees` | the birth-time outcome the flight recorder writes for a row against an object is the one dcfs decides (the recorder's rule, `TracedKnown`; its C++ is the unit tests') |

Point (4) across a restart is (1) for the client's handles: the nodeid in a
handle is re-attached to the same object (its row survived) or answered
`ESTALE` (no row, or a row of a reissued id with a fresh generation, which
the kernel compares). Point (5), a filesystem without generations, is
`Evidence`: with only the handle's generation, or only the birth time,
everything holds (`MC_ident_power.cfg`, `MC_ident_btime.cfg`); with
neither, `limitations/ident_no_generations` shows what breaks.

Abstractions: a random generation is fresh (the design's 2^-32 per
reissued nodeid taken as zero); every request and every probe is one step
(the probe reads everything through one descriptor, which pins the inode:
no recycling can come between its reads); a power loss rolls back only the
database and the subvolume creates btrfs had not committed (`dcfs.tla`'s
crash states cover the rest of the backing filesystem's side; a create that
was not taken back counts as committed from then on);
a cached dentry answers as a probe would (`dcfs.tla`'s
`CacheNeverWrong`); the root is modelled only by its birth time, and a
power loss does not roll the root row back (`PowerLoss` leaves
`dbRootBt`); btrfs's identical handle
after its own power loss (audit F6, which the birth time catches) is not
modelled: every file on a backing has its own generation. Of row F1346: a
subvolume is a directory nobody unlinks through dcfs and nothing is ever made
in; a mount's root is one name, not a tree; two subvolumes on one tree id
have different generations (`limitations/ident_subvol_generation_collision`
shows what an equal one breaks: a collision of the hashes;
`limitations/ident_subvol_zero_uuid_later` the same for two all-zero
uuids), a subvolume's uuid is drawn again once at most, and dcfs's own
subvolume ioctls are not modelled. Of the clone-of-SOURCE plan's slice S3:
a subvolume elsewhere (`SubParent`: outside SOURCE, or nested one level
deep) lives from the start to the end and only a built handle reaches it;
the subvolumes of the directory are not nested in one another (a nested
one is unreachable by name, behind its parent's stub); the empty directory
with inode 2 that a snapshot shows where a nested subvolume was (the plan's
B9) is modelled only for its identity: dcfs makes its attributes from its
parent's at each lookup, as btrfs does (`DirCacheFS::PlaceholderAttr`);
an `RMDIR` of a subvolume through dcfs is refused with `EBUSY` (the plan's
B8: stricter than btrfs, which deletes an empty one) and is no step;
the window between `open_tree` and `mount_setattr` is taken on Linux 6.15,
the one release where it propagates; a `LOOKUP(nodeid, "..")` of a
subvolume is not modelled.

A subvolume without a uuid of its own, at Linux v6.18: a root item shorter than
the kernel's (written by a kernel older than its uuid field) or whose
`generation_v2` disagrees with its generation (last changed by such a kernel)
has every field from `generation_v2` on cleared and a random uuid drawn each
time it is read (`fs/btrfs/root-tree.c:btrfs_read_root_item`). The read root
stays in `fs_roots_radix` until the subvolume is deleted or the filesystem
unmounted (`fs/btrfs/disk-io.c:btrfs_insert_fs_root`,
`btrfs_drop_and_free_fs_root`, `btrfs_free_fs_roots`), so the uuid is fixed
while dcfs's clone keeps the filesystem mounted, and is written to disk only
when `fs/btrfs/root-tree.c:btrfs_update_root` next writes the item. Until then
each mount gives such a subvolume another uuid, so another generation, and the
client's handles of it `ESTALE`, never another object's: russ, 2026-12-04, "Yes"
to accepting it, row F1346's second question. The model has such subvolumes in
`OldRootItems`: a start may draw the uuid of any of them again (`NewClone`; a
run may have written some back), once each at
most, to a generation above every `GenOf`, so one no subvolume of its tree
id had (`RedrawGen`; a new hash equal to
an old one on the same tree id is `ident_subvol_generation_collision`'s
chance). `MC_ident_subvol_redrawn.cfg` checks that their handles never reach
another object; `limitations/ident_subvol_uuid_redrawn` shows them lost.

A root item written whole with an all-zero uuid is read as it is:
`GET_SUBVOL_INFO` reports zeros, and the kernel writes the item back
unchanged (row F1346 step (b)(v), pinned by
`kernel_facts_btrfs_subvol_test`'s `AnAllZeroUuidIsReportedAndKeptAsItIs`,
which writes such an item on the unmounted disk itself; Linux v6.12 and
v7.3 read and write it as v6.18 does). Neither of the kernel's creates
(`fs/btrfs/ioctl.c:create_subvol`,
`fs/btrfs/transaction.c:create_pending_snapshot`, Linux v6.18) writes one,
and a root item an older kernel wrote gets a random uuid at each read
(`OldRootItems`). btrfs-progs leaves an all-zero uuid on tree 5, the
FS_TREE (`mkfs.btrfs` v3.12 to v4.15: v4.15's
`mkfs/common.c:btrfs_create_tree_root` sets none, and commit 0a0a0355,
first in v4.16, added one; `btrfs-convert` before v6.10:
`convert/common.c:insert_temp_root_item`), and on `btrfs-convert`'s image
subvolume before v6.10 (`convert/main.c:create_subvol` in v6.9 copies the
FS_TREE's root item). btrfs-progs sets `generation_v2` to `generation`, so
the kernel's read never draws a uuid for these. Since v6.10 (commit
d3cf350e) `mkfs.btrfs` and `btrfs-convert` end with
`common/root-tree-utils.c:btrfs_rebuild_uuid_tree`, which gives every
all-zero uuid a random one. Tree 5 is never at a name below SOURCE, so only
the image subvolume can reach dcfs as a subvolume. No btrfs-progs sets an
`otransid`, and the kernel sets one only when it makes a root
(`fs/btrfs/ioctl.c:create_subvol`,
`fs/btrfs/transaction.c:create_pending_snapshot`, Linux v6.18), so such an
item's is 0, and russ's ruling (row F1346's first question: the low 32 bits
of the `otransid`, never 0) gives every such subvolume the one fixed value,
`ZeroHash`, which is also the hash of the zeros.

That is safe because such an item is written with its filesystem: no
subvolume had its tree id before it. It may still appear at a name of
SOURCE at any time, moved in from elsewhere in its filesystem
(`mv /mnt/ext2_saved /mnt/data/x` with SOURCE at `/mnt/data`), which the
model allows (`OobCreate`, with `ZeroFirstOnTree`;
`MC_ident_subvols.cfg`'s s4). What it forbids is an all-zero uuid that
follows another subvolume on its tree id, which no writer makes
(`MC_ident_subvol_zero_uuid.cfg` fails without the guard); `Unassume`'s
`"zero_uuid_later"` takes that back, and a handle then reaches the wrong
subvolume: `limitations/ident_subvol_zero_uuid_later`. A power loss may
take back the rename that moved it in, as it may a kernel's create.

### Configurations

Distinct states from TLC's report (run of 2026-11-04 in lane-6 on russ's
machine, 2 workers, load 7-12, other lanes running; row F332's birth time
grew every configuration). Row F1346's: runs of 2026-12-03 and (for
`MC_ident_subvols.cfg` and `MC_ident_subvol_redrawn.cfg`) 2026-12-04 in
lane-112, 1 worker. Rows F1346 and F1416 of 2026-12-10 (`MC_ident_mounts`,
`MC_ident_subvols`, `MC_ident_subvol_redrawn`, `MC_ident_files_subvols`,
`MC_ident_subvol_rollback`; the others' counts were unchanged): runs of
2026-12-10 from lane-112 on BuildBuddy's remote executors
(`--config=remote`). Row F1346 step (b)(v) (`MC_ident_subvols`,
`MC_ident_subvol_zero_uuid`): runs of 2026-12-16 from lane-106, the same
way.

| Configuration | Test (tier) | Checks | States | Time |
|---|---|---|---|---|
| `MC_ident.cfg` | `ident_test` (medium) | today's identity, ext4's evidence, names a, b (o1, o2), o3 recycling o1's inode number, 3 row ids, 2 handles, 1 crash; every property | 14,361 | 15 s |
| `MC_ident_oob.cfg` | `ident_oob_test` (medium) | as above with changes behind dcfs's back; every property | 69,511 | 58 s |
| `MC_ident_power.cfg` | `ident_power_test` (medium) | a power loss and a crash, the handle's generation the only evidence; every property but `ServedWhileLive` | 389,565 | 2 min 27 s |
| `MC_ident_power_oob.cfg` | `ident_power_oob_test` (medium, `long`, `largest`) | identity resolution under out-of-band changes with generation-only evidence (`MC_ident_power.cfg` with `OutOfBand`); every property but `ServedWhileLive`. Added when a named-open design was shown to break it (Phase 13 review, 2026-10-09) | 1,562,849 | 4 min 37 s |
| `MC_ident_btime.cfg` | `ident_btime_test` (medium) | the birth time the only evidence, changes behind dcfs's back; every property, and `LiveRowMatches`, `CompareAgrees`, `RecordedOutcomeAgrees` | 69,511 | 1 min 12 s |
| `MC_ident_btime_drop.cfg` | `ident_btime_drop_test` (medium) | row F332: as above with every kind of evidence and a probe that may omit or poison the birth time; every property, and `KnownBtimeKept` | 183,493 | 2 min 48 s |
| `MC_ident_subvols.cfg` | `ident_subvols_test` (medium) | row F1346: subvolumes s1 and s2 with one generation at a and b, s3 on s1's tree id later, s1 and s2 with all-zero uuids too (one fixed generation), s4 an all-zero uuid on a tree id of its own that appears at a name later (moved in), s5 with a tree id at or above `SubBase`, no file; changes behind dcfs's back, a power loss (which may take back a create) and a wipe; every property | 243,937 | 13 s |
| `MC_ident_subvol_redrawn.cfg` | `ident_subvol_redrawn_test` (medium) | row F1346: the above without all-zero uuids, s1 and s2 root items an older kernel wrote, whose uuids a start may draw again; every property but `ServedWhileLive` and `SubvolServedWhileLive` | 155,725 | 14 s |
| `MC_ident_subvol_zero_uuid.cfg` | `ident_subvol_zero_uuid_test` (medium) | row F1346 step (b)(v): `limitations/ident_subvol_zero_uuid_later`'s constants (s1 and s3, all-zero uuids on one tree id) under the default assumptions: `ZeroFirstOnTree` keeps s3 from following s1; `HandlesResolveToTheirObject` (fails without the guard) | 22 | 1 s |
| `MC_ident_mounts.cfg` | `ident_mounts_test` (medium) | row F1346: r1 mounted on a before the start, unmounted and mounted again on a or b behind dcfs's back, o3 created on o1's inode number, SOURCE's own mount unmounted and mounted again; every property, and `SourceBusyWhileServing` and `HostMountsKept` | 60,785 | 17 s |
| `MC_ident_decode.cfg` | `ident_decode_test` (medium) | the clone-of-SOURCE plan's slice S3: s1 at a, s2 beside SOURCE, s4 nested in s1, the client's built handles of s2 and s4, renames behind dcfs's back, a crash and a wipe; every property, and `SubvolServedWhileLive` and `OnlySourceDecoded`. Run of 2026-12-15 on BuildBuddy's remote executors | 64 | 0 s |
| `MC_ident_placeholder_subvol.cfg` | `ident_placeholder_subvol_test` (medium) | slice S5a's review: p1 at a, s1 at b on tree id 5, from `PlaceBase` - `SubBase` up but below `SubBase` (refused); the identity properties and `NodeidKindsDisjoint`. Run of 2026-12-16 on BuildBuddy's remote executors | 8 | 0 s |
| `MC_ident_placeholders.cfg` | `ident_placeholders_test` (medium) | the clone-of-SOURCE plan's slice S5a: snapshot placeholders p1 at a and p2 at b, each a nodeid from `PlaceBase` up from a counter and a random generation; a power loss (which rolls the counter back) and a wipe (which resets it); every property but `ServedWhileLive`, and `NodeidKindsDisjoint`. Run of 2026-12-16 on BuildBuddy's remote executors | 2,830 | 0 s |
| `MC_ident_files_subvols.cfg` | `ident_files_subvols_test` (medium) | row F1416: o1 at a, s1 at b, o3 on o1's inode number and s3 on s1's tree id later, s5 refused; changes behind dcfs's back, a power loss that may take back a subvolume create; every property but `ServedWhileLive`, and `NodeidKindsDisjoint` | 1,074,402 | 1 min 23 s |
| `MC_ident_subvol_rollback.cfg` | `ident_subvol_rollback_test` (medium) | row F1416: s1 made while dcfs runs, a power loss that may take its create back, s3 on its tree id later; every property, and `NodeidKindsDisjoint` | 640 | 0 s |
| `MC_ident_target.cfg` | `ident_target_test` (medium) | Phase 14's identity, a crash, a power loss and a cache wipe; every property | 255,351 | 1 min 30 s |
| `MC_ident_net.cfg` | `ident_net_test` (medium) | step 14.10: today's identity on an NFS client (`NfsEvidence`), a server outage answering a transient `ESTALE`, a crash, and the backing swapped between runs for one with another identity whose o4 has o1's handle bytes (refused, then cold); every property | 63,030 | 26 s |
| `MC_ident_net_root_btime.cfg` | `ident_net_root_btime_test` (medium) | row F332: `limitations/ident_net_same_identity.cfg` with the birth time as evidence and a swapped backing whose root has another birth time: the start refuses it; `HandlesResolveToTheirObject`, `RootBtimeIsTheRoots` | 1,123 | 4 s |
| `MC_ident_net_root_btime_drop.cfg` | `ident_net_root_btime_drop_test` (medium) | row F332: as above with a root probe that may omit or poison the birth time; the same, and `KnownRootBtimeKept` | 2,377 | 10 s |
| `MC_ident_target_net.cfg` | `ident_target_net_test` (medium) | step 14.10: Phase 14's identity on an NFS client (no open by number), a crash, a server outage; every property | 9,945 | 9 s |

Coverage (`-coverage 1`): every action fires where its constants allow it
(`SubLookup` needs `Subvols`, `OobMount` `MountRoots`, `MountLookup`
`MountRoots` and `"recursive_clone"`, `"shared_propagation"` or
`"clone_then_private"` in `SubvolBugs`, `MadePrivate` `"clone_then_private"`,
`PowerLoss` and `Persist` a power loss, `Wipe` a wipe, the `Oob*` actions
`OutOfBand`, `ProbeStat` and `ProbeRead` `ProbeByName`); `Access` fires only
where a row can outlive its object (out-of-band changes, or Phase 14 after a
power loss), which under exclusive access today it cannot. `DotLookup` adds no
state the lookups did not reach already (it makes the same kernel inode).

### Known bugs and limitations

Each is a test that passes only if TLC reports the expected violation (small
tier, a few seconds each).

| Variant | Bug | Expected | The counterexample |
|---|---|---|---|
| `known_bugs/ident_skip_identity_statx` | `OpenNode` without `VerifyBackingIdentity`, on a filesystem whose handles carry no generation | `HeldResolvesToItsObject` | look a up (o1); behind dcfs's back, unlink a and create o3 on o1's inode number: the nodeid the kernel holds for o1 resolves to o3 |
| `known_bugs/ident_probe_by_name_handle_first` | a probe reading by name (statx, handle, generation), not through one descriptor; no birth time | `HeldResolvesToItsObject` | the statx of a reads o1; a is replaced by o3 on o1's inode number; the handle and generation read o3's: the row made for o1 matches o3 |
| `known_bugs/ident_probe_by_name_gen_first` | the same with the generation read first | `HeldResolvesToItsObject` | the same behavior |
| `known_bugs/ident_generation_from_counter` | a row's generation following from its id (a counter) | `OneHandleOneObject` | look a up (row 1, generation 1); the client takes its handle; a power loss loses the row; look b up: row 1, generation 1, for o2 |
| `known_bugs/ident_rowid_from_max` | row ids as `MAX(id) + 1`, not `AUTOINCREMENT` (the rows' half of step 12.4b's stub fix) | `NoBadInode` | look a up (row 1); unlink a; look b up: row 1 again with another generation while the kernel holds row 1's inode |
| `known_bugs/ident_subvol_shared_nodeid` | row F1346: every subvolume at one nodeid (the rejected design) | `NoBadInode` | look a up (s1: nodeid `SubBase`, generation 4); look b up (s4: the same nodeid, generation 6) while the kernel holds s1's inode |
| `known_bugs/ident_subvol_no_tree_limit` | row F1346: a tree id at or above 2^63 served, not refused | `NoBadInode` | look b up (s5, tree id 9 with `SubBase` 8: nodeid 1, generation 7); look a up: o1 gets row 1, nodeid 1, with another generation while the kernel holds s5's inode |
| `known_bugs/ident_recursive_clone` | row F1346: the clone taken with `AT_RECURSIVE` | `NoMountServed` | r1 is mounted on a when dcfs starts; look a up: the clone holds r1, and the reply is its root |
| `known_bugs/ident_shared_propagation` | row F1346: the clone left a peer of SOURCE's mount, not made private | `NoMountServed` | dcfs starts; r1 is mounted on a behind dcfs's back and propagates into the clone; look a up: the reply is r1's root |
| `known_bugs/ident_source_not_held` | row F1346 step (d): a start takes only its clone, no descriptor on SOURCE's own mount (`MC_ident_mounts` with `"no_source_hold"`) | `SourceBusyWhileServing` | behind dcfs's back, r1 at a unmounted, then SOURCE's mount, while dcfs runs |
| `known_bugs/ident_clone_window` | the clone-of-SOURCE plan's slice S3: the clone made in the host's namespace, then made private (`"clone_then_private"`), on Linux 6.15 | `NoMountServed` | dcfs stops; the host unmounts r1 from a; a start clones; r1 is mounted on b before the `mount_setattr` and propagates; look b up |
| `known_bugs/ident_requests_in_private_ns` | the plan's slice S3: dcfs's requests made from the private namespace its start made the clone in (`"requests_in_private_ns"`) | `HostMountsKept` | the host unmounts r1 from a and mounts it on b; dcfs unlinks b: its namespace has no mount there, so no `EBUSY`, and the host's mount is detached |
| `known_bugs/ident_decode_outside_source` | the plan's slice S3: the decode with no below-SOURCE check (`"no_below_check"`) | `OnlySourceDecoded` | the client presents its built handle of s2 (outside SOURCE) or s4 (nested in s1): the reply is that subvolume |
| `known_bugs/ident_decode_crosses_subvols` | the plan's slice S3: the decode's walk up from the subvolume's root goes on across another `st_dev` to the clone's root (`"walk_crosses_subvols"`, the walk as slice S5b first wrote it) | `OnlySourceDecoded` | the client presents its built handle of s4, nested in s1: the walk reaches the clone's root through s1, and the reply is s4 |
| `known_bugs/ident_tree_limit_at_subbase` | S5a's review: tree ids refused only from `SubBase` (`"tree_limit_at_subbase"`), not `PlaceBase` - `SubBase` | `NodeidKindsDisjoint` | look b up: s1, tree id 5, gets nodeid 13, a placeholder's |
| `known_bugs/ident_placeholder_fixed_generation` | S5a's review: generation 1 for every placeholder (`"placeholder_fixed_gen"`, as 7109adc31 had it) | `HandlesResolveToTheirObject` | look p1 up (nodeid 12, generation 1); the client takes its handle; stop, wipe, start; look p2 up (nodeid 12 again, generation 1): the handle of p1 is accepted and reaches p2 |
| `known_bugs/ident_files_subvols_wrap` | row F1416: `MC_ident_files_subvols` with a tree id at or above 2^63 served (`"no_tree_limit"`) | `NodeidKindsDisjoint` | behind dcfs's back, s1 at b deleted and s5 made there; look b up: s5 at nodeid 1 |
| `known_bugs/ident_subvol_otransid_rollback` | row F1416: `MC_ident_subvol_rollback` with the `otransid` as every subvolume's generation (`"otransid_generation"`, the design before russ's ruling of 2026-12-04) | `HandlesResolveToTheirObject` | s1 made at a while dcfs runs; look a up; the client takes its handle; a power loss takes s1's create back; start; s3 made on its tree id with its `otransid`: the client's handle of s1 reaches s3 |
| `limitations/ident_wipe` | today: a cache wipe | `ServedWhileLive` | look a up; the client takes its handle; stop; wipe; start: `ESTALE` for a live object (README: handles do not survive deleting the database) |
| `limitations/ident_power_loss` | today: a power loss | `ServedWhileLive` | look a up (its row not yet durable); the client takes its handle; power loss; start: `ESTALE` for a live object (README: handles of objects first recorded since the last durable commit) |
| `limitations/ident_no_generations` | no generation in the handle, no `FS_IOC_GETVERSION`, no birth time | `ReuseDetected` | look a up; unlink a; the kernel evicts it; create o3 on o1's inode number; power loss (the deletion of a's row is lost, the dirty mark is not); the start's probe reaches o3 and keeps the row for it |
| `limitations/ident_target_out_of_band` | Phase 14 with a recycling behind dcfs's back | `NoBadInode` | look a up (inode 1, o1's generation); a unlinked behind dcfs's back; create b: o3 gets inode 1, and the reply's generation makes the kernel mark the old inode bad (`EIO`). Today's identity gives o3 a new nodeid (`MC_ident_oob.cfg`) |
| `limitations/ident_target_uncached_nodeid` | Phase 14 with a recycling behind dcfs's back, a held nodeid whose row went | `HeldResolvesToItsObject` | look a up; a replaced behind dcfs's back by o3 on the same inode number; a request finds the row stale (`ESTALE`, the row goes); the next request opens inode 1 by number and reaches o3. Only `LOOKUP(".")` has the kernel compare generations: Phase 14 must compare the generation it handed out in this mount (or answer `ESTALE`) for every other request on a nodeid without a row |
| `known_bugs/ident_net_no_source_check` | step 14.10: a start that does not compare the backing's identity | `HandlesResolveToTheirObject` | look a up (o1, row 1); the client takes its handle; stop; the backing is swapped (o4 at a, with o1's handle bytes); start without the check: the client's handle is accepted from row 1 and decodes to o4 |
| `known_bugs/ident_net_forget_on_error` | step 14.10: a row forgotten on any error during a server outage, not only on a confirmed `ESTALE` | `ServedWhileLive` | look a up; the client takes its handle; the server goes down; a request on row 1 fails and the row goes; the server comes back: the client's handle of the live o1 is `ESTALE` |
| `known_bugs/ident_net_unconfirmed_estale` | step 14.10's review: a row forgotten on an `ESTALE` the parent check did not confirm (today's code at depth two: a parent's `ESTALE` taken as "gone", while on NFS a parent opens from the client's inode cache and its statx gets the transient `ESTALE`; 14.10b fixes it) | `ServedWhileLive` | look a up; the client takes its handle; the server goes out answering `ESTALE`; a request on row 1 forgets the row; the server comes back: the client's handle of the live o1 is `ESTALE` |
| `limitations/ident_net_same_identity` | step 14.10: the backing swapped between runs for one presenting the same root handle: two filesystems under one fsid number, on one server or two (the guarantee of a fsid unique across every server the database is used with) | `HandlesResolveToTheirObject` | as `ident_net_no_source_check`, with the check passing |
| `limitations/ident_net_swap_while_running` | step 14.10: the swap while dcfs runs (the guarantee of no replacement) | `HeldResolvesToItsObject` | look a up; the backing is swapped: the nodeid the kernel holds for o1 decodes to o4 |
| `limitations/ident_net_volatile_handles` | step 14.10: a server that hands out new handles after an outage (the guarantee of a unique, fixed fsid) | `ServedWhileLive` | look a up; the client takes its handle; an outage; the server comes back with new handles: row 1 no longer decodes, and the client's handle of the live o1 is `ESTALE` |
| `limitations/ident_target_net_wipe` | step 14.10: Phase 14 on an NFS client, a cache wipe | `ServedWhileLive` | look a up; the client takes its handle; stop; wipe; start: no row, and no open by number, so `ESTALE` for a live object until something finds it by name |
| `limitations/ident_subvol_tree_reuse_while_up` | row F1346: a tree id handed out again while dcfs runs (btrfs does not) | `HeldResolvesToItsObject` | look a up (s1: nodeid `SubBase` + 1, generation 4); behind dcfs's back, s1 deleted and s3 made at a on its tree id: the nodeid the kernel holds for s1 reaches s3 |
| `limitations/ident_subvol_generation_collision` | row F1346: one tree id, one generation, two subvolumes (a collision of the uuids' hashes, a chance of 2^-32 per reuse) | `HandlesResolveToTheirObject` | look a up (s1); the client takes its handle; stop; behind dcfs's back, s1 deleted and s3 made at a on its tree id with its generation; start: the client's handle of s1 decodes to s3 |
| `limitations/ident_subvol_zero_uuid_later` | row F1346: `Unassume`'s `"zero_uuid_later"`, two all-zero uuids on one tree id, the second following the first on that tree id (no writer makes one); TLC stops at the violation after 34 distinct states | `HandlesResolveToTheirObject` | look a up (s1, an all-zero uuid: the fixed generation); the client takes its handle; stop; behind dcfs's back, s1 deleted and s3 written at a on its tree id with an all-zero uuid; start: the client's handle of s1 decodes to s3 |
| `limitations/ident_subvol_uuid_redrawn` | row F1346: a root item an older kernel wrote, its uuid drawn again at the next mount (accepted, russ, 2026-12-04) | `SubvolServedWhileLive` | look a up (s1, generation 4); the client takes its handle; stop; start, the superblock opened again: s1's uuid drawn again (generation 8), so the client's handle of the live s1 is `ESTALE` |
| `limitations/ident_btime_only_drop` | row F332: the birth time the only evidence, and a probe may omit it | `ReuseDetected` | look a up, the probe omitting the birth time (the row records none); behind dcfs's back, unlink a and create o3 on o1's inode number: a probe of o3 matches o1's row. The class of `ident_no_generations` |

Row F332's cells (`docs/plan/notes/btime-design-2026-11-02.md` section 5), one
per case but C5, the stubs' birth time (the model has no stubs), each on a fixed
base configuration with one member of `BtimeBugs` put back (today's code, or a
wrong fix the case guards against).
A "poisoned" probe is one whose `STATX_BTIME` is clear with a dummy in the
field; "omits" is one with neither.

| Variant | Case: base, `BtimeBugs` | Expected | The counterexample |
|---|---|---|---|
| `known_bugs/ident_btime_unmasked_match` | C1a: `MC_ident_btime_drop`, `upsert_raw` | `LiveRowMatches` | look a up, poisoned: the row stores the dummy, and o1's probe no longer matches it |
| `known_bugs/ident_btime_unmasked_verify` | C1b: as above | `ServedWhileLive` | the same lookup; the client takes its handle: the reopen compares the dummy with o1's birth time, `ESTALE` |
| `known_bugs/ident_btime_unmasked_kept` | C1c, the listing's stored dummy: as above | `KnownBtimeKept` | look a up; look it up again, poisoned: the dummy replaces the known birth time |
| `known_bugs/ident_record_child_raw` | C1c, the listing's compare: `MC_ident_btime_drop`, `record_child_raw` | `CompareAgrees` | look a up; look it up again, poisoned: the raw compare calls the row different |
| `known_bugs/ident_btime_overwrite` | C2a: `MC_ident_btime_drop`, `upsert_overwrite` | `KnownBtimeKept` | look a up; look it up again, omitted: the row's birth time becomes unknown |
| `known_bugs/ident_refresh_overwrite` | C2b: `MC_ident_btime_drop`, `refresh_overwrite` | `KnownBtimeKept` | look a up; a refresh of its nodeid omits the birth time and overwrites it |
| `known_bugs/ident_btime_zero_unknown` | C3: `MC_ident_btime`, `ZeroBt` o1's, `zero_unknown` | `ReuseDetected` | look a up (o1's birth time is the epoch, read as unknown); behind dcfs's back, unlink a and create o3 on its inode number: o3's probe matches the row |
| `known_bugs/ident_refresh_unmasked` | C4: `MC_ident_btime_drop`, `refresh_raw` | `ServedWhileLive` | look a up; the client takes its handle; a poisoned refresh stores the dummy: `ESTALE` |
| `known_bugs/ident_unknown_as_zero` | C6a, C6b: `MC_ident_btime_drop`, `ZeroBt` no object's, `unknown_as_zero` | `ServedWhileLive` | look a up, omitted: the row stores the epoch as known; the client takes its handle: `ESTALE` |
| `known_bugs/ident_root_no_btime` | C7: `MC_ident_net_root_btime`, `root_no_btime` | `HandlesResolveToTheirObject` | look a up; the client takes its handle; stop; swap for a backing whose root has another birth time; the start does not compare it: the handle reaches o4 |
| `known_bugs/ident_trace_zero_unknown` | C8: `MC_ident_btime`, `ZeroBt` o1's, `trace_zero_unknown` | `RecordedOutcomeAgrees` | look a up (o1's birth time the epoch): against o2 dcfs decides "other", the recorder's rule "unknown"; the cell checks the rule (R10), not the `Key` and `Probe` encoding, which the red test T22 checks |
| `known_bugs/ident_root_unmasked` | C9a: `MC_ident_net_root_btime_drop`, `root_raw` | `RootBtimeIsTheRoots` | stop; a start whose root probe is poisoned stores the dummy in the root row |
| `known_bugs/ident_root_overwrite` | C9b: as above, `root_overwrite` | `HandlesResolveToTheirObject` | stop; a start whose root probe omits the birth time empties the root row's; look a up; the client takes its handle; stop; swap; the start agrees with the unknown birth time: the handle reaches o4 |
| `known_bugs/ident_reinstate_unmasked` | C9c: `MC_ident_btime_drop`, `reinstate_raw` | `ServedWhileLive` | look a up; unlink a (the kernel holds it); the client takes its handle; LINK it back, poisoned: the new row stores the dummy, `ESTALE` |
| `known_bugs/ident_refresh_root_unmasked` | C9d: `MC_ident_net_root_btime_drop`, `refresh_raw` | `RootBtimeIsTheRoots` | a poisoned refresh of the root stores the dummy in the root row |
| `known_bugs/ident_refresh_root_overwrite` | C9e: as above, `refresh_overwrite` | `KnownRootBtimeKept` | a refresh of the root that omits the birth time empties the root row's |

### The order of the handle and the generation (step 26.3's question)

`docs/design.md`'s population policy listed the generation before
`name_to_handle_at`; the code (`ProbeObject`, `ParentOf`, `Probe`) reads
the handle first. Neither order matters, because both reads, and the
statx before them, go through one `O_PATH` descriptor opened on the name:
`name_to_handle_at(fd, "", AT_EMPTY_PATH)` encodes the inode the
descriptor's dentry pins (`fs/fhandle.c`, `do_sys_name_to_handle` ->
`exportfs_encode_fh`), and `FS_IOC_GETVERSION` reads `i_generation` of
the same inode through a reopen of `/proc/self/fd/N`, which resolves to
the descriptor's own path, not to the name. While the descriptor is open
the inode cannot be evicted, so its number cannot be freed and handed to
another object (ext4 frees an unlinked inode's number in
`ext4_evict_inode`; xfs and btrfs likewise at the last reference). The
only thing that changes `i_generation` of a live inode is ext4's
`EXT4_IOC_SETVERSION`, which needs the owner or `CAP_FOWNER` and is
refused with `metadata_csum` (mkfs's default); between the two reads,
either order is then still fail-safe: the handle's generation and the one
recorded disagree, and the decode (`ext4_nfs_get_inode` compares the
handle's generation) or `VerifyBackingIdentity` answers `ESTALE`. The
known-bug variants above show what the descriptor buys: with reads by
name, a recycling between the statx and both identity reads goes
unnoticed in either order (only the birth time, from the statx, would
catch it); one between the two identity reads is caught in either order.
The design doc now gives the code's order and this reason.

### Trace validation of identities

`IdentTrace.tla` validates one nodeid's identity trace against
`ident.tla`, as `LifetimeTrace.tla` does its lifetime (same validator,
same depth rule). The recorder writes these traces only when made with
`identities` (the forged-request harness's `StartTrace()` does; the
guests' recorder does not), on lines `DCFS-IDENT <trace> <nodeid> <json>`.
A trace begins at the entry reply dcfs counts first; a subvolume's nodeid
(row F1346: it has no row) is not traced.

| Line | From | Model step (`IdentTrace.tla`) |
|---|---|---|
| `reply` (`via`, `fgen`) | `LifetimeChanged` `kLookup`, `kCreated`, `kTmpfile`: an entry reply; `fgen`, the generation it carried, is the row's (read from the database: nothing writes it between `EntryFor` and the event) | `T_IdReply`: the row exists, and every reply of one incarnation carries the same generation (`NoBadInode`). Today (`Target = FALSE`) the nodeid's row never went in this trace (no nodeid is handed out twice: `AUTOINCREMENT`). Under Phase 14 (14.3, `Target = TRUE`, `trace_tests/ident_target.cfg`) the nodeid is the inode number, which comes back: after its row went and the kernel holds no inode for it, a reply may carry another generation (`ident_nodeid_reused`; today's cfg rejects the same trace, `ident_nodeid_reused_today`); while the kernel holds it, or when its row never went, it may not (`ident_nodeid_reused_while_held`, `ident_generation_changed_after_forget`); the return resets "gone", so a third generation needs another row going (`ident_nodeid_reused_twice`) |
| `forget` | `kForgot`, `kForgotInBatch` | `T_IdForget` |
| `resolve` (`outcome`; `ino`, `gen`, `bt`) | `IdentityResolved`, the event added for this model: `OpenNode`'s decision (`served`, `stale_handle`, `mismatch`), and whether the inode number, generation and birth time of the object reached are the row's (`same`), another (`other`), or `unknown` (a birth time is unknown when either side's `KnownBtime` flag is false, so a known epoch is known) | `T_IdResolve`: `served` exactly when `ident.tla`'s identity check (`SameObject`, or anything with `BugSkipVerify`) says the reached object is the row's; a stale or mismatched reopen makes the row go next |
| `refresh` (`st.bt`) | a committed `WriteAttrs` of the row (`Refresh`, `RefreshRoot`), the line recorded when the event fires, after the write's own transaction commits -- on the listing and resolve paths (RecordChild's `ReconcileAttrs`) inside the outer populate or `ResolveName` transaction, before it commits; the early line cannot hide a lost birth time, and if the outer transaction rolls back a later refresh line can at worst be falsely rejected by `T_IdRefresh`, only when the backing stops reporting a birth time it reported before: the recorder writes it on `AttrsFilled` with `recorded` (a fill's or a held fill's), on `OutOfBandChange` (ReconcileAttrs's adoption) and on `AttrsWritten` (RecordNewLink's write of the link source); a skipped write changes no row and has no line; the synthetic traces `ident_refresh_keeps_btime` and `ident_refresh_lost_btime` show the step on its own | `T_IdRefresh`: the row keeps a known birth time (`KnownBtimeKept`); the line must carry `st.bt` |
| `gone` | `InodeForgotten` | `T_IdGone` |
| `destroy`, `crash`, `restart`, `start` | `Destroyed`, `RunStarting`, `RunStarted` | `T_IdRun`: the kernel holds no inode any more; the row stays |

Every line carries whether the nodeid has a row (`st.row`) and, when it
has, the row's birth time known flag (`st.bt`: `"known"` or `"unknown"`,
NULL unknown, a stored 0,0 the epoch; the line leaves `st.bt` out when the
row is gone) and, at a reply or `FORGET`, dcfs's lookup count (`lk`), which
the model's state must equal. Why the event was added: nothing else
observed a reopen's outcome.
A stale or mismatched reopen deletes the row (`InodeForgotten`), but that
event does not say why, and a served reopen had no event at all. The rest
maps onto existing events. What stays model-only: the backing objects and
their recycling (a stale handle's object freed or recycled is free in the
trace), the generations themselves (the trace sees only whether two are
equal), the NFS client's handles and the kernel's generation comparison,
power losses and wipes (no harness test makes one).

A scenario whose invalidation of a row behind the other models' backs
would end their traces (a step neither `dcfs.tla` nor `lifetime.tla` nor
`reval.tla` has) records only identity traces
(`StartTrace(/*identities_only=*/true)`: the recorder made without
`directories`, `files` and `lifetimes`). The scenarios written for this
model are `IdentityCheckRefusesAnotherObjectBehindTheHandle` (the row's
recorded generation made not the object's, as a recycling behind dcfs's
back looks where the handle carries no generation: the reopen is
`mismatch`, the row goes, the nodeid's `LOOKUP(".")` gets `ESTALE`, the
name a new nodeid and generation) and
`OutOfBandReplacementGetsEstaleFromItsHandle` (the file unlinked and
created again behind dcfs's back: `stale_handle`). `formal/trace_tests/`
keeps them as `ident_mismatch.log` and `ident_stale_handle.log`
(`//formal:trace_ident_stale_handle_test`: valid), and
`//formal:trace_ident_mismatch_test` checks it against the real model
(valid) and `//formal:trace_ident_mismatch_skip_identity_statx_test`
against `known_bugs/ident_skip_identity_statx` as the model
(`--ident-cfg`, `trace_tests/ident_skip_identity_statx.cfg`), which must
reject it at the `mismatch` reopen:

```
trace_validate: rejected: ident/t@2: the model explains 2 of 5 events; the first it cannot (event 3):
  {"i":4,"c":"IdentityResolved","ev":"resolve","outcome":"mismatch","ino":"same","gen":"other","bt":"same","st":{"row":true}}
```

The gaps: the guest recorder writes no identity traces, so the real
kernel's `LOOKUP(".")` reconnections and its NFS handles are checked only
by `handles_test` and `nfs_test`, not against the model; no traced run has
a power loss, a wipe or a recycling the handle does not show (the harness
fakes one by changing the row's recorded generation).

## The durability model

`durability.tla` (step 25.28b) answers one question `dcfs.tla` cannot,
having no clock: how old a cache commit can a power loss take away? Its
abstraction of the cache database is `dcfs.tla`'s (step 12.14's, checked
against SQLite by `sqlite_durability_test`): a normal commit may be lost,
a kSync one may not, nor any commit before one, and a durable point (an
fsync of the WAL) makes every commit so far durable. To it the model adds
a discrete clock and keeps only what the question needs:

| Variable | Meaning | In dcfs |
|---|---|---|
| `since` | ticks since the last sync point | `DirCacheFS::last_sync_` |
| `oldest` | ticks since the first commit a power loss may lose (`None`: nothing to lose) | the WAL frames since its last fsync |
| `dirty` | the dirty set may be non-empty | `DirCacheFS::SyncDue` |
| `busy`, `due` | a request is being served; its sync point's durable point is due | `DirCacheFS::durable_point_due_` |
| `failed` | an fsync of the WAL failed since the start, a durable point's, a kSync commit's or SQLite's checkpoint's; stays set until the run ends | its WARNING, or the request's `EIO` |
| `poisoned` | the run knows that failure (row F1581) and ends (step 25.28d): it serves no other request, makes no kSync commit and replies OK to no FSYNC | `sqlite3::Connection`'s `wal_->failure`, `SessionLoop::Run`'s end |
| `unsynced` | the backing holds a change not yet durable on its disk (a phase 1's syscall; a sync point's syncfs, or a power loss, ends it) | the backing's page cache |
| `owedSync` | a fresh database's start has not synced the backing yet | `cache_state.sync_owed` |
| `filledUnsynced` | a fill recorded a backing change not yet durable that no dirty row covers (history) | (checking only) |
| `age` | ticks since the dirty set's oldest row (0 while it is clean) | `Context::dirty.any_since` |
| `period`, `expiry` | the kernel's `vm.dirty_writeback_centisecs` and `vm.dirty_expire_centisecs`, in ticks (row F1062) | `/proc/sys/vm` |
| `seenPeriod`, `seenExpiry`, `changed` | the same as dcfs last read them; a change its watch has queued and it has not read yet | `Context::writeback`, `WritebackWatch` |
| `owed`, `ended` | the request started with a losable commit a period old (`MaxAge` old with no period); the last step ended a request | (checking only) |
| `early`, `zeroPoint` | a syncfs ran for a row younger than the kernel's expiry; a sync point ran with no row due at a period of zero (each with no change queued) | (checking only) |
| `fsynced` | an FSYNC replied OK and nothing committed since | (checking only) |

| Action | What it does | dcfs |
|---|---|---|
| `Commit` | A normal commit (a fill, a phase 3); not before a fresh database's owed sync (not under `BugFillBeforeOwedSync`) | every transaction at `Durability::kNormal` |
| `Phase1` | A kSync commit that marks a row dirty: everything so far durable (`Durable`: unless a durable point failed before it); not in a `poisoned` run, whose connection refuses it with its failure | `BeginMutation`, `Connection::Transaction` |
| `Phase1Fails` | The same, its COMMIT's fsync of the WAL failing: rolled back, the mutation replies `EIO`; sets `failed`, and `poisoned` (row F1581; not under `BugCommitErrorForgotten`) | `Connection::RunTransaction` |
| `AutoCheckpoint` | SQLite's own checkpoint, every 1000 pages (`Durable` too) | SQLite, under dcfs's wal hook |
| `AutoCheckpointFails` | The same, failing (an I/O error of the cache disk): sets `failed`, and `poisoned` (row F1581; not under `BugCheckpointErrorIgnored`) | `CheckpointAfterCommit` in `dcfs/sqlite.cc` |
| `Start` | A request starts: the sync point first if one is due (`PointDue`: a period since the last; with a period of zero, only for a due row, at most once an expiry), whose backing half runs only for a row as old as the expiry (`RowDue`, `SyncNow`); not in a `poisoned` run | `DirCacheFS::MaybeSyncNow`, `SyncDue` |
| `Fsync` | An FSYNC or FSYNCDIR (step 25.28b): a sync point of a file that runs no `syncfs` (the clock and the dirty set stay), but the cache's durable point before its reply; only while not `poisoned` | `DirCacheFS::Fsync`, `Fsyncdir`, `MakeCacheDurable` |
| `FsyncFails` | The same with a durable point that fails (its fsync, or the failure the connection holds): the request replies `EIO`, and the run is `poisoned` | the same |
| `Finish` | The request ends: its reply, then the durable point if one is due; not in a `poisoned` run, whose request ends the run | `DirCacheFS::FinishSyncPoint` |
| `DurablePointFails` | The same with a durable point that fails (an I/O error of the cache disk): the run is `poisoned`, and its request's end is the run's | its WARNING, `SessionLoop::Run` |
| `DiscardAndRestart` | A `poisoned` run ends with its cache renamed aside, and the next start makes a fresh one: nothing is left to lose, and no dirty row; the backing's changes not yet durable stay, so it owes a sync (`owedSync`; not under `BugDiscardSkipsSync`) | `main.cc`'s `DiscardIfPoisoned`, the first mount's path |
| `OwedSync` | A fresh database's start syncs the backing before it caches anything or serves (`Commit`, `Phase1` and `Start` wait for it) | `InitRoot`'s `SyncIfOwed` |
| `Tick` | One tick of time passes (saturating at `MaxAge`) | the clock |
| `Change` | The kernel's settings change (a write to `/proc/sys/vm`), queuing an event on dcfs's watch | an administrator's `sysctl` |
| `MissedChange` | The same through another proc mount: no event (only with `ChangesMissed`) | the same |
| `SeeChange` | Between requests, dcfs reads the queued event and both values again | `WritebackWatch::OnChanges` |
| `PowerLossAndRestart` | The commits a power loss may lose are lost; the next process's clock starts | `StartRun` |

`SyncNow` resets the clock, clears the dirty set (`ClearDirty`, a normal
commit) if it may be non-empty, and leaves the durable point due, which
the request's end runs. Commits may come at any moment, not only inside
requests, in any number: a request may run for many intervals on a slow
backing. That only adds behaviors. Requests do not overlap: dcfs serves
one at a time, and the durable point comes before it serves the next.

A durable point that fails is not repaired by a later one. Linux reports
a writeback error to one fsync only: "After an error has been reported on
one request, subsequent requests on the same file descriptor should
return 0, unless further writeback errors have occurred"
(`Documentation/filesystems/vfs.rst:718`, Linux v7.3-rc7), and the pages
it could not write may never reach the disk (ext4 ends their writeback
without dirtying them again, `fs/ext4/page-io.c:114`). SQLite's recovery
stops at the first WAL frame whose checksum chain breaks, so every commit
after the gap is lost with it, kSync commits included. So `failed` stays
set until the run ends, and every durable point after a failure leaves
`oldest` as it is (`Durable`). So the first failure poisons the run
(`poisoned`, step 25.28d; row F1581 made the connection hold it): the
request it failed in replies `EIO`, the run serves no other request,
makes no kSync commit and replies OK to no FSYNC, and it ends with its
cache database renamed aside (`DiscardAndRestart`), so that the next
start makes a fresh one rather than recover a WAL with a gap. A power
loss before the rename is an ordinary one: recovery stops at the gap,
which comes after the last durable point that succeeded, so it loses
only what `oldest` says a power loss may lose. The failure may be a
kSync commit's, which SQLite rolls back, or SQLite's
own checkpoint after a commit, which fsyncs the
WAL before it copies a frame (`walCheckpoint` in `wal.c`): SQLite's hook
for it, `sqlite3WalDefaultHook` (`main.c`, SQLite 3.53.4), returns
`SQLITE_OK` whatever the checkpoint returned, and the error it consumed
is gone from the next fsync, so dcfs runs that checkpoint from a hook of
its own that records a failure of the cache's storage
(`dcfs/sqlite.cc`'s `CheckpointAfterCommit`; `sqlite_durable_test`'s
`FailedAutocheckpointFailsEveryLaterDurablePoint`). `dcfs.tla`'s
`dbOpts` makes the same assumption as the abstraction above and does not
model this.

Properties, each with no exception for a failed fsync of the WAL, which
ends the run: `FailureKnown` says that every failed fsync of the WAL
poisons the run (`failed => poisoned`); `NoFillOfUnsynced` says that no
fill records a backing change not yet durable that no dirty row covers;
`UnsyncedIsDirty`, its reason, says that once
a start may cache, every change the backing holds not yet durably is
covered by a dirty row (`unsynced /\ ~owedSync => dirty`), so a fresh
database, which has none, syncs the backing first; `BoundAtRequestEnd`, the bound,
says that a request that starts while a commit a power loss may lose is
an interval old (`owed`) ends with every commit durable
(`oldest = None`); `LostOnlySinceSync`, the reason, says that between
requests every commit a power loss may lose came after the last sync
point (`oldest <= since`); `FsyncedDurable` says that once an FSYNC has
replied OK, and
until the next commit, a power loss loses nothing (`oldest = None`): what
the FSYNC's durable point is for, the inode rows an NFS client's handles
name among it. (`dcfs.tla`'s
`FsyncedCacheDurable` says the same of `FsyncDurable`, in the
`MC_litmus_fsync_*` configurations.) The bound is at requests, not at
every moment: with no timer (docs/style.md, "No timers") an idle daemon
runs nothing, so its last interval's commits wait for its next request.
Row F1062 adds the rule [A dirty row drives no syncfs before the kernel's
own writeback](/docs/rules/design/dirty-row-no-sooner.md): `NoEarlySyncfs`
says that no syncfs runs for a row younger than the kernel's expiry, and
`NoPeriodicPointAtZero` that with the kernel's periodic writeback off no
sync point runs but for a row past it; both except while a change of the
settings is queued and dcfs has not read it yet. The settings change at any
moment; the safety properties hold whatever they are, and with a change the
watch misses too (`limitations/durability_missed_change.cfg` checks them
there); only the rule can then fail, in the direction of a sync sooner than
the kernel's. `MC_durability.cfg` checks all eight with periods of two and
three ticks and expiries of none and two (18580 distinct states, 2026-12-18;
578 before row F1062); `MC_durability_zero.cfg` with periods of zero and
two, all but `BoundAtRequestEnd` (18635). Before row F1062,
`MC_durability.cfg` checked the six at an interval of three ticks (578
distinct states). The limitation, a small test that expects its property
violated:

| Configuration | Property | What it shows |
|---|---|---|
| `limitations/durability_idle.cfg` | `LostWithinInterval` (`oldest = None \/ oldest < MaxAge`), the bound at every moment | with no timer an idle daemon runs nothing: a commit, then time passing with no request |
| `limitations/durability_zero_period.cfg` | `BoundAtRequestEnd`, with the kernel's periodic writeback off | no periodic sync point: a fill, ticks, a request that starts and ends with the fill still losable |
| `limitations/durability_missed_change.cfg` | `NoEarlySyncfs`, with a change the watch misses | the expiry raised through another proc mount, a dirty row, ticks to the old expiry, a request whose sync point syncs it |

Known bugs, the code before this step, row F1581's and step 25.28d's, and
one change the properties must catch (`Bug*` constants, FALSE in the real
configuration; small tests):

| Variant | Bug | Expected | The counterexample |
|---|---|---|---|
| `durability_never_checkpoint` | before step 25.28: no sync point checkpointed the WAL (made the cache durable) | `BoundAtRequestEnd` | a fill, three ticks, a request starts and ends with the fill still losable |
| `durability_sync_point_skips_checkpoint` | step 25.28: a sync point that clears a dirty set resets the clock without a durable point (its `MaybeCheckpointWal` ran only when no sync point was due) | `BoundAtRequestEnd` | a phase 1, a phase 3, three ticks; the request whose sync point clears the dirty set ends with phase 3's commit losable |
| `durability_fsync_skips_durable_point` | not the code (the 25.28b Opus review's S3): an FSYNC that replies without the cache's durable point | `FsyncedDurable` | a fill, a tick, a request whose FSYNC replies with the fill still losable |
| `durability_checkpoint_error_ignored` | before row F1581: SQLite's autocheckpoint under its own hook, which drops a failed checkpoint (`BugCheckpointErrorIgnored`) | `FsyncedDurable` | a fill, a failed autocheckpoint, a request whose FSYNC replies OK with the fill still losable |
| `durability_commit_error_forgotten` | before row F1581: a kSync commit whose fsync of the WAL failed, rolled back and reported to its mutation only (`BugCommitErrorForgotten`) | `FsyncedDurable` | a fill, a failed phase 1, a request whose FSYNC replies OK with the fill still losable |
| `durability_poisoned_run_goes_on` | before step 25.28d (row F1581's code): the connection holds a failed fsync of the WAL, but the run serves on (`BugPoisonedRunGoesOn`) | `BoundAtRequestEnd` | a fill, three ticks, a request whose sync point's durable point fails, and which ends with the fill still losable |
| `durability_discard_skips_sync` | not the code (review finding 1 on step 25.28d): the start after a poisoned run caches before it syncs the backing (`BugDiscardSkipsSync`) | `UnsyncedIsDirty` | the backing holds a change not yet durable at the first start, an autocheckpoint fails, and the fresh start leaves the change undirtied |
| `durability_fill_before_owed_sync` | not the code (the poison's review): a fresh database's start fills before it pays the sync it owes, as `InitRoot` filled the root before `SyncIfOwed` (`BugFillBeforeOwedSync`) | `NoFillOfUnsynced` | the first start over a backing with a change not yet durable, and a fill |
| `durability_durable_point_error_forgotten` | before row F1581: a durable point's failed fsync reported once, the next one fsyncing again (`BugDurablePointErrorForgotten`) | `FsyncedDurable` | a fill, a request whose FSYNC fails and then replies OK to a second FSYNC with the fill still losable |
| `durability_sync_before_expiry` | before row F1062: the periodic sync point's syncfs ran for any dirty row, however young (`BugSyncBeforeExpiry`) | `NoEarlySyncfs` | a dirty row recovery kept, a period's ticks, a request whose sync point syncs it before the expiry |
| `durability_zero_period_every_request` | not the code: a period of zero taken as a period, so every request runs a sync point (`BugZeroPeriodEveryRequest`) | `NoPeriodicPointAtZero` | a request whose start runs a sync point with nothing due |

`premise_lost_only_since_sync_test` checks `LostOnlySinceSync` alone on
the second. Its links to the code: `CacheDurable` is the periodic sync
point's durable point in `dcfs.tla` and its traces (the
`CacheMadeDurable` event), `FsyncDurable` an FSYNC's or FSYNCDIR's;
`fault_power_test`'s `lag` and `lagclean` scenarios cut the power on real
disks with a fill on each side of a periodic sync point, with a dirty set
and without: the one before survives, the one after does not; and
`sqlite_durability_test` judges the crash states of the durable points
(an FSYNC's, the periodic sync point's).

```sh
bazel test //formal:durability_test //formal:known_bug_durability_never_checkpoint_test \
           //formal:known_bug_durability_sync_point_skips_checkpoint_test \
           //formal:known_bug_durability_fsync_skips_durable_point_test \
           //formal:known_bug_durability_checkpoint_error_ignored_test \
           //formal:known_bug_durability_commit_error_forgotten_test \
           //formal:known_bug_durability_durable_point_error_forgotten_test \
           //formal:known_bug_durability_poisoned_run_goes_on_test \
           //formal:known_bug_durability_discard_skips_sync_test \
           //formal:known_bug_durability_fill_before_owed_sync_test \
           //formal:premise_lost_only_since_sync_test \
           //formal:limitation_durability_idle_test
```

## The cache filesystem's WAL

`cachefs_wal.tla` makes `dcfs.tla`'s axiom about the cache database a
checked statement. The axiom is `dbOpts`: a crash leaves the last synced
commit or a later one (`dcfs_base.tla`'s `Commit`, `dcfs_steps.tla`'s
`PowerLoss` and `StopCkpt`). Until this model its only evidence was
`sqlite_durability_test`, which samples crash states it cannot enumerate
(`docs/plan/notes/deterministic-sqlite-durability-2026-12-16.md`, section
4.2). The model has SQLite's WAL as dcfs runs it, the cache filesystem's
persistence contract, and SQLite's recovery at open. SQLite is 3.53.4
(`MODULE.bazel`; the symbols are in its `src/`), Linux v6.18.

What dcfs runs (`dcfs/sqlite.cc`): `journal_mode=WAL` and
`synchronous=NORMAL` (`ApplyOpenPragmas`), `synchronous=FULL` around a
kSync transaction (`Connection::Transaction`), an fsync of the WAL at a
durable point (`Connection::MakeDurable`), the default autocheckpoint
(1000 pages, `sqliteLimit.h`: `SQLITE_DEFAULT_WAL_AUTOCHECKPOINT`) and a
TRUNCATE checkpoint at shutdown (`Connection::Checkpoint`). The page size
is the default 4096 (`SQLITE_DEFAULT_PAGE_SIZE`).

| Step | What it does | SQLite |
|---|---|---|
| `CommitStep(W, sync)` | Writes one frame per page in `W`, the last with the commit mark. After a complete checkpoint it first restarts the WAL (salt-1 plus one: a new generation; frames from slot 1 again). The first frame of a WAL writes the file header and fsyncs it, also at `synchronous=NORMAL`, with new random salts when nCkpt is 0 and the old ones otherwise. A kSync commit fsyncs the WAL after its frames | `walFrames`, `walRestartLog`, `walRestartHdr`, `walWriteOneFrame`; `wal.h`: `WAL_SYNC_FLAGS`, `CKPT_SYNC_FLAGS`; `pager.c`: `sqlite3PagerSetFlags` |
| `RepeatStep(c1, sync)` | With `Repeats`: a commit that writes, at the same slots, the bytes of commit `c1`, which a crash lost (below); like `CommitStep`, never between a crash and the start's checkpoint | `walFrames` after `walIndexRecover` |
| `DurablePoint` | An fsync of the WAL | `Connection::MakeDurable` (`xSync`) |
| `CkptSyncWal`, `CkptBackfill`, `CkptSyncDb` | A checkpoint: fsync the WAL, copy each page's last frame into the database file, fsync it and mark the WAL copied (nBackfill = mxFrame) | `walCheckpoint` |
| `OpenRestart` | The start's TRUNCATE checkpoint over a WAL recovery left no frame in: the header restarted in memory, so the next commit restarts the WAL (with frames to copy the start's checkpoint is the three steps above); with `CheckpointMode = "RESTART"` it is `OpenNoop`, which does nothing (below) | `walCheckpoint`, `walRestartHdr`; `Migrate` |
| `Crash` | A power loss, then the next process's recovery | `walIndexRecover`, `walDecodeFrame` |

**The file layout.** A frame is a 24-byte header and a page, after a
32-byte file header (`WAL_FRAME_HDRSIZE`, `WAL_HDRSIZE`). The model gives
each frame two parts, called pieces: frame k ends in the file's page k and
starts in page k - 1, so page j holds the end of frame j (the file header
for j = 0) and the start of frame j + 1, which holds its header: salt,
commit mark and checksum. In the real file this is exact only for the
first 169 frames; past them a frame spans three pages and its header may
straddle two (the bound, below, says why the model still covers them). A
piece holds what was last written to it, named by its bytes (`Hdr(g)`, or
frame i of commit c), so a frame is whole when its two pieces name it.

**The filesystem's contract.** What a crash may leave of the WAL is, per
page, its last synced content or any content it had since (each piece
write is one): writeback, a journal commit or a btrfs transaction may
persist any of them at any moment, and an fsync persists all
(`ext4_sync_file`, `xfs_file_fsync`, `btrfs_sync_file`; SQLite's `unixSync`
calls fsync, since its `fdatasync` is `fsync` unless built with
`HAVE_FDATASYNC`, `os_unix.c`). On ext4 and xfs, which write a page over in
place, a crash may cut the page between sectors, so each of its two pieces
is kept or lost alone; btrfs writes a page elsewhere and switches to it
whole (copy on write), so a crash keeps one of the page's contents. The
database file's pages, written only by a checkpoint, may be cut on ext4 and
xfs (`Torn`) and not on btrfs. The size of a growing WAL is no separate
state: each filesystem makes a size durable only with the data under it
or as zeros (ext4's `data=ordered`, `Documentation/admin-guide/ext4.rst`;
xfs's `xfs_end_ioend` -> `xfs_setfilesize`; btrfs's
`btrfs_finish_one_ordered`), and a frame read as zeros or past the end is
invalid, as one not written. The kernel's own persistence (writeback, a
jbd2 commit, an xfs log force, a btrfs transaction) is not a step: what it
persists is one of the contents a crash already chooses from, so it only
removes crash outcomes.

**Recovery** reads the header and then frames from slot 1 while each is
valid: its salt is the header's, and its checksum, a chain over the header
and every frame before it, matches; it keeps the frames up to the last
valid commit frame. A frame whose two pieces differ fails its checksum.

**A commit that repeats a lost one** (`Repeats`, `RepeatStep`). After a
crash recovery keeps the salts (`walIndexRecover`) and the next commit
writes at mxFrame + 1 (`walFrames`), chaining from the last kept frame. A
commit whose bytes equal those of a commit the crash lost, at the same
slots, therefore chains exactly as it did, and the lost commit's later
frames, still on the disk, chain from it again: a second crash can
recover them, a database dcfs's axiom does not allow.
`known_bugs/cachefs_wal_no_ckpt_at_open` shows it (3,918 states):
commits 1, 2 and 3 of page 1 in slots 1 to 3; a crash keeps slots 1 and
3 and loses slot 2, and recovery keeps commit 1; a commit writes commit
2's bytes again into slot 2, and a crash may now recover commit 3, which
this run never made. dcfs's starts could do that before `Migrate` began
with a checkpoint: `Migrate`, `RecoverDirty` and `ForgetUnnamedRows` each
committed a function of the recovered database before anything new.

What rules it out is the start's checkpoint (`OpenRestart`, `Started`):
`Migrate` begins with a TRUNCATE checkpoint (`Connection::Checkpoint`),
before anything commits. It copies what recovery kept into the database
file and restarts the WAL header (`walRestartHdr`: salt-1 plus one, a
random salt-2), also when recovery kept no frame, and the next commit
writes that header. Every frame the run commits then carries the new
salts, so no frame a crash lost chains from any of them, whatever bytes
the run writes. A new boot id in the first commit would not do: SQLite
writes a commit's pages in page order, so its frames before the boot id's
page may repeat a lost commit's and, if a crash keeps those and not the
boot id's, chain the lost commit's later frames again; and a fresh or
older cache has no boot id to write before `Migrate` commits. The regime
configurations run with `Repeats` and the checkpoint, and hold;
`dcfs/migrate_test.cc`'s `TheFirstCommitOfAStartWritesANewWalHeader`
checks that the code writes a new header before `Migrate`'s own commit.
`dcfs.tla` has the checkpoint as a durable point at the start of
`Recover` (`dcfs_steps.tla`; `CommitAfter`, `dcfs_base.tla`).

**Spilled transactions.** A transaction larger than the page cache
(`cache_size`, -2000 by default) spills frames before its commit
(`pagerStress` calls `pagerWalFrames` with no commit mark), and
`PopulateDirectory` writes a whole directory in one transaction, so dcfs
can spill. The model has no spill; the argument that it adds no outcome,
from SQLite's source: a spilled frame has no commit mark, so recovery
keeps it only with a later commit frame. When the transaction then writes
a page it already spilled it overwrites that frame's data in place
(`walFrames`, `iFirst`) and sets `iReCksum`, and while `iReCksum` is set
`walEncodeFrame` writes every new frame header, the commit frame's too,
with zero salt and checksum, which recovery rejects. At the commit
`walRewriteChecksums` rewrites the headers from the first overwritten
frame through the commit frame. So recovery can keep the commit only once
every rewritten header is on the disk, and those headers' checksums cover
the final data of every frame from the first overwritten one: the
transaction's final bytes. A rolled-back transaction
(`sqlite3WalUndo`, `sqlite3WalSavepointUndo`) leaves its frames past
mxFrame with no commit mark, and the next transaction overwrites them
from mxFrame + 1 with frames that chain from the kept ones, so a
rolled-back frame is kept only before a commit frame that chains from it,
which none does unless it repeats the rolled-back bytes: `Repeats` again.

**Properties.**

- `CrashSound`: every database a crash may leave is in `opts`, so never a
  torn or partial commit, and never one older than the last synced.
- `CrashExact`: outside a checkpoint, every database in `opts` is one a
  crash may leave, so the axiom is no looser than SQLite. Inside one the
  WAL is already synced before the checkpoint's end says so.
- `SimulatesAxiom` (a temporal property): every step changes
  `(cur, opts, crashes)` as `AxiomNext` allows, that is as a commit
  (`dcfs_base.tla`'s `Commit`), a durable point or a power loss
  (`dcfs_steps.tla`'s `PowerLoss`, whose database is one of the set) of
  `dcfs.tla` does. So this module simulates `AxiomNext` with
  `dbOpts \supseteq opts`: the completed checkpoint is a durable point
  here, and `dcfs.tla` takes one at each checkpoint the code runs: the
  autocheckpoint's at any commit (`dcfs_base.tla`'s `CommitAfter`: the
  model counts no WAL frames, so any commit may be the one that reaches
  1000), the start's at `Recover`, the shutdown's at `StopCkpt`. Here a
  checkpoint may also run between commits, where `dcfs.tla` takes none,
  so its `dbOpts` may stay larger on such a behaviour; but every run of
  the code has a `dcfs.tla` behaviour whose durable points are its own. A
  larger set is sound where `dcfs.tla` reads `dbOpts` universally
  (`\A s \in dbOpts`, `PowerLoss` choosing any member, the views of
  `MCview.tla`) or resets it to `{dbCur'}`: it only adds databases a
  property must hold for. Two kinds of use read it existentially: the
  reach witnesses (`ClearDropUnreached`, `AtimeLossUnreached`), which are
  expected violated and only reach a window more easily, and
  `AtimeMarkDropped`, the exception `CleanNotBehind` allows, which a
  larger set satisfies more easily. That is why the autocheckpoint is a
  step of `dcfs.tla`'s: before it was, `dcfs.tla`'s set could still
  hold an older state with F's mark after an autocheckpoint, so
  `CleanNotBehind` could take its exception for a mark no crash can drop
  any more; now the behaviour with the autocheckpoint's durable point is
  checked too.

`dcfs.tla` does not `INSTANCE` this module: its chain would carry another
file in every source list (`dcfs_modules_test.py`). The tie is the
simulation above and `dcfs_base.tla`'s `Commit` comment, which points here.

**The bound.** TLC enumerates every crash image of 3 frame slots, and of
4 slots with 4 commits and 2 power losses in
`MC_cachefs_wal_ext4_larger.cfg`. It cannot enumerate those of a real
WAL: the note's dirty run of about 140 pages has 2^140 images, and the
WAL grows past 1000 frames before the autocheckpoint copies it. The
argument that the bound covers them:

- Recovery reads slots in order and stops at the first invalid one.
  Whether slot k is valid depends only on its own bytes, the header's
  salt, and the frame its checksum chains from (slot k - 1's). So an
  image's outcome is decided by the slots before the first invalid one.
- A page (4096 bytes) is smaller than a frame (4120), so it holds parts of
  at most two frames, and two frames share a page only if they are
  neighbours. A frame that spans three pages has its middle page to
  itself, and a header that straddles a page boundary is cut with the
  frame. Either way the frame is whole only if every part of it is, and a
  lost part makes it invalid without touching any other frame. On ext4
  and xfs the model keeps or loses each piece alone, which holds every
  such combination for a frame of two parts or three; btrfs's images are
  a subset of those (a page kept whole), so its configurations add
  nothing on longer frames that ext4's do not cover.
- Every way a slot can be invalid (not written, a part lost, a frame of
  another generation, or a stale frame of this one) is a configuration of
  at most two neighbouring slots, the header and a restart. Three slots
  hold a restart over a two-slot old WAL, a commit of two frames, a stale
  frame after a recovered one, and a repeated commit with the frame after
  it: every configuration the known bugs need. A longer run repeats them.

The larger configuration, a slot more, a commit more and two power
losses, finds nothing the three slots miss.

**Left out**, each argued in the module's comments or here:

- A piece cut inside itself is not a value of its own. A commit writes
  both pieces of each of its frames with no fsync between, so on ext4 and
  xfs the images already hold the frame with one piece written and one
  not, which recovery reads as the cut frame (its checksum fails); btrfs
  cuts no page; and a piece rewritten with the bytes it held stays as it
  was (`SQLITE_POWERSAFE_OVERWRITE`, below).
- Spills, overwrites and rollbacks within a transaction: argued above.
- Readers that hold a checkpoint back (`mxSafeFrame` below `mxFrame`):
  dcfs has one connection.
- The database file's size (pages are a fixed set) and the WAL's name. A
  WAL whose name a crash loses recovers as an empty one, and its first
  fsync (the header's) also fsyncs the directory (`os_unix.c`: `unixOpen`'s
  `isNewJrnl` sets `UNIXFILE_DIRSYNC`, `unixSync`), before any commit can
  be synced.
- A failed fsync of the WAL (`durability.tla`'s `failed`): it ends the run
  and the next start makes a fresh cache (step 25.28d).
- The WAL's deletion when the connection closes (`sqlite3WalClose`: a
  PASSIVE checkpoint, then `sqlite3OsDelete` unless
  `SQLITE_FCNTL_PERSIST_WAL`, which dcfs does not set). On `StaleBlocks`
  regimes it frees the WAL's blocks as a truncation does, with no fsync
  after it (`unixDelete` with `dirSync` 0), so a crash before the unlink
  is durable may leave the old WAL with blocks another file has written,
  and recovery may keep a prefix of the commits under its live header,
  older than the database file. Not modelled in either `CheckpointMode`.
  dcfs closes a WAL with commits under its live header on: the clean
  stop, whose two kSync commits after the shutdown checkpoint
  (`SetCleanShutdown` in `FinishRun`, then `ClearHeldMounts` in
  `dcfs/main.cc`) are both there at the close; a `SyncBacking` failure,
  before the checkpoint; and a start that fails after `Migrate`'s
  commits. Not on `FinishRun`'s dirty path: its TRUNCATE checkpoint left
  the WAL at 0 bytes and nothing commits after it.
- Salt and checksum collisions: two random generations never share salts,
  and a checksum never matches content it was not computed over.

**Assumptions** the model does not check:

- A sector is written whole. SQLite assumes it
  (`SQLITE_POWERSAFE_OVERWRITE`, 1 by default in `sqliteInt.h`), and it is
  why a kSync commit pads nothing (`sqlite3WalOpen`'s
  `padToSectorBoundary`). No filesystem or kernel source states it.
- On btrfs a copy-on-write data page is never seen half written after a
  crash; that is argued from the design, not pinned by a kernel-facts test.
  NOCOW files and `nodatacow` mounts are the `btrfs_nocow` regime below.
- ext4 has a journal that orders data (`data=ordered`, the default, or
  `data=journal`); the `ext4_writeback` and `ext4_nojournal` regimes below
  show what it does not hold without.

dcfs checks the ext4 assumption and the filesystem's type at start and
warns (`dcfs/cache_fs_regime.h`).

**Regimes the contract does not name.** `Regime` also takes
`"btrfs_nocow"`, `"ext4_writeback"` and `"ext4_nojournal"`:

- `btrfs_nocow` (a file with `chattr +C`, or made on a `nodatacow` mount,
  or in a NOCOW directory): the data is written in place and a page may be
  cut, as on xfs (`Tears`), and the size follows the data: an ordered
  extent of a NOCOW range completes after its data is written, and
  `btrfs_finish_one_ordered` then advances `disk_i_size`
  (`btrfs_inode_safe_disk_i_size_write`) in its NOCOW branch; an fsync
  starts and waits for the ordered extents (`btrfs_sync_file`, Linux
  v6.18). Its images are xfs's: `MC_cachefs_wal_btrfs_nocow.cfg` holds
  `CrashSound` with the same 58,103 states, so dcfs does not warn for it.
- `ext4_writeback` and `ext4_nojournal` (`StaleBlocks`): a size, or an
  extent, can become durable before the data under it
  (`Documentation/admin-guide/ext4.rst`, `data=writeback`; without a
  journal the inode is written back on its own,
  `fs/ext4/fsync.c:ext4_fsync_nojournal`), so a page the file grew onto and
  never synced can read as the old content of its blocks instead of zeros
  (below, "Stale blocks"). `CrashSound` is violated on both
  (`limitations/cachefs_wal_ext4_writeback.cfg` and
  `cachefs_wal_ext4_nojournal.cfg`), so dcfs warns for both: commits 1 and
  2 of one page in slots 1 and 2; a checkpoint copies commit 2 into the
  database file, fsyncs it and truncates the WAL; a crash before the
  truncation is durable keeps the old WAL, but a block it freed, under
  slot 2, holds another file's data, so recovery keeps commit 1 over the
  database file's commit 2. Without the start's checkpoint a lost frame
  also comes back through a later commit's unwritten piece
  (`known_bugs/cachefs_wal_no_ckpt_at_open`'s scenario, with stale blocks).

<a id="stale-blocks"></a>**Stale blocks.** What a crash may show of the WAL
on those two regimes, in Linux v6.18:

- What may persist without its data. With `data=writeback`, ext4 orders no
  data write before the journal commit that allocates its block and moves
  the inode's size (`fs/ext4/inode.c:ext4_map_blocks` puts a freshly
  allocated block on the transaction's ordered data list only when
  `fs/ext4/ext4_jbd2.h:ext4_should_order_data`, false here;
  `Documentation/admin-guide/ext4.rst`: "data may be written into the main
  file system after its metadata has been committed to the journal"). With
  no journal, the inode and the block bitmap are written back on their own,
  in any order with the data. Either way, a block allocated to the WAL since
  its last fsync may read, after a crash, as whatever the disk held there:
  the WAL's own data from earlier in its life (freed by a truncation, or a
  WAL deleted at a clean close), another file's freed data, or zeros.
- What may not. A block written over in place, already allocated and
  durable, holds per sector the old or the new bytes, as on `ext4`; that is
  `Tears`. An fsync of the WAL makes every block written before it durable,
  data and allocation (`fs/ext4/fsync.c:ext4_sync_file`:
  `file_write_and_wait_range`, then the journal commit;
  `ext4_fsync_nojournal`: `generic_buffers_fsync_noflush`).
- Truncation. The TRUNCATE checkpoint truncates the WAL to 0 bytes
  (`walCheckpoint`, after it has copied every frame and fsynced the
  database file), and nothing fsyncs the WAL until the next commit's
  header (`syncHeader`). Until the truncation is durable a crash may leave
  the old inode, with the old size and blocks, yet a block the truncation
  freed may already hold another file's data: with `data=writeback`,
  ext4 lets a freed data block be reused before the transaction that freed
  it commits (`fs/ext4/mballoc.c:ext4_mb_clear_bb`: "We make an exception
  if the inode is to be written in writeback mode", which skips
  `ext4_mb_free_metadata`), and the new owner's data is not ordered either;
  with no journal the inode and the block bitmap reach the disk apart. So
  any page of the old WAL may read as other bytes. (With `data=ordered` a
  freed block waits for the commit, and `ext4_setattr` puts the new size
  and the orphan record in one transaction, so the WAL is whole or empty.)
- The model. `unalloc` holds the WAL pages with no durable block: every
  page at first; every page at the end of a checkpoint under TRUNCATE
  (`CkptSyncDb`; the PASSIVE autocheckpoint truncates nothing, and taking
  every checkpoint to truncate only adds outcomes); after a crash, the
  pages read as zeros. `pend` holds the pages written since the WAL's last
  fsync, and an fsync takes them out of `unalloc`. A crash may leave each
  piece of a page in both as zeros or as any frame or header ever written
  (`StaleValues`: every generation, every slot, every run). `trunc` holds
  from a checkpoint's end to the next fsync of the WAL; a crash in that
  window may leave any page of the WAL as zeros (`FreedFrom`; every page
  zeros is the empty WAL; the reach witness `FreedUnreached`,
  `MC_cachefs_wal_freed.cfg`, expected violated). Any byte pattern
  that is not a frame or header of this database fails the salt or the
  checksum as zeros do, given the collision assumption above, so Zero
  stands for it.
- Why it is a superset across crashes. What a crash leaves, the next run
  reads from the disk, allocated and durable, so `wopts` starts from it. A
  page in `unalloc` but not in `pend` lies past the WAL's durable size, so
  SQLite reads it as nothing; the model keeps its old content there, which
  is of an older salt generation (every truncation is followed by a new
  header) or zeros, and recovery stops at either as at nothing. A page
  grown over again after a truncation is back in `unalloc`, so it is given
  stale content whatever it held before
  (`MC_cachefs_wal_stale_regrown.cfg`, the reach witness
  `StaleOverOldContentUnreached`, expected violated). What is not modelled
  can only remove outcomes: stale content that is not a WAL frame or
  header of this database, and an order among the stale pieces.
- The database file. Its pages are all present from the start (`DbPages`)
  and a checkpoint writes over them in place; a page it cuts is `Torn`,
  which no allowed database holds, so `Torn` covers a stale page too.
- What `ext4_nojournal` assumes: e2fsck after every unclean stop. Without a
  journal the block bitmap is marked dirty apart from the file
  (`fs/ext4/mballoc.c:ext4_mb_mark_context` passes no inode to
  `ext4_handle_dirty_metadata`, so
  `fs/ext4/ext4_jbd2.c:__ext4_handle_dirty_metadata` calls
  `mark_buffer_dirty`, not `mark_buffer_dirty_inode`), so
  `ext4_fsync_nojournal` never writes it. After a crash the bitmap on disk
  may show a durably allocated block of the WAL or the database file as
  free, and an unchecked filesystem mounts with only a warning
  (`fs/ext4/super.c:ext4_setup_super`: "warning: mounting unchecked fs,
  running e2fsck is recommended"), so the next run may hand that block to
  another file. The model does not give a durable block stale content; it
  assumes e2fsck has repaired the bitmap. The regime is violated without
  that (above), so the assumption changes no verdict.

<a id="restart-checkpoint"></a>**A RESTART checkpoint instead**
(`CheckpointMode`; russ, 2026-12-17: "Model SQLite's RESTART checkpoint,
which resets the log without shrinking it and so frees no blocks, at start
and shutdown"). Every regime configuration sets `"TRUNCATE"`, what dcfs
runs; `"RESTART"` gives dcfs's two checkpoints SQLite's RESTART mode. In
SQLite 3.53.4 RESTART differs from TRUNCATE in one place: once the WAL is
copied, `walCheckpoint` waits for the readers, and only for TRUNCATE calls
`walRestartHdr` and `sqlite3OsTruncate(pWal->pWalFd, 0)`. So the RESTART
checkpoint itself frees no block: the next commit's `walRestartLog`
restarts the header (salt-1 plus one, a random salt-2) when nBackfill > 0
and writes from slot 1 over the old blocks, in place, and the frames past
it keep their old salts, which recovery rejects. Nothing else shrinks the
WAL while it is open: `walLimitSize` runs
only with `journal_size_limit` set (`mxWalSize`, -1 by default:
`pager.h`'s `SQLITE_DEFAULT_JOURNAL_SIZE_LIMIT`), which dcfs never sets.
But with no frame to copy (recovery kept none) RESTART does nothing at all
(`OpenNoop`): nBackfill is 0, so neither `walCheckpoint` nor the next
`walRestartLog` restarts the header, and the next commit writes the header
recovery read, with its salts again when its nCkpt is not 0 (`walFrames`).
That is the window the start's checkpoint closes (above, "A commit that
repeats a lost one"), and RESTART opens it again on every regime
(`limitations/cachefs_wal_restart_ext4.cfg` for ext4, xfs and
`btrfs_nocow`, whose state graphs are the same, since `Regime` enters only
through `StaleBlocks` and `Tears`; `cachefs_wal_restart_btrfs.cfg`;
`cachefs_wal_restart_ext4_writeback.cfg` for it and `ext4_nojournal`): a
commit, a checkpoint, commit 2
restarts the WAL (nCkpt now 1) in slot 1, commit 3 in slot 2; a crash
keeps the header and slot 2 and loses slot 1, so recovery keeps no frame;
the start's RESTART does nothing; a commit writes commit 2's bytes into
slot 1 under the same salts, and commit 3's frame chains from it again, so
a second crash may recover commit 3, which the first discarded. Nor does
RESTART remove the truncation's window on `ext4_writeback` and
`ext4_nojournal`; it moves it to the close. RESTART leaves the whole WAL,
and `sqlite3_close` unlinks it with no fsync after (below, "Left out", the
WAL's deletion), whose freed data blocks `ext4_mb_clear_bb` lets another
file reuse at once on `data=writeback`. So dcfs keeps TRUNCATE and the
warning for both stays.

Known bugs, each an assumption the property rests on put back (`Bug*`
constants; small tests that expect `CrashSound` violated):

| Variant | Assumption | The counterexample |
|---|---|---|
| `cachefs_wal_no_wal_sync` | a kSync commit fsyncs the WAL before it returns (`walFrames`, at `WAL_SYNC_FLAGS`) | a kSync commit whose frame a crash loses; the axiom has only that commit left |
| `cachefs_wal_no_chain` | recovery checks the checksum chain, not each frame alone; only without the start's checkpoint too, which by itself makes every stale frame of an older salt (`BugNoCkptAtOpen` as well: with the checkpoint the variant holds) | commit 1 (slot 1); commit 2 (slots 2 and 3); a crash keeps slots 1 and 3; recovery keeps commit 1; commit 3 writes slot 2; a crash may keep commit 2's stale slot 3, valid by itself and of the same salt, read as committed |
| `cachefs_wal_header_not_synced` | a restart's header is fsynced before the frames that overwrite the old WAL (`walFrames`' `syncHeader`; SQLite's ticket ff5be73dee, an overwritten WAL page persisted out of order); on btrfs | two commits of page 1, a checkpoint, a restart's commit of both pages: its frames reach the disk, its header does not, and recovery replays the old commit 1 over a database that holds commit 2 |
| `cachefs_wal_ckpt_no_wal_sync` | a checkpoint fsyncs the WAL before it copies (`walCheckpoint`) | a commit; the checkpoint's copy of its page is torn by a crash that also loses the frame, so nothing covers the torn page |
| `cachefs_wal_ckpt_no_db_sync` | a complete checkpoint fsyncs the database file (`walCheckpoint`) | a commit, a checkpoint, the restart's commit; a crash keeps the new header and loses the copied page |
| `cachefs_wal_no_ckpt_at_open` | the start checkpoints before its first commit (`Migrate`) | commits 1, 2 and 3 in slots 1 to 3; a crash loses slot 2; a commit repeats commit 2's bytes; a crash recovers commit 3 (above) |
| `cachefs_wal_restart_keeps_salt` | a restart writes a new header, salt-1 plus one (`walRestartHdr`), so its frames never chain from the old one | two commits of page 1, a checkpoint, a restart's commit of both pages under the same header; a crash keeps the old frame in slot 1, which still chains from the header, and loses the new frame in slot 2: recovery replays commit 1 over a database that holds commit 2 |

```sh
bazel test //formal:cachefs_wal_ext4_test //formal:cachefs_wal_xfs_test \
           //formal:cachefs_wal_btrfs_test \
           //formal:cachefs_wal_ext4_larger_test \
           //formal:known_bug_cachefs_wal_no_wal_sync_test \
           //formal:known_bug_cachefs_wal_no_chain_test \
           //formal:known_bug_cachefs_wal_header_not_synced_test \
           //formal:known_bug_cachefs_wal_ckpt_no_wal_sync_test \
           //formal:known_bug_cachefs_wal_ckpt_no_db_sync_test \
           //formal:known_bug_cachefs_wal_restart_keeps_salt_test \
           //formal:known_bug_cachefs_wal_no_ckpt_at_open_test
```

## The instance model

`instance.tla` (step 12.30) answers a question `dcfs.tla` leaves out: when
`umount.fuse.dcfs` returns and systemd starts the unit again, has the daemon
stopped, is the cache database free, and does the helper wait for nothing
else? `dcfs.tla`'s `Crash` drops everything the daemon holds in one step, and
its `Restart` may follow. In the kernel a dying process lets go of its files
one at a time: `close_files` (`fs/file.c`) queues an `fput` for each as task
work, and `task_work_run` (`kernel/task_work.c`) runs them newest first with a
`cond_resched()` after each, so the dying daemon can wait for a CPU between
two releases while other processes run. Here each release is a step of its
own, in any order, since nothing promises the kernel's.

The helper waits for the flock of the daemon's lock file in `/run/dcfs`
(russ, 2026-12-12: "Change the main path to the simpler flock version"): it
opens the file at its mount's device name before the unmount and, after it,
waits for a shared flock of that file. A daemon holds the file's flock from
the moment it is at the name until the kernel tears it down, so what the
helper's return means depends on how the daemon ended, and the model says
which: always, the daemon runs no more code (`MakerStopped`); after an orderly
exit, in which the daemon lets go of its database and its instance lock in
its own code first, the instance lock is free too (`OwnerReleased`,
`HelperReturnedMeansFree`, `RestartSucceeds`, `RestartHappens`); after a
kill, only the first (`instance_kill_limit`: the kernel may let go of the lock
file before the instance lock, as step 26.46 found, 2026-10-21; russ accepted
it on 2026-12-12: "I still think flock is safe ... it's guaranteed to not do
anything with the database, which is the real thing it's protecting"). The
constant `Kills` says whether a daemon may be killed: the configurations
without kills check the orderly properties, those with kills the rest.

The model is also of the start russ chose on 2026-12-11 ("Option 1":
everything that can fail is done before the mount, so that a failed start
leaves nothing; `docs/rules/design/dcfs-never-unmounts.md`). It has two cache
databases, two device numbers and five daemons: `A` (database a), whose mount
the helper unmounts, serving at the start, or under `AStarts` starting from
nothing, the helper running at any moment once `A`'s mount exists; `B` (a),
started by hand at another mount point at any moment (`HandStart`; or
fsck.dcfs, which takes the same lock); `R` (a), the start systemd makes once
the helper has returned; `C` (b), a daemon of the second database at any
moment (`SecondDatabase`); and `Z` (a), killed before the model begins, whose
lock file on d1 is still there under `AStarts`. A mount takes a device number
no mounted mount has, so numbers are reused once their mount is unmounted.

A start's lock file in `/run/dcfs` is named by its mount's device number,
which exists only after mount(2) and is given out again as soon as a mount is
gone (docs/design.md, "Which lock key"). So the start makes it before the
mount under a name of its own (`pending-TOKEN.lock`, made with `O_EXCL` and
locked; TOKEN 128 random bits), and after the mount only renames it to the
device's name, through a held descriptor. No other process uses a start's
pending name; a killed start's stays until `/run` is emptied at boot, and
nothing reads it.

| Variable | Meaning | In dcfs |
|---|---|---|
| `pc` | each daemon's step: `"none"`, `"refused"`, `"locked"`, `"prepared"` (before the mount), `"mounted"` and the publication's steps, `"serving"`, `"ended"` (its session ended with the mount mounted: a refused FUSE_INIT, a signal), `"stop_release"` (a shutdown about to close its database and let go of its instance lock), `"failed"` (a start that failed before its mount), `"failing"`, `"failed_after"` (one that failed after it, its code running, then ended), `"exiting"` (killed, crashed or shut down); `"bare"`, mounted unprepared, under `BugPrepareAfterMount` | `RunDaemon` |
| `held` | which of `"cache"`, `"lockfile"`, `"oldlock"`, `"fuse"` each daemon's process still holds | the instance lock (`InstanceLock`), the flock on its own lock file (`PrepareDaemonFiles`), the flock on the lock file it found at its device's name while it replaces it (`PublishDaemonFiles`), `/dev/fuse` |
| `lfAt` | whose lock file is at each device number's `/run/dcfs/<major>_<minor>.lock` | `PublishDaemonFiles`, `RemoveDaemonFiles` |
| `pend` | each daemon still has its `pending-TOKEN.lock` | `PrepareDaemonFiles` |
| `oldf` | whose lock file each start found at its device's name | |
| `dev`, `mounted` | each daemon's device number, and whether its mount is still mounted | |
| `hpc`, `hUnm` | the helper: `"start"`, `"opened"`, `"waiting"`, `"returned"`; whether it has unmounted | `umount.fuse.dcfs` (`UmountAndWait`) |
| `hHolder`, `hBefore` | the maker of the lock file it opened, whose flock it waits for (None: no file there); the daemons that had begun starting when it opened (a ghost, for `WaitsOnlyOnOwn`) | `LockFileToWaitFor` |

| Action | What it does | dcfs |
|---|---|---|
| `Start(i)` | `A` under `AStarts`, `B` and `C` at any moment, `R` once the helper has returned: takes its database's instance lock, or is refused if a process holds it | `InstanceLock::TryAcquire` ("Cache database ... is in use by another dcfs process"); `dcfs.tla`'s `Restart` when it succeeds |
| `Prepare(i)`, `PrepareFails(i)` | makes and locks its pending lock file; a failure removes it, its code lets go of the instance lock, and the start fails | `PrepareDaemonFiles` |
| `Mount(i)`, `MountFails(i)` | mounts on a device number no mounted mount has; a failure mounts nothing and removes the pending file | `fuse_session_mount` |
| `OpenOld(i)` | opens the file at its device's lock name, if any | `PublishDaemonFiles` |
| `RenameNew(i)` | none there: renames its lock file there with `RENAME_NOREPLACE` and serves, or opens again on `EEXIST` | |
| `LockOld(i)`, `CheckOld(i)`, `RenameOver(i)` | one there: takes its flock (waiting while a process holds it: an earlier daemon of the device number still shutting down, or another start replacing it), checks it is still the file at the name (else lets go and opens again), renames its own over it, lets go of it, and serves | |
| `PublishFails(i)`, `FailedExits(i)` | what can fail after the mount, before its lock file is at the name (ENOMEM, a signal ending its wait): removes its pending file and leaves the device's name; the mount stays, dead; its code then closes its database and lets go of the instance lock | |
| `Crash(i)` | under `Kills`, a kill or a crash (not `R`), at any step: from here the kernel lets go of what is left, the instance lock included; its files stay | SIGKILL, or any fatal signal |
| `SessionEnds(i)` | the session of a serving daemon ends with its mount mounted (a refused FUSE_INIT, a signal): dcfs never unmounts itself | `SessionLoop::Run` returning |
| `StopUnlink(i)`, `StopRelease(i)` | once its session has ended and its mount is gone: the lock file's unlink by name (its descriptor stays open), then the database's close and the instance lock's release in its own code, and the exit. The connection's end closed `/dev/fuse` before them, folded into the first step | `RemoveDaemonFiles`, `db.Close` and `InstanceLock::Release` |
| `StopLeaveFiles(i)` | its session ended with its mount still there (a dead mount): it leaves its lock file, as a killed daemon's, and goes to the instance lock's release, so that a helper that unmounts the dead mount meanwhile finds it and waits (`BugDeadMountRemovesFiles`: it removes it) | `RunDaemon`, by `SayHowTheMountIsLeft` |
| `Release(i, r)` | the exiting process's kernel lets go of one resource, in any order | the task work of its `fput` |
| `HelperOpens` | once `A`'s mount exists, opens the lock file at `A`'s device's name, if any (`BugHelperOpensAfterUnmount`: after the unmount) | `LockFileToWaitFor` |
| `HelperUnmounts` | `umount -i`; then it waits, or returns if it found no lock file | `UmountAndWait` |
| `HelperReturns` | its shared flock is granted once no process holds the file's lock; it lets go and returns | `WaitWhileMakerRuns` |

The helper's own shared lock is gone before umount(8)'s parent sees it exit
(`do_exit` in `kernel/exit.c` runs `exit_files` and its task work before
`exit_notify`), so its wait and its return are one step. Every start that has
begun goes on under `FairSpec` (`GoesOn`): a start of `A`'s device number may
hold the lock of the file the helper waits for while it puts its own there.

| Property | Kind | Says |
|---|---|---|
| `OneHolder` | invariant | at most one process holds a database's instance lock |
| `MakerStopped` | invariant | (a) the helper returns only once the daemon whose lock file it opened runs no more code, kills included: a daemon never closes that file's descriptor in its own code |
| `OwnerReleased` | invariant | (b) the helper returns only once `A` has let go of its database. Only on orderly exits, not under `AStarts` |
| `HelperReturnedMeansFree` | invariant | (b) once the helper has returned, and until `R` starts, database a's instance lock is free. Only on orderly exits, without `B` and `AStarts` |
| `RestartSucceeds` | invariant | (b) `R` is not refused. Only on orderly exits, without `B` and `AStarts` |
| `WaitsOnlyOnOwn` | invariant | the helper waits only on `A`, on a start that began after it opened the lock file (during the unmount), or on a start of the device number holding the lock of that file while it puts its own there |
| `NamedToOwn` | invariant | a serving daemon whose mount is mounted has its device number's lock file, so its helper would wait for the right process |
| `FailedLeavesNothing` | invariant | a start that failed ("Option 1": before its mount) left no mount and no file, pending or at a device's name |
| `FailedAfterMountLeavesNoPending` | invariant | one that failed after its mount left no pending file |
| `LockHeldWhileNamed` | invariant | a live daemon's lock file at a device's name is locked by it: its lock file appears at the name already locked, and no other start puts its own there while it lives |
| `RestartHappens` | temporal (`FairSpec`) | (b) every behavior gets to an `R` that serves, so the helper never returning cannot make the others hold. Only on orderly exits |

| Configuration | Test (tier) | Bounds | States | Time |
|---|---|---|---|---|
| `MC_instance.cfg` | `instance_test` (small) | `A` serving, `C`, no `B`, no kills; every property | 1,627 | not timed |
| `MC_instance_kill.cfg` | `instance_kill_test` (small) | as above, with kills; all but the four of an orderly exit | 10,757 | not timed |
| `MC_instance_hand.cfg` | `instance_hand_test` (small) | `B`, `C` and kills; the same | 373,650 | not timed |
| `MC_instance_start.cfg` | `instance_start_test` (small) | `A` starting, `Z`'s lock file on d1, `C`, kills; the same | 178,398 | not timed |

What is left out, each outside the guarantee:

- An unmount while the daemon is still starting, after its mount and before
  its lock file is at the device's name, does not wait: the helper finds no
  lock file, or a killed daemon's (`Z`'s), whose maker has exited.
  `instance_start_test` checks that it waits whenever it found `A`'s lock
  file (`MakerStopped`), but not `OwnerReleased`. `mount(8)` returns only once
  the daemon answered FUSE_INIT, after its lock file is in place
  (`dcfs/startup_channel.h`), and systemd stops a unit only once its start
  has finished: such an unmount is a person's, during `mount`. No helper
  unmounts `B`'s, `R`'s or `C`'s mount.
- A start's pending name is 128 random bits made with `O_EXCL`, never
  removed when there, so the model gives each daemon its own pending file.
- The helper waits only when its unmount ended the superblock (fusectl); here
  it always does.
- `R`'s own end is `A`'s again (`R` does not crash or fail here), and its
  steps after it serves are `dcfs.tla`'s.

No protocol event marks these steps: the code records none for the helper or
for a process's exit, and `RunStarting` (`dcfs.tla`'s `Restart`) comes after
the start's instance lock check. So the model has no trace test.

Known bugs (`Bug*` constants, FALSE in the real configurations; small
tests), and the stated limit:

| Variant | Bug | Expected | The counterexample |
|---|---|---|---|
| `instance_kill_limit` | the stated limit (and the code before step 26.46, which first met it): a killed daemon, no `B` or `C`, so the kill is the only cause | `HelperReturnedMeansFree` | `A` is killed and the kernel lets go of its lock file first; the helper, which opened it, unmounts and returns while `A` still holds the instance lock |
| `instance_helper_opens_after_unmount` | not the code: the helper opens the lock file after the unmount | `HelperReturnedMeansFree` | the helper unmounts; `A` removes its lock file as it shuts down; the helper finds none and returns while `A` still holds the instance lock |
| `instance_no_lock_file_guard` | not the code: a start puts its lock file at the device's name without the lock of the file there | `NamedToOwn` | the helper unmounts `A`, freeing d1; `C` mounts on d1 and replaces `A`'s lock file before `A` has shut down; `A`'s shutdown removes d1's name, which is `C`'s |
| `instance_prepare_after_mount` | the code before "Option 1": the lock file made after the mount | `FailedLeavesNothing` | `A` mounts, then its preparation fails: the start fails with the mount there, dead |
| `instance_release_old_early` | not the code: a start lets go of the old lock file before its own is at the name | `NamedToOwn` | `A` mounts on d1 (`Z`'s lock file) and is unmounted before it publishes; `C` mounts on d1; both lock `Z`'s file in turn, find it at the name, and rename theirs over it; `A`'s shutdown removes `C`'s name |
| `instance_rename_replaces` | not the code: a start that found no lock file renames its own into place without `RENAME_NOREPLACE` | `NamedToOwn` | `A` mounts on d2 and is unmounted before it publishes; `C` mounts on d2; both find no lock file and rename theirs there; `A`'s shutdown removes `C`'s name |
| `instance_dead_mount_removes_files` | an earlier version of the code: a daemon whose session ended with its mount there removed its files before it let go of its instance lock | `OwnerReleased` | `A`'s session ends (a signal); `A` removes its lock file; the helper finds none, unmounts and returns while `A` still holds the instance lock |
| `instance_no_recheck` | not the code: no check, once the old lock file's lock is granted, that it is still the file at the name | `NamedToOwn` | `A` and `C` on d1 both open `Z`'s lock file; `A` locks it and puts its own there; `C`, granted `Z`'s lock after, replaces `A`'s; `A`'s shutdown removes `C`'s name |
| `instance_release_lock_file_in_user_code` | not the code: a daemon closes its lock file's descriptor in its own code as it removes the file at shutdown | `MakerStopped` | the helper opens `A`'s lock file and unmounts; `A` removes and closes it; the helper returns while `A` still runs |
| `instance_exit_holding_instance_lock` | not the code: an orderly exit leaves the instance lock to the kernel | `HelperReturnedMeansFree` | `A` shuts down after the unmount without letting go of its instance lock; the kernel lets go of its lock file first; the helper returns while the instance lock is held |

The premises, each a property of an orderly exit alone on
`instance_kill_limit` (small tests):

| Test | Configuration | Property | Bites because |
|---|---|---|---|
| `premise_owner_released_test` | `known_bugs/premise_owner_released.cfg` | `OwnerReleased` | the helper returns while `A` holds the instance lock |
| `premise_restart_succeeds_test` | `known_bugs/premise_restart_succeeds.cfg` | `RestartSucceeds` | one step further, `R` is refused |
| `premise_restart_happens_test` | `known_bugs/premise_restart_happens.cfg` | `RestartHappens` (under `FairSpec`) | `R` is refused, so it never serves |

`OneHolder` holds by construction (`Start` takes a lock only when no process
holds it) and is stated for what it documents;
`FailedAfterMountLeavesNoPending` holds by the steps' construction too, and so
does `WaitsOnlyOnOwn` now that the helper waits for the lock file it found
before the unmount. `LockHeldWhileNamed` is stated for the invariant
`MakerStopped` rests on; `FailedLeavesNothing` is broken only by
`instance_prepare_after_mount`.

```sh
bazel test //formal:instance_test //formal:instance_kill_test \
           //formal:instance_hand_test //formal:instance_start_test \
           //formal:known_bug_instance_kill_limit_test \
           //formal:known_bug_instance_helper_opens_after_unmount_test \
           //formal:known_bug_instance_no_lock_file_guard_test \
           //formal:known_bug_instance_prepare_after_mount_test \
           //formal:known_bug_instance_release_old_early_test \
           //formal:known_bug_instance_rename_replaces_test \
           //formal:known_bug_instance_dead_mount_removes_files_test \
           //formal:known_bug_instance_release_lock_file_in_user_code_test \
           //formal:known_bug_instance_exit_holding_instance_lock_test \
           //formal:known_bug_instance_no_recheck_test \
           //formal:premise_owner_released_test \
           //formal:premise_restart_succeeds_test \
           //formal:premise_restart_happens_test
```

## The pinned subvolume roots model

`subvol_pins.tla` (the clone-of-SOURCE plan's slice S5d,
`docs/plan/notes/clone-of-source-plan-2026-12-15.md`, Q3 as russ refined it
on 2026-12-15: "Yes. Option 2.") covers the attributes of the btrfs
subvolumes below SOURCE, which dcfs serves as stub directories. A probe of
a name that holds a subvolume caches it as refused, with a `subvolumes` row
holding the root's attributes as the probe read them. Writes inside the
subvolume never pass through dcfs (it refuses them; the administrator's
bind of the subvolume carries them), so those attributes go stale. dcfs
pins the root of each stub it hands out instead: an `O_PATH` descriptor,
opened by the row's name and checked against the row's identity
(`PinBoundary`), from the first entry or attribute reply to
`DESTROY` or a crash, through the kernel's `FORGET`s of the nodeid (russ,
2026-12-16: "Pin for dcfs's lifetime"; F1549), unless a request finds the
subvolume deleted or with no row. Every reply's attributes are an `fstat`
of the pin (`DirCacheFS::PinnedRootStat`), with a zero attribute timeout:
the pin is the inode the writes reach, and, held, the host cannot evict
it, so only the first reply after a start reads the disk. The pins are one
descriptor and one inode for each subvolume dcfs handed out. A pin on a deleted
subvolume's root still answers (`kernel_facts_btrfs_subvol_test`'s B7),
so before it answers, a pinned root is checked live by reopening its own
handle, which reads no disk (russ, 2026-12-15: "Check on each stat, accept
residue"; `CheckPinLive`); a dead one is dropped and its stub
answered as the backing answers for the name. The accepted residue: a pin
of a deleted subvolume that no request touches stays until the next sync
point's sweep finds it dead and unlisted (`DirCacheFS::SweepPins`), or dcfs
stops, and
its space stays allocated until then (`btrfs_del_inode_from_root` in
`fs/btrfs/inode.c` frees a deleted root only when its last inode is gone,
Linux v6.18), as for any process holding that directory open.

It shares no module with the other models. A subvolume is its own nodeid
(`lifetime.tla`'s `NodeidStable` is why that is sound), a root's
attributes are a version that a write inside it advances, and a probe of a
name may come at any time (when a listing runs is `dcfs.tla`'s business).
A subvolume renamed or replaced behind dcfs while its pin is held is not
detected, as a plain directory renamed behind dcfs is not (only
subvolumes may be modified behind it): a `LOOKUP` of the old name reuses
the pin. Moves, snapshot placeholders and nested subvolumes are left out. A
placeholder is not pinned (its handle never decodes): btrfs makes it anew
at each lookup that finds no dentry of it, from its parent's owner and
atime and the time then, and dcfs makes it the same way at each `LOOKUP`
of its name, from the parent it serves, and keeps it until the kernel
forgets the nodeid (`DirCacheFS::PlaceholderAttr`; russ, 2026-12-16:
"synthesize snapshot placeholders from the parent in the same way btrfs
does"). The bounded simplification: a walk of a name the kernel holds makes
a new one where btrfs finds the held one, and a descriptor held on it then
follows the newest lookup's instance. No
`*Trace.tla` replays it: the writes that change the attributes never reach
dcfs (`tools/repo_shape_models.txt`'s gap line).

| Variable | Meaning | In dcfs |
|---|---|---|
| `at`, `life` | the subvolume at each name; each one unborn, alive or deleted | the backing btrfs |
| `attrs` | each root's current attributes | its inode |
| `row` | each name's `subvolumes` row: the subvolume and the attributes its probe read | `SetRefused`, `GetSubvolume` |
| `k` | the kernel's lookups of each stub | `lookups_` (counted exactly: `lifetime.tla`) |
| `pin` | a pin held on the root | `DirCacheFS::pins_` |
| `opened` | dcfs pinned the root in this run and has not found it dead or unlisted since | (checking only) |
| `stale`, `unlisted`, `dead` | a reply carried attributes that were not current; one answered for a subvolume with no row; one carried a deleted subvolume's attributes | (checking only) |

| Action | What it does | dcfs |
|---|---|---|
| `Probe(m)` | a listing's or a lookup's probe of name m records what is there; a name that holds no subvolume loses its row | `PopulateDirectory`, `ResolveName`, `SetRefused`, the triggers on `dentries` |
| `Lookup(m)` | a `LOOKUP` of a name cached as refused, or its `READDIRPLUS` entry: the stub handed out with its attributes (`StubReply`: from the pin, or the root opened by name, checked and pinned; another object or none at the name is `ESTALE`) | `ReplyEntry`, `Readdirplus`, `StubEntry`, `PinnedRootStat`, `PinBoundary` |
| `Getattr(s)` | `GETATTR` of a stub the kernel holds: `StubReply`, or `ESTALE` and the pin dropped once no row names it | `Getattr`, `StubEntry` |
| `StaleCheck(s)` | a request on a stub whose pinned root's check finds it dead (`PinLive`): the pin goes, `ESTALE` (a `READDIRPLUS` lists the name plainly) | `PinnedRootStat`, `CheckPinLive` |
| `Sweep(s)` | a sync point drops the pin of a deleted subvolume that no row lists (a relisting or a cascade dropped the row after the kernel forgot the nodeid, so no request names it); a live one stays | `DirCacheFS::SweepPins`, `PinGone` |
| `Forget(s, n)` | the kernel gives back n lookups; the pin stays | `Forget`, `ForgetMulti` |
| `Stop`, `Start` | `DESTROY` or a crash: the kernel lets go of everything and the pins go; the rows stay | `Destroy` |
| `Write(s)`, `Delete(m)`, `Make(m)` | the host writes inside a live subvolume, deletes one, or makes one at a free name, running or not | |

| Property | Says |
|---|---|
| `AttrsLive` | every reply carries the current attributes of the subvolume its nodeid stands for |
| `PinsKept` | a pin, once taken, is kept until `DESTROY`, a crash, or a request that finds its subvolume dead or unlisted: the kernel's `FORGET`s do not drop it |
| `UnlistedNotServed` | once a listing dropped a subvolume's row, no reply answers for it |
| `DeadNotServed` | no reply carries a deleted subvolume's attributes |
| `NothingBelowPinned` | no subvolume below a mountpoint's directory is pinned: dcfs never lists or looks up names there |
| `MountpointsNeverPinned` | a mountpoint's subvolume (`dcfs.mountpoints`) is never pinned, so deleting it frees it at once |
| `DeadUnlistedPinDropped` | (liveness, under `Sweep`'s weak fairness) the pin of a deleted subvolume that no row lists is eventually dropped: sync points come with requests, so this holds while requests keep arriving, and an idle dcfs holds the pin until the next request |

| Configuration | Test (tier) | Checks | States |
|---|---|---|---|
| `MC_subvol_pins.cfg` | `subvol_pins_test` (small) | names 1 and 2 holding subvolumes at the start, a third one the host may make, one write inside each, lookups to 2, one `DESTROY` or crash; every property | 103,682 |
| `MC_subvol_pins_mountpoints.cfg` | `subvol_pins_mountpoints_test` (default) | as `MC_subvol_pins.cfg`, with name 2 a mountpoint (`dcfs.mountpoints`), name 3 below one and a fourth subvolume the host may make; every property, `MountpointsNeverPinned` and `NothingBelowPinned` | 205,676 |

| Variant | Bug | Expected | The counterexample |
|---|---|---|---|
| `known_bugs/subvol_pins_attrs_from_row` | the code before slice S5d: replies carry the row's attributes (`BugAttrsFromRow`) | `AttrsLive` | the probe of name 1 records v1's attributes; a write inside v1; a `LOOKUP` of name 1 replies the recorded ones |
| `known_bugs/subvol_pins_pin_dropped_at_forget` | the last `FORGET` drops the pin, the code before F1549 (`BugPinDroppedAtForget`) | `PinsKept` | a `LOOKUP` of name 1 pins v1; the kernel forgets it |
| `known_bugs/subvol_pins_no_liveness_check` | the code before russ's "Check on each stat": a pin answers with no check (`BugNoLivenessCheck`) | `DeadNotServed` | a probe and a `LOOKUP` of name 1 pin v1; the host deletes it; a `GETATTR` replies from the pin |
| `known_bugs/subvol_pins_no_sweep` | nothing drops a deleted, unlisted subvolume's pin (`BugNoSweep`) | `DeadUnlistedPinDropped` | a `LOOKUP` of name 1 pins v1; the kernel forgets it; the host deletes it; a probe drops the row; the pin stays for ever |
| `known_bugs/subvol_pins_lists_below` | a mountpoint's listing and lookups read from the backing, as any directory's (`BugListsBelow`) | `NothingBelowPinned` | a probe of name 1, below the mountpoint, records v1; a `LOOKUP` of it pins v1 |
| `known_bugs/subvol_pins_mountpoint_pinned` | a mountpoint's `LOOKUP` pins its root as any stub's (`BugMountpointPinned`) | `MountpointsNeverPinned` | a probe of name 1 records v1; a `LOOKUP` of name 1 pins it |
| `known_bugs/subvol_pins_mountpoint_served` | a mountpoint's `GETATTR` answered with the subvolume's attributes from its row, not dcfs's empty directory (`BugMountpointServed`) | `AttrsLive` | a probe and a `LOOKUP` of name 1; a write inside v1; a `GETATTR` of v1 |
| `known_bugs/subvol_pins_pin_without_row` | the pin answers after the row is gone (`BugPinWithoutRow`) | `UnlistedNotServed` | a probe and a `LOOKUP` of name 1 pin v1; the host deletes it; a probe drops its row; a `GETATTR` replies from the pin |

## The kernel cache model

`kcache.tla` (plan step 12.20a) is the kernel's caches between a client and
dcfs: its dentries, negative dentries and attributes, which serve a client
without asking dcfs. russ, 2026-10-17: "this kind of subtle cache
invalidation interaction with the kernel needs to be part of the formal
model", and "I want invalidation to be part of the formal model, but after
that you can make attr/entry timeouts effectively infinite" (26.40c).

How it relates to `dcfs.tla`: it shares no module and no state, as
`reval.tla` does not. `dcfs.tla` shows that what dcfs's cache answers is
what the backing holds (`CacheNeverWrong`, `ReplyObservable`); here that is
the starting assumption, and the property is stated against the backing
("before 12.16, what the backing holds where the cache is complete", in
12.20's words: 12.16a has delivered the pinned reading reference of
SibylFS's model, `third_party/sibylfs`, and no `Ideal.tla` yet). dcfs's
records of files' attributes are in the state for the place the
assumption failed (26.40b), and `DcfsRecordsCurrent` checks them.

**What it says.** Six client behaviours need dcfs to act for the kernel's
cached attributes; without it each is stale until the timeout, with an
infinite one until the inode is evicted. For five dcfs drops them
(kcache-drops: `DirCacheFS::DropKernelAttrs`). For the sixth, 26.40b's
mapping that outlives its open, no drop can come at the right time (dcfs
sees no store), so dcfs keeps the file's attributes unknown and every reply
of them at a zero timeout until the kernel's last FORGET of it. The real
configurations check all six; each is red without its fix (`known_bugs/`).

```sh
bazel test //formal:kcache_test //formal:kcache_expiring_test
bazel test //formal:known_bug_kcache_getattr_race_test  # and the others
bazel test //formal:known_bug_kcache_map_store_after_close_test
```

### What is in it

The kernel decides per field whether a stat asks dcfs: it asks when a field
the caller wants is marked stale (`inval_mask`) or the attribute timeout has
ended (`fs/fuse/dir.c:fuse_update_get_attr`, Linux v7.3-rc7 and v6.12), so a
`statx(STATX_MTIME)` or an `ls -l`, which want no access time, is served
cached fields whenever only the access time is marked. The model has three
groups of fields, by how the kernel marks them: `A` the access time
(`fuse_invalidate_atime`), `T` the modify group (mtime, ctime, size, blocks:
`FUSE_STATX_MODSIZE`), `P` the mode and owners. Each field of `T` and `P`
holds a version; `A` is only ever marked.

| Variable | Meaning | In dcfs or the kernel |
|---|---|---|
| `bN`, `b`, `used` | D's names on the backing, each inode's fields (D's too), the objects made so far | the backing |
| `dA`, `written` | dcfs's record of each object's fields, or `Unknown`; whether it had a writable open in this run, not forgotten since and not removed by dcfs | `inodes.attrs_valid` and attributes; `DirCacheFS::written_` |
| `kE`, `kEV` | the kernel's dentry of each name (an object, negative, or none) and whether its timeout has not ended | the dcache, `fuse_dentry_time` |
| `kv`, `kinv`, `kt` | the kernel's cached fields of each inode, the fields marked stale, whether the attribute timeout has not ended | `fuse_inode`'s attributes, `inval_mask`, `i_time` |
| `fly` | a GETATTR between dcfs's reply and the kernel's install, and whether the inode's `attr_version` moved since it was sent | `fuse_change_attributes`'s `attr_version` check |
| `wOpen`, `mapped` | the client's writable passthrough open of each object, and its writable `MAP_SHARED` mapping: none, live (its open is still open) or outlived | the client |
| `changes` | changes of the backing so far (the bound) | (checking only) |

What moves `attr_version`, so that a GETATTR in flight is not installed:
an install (`fuse_change_attributes_common`), `fuse_entry_unlinked`,
`fuse_write_update_attr` and dcfs's `notify_inval_inode`
(`fuse_reverse_inval_inode`, which also marks every basic field). What marks
fields without moving it: `fuse_dir_changed`, `fuse_update_ctime`,
`fuse_invalidate_atime`.

| Action | What it does | Kernel (fs/fuse) | dcfs |
|---|---|---|---|
| `Lookup(n)` | LOOKUP when the kernel has no unexpired dentry: the entry (a negative one for its timeout) and the attributes installed | `dir.c`: `fuse_lookup`, `fuse_dentry_revalidate` | `Lookup`, `EntryFor`, `AttrTimeoutFor` |
| `Getattr(i)`; with `getattr_race`, `GetattrSend(i)` and `GetattrInstall` | GETATTR of an inode whose stat needs dcfs: in one step, or dcfs's reply and, later, the install, skipped if `attr_version` moved | `dir.c:fuse_do_getattr`, `inode.c:fuse_change_attributes` | `Getattr` |
| `ExpireEntry`, `ExpireAttrs` | a timeout ends, only with `Expires` | `fuse_dentry_time`, `i_time` | none: `kKernelCacheTimeout` is infinite |
| `Evict(n)` | the kernel drops an unused dentry | the dcache's shrinker | `Forget` |
| `Create(n, o)` | the kernel instantiates the reply and marks D's modify fields | `dir.c`: `create_new_entry`, `fuse_dir_changed` | `CreateChild` |
| `CreateFails(n, o)` | with `create_error` or `create_eexist`: the backing made the object, the reply is an error; the kernel drops its negative dentry on EEXIST only, and marks nothing of D's | `dir.c`: `create_new_entry`, `fuse_atomic_open` | `RecordNewChild`, `CreatedButNotCompleted` |
| `Unlink(n, o)` | the kernel marks D's modify fields and o's ctime (moving `attr_version`), and leaves an expired negative dentry | `dir.c`: `fuse_unlink`, `fuse_entry_unlinked` | `RemoveChild` |
| `Rename(n, m, o)`, `Exchange(n, m, o, p)` | the kernel marks the ctimes and D's, moves the dentries | `dir.c:fuse_rename_common` | `Rename` |
| `Setattr(o)`; with `setattr_error`, `SetattrFails(o)` | the kernel installs the reply; on an error (the size changed, a later step failed) it keeps what it had | `dir.c:fuse_do_setattr` | `Setattr`, `backing.cc:SetAttr` |
| `Setxattr(o)` | the kernel marks the ctime | `xattr.c:fuse_setxattr` | `Setxattr`, `Removexattr` |
| `SetFlags(o)` | the ctime, maybe the mode (xfs); the kernel does nothing, dcfs drops its attributes before it replies | `ioctl.c:fuse_fileattr_set` | `Ioctl`, `KernelCache::DropAttributes` |
| `OpenW(n, o)`, `ReleaseW(o)` | a writable open (the kernel keeps its attributes) and its release (dcfs records the fields it reads, unknown with `unknown_until_forget`) | `file.c:fuse_open` | `Open`, `BeginWriting`; `Release`, `RecordWrittenAttrs` |
| `Write(o)` | a passthrough write: the kernel marks the modify fields with a move of `attr_version`. Setuid and setgid are not the write's: the kernel removes them first, as the caller, with a SETATTR (`fs/backing-file.c:backing_file_write_iter`'s `file_remove_privs` on the FUSE file; `fuse_setattr` sends it for `ATTR_FORCE`), a `Setattr` step here; the backing write runs with dcfs's credentials (`backing.c`'s `fb->cred`, `CAP_FSETID`) and clears nothing. Suspected, not modelled: the kernel decides from the FUSE inode's cached mode, with no refresh, and skips an `S_NOSEC` inode (`fs/inode.c:file_remove_privs_flags`), so with a stale cached mode (a `setattr_error` that set setuid and then failed on the times) a non-owner's write sends no SETATTR and the backing keeps setuid where a native write clears it; `error_paths`' drop marks the mode stale, but `file_remove_privs` does not read the marks | `file.c:fuse_write_update_attr` | none (passthrough); the SETATTR: `Setattr` |
| `Mmap(o)`, `MapStore(o)`, `Munmap(o)` | the kernel marks the access time alone when the mapping is made; with `map_store` a store changes the modify fields, no request (through an outlived mapping only with `map_store_after_close`) | `passthrough.c:fuse_passthrough_mmap`, `fs/backing-file.c:backing_file_mmap` | none |

| Property | Kind | Says |
|---|---|---|
| `KernelServesCurrent` | invariant | an unexpired dentry, positive or negative, is the backing's; and every field of `T` and `P` the kernel would serve with no request (not marked, timeout not ended) is the backing's now |
| `DcfsRecordsCurrent` | invariant | dcfs's record of a named object's fields is unknown or current |
| `TypeOK` | invariant | every variable has the expected shape |

`Gaps` turns on the client behaviours above that need dcfs to act,
`Fixes` what dcfs does for them: `drop_at_open` (dcfs's
`notify_inval_inode` of the file at a writable OPEN, before its reply),
`drop_after_change` (of every inode a change through dcfs touched, before
its reply), `error_paths` (after a backing change, an error reply drops it
too, and a create replies EEXIST), `unknown_until_forget` (a file with a
writable open in this run keeps its record unknown and every reply of its
attributes a zero timeout until the kernel's last FORGET; a removed object
is replied with a zero timeout too). The real configurations have every
gap and every fix.

Abstractions, each in the module's header: one directory, no hard links
(the link count is the kernel's own), objects never reused (`ident.tla`'s;
`//test/qemu:handle_open_test` checks the kernel's side: `open_by_handle_at`
through dcfs after a removal, a rename and a reuse answers as natively, on
the default kernel and 6.12); one GETATTR in flight; LOOKUP's attributes
installed in its own step (the same race exists there, and the same fix
covers it); the FORGET in the same step as the eviction (it can come
later, as that test's wait shows, which delays only `ReconcileWritten`).
Not modelled: readdir, readdirplus, the lockless revalidation of an entry
racing a rename, xattr values and ACLs, `RENAME_WHITEOUT`, out-of-band
changes.

### The gaps, and the fixes

Each fix is built (kcache-drops, 26.40b), and each gap is red without its
fix (`known_bugs/`, below: the code before kcache-drops or 26.40b) and
green in `MC_kcache.cfg` and `MC_kcache_expiring.cfg`. Every fix but the
fourth's is a `notify_inval_inode` with a negative offset, attributes only
(`DirCacheFS::DropKernelAttrs`, through `SessionLoop::DropAttributes`): it
takes no inode lock (`inode.c:fuse_reverse_inval_inode`: `fc->killsb`,
`fi->lock`), so it is safe inside any request, as `DirCacheFS::Ioctl`'s
was before them. None needs an entry invalidation, and none needs
deferring past the reply. One case the model leaves out: the kernel
refuses the drop of an inode it does not hold (ENOENT, from
`fuse_ilookup`), which has nothing cached; `SessionLoop::DropAttributes`
takes that for done.

Where dcfs drops, and its tests: `//dcfs:dir_cache_fs_test`'s
`ExpectDrops` checks each drop's inodes and both ends of its order (a
GETATTR answered at the drop is answered as one after the request, and
the reply comes after the drop); `//test/qemu:kernel_cache_test` checks
through a mount, on the kernel's own caches, what a stat shows after a
store through a mapping, a create whose probe failed and a SETATTR that
failed after its size step (the hold build's backing failures).

| Fix | Where (`dcfs/dir_cache_fs.cc`) | Inodes |
|---|---|---|
| `drop_at_open` | `OpenInode`, each writable open, after `BeginWriting` | the file |
| `drop_after_change` | `CreateChild` (mknod, mkdir, symlink, create), after phase 3 | the parent |
| | `RemoveChild` (unlink, rmdir), after phase 3 and the removal's settling | the parent, the removed object |
| | `Rename`, after phase 3 | both parents, the moved object, a replaced or exchanged one |
| | `Link`, `LinkRemoved`, after phase 3 | the new parent (the linked object's attributes come in the reply, whose install moves its `attr_version`) |
| | `Setxattr`, `Removexattr`, after phase 3 (or the removed object's backing call) | the object |
| | `Ioctl`'s flag sets (before kcache-drops already) | the object |
| `error_paths` | `CreateChild`, a create whose syscall succeeded and whose probe or record failed: EEXIST, but ENOENT where the probe found the name gone (the kernel's negative entry is then right); the parent dropped as above | the parent |
| | `Setattr` and `SetattrRemoved`, a failure after a step changed the object (`SetAttrFd`'s `changed`), after the refresh; and an error replied after the whole set succeeded (`DropAfterChange`: no reply could be made) | the object |
| | `Link`, `LinkRemoved`, a link that happened whose entry cannot be replied: EEXIST, which drops the kernel's negative entry of the name (`LinkNotCompleted`) | the linked object |

The getattr race itself (a GETATTR answered before a change and installed
after it) needs the kernel to send a GETATTR while dcfs serves the change,
which a dcfs serving one request at a time never shows: it is pinned by
`known_bugs/kcache_getattr_race` and `ExpectDrops`'s order check, not by a
guest test.

**Where the drop goes.** After the change it covers (the backing call,
dcfs's record and its writer state: `BeginWriting`, phase 3) and before
the reply. A drop before the change would let a GETATTR sent after it, and
answered before the change, install the old fields with the full timeout:
`known_bugs/kcache_drop_before_change` makes `drop_at_open`'s drop a step
of its own before the open, with requests answered between, and is red.
Today dcfs serves one request at a time, so no GETATTR is answered between
a handler's drop and its state change; the order is still an assumption
the code must keep, for when serving is not single-threaded (row F1552).
Only `drop_at_open`'s order is checked. `drop_after_change`'s and
`error_paths`' drops are made in the same step as the change they cover,
so their order is assumed, not checked: a `drop_after_change` placed
before the backing change would reopen `getattr_race` once serving is
concurrent, and no configuration can show it.

1. **Stores through a mapping, attributes cached before the open**
   (`map_store`). A writable open drops nothing (`fuse_open`) and the
   mapping marks the access time alone, so the modify fields cached before
   the open stay served to a `statx` that does not ask for the access time.
   (A passthrough write is not one of these: it marks the modify fields,
   and the kernel removes setuid itself with a SETATTR first.) The
   writer's zero timeout never applies: no reply comes after the open.
   Fix: `drop_at_open`. With it, every later reply carries the zero
   timeout, which `known_bugs/kcache_writer_attr_timeout` checks.
2. **A GETATTR racing a change** (`getattr_race`). dcfs answers it with the
   old fields, then makes the change; `fuse_dir_changed` and
   `fuse_update_ctime` mark fields without moving `attr_version`, so the
   late install is accepted, clears the marks and sets the full timeout.
   Fix: `drop_after_change`, which moves `attr_version` (the install is
   skipped) or, if the install came first, marks the fields after it.
3. **Error replies after a backing change.**
   (a) `create_error`: the create's backing syscall made the object, a
   later step failed (`RecordNewChild`'s open of it), and the error reply
   leaves the kernel's negative dentry: ENOENT served for a name the
   backing has. (b) `create_eexist`: `CreatedButNotCompleted`'s EEXIST drops
   the negative dentry, but no `fuse_dir_changed` runs, so D's mtime stays.
   (c) `setattr_error`: `SetAttr` changed the size, a later step failed,
   and `fuse_do_setattr` marks nothing on an error but EINTR. Fix:
   `error_paths`: a create that made the object replies EEXIST (the
   kernel then drops the dentry itself: no entry invalidation, which would
   take D's lock the kernel holds) and drops D's attributes; a setattr
   that changed something drops the file's.
4. **A mapping that outlives its open** (`map_store_after_close`, 26.40b).
   A passthrough mapping holds the backing file, not dcfs's
   (`fs/backing-file.c:backing_file_mmap`'s `vma_set_file`, v7.3-rc7 and
   v6.12), so close(2) sends the last RELEASE while it can still store,
   and its stores, and its munmap, send nothing (the backing file's last
   fput releases the backing filesystem's file; its path reference,
   `backing_file_open`'s `path_get` of the FUSE path, keeps dcfs's inode
   until then). Nothing tells dcfs whether a writable mapping exists: the
   backing inode's writer count is not readable from user space, and a
   lease (`F_SETLEASE`) would only probe it with a signal handler, a
   blocked opener and dcfs's own descriptors in the count. The last FORGET
   is the first event after which no store can come. So without a fix,
   dcfs's record, current at the release, and the kernel's fields from it
   go stale at the next store, also while the file is open again for
   reading (`known_bugs/kcache_map_store_after_close`). Fix:
   `unknown_until_forget` (`DirCacheFS::MayStoreUnseen`, `AttrTimeoutFor`,
   `Context::written`): until the last FORGET the record stays unknown
   (every record of it marks it so, as a writable open's does), every
   reply carries a zero timeout, and a stat reads the O_PATH descriptor
   held since the last close, recording nothing; the FORGET records the
   attributes (`ReconcileWritten`). A removed object has left `written_`
   but may still be mapped: it is answered from its held descriptor, with
   a zero timeout (red without it: unlink while open, mmap, release, a
   SETATTR, a store). No drop is needed, and nothing is deferred: the
   kernel never holds the file's attributes with a timeout.

The model has no entry invalidation (`notify_inval_entry`,
`notify_delete`): every name change goes through the kernel, which updates
its own dentries, and the one error path that leaves a dentry wrong (3a)
is fixed by its reply.

### Configurations

Distinct states from TLC's report (the runs of 2026-12-19, remote; with
26.40b's gap and fix).
`MCkcache.tla` declares the names and the objects symmetric (D starts
empty, so no element of either is special).

| Configuration | Test | Checks | States | Depth |
|---|---|---|---|---|
| `MC_kcache.cfg` | `kcache_test` (largest class, eternal timeout: 3 min 2 s) | the code as it is, every fix, against every gap: 2 names, 3 objects, 4 changes, nothing expires; every invariant | 3,393,029 | 32 |
| `MC_kcache_expiring.cfg` | `kcache_expiring_test` (default class, 2 min 35 s) | the same with any timeout ending at any step, 2 objects, 3 changes: dcfs sends no finite timeout but zero (`kKernelCacheTimeout`), so this shows only that no fix needs the cache to be kept | 1,532,034 | 26 |

Before kcache-drops the two had no gaps and no fixes (817,632 and 283,685
states), and `MC_kcache_fixed.cfg` checked the fixes against the gaps at 2
objects and 3 changes (323,587); `MC_kcache.cfg` now holds those bounds and
more, so it went.

Why these bounds. Five changes over three objects did not finish in five
minutes (over 1.1 million states and growing), so `MC_kcache.cfg` has
four: enough for three objects at once with one of them unnamed and held
(create o1, open it, unlink it, create o2 at the name, create o3), but not
for a rename after that (the review's example needs five). A third object
needs four changes (two names: a third create needs an unlink first), so
with three changes a third object adds nothing (283,685 states either way,
before kcache-drops). Every red trace below uses one object and at most two
changes (the longest, 8 states, `kcache_map_store_after_close` and
`kcache_drop_before_change`), so the expiring configuration's three
changes hold each trace with a change to spare, interleaved anywhere;
behaviours that need a trace and two further changes are not covered
there. No configuration checks a held unlinked third object together with
an exchange or a replacing rename of two named objects (3 objects, 5
changes).

### Known bugs and limitations

Each test passes only if TLC reports `KernelServesCurrent` violated (small
class, a second each). Lengths in states, the initial one included.

| Variant | Bug or gap | The counterexample |
|---|---|---|
| `known_bugs/kcache_setflags_no_drop` | no drop after a chattr (before a104c9078; the 2026-10-17 note's first gap) | 4: lookup, create, `SETFLAGS` |
| `known_bugs/kcache_writer_attr_timeout` | a writer answered with the configured timeout (before audit-races F1b), with `drop_at_open` | 7: lookup, create, writable open (the drop), getattr (kept), mmap, a store |
| `known_bugs/kcache_drop_before_change` | `drop_at_open`'s drop made before the open changes dcfs's state, a GETATTR answered between | 8: lookup, create, the early drop, getattr (full timeout: not yet open for writing), the writable open, mmap, a store |
| `known_bugs/kcache_map_store_cached_attrs` | gap 1, every fix but `drop_at_open` (before kcache-drops) | 6: lookup, create (fields cached), writable open, mmap (the access time alone), a store |
| `known_bugs/kcache_getattr_race` | gap 2, every fix but `drop_after_change` (before kcache-drops) | 5: lookup, GETATTR of D sent (old fields), create (D's modify fields marked), the install |
| `known_bugs/kcache_create_error` | gap 3a, every fix but `error_paths` (before kcache-drops) | 3: lookup (negative), a create that fails after its syscall |
| `known_bugs/kcache_create_eexist` | gap 3b, every fix but `error_paths` (before kcache-drops) | 4: lookup, getattr of D, a create that replies EEXIST after its syscall |
| `known_bugs/kcache_setattr_error` | gap 3c, every fix but `error_paths` (before kcache-drops) | 4: lookup, create, a setattr that fails after changing the size |
| `known_bugs/kcache_map_store_after_close` | gap 4, every fix but `unknown_until_forget` (before 26.40b) | 8: lookup, create, writable open, mmap, release (dcfs records the fields), getattr (cached), a store |

## The foreman model

The separate [foreman lifecycle contract](README-foreman.md) checks lane and
branch safety, child cleanup, detached handoff, acknowledged notices, quota
self-resume, and lifecycle liveness. It reuses this gate's admission checks
at an assume/guarantee boundary; its trace fixtures are not production traces.

## The foreman inbox model

The [foreman inbox model](README-foreman-inbox.md) is the design of a
persistent coordinator's message path, written before its code: a send names
its message from a counter under a sequence lock only senders take, links it
into the recipient's inbox and tries the session lock without waiting, and a
drainer that holds the lock reads the messages in turns, acks them at the read
and lists again after its release.

## The gate model

`gate.tla` models `tools/agents/bazel_gate.py`, the host-wide
weighted admission of Bazel clients (`tools/agents/README.md`,
"bazel_gate"). It shares nothing with the models above. The gate is a
Python process that holds `flock(2)` locks on the files in
`/tmp/opencode/dcfs-bazel-slots`: `admission`, which serializes claims, and
`unit-0` to `unit-3`, one per unit of the budget. A flock belongs to an open
file description and goes with its last close (`flock(2)`), so a lock
survives a `fork` or `exec` that keeps the descriptor, and goes when the
last process holding it dies, SIGKILL included.

One gate invocation is one supervisor: it installs handlers for SIGINT,
SIGTERM, SIGHUP and SIGQUIT, claims its weight in units under admission, and
starts the Bazel client as a child that has none of the lock descriptors
(`open`'s close-on-exec, `Popen(close_fds=True)`). It waits for the client
and closes the claim. A claim that does not fit keeps the units it took and
admission (2026-10-31), and waits on every unit it found occupied at once
(2026-11-01): a thread per unit blocks in `flock(LOCK_EX)` on an open file
description of its own; the kernel wakes a call when its unit is released
(the holder's exit, or its death: the locks of a process go with its last
descriptor), and the claim takes that thread's file, until it has its weight.
A thread whose call returns once the claim waits no more lets go of the lock
at once and touches nothing of the claim; the threads that lost stay blocked
until their unit is released or the gate's process ends (a blocked flock
cannot be stopped from Python: tools/agents/README.md, "The wait"). So the
claims are served in the order of admission, a full-budget claim is not
overtaken by the lights that come after it, and no unit stands idle while a
claim waits. The gate before 2026-10-31 waited on the lowest occupied unit
with admission let go, and starved (`BugAdmitWhileWaiting`, below); the gate
until 2026-11-01 kept admission but blocked on the first unit it found
occupied alone, and a unit let go of meanwhile stood idle until that call
returned (`BugWaitOnFirst`, below). A version of the 2026-10-31 change waited
on an inotify watch for the release of any unit; the kernel sends the close
event before it removes the lock, so the waiter could miss the release it
waited for, and holding admission it stalled the host (the review of
2026-10-31). The blocking call has no event to miss, which the model states by
making the wake the unit's being free (`ThreadLock`). The client may start a
Bazel server that outlives it; it has the descriptors the client has, which
are none.

No other claim holds a partial claim beside a waiter, since admission is held;
and the holder of a unit needs no admission to release it, since an admitted
client only runs and exits. The one holder that does is a gate that started a
gate under its claim: its client waits for the nested gate, which waits for
admission behind the waiter, which waits for the units that client holds. The
gate refuses it: while a gate holds units its clients carry the marker
`DCFS_GATE_CLAIM=<pid>:<start time>`, and a gate started with a marker that
names a live process of that start time refuses at once (`RefuseUnderClaim`,
`Refuse`). A run's program runs after the claim is let go (F237d), carries no
marker, and its nested gates claim as any other. The cells below show both: the
deadlock without the refusal (`known_bug_gate_nested_under_claim_test`) and
the end with it (`gate_nested_refused_test`). Every cell that is the code sets
`RefuseUnderClaim <- Yes`; only the known bugs leave it off. The model has the
refusal wherever the marker reaches the nested gate: a client that clears its
environment, or a gate in a pid namespace of its own, is not refused, and the
model does not show it (tools/agents/README.md, "A gate under a held claim").

A gate of a `bazel run` has two phases (F237d): the build, under its claim,
by the Bazel client; then the program, which holds no unit, because the gate
let go of the claim between the two. A program may run Bazel through the gate
again; that nested gate (`Parents`) starts only in its parent's program phase,
so it never waits for a unit its parent holds. The model takes a gate with
nested gates for a run and the others for builds.

The gate is there for the host's load: on 2026-10-30 the load average reached
41 on 8 cores and `//formal:trace_merge_test` timed out at 300 s (F309). The
model therefore has the work the clients do (`Load`, in units: the sum of
`Costs` of the clients running) beside the claims (`Weights`), and a running
client may time out while `Load` exceeds `NumUnits` (`TimedOut`, which
downstream reads as a red: a timeout from load, not a failure of the test).
With every invocation metered and the host's slots seen by all, the claims
cover the work and no timeout can occur; each way past a claim (an unmetered
command that is heavy, a client that never reached the gate, a sandbox that
does not see the slots, the switch the code had until F214, a killed gate) is
a known bug or a limit below, with the counterexample.

```sh
bazel test //formal:gate_test //formal:gate_env_test //formal:gate_unmetered_test \
           //formal:gate_nested_test //formal:gate_sequential_test \
           //formal:gate_wrapper_test //formal:gate_nested_gated_test \
           //formal:gate_sandbox_bound_test //formal:gate_wait_any_test
```

### What is in it

| Variable | Meaning | In the gate |
|---|---|---|
| `pc` | each gate's step: `"new"`, `"admit"`, `"scan"`, `"waiting"` (the claim did not fit: the units it took kept, admission kept, its threads blocked in flock on the units it found occupied; `BugWaitOnFirst`: the gate blocked on the first of them), `"woken"` (`BugAdmitWhileWaiting` only), `"claimed"`, `"launching"`, `"spawned"`, `"running"`, `"reaped"`, `"program"` (a run's build has ended, its units are let go, and its program runs), `"unwinding"`, `"released"`, and the ends `"done"`, `"aborted"`, `"dead"` | `main`, `reserve` |
| `refs[s][u]` | the processes (`"sup"`, `"cli"`, `"srv"`) of gate `s` that hold the open file description of its `unit-u` file that has the flock on it | the flock on `locks[u]`; closing, `Popen`'s `close_fds` |
| `adm[d]` | the gate holding `admission` of slots directory `d` (`Domains`: 1 is the host's) | `admission`'s flock |
| `sc[s]` | the scan: `idx` (the next unit), `got` (units locked, and kept across a wait), `occ` (units found locked by another), `tgt` (the unit it waits on, `BugWaitOnFirst` and `BugAdmitWhileWaiting`); `Todo` is the units from `idx` it does not hold. The fields the gate reads no more are reset: `idx` and `occ` when it waits, all four when its claim is whole. And the threads of its wait: `blk` (the units a thread is blocked in flock on) and `lkd` (the units a thread has locked, neither taken by the claim nor let go of yet) | `claim`'s `held`, `occupied`; `_Waits` |
| `cl[s]` | the client (`"none"`, `"running"`, `"exited"`) and the server it started (`"none"`, `"up"`, `"gone"`); `more` (clients started after the first, under the same claim), `skip` (a signal was lost when the latest of them started), `timedOut` (the client ran while `Load` exceeded the units) | `child`, a Bazel server |
| `sg[s]` | `inst` (handlers installed), `pend` (a signal queued for the client), `lost` (a signal was not acted on), `n` (signals so far) | `forward`, `pending` |

A gate's weight is `Weights[s]`: 0 for an unmetered command (a query), 1 for
a light build, 2 for a full invocation (`FULL`). `NumUnits` is `UNITS`.
A configuration overrides the other four knobs (`Costs <- C22`) or leaves the
default of the gate as designed:

| Knob | Default | Means | Where the code's value comes from |
|---|---|---|---|
| `Costs[s]` | `Weights` | the units of work gate `s`'s client does on the host | `weight` prices a command from its argv: a full invocation is four CPUs (`jobs=4`, `cpu=4` of `user.bazelrc`), two units of two CPUs (`CPUS_PER_UNIT`); a gate priced below its work has `Costs > Weights` |
| `Steps[s]` | 1 | Bazel clients the supervisor of `s` runs one after another under its claim | `main` runs one client; step-F277's `diff_coverage` runs the coverage step's clients in the same `with reserve(...)` |
| `Afters[s]` | 0 | a gate that must have ended before `s` starts (a wrapper that runs Bazel through the gate in turn), no claim held between | a script's successive `bazel` calls |
| `Domains[s]` | 1 | the slots directory `s` sees: the host's, or another's (a sandbox with a `/tmp` of its own) | `LOCK_DIRECTORY` is a path: a mount namespace with another `/tmp` is another directory |
| `Timeouts` | TRUE | whether the model keeps the timeouts (off where the configuration checks neither load property: SIGKILL's overload is a limit of its own, and the flag would double the states) | |

| Action | What it does | In the gate |
|---|---|---|
| `Refuse(s)` | a gate started with the marker of a held claim (`RefuseUnderClaim`; `UnderClaim`: its parent's client runs, the parent holds units and is alive) refuses before it installs handlers or begins, and ends (`"aborted"`, exit 1) | `main`, `claim_holder` |
| `Install(s)` | the handlers are installed, before admission | `main`'s loop of `signal.signal` |
| `Begin(s)` | `reserve` is entered; weight 0 yields at once | `reserve`, `units == 0` |
| `LockAdmission(s)` | `flock(admission, LOCK_EX)`: blocks while another gate holds it | `claim` |
| `TryUnit(s)` | one `flock(unit, LOCK_EX \| LOCK_NB)` of the scan, of the next unit it does not hold: locked, or occupied | `claim`'s loop |
| `ReleasePartial(s)` | `BugAdmitWhileWaiting` only: a scan that did not reach the weight unlocks what it took, one flock each; the gate as it is keeps it | the old `claim`'s `flock(fd, LOCK_UN)` |
| `Unadmit(s)` | `flock(admission, LOCK_UN)` of a whole claim (`BugAdmitWhileWaiting` and `BugPartialAcrossWait`: also of a claim that does not fit, which goes on to wait with admission let go) | `claim` |
| `GoWait(s)` | the scan did not reach the weight: the gate keeps what it took and admission, and starts a thread on each unit it found occupied (`blk`); `BugWaitOnFirst`: it blocks on the first of them (`tgt`) | `claim`'s `wait` line, `_Waits.start` |
| `ThreadLock(s, u)` | a thread's blocked flock returns, nobody holding `u`: the thread has the lock, on its own file description (`lkd`); the gate may wait no more (a thread that lost) | `_Waits._wait` |
| `ThreadTake(s, u)` | the waiting gate takes the unit a thread locked: its claim's, closed with the others; with its weight the claim is whole and `Unadmit` follows | `_Waits.take`, `claim`'s `take` line |
| `ThreadDrop(s, u)` | a thread locked `u` once the gate waited no more (its claim whole, cancelled or failed): the lock is let go of at once; nothing of the claim is | `_Waits._drop` |
| `BlockAcquire(s)` | `BugWaitOnFirst` only: the blocked flock returns, nobody holding the unit: the unit is the gate's own (kept), and the scan starts again for the units it does not hold, still under admission | the gate until 2026-11-01 |
| `WakeLock(s)`, `WakeUnlock(s)` | `BugAdmitWhileWaiting` only: the blocking `flock` on the lowest occupied unit returns once no gate has it; the gate unlocks it at once and claims again | the old `wait_for_unit` |
| `Launch(s)` | `launching = True` | `main` |
| `Spawn(s)`, `Bind(s)` | `Popen` returns (a client exists); `child` is bound and the queued signals are sent | `main` |
| `LaunchFails(s)` | `Popen` or `client_args` raises | `main`'s `except (OSError, ValueError)` |
| `ReturnClaim(s)` | the body of `reserve` ends with no client (a library use, the tests'; `main` never does) | `reserve`'s caller |
| `Reaped(s)` | `child.wait()` returns | `main` |
| `NextClient(s)` | the supervisor starts its next client under the same claim (`Steps`); `child` named the exited one until now, so a signal in between was lost, and `skip` says the next client started anyway | step-F277's `diff_coverage`, `spawn` |
| `Released(s)` | the body of `reserve` ends, normally or by an exception: the file objects close, the claim goes (a run whose build failed runs no program) | `reserve`'s `finally`, `ExitStack` |
| `ReleaseForProgram(s)` | a run whose build succeeded lets go of its units and runs its program, which holds none; its nested gates may start | `main`, the claim's end before the program |
| `ProgramExits(s)` | the program exits, its nested gates having ended | `main`, the program's `wait` |
| `Exit(s)` | the handlers are restored and `main` returns the client's status | `main`'s `handlers` stack |
| `ClientExit(s)` | the client exits; its descriptors close | Bazel |
| `ServerStart(s)`, `ServerExit(s)` | the client starts a server, which has the client's descriptors, and outlives it | Bazel's `ExecuteDaemon` |
| `SigCancel(s)` | a signal before the claim is whole: `forward` raises `AdmissionCancelled`, which closes what the gate holds | `forward`, the `else` |
| `SigCancelClaimed(s)`, `SigUnwinding(s)` | the same with the claim whole and `launching` not set: the exception leaves `reserve`'s body; and a second signal while it does | `forward`, the `else` |
| `SigQueue(s)` | `launching` is set and `child` is not: the signal waits in `pending` | `forward`, the `elif` |
| `SigChild(s)` | `child` is bound: `send_signal`. `Popen.send_signal` does nothing once the client has exited ([`subprocess`](https://docs.python.org/3/library/subprocess.html#subprocess.Popen.send_signal)): after `child.wait()` returned, until the handlers are restored, the signal is lost; in a run's program phase `child` is the program, which is alive, and the signal reaches it | `forward`, the `if` |
| `Kill(s)` | SIGKILL: the kernel closes the gate's descriptors; a client keeps running | `kill -9` |
| `FlockFail(s)` | a `flock` raises `OSError` | `flock(2)` errors |
| `Timeout(s)` | a running client times out while `Load` exceeds the units (`timedOut`): the environment's step, never the gate's | the host's load |

| Property | Kind | Says |
|---|---|---|
| `UnitsExclusive` | invariant | no unit of a slots directory is held by two claimants, a thread of a gate's wait included (a sandbox's files are not the host's: its gates are another directory's claimants) |
| `NoLeakedUnit` | invariant | a unit is locked only by a gate that is running and holds its own descriptor of it: a gate that returned or was cancelled leaves none, so no unit is kept by a client or a server it started |
| `ClaimReleasedOnDeath` | invariant | a gate that was killed holds nothing |
| `WaiterHoldsAdmission` | invariant | a gate that waits for a unit holds admission, so the claims are served in the order of admission; the gate before let go of it (`BugAdmitWhileWaiting`) |
| `PartialClaimHoldsAdmission` | invariant | a gate that holds units and has not got its weight holds admission: no other gate is admitted beside a partial claim, so two partial claims never cross (`BugPartialAcrossWait` lets go of admission and deadlocks) |
| `WaiterHoldsItsPartialClaim` | invariant | while a gate waits it holds exactly the units it took and kept: not the one it waits on, and none it let go of (`BugAdmitWhileWaiting`: nothing, and the one it waits on for a step) |
| `NoUnitIdleWhileClaimWaits` | invariant | a unit that is free while a claim waits is one a blocked flock of that claim waits on, which the kernel wakes (`ThreadLock`): no unit stands idle while a claim waits (`BugWaitOnFirst` blocked on the first unit it found occupied, and a unit let go of meanwhile was free with nobody waiting on it) |
| `WaitsApartFromClaim` | invariant | a gate's threads never wait on, nor hold, a unit its claim holds: a thread that lost lets go only of what it locked itself |
| `ClaimIsWhole` | invariant | a gate past admission holds exactly its weight |
| `ClientRunsUnderClaim` | invariant | a client runs only under its gate's claim, unless the gate was killed |
| `NoSignalLostWhileClientRuns` | invariant | a signal is lost (not forwarded) only once there is no client to forward it to: the window after `child.wait()` returned |
| `QueuedSignalsSent` | invariant | a signal that waited for the client is sent once `child` is bound |
| `ProgramHoldsNothing` | invariant | a run's program runs under no claim: the run let go of its units first |
| `AdmittedWithinCapacity` | invariant, P1 | the units held, by the gates of every slots directory, never exceed `NumUnits` |
| `LoadWithinCapacity` | invariant, P1 | the work of the clients running (`Load`) never exceeds `NumUnits`: what the claims are meant to cover |
| `NoOverloadTimeout` | invariant, P1 | no client times out from load, so no red is a timeout |
| `NoSignalDroppedBeforeNextClient` | invariant | a signal that reached a supervisor between two of its clients is not dropped: the next client does not start as if it had not come |
| `EveryGateEnds` | temporal (`FairSpec`, `StreamSpec`), P2 | every gate ends, so no unit is kept for ever and no gate waits for ever: a waiting invocation is admitted, a full-budget one beside a stream of lights included (`gate_stream.tla`) |
| no deadlock | TLC's check, P3 | the state of a finished run repeats (`Terminating`); any other state without a step is a deadlock, nested gates included |

`FairSpec` makes each gate's own steps and a client's exit weakly fair; a
signal, a kill, a failed flock and a server's start or exit may never come,
and a server may never exit. It assumes a blocked `flock` that can be granted
is granted (the kernel wakes the waiters of a lock when it is unlocked), and
that the claims are finite: `FairSpec` has a fixed set of gates that each
begin once. A stream of gates that never ends is `StreamSpec`
(`gate_stream.tla`), below.

The fairness P2 (`EveryGateEnds`: a waiting invocation is eventually admitted)
assumes is real. A holder's client finishes, or is killed, and the kernel then
releases the flocks of a process that dies (`flock(2)`), so no claim is held
for ever: `WF` of each gate's own steps (its threads' included) and of each
client's exit. A gate that waits has a thread blocked in flock on each unit it
does not hold, and a call returns when its unit is released (`ThreadLock`,
enabled while the unit is free); holding admission, no other claim takes that
unit before it does (a thread of another gate's wait that lost may take it
for the two calls of `ThreadDrop`). That is a property of the kernel's call,
not of an event that could come early: the model's wake is the unit's being
free, and the code's is the return of the call. (The version of this change
that waited on an inotify watch had a wake that could come before the unit was
free, the close event preceding the removal of the lock; the model hid it by
enabling its wake while any unit was free. The blocking call does not have the
gap, and the model does not need a delay to be honest.)

**The stream.** `flock` has no FIFO order, and until 2026-10-31
the model said only that "a model with a fixed set of gates cannot say" that a
full-budget gate starves behind a stream of smaller ones. It was true in the
code: on 2026-10-31 one full presubmit and two lights held the four units, eight
gates waited (a `bazel clean --expunge` for 39 minutes) and the host
was at a load of 6.4 on 8 cores. `gate_stream.tla` says it: gate 1 weighs the
whole budget, and gate 2 is a stream of lights, each beginning again when it
has ended (`Again`: a new process, with no thread of the last one's wait
left). `StreamSpec` makes every step weakly fair, and admission and each unit
a gate waits on strongly fair: a lock that can be
taken again and again is taken, as a kernel that wakes its waiters does, so
that bad luck at a lock alone is not what starves the gate. Beside the stream
the gate before 2026-10-31 (`BugAdmitWhileWaiting`: it let go of admission and
waited on the lowest occupied unit) never ends: it scans, finds one unit, waits
for the other, and the light that begins again takes the one it found, or the
one it waited on, first
(`known_bug_gate_full_starved_test`: `EveryGateEnds` violated, 2,072 distinct
states). The gate as it is ends
(`gate_full_not_starved_test`, 2,640 distinct states; 3,084 with the wait on
the first unit, 1,524 with the inotify wait): it holds admission and the unit
it took, so the light queues behind it, and a unit it waits on is not taken
before it is.

**The wait on any release.** From 2026-10-31 to 2026-11-01 the waiting claim
blocked on the first unit it found occupied, and a unit released meanwhile
stood idle until that call returned (`BugWaitOnFirst`).
`MC_gate_wait_any.cfg` has three light gates on two units: two hold one unit
each, the third waits, and one of the two lets go while the other holds on.
With the wait on every occupied unit no unit stands idle
(`gate_wait_any_test`, `NoUnitIdleWhileClaimWaits`, `EveryGateEnds`; 176,000
distinct states), and with the wait on the first it does
(`known_bug_gate_wait_on_first_test`). What the order costs, and the
simulation and the samples of the host that measured the idle units, are in
`tools/agents/README.md`, "bazel_gate" ("What the order costs").

Times are one run each, in a Bazel test sandbox on the lane's host (8 cores,
KVM, other lanes running: the load average reached 41 on 2026-10-30, not
recorded per run), so they only show the order of size.

| Configuration | Test (tier) | Bounds | States | Time |
|---|---|---|---|---|
| `MC_gate.cfg` | `gate_test` (largest) | 4 units, gates of weight 2, 2 and 1; no signal, kill, server or failed flock; every property | 775,712 (352,112 with the wait on the first unit; 313,840 with the inotify wait; 320,080 before) | 6 min 31 s with 4 workers (2026-11-01) |
| `MC_gate_env.cfg` | `gate_env_test` (medium) | 3 units, two gates of weight 2; up to 2 signals each, SIGKILL, a server, a failed flock; every property but the load ones (`Timeouts <- Never`: SIGKILL breaks them, `limitation_gate_sigkill_overload_test`) | 200,556 (118,116; 83,492; 84,292) | 80 s with 2 workers (2026-11-01; timeout `moderate`; over the minute of the `small` tier, `docs/rules/style/test-tiers.md`) |
| `MC_gate_unmetered.cfg` | `gate_unmetered_test` (small) | 3 units, gates of weight 2 and 0; the same environment, 1 signal | 18,688 (unchanged) | 19 s (2026-11-01) |
| `MC_gate_nested.cfg` | `gate_nested_test` (small) | 2 units, a run of weight 2 that holds both, a nested gate of weight 1 under it, a gate of weight 1 (`P010`); no signal, kill, server or failed flock; every property, P1 included. Two runs of weight 2 on four units, a nested gate under each, were 168,236 states and 2 min (2026-10-30, load as above): too big for a cell in the gate set | 25,752 (13,632; 8,892; 10,076) | 26 s (2026-11-01) |
| `MC_gate_sequential.cfg` | `gate_sequential_test` (small) | shape 1a: 3 units, two gates of weight 2, each running two clients under its claim (`Steps`) | 7,876 (4,180; 3,260; 3,372) | 8 s (2026-11-01) |
| `MC_gate_wrapper.cfg` | `gate_wrapper_test` (small) | shape 1d: 4 units, a query (weight 0) and then a `bazel test` (weight 2) in turn (`Afters`), beside a gate of weight 2 | 15,936 (20,256) | 23 s (2026-11-01) |
| `MC_gate_nested_gated.cfg` | `gate_nested_gated_test` (small) | shape 1c: 4 units, a run of weight 1 whose program starts a gate of weight 2, beside a gate of weight 2 | 10,948 (21,800) | 21 s (2026-11-01) |
| `MC_gate_sandbox_bound.cfg` | `gate_sandbox_bound_test` (small) | shape 1e with the fix: 3 units, two gates of weight 2 that see the same slots | 4,452 (2,452; 1,996; 2,076) | 6 s (2026-11-01) |
| `MC_gate_stream.cfg` | `gate_full_not_starved_test` (small) | 2 units, a gate of weight 2 beside a stream of gates of weight 1 (gate 2 begins again each time it ends, `StreamSpec` of `gate_stream.tla`); no signal, kill, server or failed flock; every property, `EveryGateEnds` for the full gate included | 2,640 (3,084; 1,524) | 8 s (2026-11-01) |
| `MC_gate_nested_refused.cfg` | `gate_nested_refused_test` (small) | 2 units, a run of weight 1 whose client starts a gate (gate 2, `BugHoldThroughProgram`: the client holds its unit while it runs), beside a gate of weight 2 at the head of the line; `RefuseUnderClaim`: the nested gate is refused at once; every property, `EveryGateEnds` included, and the deadlock check | 2,888 (2,168) | 5 s (2026-11-01) |
| `MC_gate_wait_any.cfg` | `gate_wait_any_test` (medium) | 2 units, three gates of weight 1: two hold a unit each, the third waits, and one of the two lets go while the other holds on; no signal, kill, server or failed flock; every property, `NoUnitIdleWhileClaimWaits` and `EveryGateEnds` included | 176,000 (new) | 104 s with 2 workers (2026-11-01; timeout `moderate`) |

Three gates with the environment were too many for one run (weights 2, 1
and 1, 3 units, one signal each: 2,100,274 distinct states found and 538,639
on the queue after 9 min 40 s, 2026-10-26, when the run was stopped); two
cover every action, and the two runs without the environment (the nested
one too) cover three. The state counts of `gate_test`,
`gate_env_test` and `gate_unmetered_test` did not change with the load
variables (320,080, 84,292 and 18,688 before and after, and 168,236 for the
larger nested cell above): the new
variables add no behaviour to the code's shapes. Two gates with two clients
each (shape 1a) on the code's four units and a third gate was 425,344 states
(3 min 55 s, 2026-10-30); three units show the same step in 12 s
(2026-10-30).

The change from the inotify wait to the blocking flock (2026-11-01) moved the
counts of the cells where a gate waits: a waiter now holds the units it took,
and the scan that follows a wake is of the units it does not hold, so there are
more states between a wait and a claim (`gate_test` 313,840 to 352,112,
`gate_env_test` 83,492 to 118,116, `gate_nested_test` 8,892 to 13,632,
`gate_sequential_test` 3,260 to 4,180, `gate_sandbox_bound_test` 1,996 to
2,452, `gate_full_not_starved_test` 1,524 to 3,084). The cells where no gate
waits were unchanged by that change (`gate_unmetered_test` 18,688,
`gate_wrapper_test` 20,256, `gate_nested_gated_test` 21,800), and
`known_bug_gate_full_starved_test` kept its 2,492 states. These are the counts
of that day; the next paragraph gives the counts since.

The wait on every occupied unit (2026-11-01) moved them again. A waiting gate
has a thread per unit it does not hold, and the threads lock in any order and
apart from the gate's take, so the cells where a gate waits on several units
grew (`gate_test` 352,112 to 1,469,152 states, `gate_env_test` 118,116 to
270,620, `MC_gate_wait_any.cfg` 188,840 with the wait on the first unit to
307,160). What the scan noted and no step reads again (`idx` and `occ` once
the gate waits, all of `idx`, `got`, `occ` and `tgt` once its claim is whole)
is now reset, so that two states that differ only there are one: that took
them to the counts above (775,712, 200,556 and 176,000), and the cells where
no gate waits on two units below their counts before
(`gate_wrapper_test` 15,936, `gate_nested_gated_test` 10,948,
`known_bug_gate_full_starved_test` 2,072). The threads that lost are not
what costs: with `ThreadLock` taken only while the gate waits (no thread that
lost ever locking), the counts were the same (270,620 for `gate_env_test`,
307,160 for the new cell, before the reset).

Coverage (`-coverage 1`, measured before 2026-11-01): every action fires in
the configurations together except `ReleasePartial`, `WakeLock` and
`WakeUnlock`, which belong to the gate before 2026-10-31
(`BugAdmitWhileWaiting`: only the known-bug cells take them). Since
2026-11-01 `BlockAcquire` belongs to the gate before that day
(`BugWaitOnFirst`, `known_bug_gate_wait_on_first_test`), and the unit tests'
traces take `ThreadLock`, `ThreadTake` and `ThreadDrop` (`trace_gate_test`,
which checks that every trace action is taken). `NextClient` and `Timeout`
(F309) are taken by the cells that show them: `gate_sequential_test` and the
limit of the signal between two clients, and the overload bugs below.
`Refuse` is taken by `gate_nested_refused_test`.

### Today's invocations (F309)

What nests or repeats in the code as it is on 2026-10-30, each as the shape
the model takes. The weights are what `bazel_gate.weight` gives
(`UNMETERED`: `query`, `cquery`, `aquery`, `info`, `shutdown`, `version`,
`help`, `license`, `clean`, `dump`, `canonicalize-flags`, `mod`, `fetch` and
`vendor` are 0; `build` is 1; `test`, `run` and `coverage` are 1 for
`//tools/agents` targets and for a tools selection with no guest test, else
`FULL` = 2; anything else, `mobile-install` for one, is 2). A cost is the
work: four CPUs of `user.bazelrc` (`jobs=4`, `cpu=4`) are two units.

| Shape | In the code | In the model | Cell |
|---|---|---|---|
| 1a F277's pre-merge recording | step-F277, not main: ONE gate invocation, `bazel test --config=presubmit //...` (`FULL`: 2), then in the same `with reserve(...)` the coverage step's clients (`bazel build //tools:test_graph`, `bazel info bazel-bin`, `bazel coverage`) through `diff_coverage` and `spawn`, capped by the same units: sequential, the same supervisor, ONE claim held across all of them (a comment says so: "the coverage step runs Bazel as heavily as the run did"). Main has no second client | one gate of weight 2 with `Steps` 2 (the third and later are the same step) | `gate_sequential_test`; the signal between clients: `limitation_gate_sequential_signal_test` |
| 1b `merge_lane --check`, `bazel run //tools/agents:merge_lane` | a `run` of weight 1 (`//tools/agents`) whose program calls no Bazel: the test graph is built by Bazel before the tool starts (`merge_lane.py`, `TestGraph`) | a gate of weight 1 with no nested gate: a build | `gate_test` (weights 2, 2, 1) |
| 1c a program's `bazel test` inside `bazel run` (`test_first_tool`'s, deleted 2026-12-14) | a `run` of weight 1 (`//tools`, no guest test: `tools_have_guests` false) whose program runs `bazel test` as `bazel` from the PATH (`test_first.cc`, `Test`), which is bazelisk, not the gate: an ungated client of cost 2. With the gate in front of it, a nested gate of weight 2 | main: a gate of weight 0 and cost 2 under a run of weight 1 (`Parents`), the claim of the run let go before its program (F237d); with the gate: a nested gate of weight 2 | ungated: `limitation_gate_test_first_nested_ungated_test`; gated: `gate_nested_gated_test`, and `gate_nested_test` for a run of weight 2 whose nested gate has a unit to claim |
| 1d the large tier, `ci_test_driver` | several plain `bazel` clients one after another (`cquery` per size, then `bazel test`), none through the gate: nothing in the script or the PATH sends them there, and `bash_guard` sees the script's command line, not what it runs | ungated: weight 0 and cost 2 (`known_bugs/gate_unmetered_heavy.cfg`); gated, as one wrapper's invocations in turn with no claim held between (`Afters`): a query (0), then a test (2) | `known_bug_gate_unmetered_heavy_test`; `gate_wrapper_test` |
| 1e nested Bazel in a lane (F207, to come) | a client in the lane's sandbox (bwrap, `/tmp` a tmpfs): `LOCK_DIRECTORY` is a path, so the sandbox's `/tmp/opencode/dcfs-bazel-slots` is not the host's, and the gate there is a gate over files of its own | `Domains`: the sandbox's gate is in another directory, with a budget of its own; the fix is to bind the host's directory read-write into the lane (one directory) | `known_bug_gate_sandbox_bypass_test`; `gate_sandbox_bound_test` |
| a gate started under a held claim | no gate does it today: the tools that run Bazel through the gate do it from the program of a `bazel run`, which holds no claim, or from the shell (`Grep` of `tools/`, `.github/`, 2026-11-01); the clients under a claim are Bazel's and the coverage step's, whose program (`//tools/diff_coverage:check`) runs only git. A waiter holds admission, so such a gate would queue behind the claim at the head of the line, which waits for the very units its parent's client holds: the deadlock of the cell below, not only when units run short | `BugHoldThroughProgram` for the client that keeps its units while it starts a gate; the code refuses it (`RefuseUnderClaim`: the marker `DCFS_GATE_CLAIM`) | `known_bug_gate_nested_under_claim_test` (deadlock), `gate_nested_refused_test` (ends) |
| the parent that holds its units (main's `bazel run`) | main holds the units of a run through its program, so a program that runs Bazel through the gate again claims while its parent holds: F200, F237 | `BugHoldThroughProgram`; with Bazel's output-base lock too (`BugRunHoldsOutputBase`: the nested client of the same workspace cannot finish while the run's client holds it, which F237's check found Bazel 9.2.0 does not do after the build) | `known_bug_gate_hold_through_program_test`, `known_bug_gate_run_holds_output_base_test` |

The verdicts (all with the code's units unless a cell says otherwise; P1:
`AdmittedWithinCapacity`, `LoadWithinCapacity` and `NoOverloadTimeout`; P2:
`EveryGateEnds` under `FairSpec`; P3: TLC's deadlock check; distinct states
from TLC, 2026-10-30):

| Shape | P1 | P2 | P3 |
|---|---|---|---|
| flat: gates of weight 2, 2, 1 (1b) | holds (352,112) | holds | no deadlock |
| 1a one claim across two clients, two gates, 3 units | holds (4,180) | holds | no deadlock |
| 1a, a signal between two clients | holds for the claims; `NoSignalDroppedBeforeNextClient` is violated (59) | n/a: the search stops at the violation | n/a |
| 1c with the gate in front, a run of weight 1 and its nested gate of weight 2 beside a gate of weight 2 | holds (21,800) | holds | no deadlock |
| 1c, a run of weight 2 on two units, a nested gate of weight 1 and a gate of weight 1 (F237d: the run lets go of its units) | holds (13,632; 8,892 with the inotify wait; 168,236 for two runs of weight 2 on four units with a nested gate each, 2026-10-30) | holds | no deadlock |
| 1c, main: the run keeps its units through its program | holds up to the deadlock | not checked: the search stops at the deadlock, where the nested gates wait for ever (`BugHoldThroughProgram`; no cell checks `EveryGateEnds` here) | **deadlock** (`known_bug_gate_hold_through_program_test`, 2 units, a run of weight 2 and its nested gate of weight 1) |
| 1c as it is: the nested `bazel test` is no gate (weight 0, cost 2) beside a gate of weight 2 on 3 units | **violated**: `NoOverloadTimeout` (4,373): work 4 on 3 units | not checked | not checked |
| 1d with the gate: a query, then a test in turn, beside a gate of weight 2 | holds (20,256) | holds | no deadlock |
| 1d as it is, the unmetered heavy client | **violated**: `NoOverloadTimeout` (502): a gate of weight 0 and cost 2 beside a gate of weight 2 on 3 units; `LoadWithinCapacity` alone is violated too (394) | not checked | not checked |
| 1e, the sandbox sees the slots (bound), 3 units | holds (2,452) | holds | no deadlock |
| 1e, the sandbox sees slots of its own | **violated**: `NoOverloadTimeout` (785): each gate of weight 2 claims two units of its own budget of 3, so 4 units of work on 3 | not checked | not checked |
| the code's old switch (`DCFS_BAZEL_GATE` unset; deleted in F214) | **violated**: `NoOverloadTimeout` (286): every client runs with no claim, two of weight 2 on 3 units | not checked | not checked |
| a killed gate (SIGKILL), 3 units | **violated**: `NoOverloadTimeout` (2,575): the client of the dead gate runs on while the next gate is admitted | not checked | not checked |
| output-base lock held by a run's client, weights 1 and 1 on 4 units | holds up to the deadlock | not checked: the search stops at the deadlock | **deadlock** (131 states) |
| a gate started under a held claim, weights 1, 1 and 2 on 2 units, no refusal | holds up to the deadlock | not checked | **deadlock** (`known_bug_gate_nested_under_claim_test`, 1,000 states) |
| the same with the refusal (`RefuseUnderClaim`, the code) | holds (2,168) | holds | no deadlock (`gate_nested_refused_test`) |

The number in brackets is TLC's distinct states: the total for a cell that
holds, the states found when it stopped for a violation. The cells for P2 and
P3 of a violated P1 are not run: the search stops at the first violation.

The counterexamples in words. **1c, main**: two runs of weight 2 take the four
units and start their programs; each program runs a gate of weight 1, which
scans, finds every unit occupied, lets go of admission and blocks on `unit-0`;
each run's client waits for its program, which waits for the nested gate,
which waits for a unit only the other run's end would free. It was recorded
for real (`gate_recorded_real_deadlock_main.jsonl`, below): nothing moved for
34 s (2026-10-30, the lane's host), until a `timeout` ended the first run.
F237d's gate lets go of the units
between the build and the program, so the nested gates claim at once
(`gate_recorded_real_overlap_f237d.jsonl`). **1c as it is**: the run of
weight 1 builds, lets go (F237d), its program starts `bazel test` with no claim,
a gate of weight 2 claims two units and starts: work 4 on 3 units, a client
times out (a false red). With the nested call through the gate, the nested
gate would wait for a unit. **1e**: the host's gate admits one gate of weight
2; the lane's gate, in a `/tmp` of its own, finds all of its own units free and
admits another: two budgets, and the work exceeds the host's. **Disabled**: the
switch off (`DCFS_BAZEL_GATE` unset), `os.execvp` started each client with no
claim and no cap, so any number ran together: this was the model's case for
deleting the switch, which F214 ("no escape hatch") did. The code has no
switch now (`NoSwitchTest` in `bazel_gate_test.py`); the cell stays as the
record of what it was. **SIGKILL**: the gate dies, the
kernel lets go of its claim, the client runs on, the next gate is admitted
(the `bazel_gate` README's SIGKILL tradeoff; it shows as load).

### Known bugs and limits

Each known bug is a `Bug*` constant that puts back a gate the properties
must catch, with a test that passes only if TLC reports the expected
violation (small tier, seconds each).

| Variant | Bug | Expected | The counterexample |
|---|---|---|---|
| `gate_nested_under_claim` | not the code (it refuses, `RefuseUnderClaim`): a gate started by a client that holds a claim (`BugHoldThroughProgram`: the client keeps its units) while another claim is at the head of the line; the waiter keeps admission | deadlock | on two units gate 1 (a run of weight 1) holds one, gate 3 (weight 2) takes the other and blocks on gate 1's unit with admission held, gate 2 (started by gate 1's client) waits for admission, and gate 1's client waits for gate 2; a unit is free all the time (1,000 states) |
| `gate_admit_while_waiting` | the gate before 2026-10-31 (`BugAdmitWhileWaiting`): a claim that did not fit let go of admission and blocked on the lowest occupied unit | `WaiterHoldsAdmission` | the waiting gate holds no admission, so a gate that comes later is admitted, and takes the free unit, before it |
| `gate_full_starved` | the same, beside a stream of lights (`gate_stream.tla`) | `EveryGateEnds` (under `StreamSpec`) | the full gate scans, finds one unit, waits for the other; the light that begins again takes the one it found, or the one it waited on, first, for ever (2,072 distinct states; 2,492 before the wait on every occupied unit). The incident of 2026-10-31 |
| `gate_wait_on_first` | the gate from 2026-10-31 to 2026-11-01 (`BugWaitOnFirst`): a claim that did not fit kept admission and what it took, and blocked in flock on the first unit it found occupied | `NoUnitIdleWhileClaimWaits` | in the cell of `MC_gate_wait_any.cfg`, gate 3 waits on unit 0, which gate 1 holds; gate 2 lets go of unit 1, which is free with nobody waiting on it until gate 1 ends |
| `gate_partial_across_wait` | not the code: a claim that does not fit lets go of admission but keeps the units it took while it waits (the gate as it is keeps admission too) | deadlock; `PartialClaimHoldsAdmission` (premise) | two gates of weight 2 on 2 units take one each and wait for the other's (1,358 states) |
| `gate_inherit_fds` | not the code: the gate's first design; the client has the lock descriptors (exec, or `Popen` without `close_fds`) and the server it starts keeps them (`ExecuteDaemon` does not close what it inherited) | `NoLeakedUnit` | the gate returns, the server holds the unit, and the next gate never gets it |
| `gate_no_admission` | not the code: no admission lock | `EveryGateEnds` | on 2 units two gates of weight 2 take one each and block in flock on the unit the other holds, each keeping its own: stuck (the cell has the deadlock check off, so the property is what fails; 566 states). It is why a partial claim crosses a wait only under admission |
| `gate_shared_lock` | not the code: `LOCK_SH` for `LOCK_EX` | `UnitsExclusive` | two gates hold one unit |
| `gate_cancel_while_launching` | not the code: a signal while the client starts raises instead of waiting in `pending` | `ClientRunsUnderClaim` | `Popen` returned, `child` is not bound, the exception closes the claim, and the client runs without one |
| `gate_drop_signal_while_launching` | not the code: such a signal is dropped | `NoSignalLostWhileClientRuns` | the client never gets the SIGINT its gate was sent |
| `gate_accept_short_claim` | not the code: a scan that did not reach the weight starts the client | `ClaimIsWhole` | a gate of weight 2 runs its client with one unit |
| `gate_pending_not_sent` | not the code: the queued signals are never sent | `QueuedSignalsSent` | the signal is queued and never reaches the client |
| `gate_hold_through_program` | the gate before F237d: a run kept its units while its program ran (`BugHoldThroughProgram`) | deadlock | on two units a run of weight 2 holds both, and its nested gate (weight 1) waits for a unit that only the run's end would free, which waits for the nested gate (on four units two runs of weight 2 do it to each other: `real_deadlock_main`) |
| `gate_unmetered_heavy` | not the code: a heavy invocation the gate does not price (weight 0, cost 2: a nested `bazel test`, `ci_test_driver`'s) | `NoOverloadTimeout` | with a gate of weight 2 on 3 units the host runs 4 units of work and the client times out |
| `gate_sandbox_bypass` | not the code: a gate in a sandbox with a `/tmp` of its own (`Domains`) | `NoOverloadTimeout` | two budgets: both gates of weight 2 are admitted on 3 units; the fix, the host's directory bound into the lane, is `gate_sandbox_bound_test` |
| `gate_disabled` | not the code since F214, which deleted the switch (`DCFS_BAZEL_GATE` unset, `BugDisabled`): the client started with no claim | `NoOverloadTimeout` | two invocations of weight 2 run together on 3 units; the model's case for deleting the switch (F214) |
| `gate_run_holds_output_base` | F200's lock (`BugRunHoldsOutputBase` with `BugHoldThroughProgram`): the run's client, which is its program, holds Bazel's output-base lock | deadlock | weights 1 and 1 on four units: the nested client never finishes and its parent waits for it, with units to spare |

The premises, each a property alone on a bug that breaks it (small tests):

| Test | Configuration | Property | Bites because |
|---|---|---|---|
| `premise_gate_partial_claim_holds_admission_test` | `known_bugs/premise_gate_partial_claim_holds_admission.cfg` | `PartialClaimHoldsAdmission` | on `gate_partial_across_wait` the waiting gate holds the units it took with admission let go (388 states) |
| `premise_gate_claim_released_on_death_test` | `known_bugs/premise_gate_claim_released_on_death.cfg` | `ClaimReleasedOnDeath` | on `gate_inherit_fds` with SIGKILL the client keeps the dead gate's units |
| `premise_gate_every_gate_ends_test` | `known_bugs/premise_gate_every_gate_ends.cfg` | `EveryGateEnds` (under `FairSpec`) | on `gate_inherit_fds` a server that never exits keeps a unit, and a gate waits for it for ever |
| `premise_gate_load_within_capacity_test` | `known_bugs/premise_gate_load_within_capacity.cfg` | `LoadWithinCapacity` | on `gate_unmetered_heavy` the work is 4 units on 3, before any timeout |
| `premise_gate_admitted_within_capacity_test` | `known_bugs/premise_gate_admitted_within_capacity.cfg` | `AdmittedWithinCapacity` | on `gate_shared_lock` two gates hold the same units, so the units held exceed the budget |

The deadlock is the one the model is checked for: `known_bug_gate_partial_across_wait_test`
sets `expect_deadlock`: TLC's "Deadlock reached" with exit status 11, which
`tlc_test`'s runner accepts only there (an expected violation needs 12 or 13).

What the model shows is a limit, kept as a test that expects the violation
(`limitations/`):

- `limitation_gate_sigkill_unclaimed_client_test`: SIGKILL of the gate lets
  go of its claim while its client runs (`ClientAlwaysClaimed`, which
  `ClientRunsUnderClaim` weakens for a killed gate). This is the SIGKILL
  tradeoff of the `bazel_gate` README: `PR_SET_PDEATHSIG` cannot cover the
  client's descendants.
- `limitation_gate_sigkill_overload_test`: the same as load: the client of a
  killed gate runs on, the next gate is admitted, and `NoOverloadTimeout` is
  violated (4 units of work on 3).
- `limitation_gate_test_first_nested_ungated_test`: a program's
  `bazel test` run as `bazel`, not through the gate (`test_first_tool`'s
  was, until its deletion on 2026-12-14; no program of the tree is today);
  since F237d lets go of the run's units before its program, nothing at all
  covers its four CPUs.
  Fix: a gate in front of it (an executable named `bazel` the gate's wrapper
  puts first on the PATH of the program, or `test_first.cc` running the
  gate), which is a decision for the plan, not the model.
- `limitation_gate_sequential_signal_test`: the model of the supervisor of
  step-F277's pre-merge command, which starts the coverage clients under the
  claim after the first has exited. `child` still names the exited first
  client, so a signal that reaches the gate between two clients (while
  `run.finish` and the test graph run) is `swallowed` and the next client
  starts as if it had not come: `NoSignalDroppedBeforeNextClient` is
  violated. The code no longer does that (F311: `forward` raises
  `AdmissionCancelled` there, `more`; `GateCoverageTest` in
  `premerge_test.py`); the model has no cancel at `reaped` yet, so this cell
  is of the code before F311 (the F309 follow-up, which also gives the trace
  spec those cancels). The same holds for a run's program as the next
  client: a signal in the few instructions after the build's wait returned
  is lost, which `bazel_gate_test` pins (`T_SigSwallowed`).

What is left out:

- The classification query before the handlers are installed
  (`tools_have_guests`): a signal there ends the gate with no claim.
- The weights (`weight`, `client_args`): the model takes each gate's weight
  as given; `reserve` refuses a weight outside 0 to `UNITS` before any lock.
- One kind of signal. The four handled signals take the same path; SIGPIPE,
  SIGUSR1 and others kill the gate by default and are SIGKILL here.
- The client's behaviour on a forwarded signal (Bazel's own).
- Fairness among the callers that wait for admission: `StreamSpec` assumes
  strong fairness for admission (above), which flock(2) does not promise.
- A run without nested gates: it is a build here, since its program holds
  no unit and starts no gate, so the two phases change nothing for the others.
- `os.execvp` when the gate was switched off: no claim (`BugDisabled`, a
  model of the switch F214 deleted; the code has no such path now).
- Output-base lock waits, except `BugRunHoldsOutputBase`: Bazel's lock is per
  output base, held by every running command of a workspace (a second command
  of the same lane waits for the first, outside the gate), which the model
  does not have; the gate's claims of two lanes do not wait on each other's
  locks.
- Memory and the servers: a Bazel server stays up after its client, with its
  heap; the load is units of CPU work, not RAM, disk or the number of
  servers.
- The real load is cores, not weights: `Costs` are the weights the gate
  would give a command right (two CPUs a unit), not a measurement; a
  `cquery` of `//...` is weight 0 and not free.
- The weights of a nested invocation inside a script the gate does not see
  (it prices an argv, not what a program runs).
- The third and later clients of a supervisor (`Steps` 2 stands for them).

### Trace validation of the gate

`GateTrace.tla` validates a recorded run of `tools/agents/bazel_gate.py`
against `gate.tla`, as `LifetimeTrace.tla` does a nodeid's. When
`DCFS_BAZEL_GATE_TRACE` names a file, the gate appends one JSON line per
step (`trace` in `bazel_gate.py`: one `O_APPEND` write per line, nothing
without the variable). A line has the gate (`s`: the process id and a count)
and the event (`ev`); the gates of a trace are the model's gates, in the
order they first appear, and a gate's weight is its `begin` line's. A gate
that another's program started has `parent` on its `begin` line (the
parent's `s`, which the parent put in `DCFS_BAZEL_GATE_TRACE_PARENT` for what it
starts): the model's `Parents`. A gate with a `program_exited` line is a
run (`TraceIsRun` overrides `IsRun`).

```sh
bazel test //formal:trace_gate_test       # every unit test of the gate, traced
bazel test //formal:trace_gate_hold_across_wait_test \
           //formal:trace_gate_partial_across_wait_test \
           //formal:trace_gate_inherit_fds_test \
           //formal:trace_gate_drop_signal_while_launching_test \
           //formal:trace_gate_recorded_hold_through_program_test
```

`trace_gate_test` runs `//tools/agents:bazel_gate_test` with
`DCFS_BAZEL_GATE_TRACE_DIR` set (each test then traces to its own file) and
runs TLC on each file with `GateTrace.cfg`, every invariant of the model
included. The order of the lines has to be the order of the locks, so the
gate writes a line right after it took a lock and right before it lets one
go (`traced_flock`, the `released` line before the descriptors close, the
signal line before `forward` raises), and a test that sends SIGKILL writes
the `killed` line first, while the victim is blocked. Two gates that
become runnable at the same instant (a release that wakes a waiter while
another gate scans) could write their lines in the other order; no test
does that.

For hang diagnosis, `tools/gate_trace_validate_main.cc:RunTest` streams
the unit test's output with verbose test names rather than collecting it
until exit. `Validate` names each nonempty trace and its event count before
starting TLC. Thus a harness timeout can identify the active unit test or
trace without a polling timer or a longer hang guard. The FIFO-synchronized
`tools/gate_trace_validate_progress_test.py:ProgressTest` checks that these
diagnostics exist while the child is still blocked, not merely after it ends.

| Line | Written | Model action (`GateTrace.tla`) |
|---|---|---|
| `refused` (`holder`, `parent`) | `main`, first: the marker of a held claim names a live process | `T_Refused` (`Refuse`; the line has the `parent` of the client's environment, since a refused gate writes no `begin`) |
| `install` | `main`, after the handlers | `T_Install` |
| `begin` (`w`, `parent`, `marker`) | `reserve`, on entry | `T_Begin` (`Begin`: the weight; 0 yields at once; `marker` is `stale` or `malformed` when `DCFS_GATE_CLAIM` was set and named no holder: no model action, the gate went on) |
| `flock` `op`:`ex`, `f`:`admission` | after the blocking flock returned | `T_LockAdmission` |
| `flock` `op`:`nb`, `f`:`unit-N`, `ok` | after each scan flock | `T_TryUnit` (the unit tried is the scan's next that the gate does not hold; `ok` is whether it was locked) |
| `flock` `op`:`un`, `f`:`admission` | before the unlock | `T_Unadmit` |
| `wait` (`fs`) | `claim`, after a scan that did not reach the weight, before the threads that wait on the units it found occupied (`fs`) start | `T_GoWait` (`GoWait`: the gate keeps what it took and admission; `fs` is the units it found occupied; the gate before 2026-11-01 wrote one unit, `f`, which this rejects) |
| `flock` `op`:`ex`, `f`:`unit-N` | a thread of the wait, after its blocking flock returned | `T_ThreadLock` (`ThreadLock`: the unit is free and the thread's; its gate may wait no more) |
| `take` (`f`) | `claim`, once it took the file of a thread that got its unit | `T_ThreadTake` (`ThreadTake`: the unit is the claim's) |
| `flock` `op`:`un`, `f`:`unit-N` | a thread of the wait, or the claim for a thread's lock it did not take, before the unlock | `T_ThreadDrop` (`ThreadDrop`: the gate waits no more; no other unlock of a unit is written, the claim's units going with the close of their files) |
| `flock_failed` | a flock raised `OSError` | `T_FlockFail` |
| `launching` | `main`, after `launching = True` | `T_Launch` |
| `spawned` | `main`, first in the `with` of `Popen` | `T_Spawn` (`Spawn` and `Bind`) |
| `launch_failed` | `Popen` or `client_args` raised | `T_LaunchFails` |
| `reaped` (`status`) | after `child.wait()` | `T_Reaped` (the client's exit, `ClientExit`, if nothing showed it yet) |
| `released` | `reserve`, before its descriptors close, on any exit from the body | `T_Released` (`Released`, or `ReturnClaim` at `claimed`, or a run's `ReleaseForProgram`: the next line says whether the program ran) |
| `program_exited` (`status`) | `main`, after the program's `wait` | `T_ProgramExits` |
| `exit` (`status`) | `main`, on its return | `T_Exit` |
| `signal` `where`:`cancel` | `forward`, before it raises | `T_SigCancel` (`SigCancel`, `SigCancelClaimed` or `SigUnwinding`, by where the gate is) |
| `signal` `where`:`queued` | `forward`, `launching` set, no `child` | `T_SigQueue` (`SigQueue`; for a run whose build succeeded, at `reaped` and `program`, where the model has no binding of the program: only counted) |
| `signal` `where`:`forwarded` | `forward`, after `send_signal`, the client not yet exited | `T_SigForwarded` (`SigChild`; at `launching`, with `child` bound before the `spawned` line came, `Spawn`, `Bind` and `SigChild` in one step; the client may have exited without `wait` returning) |
| `signal` `where`:`swallowed` | the same, `child.returncode` set | `T_SigSwallowed` (`SigChild` at `reaped` or `released`; at `running` the client's exit is the hidden step; at `program` the program's exit is: the signal is lost) |
| `killed` | the test, before `kill()` | `T_Kill` |
| `server_started`, `server_exited` | the fake client and the server it forks, in `test_daemon_outliving_client_does_not_retain_units` | `T_ServerStart`, `T_ServerExit` |

`trace_tests/gate_actions.txt` maps every action of `gate.tla` to its trace
action or says why it has no event, and `tools/gate_trace_validate.cc` fails when
an action of `gate.tla` or a `T_` action is not in it, or when no test's
trace takes a `T_` action the file names (so that an action cannot be added
to the model without a test that reaches it). The actions with no event of
their own:

- `ClientExit`: the client's exit is seen at `child.wait()`, or by a signal
  that finds the client gone, not before; `T_Reaped` and `T_SigSwallowed`
  do it.
- `Bind`: with `Spawn`, one line (`T_Spawn`); the gate cannot write a line
  between `Popen`'s return and the binding of `child`.
- `ReleasePartial`, `WakeLock` and `WakeUnlock`: the gate before 2026-10-31
  (`BugAdmitWhileWaiting`); the code has no such step.
- `BlockAcquire`: the gate from 2026-10-31 to 2026-11-01 (`BugWaitOnFirst`);
  the code waits on each unit it found occupied.

What stays model-only: the `Bug*` variants, what a server does with
descriptors (the client has none, so the lines `server_started` and
`server_exited` only show that the units are free while the server runs), and
F309's `NextClient` (no line: step-F277's coverage clients write none, and
main's gate runs one client), `Timeout` (the host's load, which no gate sees),
`Costs`, `Steps`, `Afters` and `Domains` (the trace's gates all see one
directory; their cost is their weight).

The known-bug traces. The same recorded traces checked against a model with
a bug must be rejected, at the line or invariant named (`--cfg`,
`trace_tests/gate_<bug>.cfg`):

| Test | Trace, model | Rejected at |
|---|---|---|
| `trace_gate_hold_across_wait_test` | `test_third_full_invocation_waits_and_exit_releases`, `BugAdmitWhileWaiting` | the `wait` line of the gate that cannot claim and waits holding admission and the units it took (the model's gate lets go of admission and holds nothing to wait: the hold across the wait is the code's, and the trace test sees it) |
| `trace_gate_partial_across_wait_test` | `test_sigkill_of_a_blocked_waiter_frees_its_claims`, `BugPartialAcrossWait` | the `wait` line (the model's gate lets go of admission before it waits, keeping the units) |
| `trace_gate_inherit_fds_test` | `test_daemon_outliving_client_does_not_retain_units`, `BugInheritFds` | `NoLeakedUnit`, after the gate released: the server holds the unit |
| `trace_gate_recorded_hold_through_program_test` | the recorded nested run (`gate_recorded_nested_run.jsonl`), `BugHoldThroughProgram` | the parent's `reaped` line: its client exits before the nested gate ended (the model's client is the program) |
| `trace_gate_drop_signal_while_launching_test` | `test_signal_while_the_client_starts_is_queued_for_it`, `BugDropSignalWhileLaunching` | `NoSignalLostWhileClientRuns`, at the `spawned` line |

The gaps. The tests drive the gate with fake Bazel clients, not Bazel, so a
real server's descriptors are the `server_started` lines' and not a real
`ExecuteDaemon`'s. A signal from the end of a run's build to the binding of
its program is queued (`pending`, a `queued` line at `reaped` or `program`),
except in the few instructions after `child.wait()` returned, where it is
`swallowed` as after any client; `T_SigQueue` only counts it, because the
model has no step for the program's binding. A program that fails to start
writes no `program_exited` line.
`BugCancelWhileLaunching` is not rejected by a trace: its window (between
`Popen`'s return and the binding of `child`) has no line. A signal that lands
between a step and its line (a few instructions) writes its line first; the
trace spec accepts that only where the model has the state (`T_SigForwarded`
before `spawned`, `T_SigSwallowed` before `reaped`). The classification query
and an invalid weight are not traced (see the model's "left out").

### Real traces of the gate

The unit tests drive the gate with fake Bazel clients. F309 recorded runs of
`bazel_gate.py` with the real Bazel (9.2.0, the lane's server) in the lane and
checked them against the model. Not all came from the code of this branch
(`origin/main`): `real_info`, `real_concurrent`, `real_nested_main` and
`real_deadlock_main` were recorded from `main`'s gate (no `parent` field, no
`released` line before a program, and for the last two a waiter that let go of
admission: the gate before 2026-10-31); `real_nested_f237d`, `real_nested_failed`
and `real_overlap_f237d` from the gate of branch `step-F237d` (the Gate
column below), which this branch does not contain; `real_flock_wait` from the
gate of 2026-10-31 to 2026-11-01, which waited on the first unit it found
occupied. So `trace_gate_test` on
`main` validates static files, three of them written by code `main` does not
have yet; it does not run that code. It copies the
`testdata/gate_recorded_real_*.jsonl` files into the directory of the unit
tests' traces (`testdata/gate_run_with_recorded_traces.py`, the test it runs
instead of `//tools/agents:bazel_gate_test`, which it then runs), so that the
check of the model's actions stays whole. Each gate's process id was replaced
by a name (`g1.1`, ...), in the order the gates first appear; nothing else was
changed. To record one:

```sh
DCFS_BAZEL_GATE_TRACE=/tmp/x.jsonl \
    python3 -I tools/agents/bazel_gate.py bazel info workspace
```

The runs are light (`info`, `canonicalize-flags` (`bazel help canonicalize-flags`,
Bazel 9.2.0: "canonicalizes a list of bazel options", the flags after `--`; a
command `weight` does not know, so full weight, and no build), a build of one
`py_library`, and a `sh_binary` in a scratch package at the workspace root,
removed afterwards, that sleeps and runs a gate: `bazel run //scratch:n`, with
`DCFS_BAZEL_GATE_TRACE` and `NESTED_GATE` in the environment), never more than
four at once. `real_flock_wait` was recorded with the gate over a slots
directory of its own (a `python3 -I` script that calls
`bazel_gate.main(argv, directory)`, as the tests do), because the model has the
gates of the trace only: on the host's directory the units other lanes hold
show as occupied for no gate of the trace. The runs are three
`bazel print_action` of one source file (`weight` does not know it, so full
weight; it builds, finds no extra action to print and exits 1, as the trace
says) and a `bazel info`, started together; the lane's Bazel server runs one
command at a time, so the claims overlap.

| Trace | The run | Gate | Shows |
|---|---|---|---|
| `real_info` | `bazel info workspace` | main | one unmetered gate (weight 0), no claim |
| `real_concurrent` | four at once: three `bazel canonicalize-flags` (then an unknown command, so weight 2; it is free now) and a `bazel info` | main, before 2026-10-31 | two admitted, the third finds every unit occupied, lets go of admission and blocks on `unit-0` until a holder ends, then claims (the waiter's flock, the wake). Rejected by the model, at that unlock of admission (`trace_gate_real_concurrent_before_the_fair_wait_test`) |
| `real_flock_wait` | four at once through the gate over a directory of its own: three `bazel print_action` (weight 2) and a `bazel info` (2026-11-01) | 2026-10-31 to 2026-11-01 (rejected since: `trace_gate_real_flock_wait_before_the_wait_on_any_test`, at its `wait` line, which names one unit) | the first takes `unit-0` and `unit-1`, the second `unit-2` and `unit-3`; the third finds every unit occupied, writes `wait` on `unit-0`, keeps admission and blocks in flock; the first ends, the third's flock returns (`flock` `ex` on `unit-0`), it scans, takes `unit-1`, lets go of admission and claims. Valid then (the model's `GoWait` and `BlockAcquire`, now `BugWaitOnFirst`); rejected by the gate that lets go of admission to wait (`trace_gate_real_admit_while_waiting_test`, at the `wait` line) |
| `real_nested_main` | `bazel run //scratch:n`, whose program runs a nested gate for a build | main | the run (weight 2) holds its units through the program (its `reaped` line is after the nested gate's `exit`), the nested build claims one more; main writes no `parent`, so the model sees two gates |
| `real_nested_f237d` | the same | step-F237d | the run's `released` line comes before the nested gate's `begin` (with `parent`), and `program_exited` after the nested `exit` |
| `real_nested_failed` | the same, the program starting the nested gate in the runfiles directory | step-F237d | the nested `bazel build` fails in 0 s with status 2 ("bazel should not be called from a bazel output directory": a program that calls Bazel must `cd` to `BUILD_WORKSPACE_DIRECTORY`, as `test_first_tool`'s `--workspace` does) |
| `real_deadlock_main` | two overlapping `bazel run //scratch:n` (weight 2 each), each program waiting 6 s before its nested gate; `timeout 40` | main, before 2026-10-31 (rejected since, like `real_concurrent`: `trace_gate_real_deadlock_main_before_the_fair_wait_test`) | the deadlock of the table above for real: both nested gates blocked on `unit-0` for 34 s, until the `timeout`'s SIGTERM reached the first run (`signal` `forwarded`, `cancel`, status 143) |
| `real_overlap_f237d` | the same | step-F237d | no wait: both runs let go of their units after the build, both nested gates scan with a free unit |

Five are valid (`trace_gate_test`, 2026-11-01: 46 valid with the unit tests'
41, 0 invalid, 0 TLC errors); the two with a waiter of the gate before
2026-10-31 are not, and are rejected on purpose, nor is `real_flock_wait`, the
real-Bazel trace of the wait on the first unit, whose `wait` line names one
unit. No real-Bazel trace of the wait on every unit was recorded: the unit
tests' traces take its steps. Two tests show the traces bite
(`trace_gate_real_admit_while_waiting_test`: the waiter of `real_flock_wait` is
rejected by the gate that lets go of admission to wait, at its `wait` line;
`trace_gate_real_hold_through_program_test`: `real_nested_f237d` is rejected by
the gate that keeps its units through the program, at the parent's `reaped`
line).

What the real traces do not cover. Shape 1a (step-F277's second client): its
run is `bazel test --config=presubmit //...`, not a light run, and the
coverage clients write no trace line. A real kill, a real server and a real
signal beyond the `timeout`'s. The sandbox of shape 1e: there is no
sandboxed Bazel yet (F207).

## The merge gate model

`mergegate.tla` models the broken-main rule that `tools/agents/merge_lane.py`
enforces (`docs/rules/process/broken-main-blocks-merges.md`; the tool's
section of `tools/agents/README.md`): a red test on `main` blocks every merge
that can change its outcome, and no other.

**What is in it.** A step `s` merges. `Affects[s]` is the tests Bazel's rdeps
reach from its files, `Global[s]` that it changes a build input the graph
does not show, `Docs[s]` that it changes docs only, and `Fixes[s]` the targets
it fixes. The record is two variables: `red`, the targets it holds, and
`fixer`, the step it names for each. `MarkRed(s)` records one of `Fixes[s]`
as red with `s` as its fix, `ClearRed(s)` blindly removes one (the operator
asserts `main` is green; landing a fix is not proof), `Land(s)` merges and
`Refuse(s)` refuses.
The tool decides by the record alone (`Decided`); `Blocking` is the truth the
property is stated in, which a bug can make differ.

**Properties.** `NoBlockedMerge`: no step landed while a red target that is
not its own fix was in its affected set (or anywhere, for a global change).
`RedHasFixer`: every red target names the step that fixes it. `TypeOK`. TLC's
deadlock check passes (`Terminating`).

**Left out.** That the merge's own affected tests pass, which the
orchestrator checks; whether the record is true (it is taken to be); how the
affected set is computed (the model takes it as given, and
`merge_lane_test.py` tests `TestGraph`). Five steps and two targets
(`MCmergegate.tla`) cover a fix, a second fix, a plain affected merge, a
global change and a docs-only merge.

```sh
bazel test //formal:mergegate_test
bazel test //formal:known_bug_merge_ignore_red_test \
           //formal:known_bug_merge_ignore_global_test \
           //formal:known_bug_merge_exempt_docs_test
```

**Known bugs.** `BugIgnoreRed`: the tool checks the merge's own tests, which
pass, and never consults the record; `aff` lands while `t1` is red.
`BugIgnoreGlobal`: the tool consults the record for the affected set only;
`glob` changes a global input and lands while `t1` is red. `BugExemptDocs`:
the tool treats a docs merge as exempt even when an affected target is red
on main. All three violate `NoBlockedMerge`.

### Owned-red progress

The record-only model above checks **safety, not progress**. `Refuse` is a
stutter, `Terminating` makes the built-in deadlock check pass at completion,
and `Spec` has no fairness. `ClearRed` removes a record without checking
green evidence. Neither `NoBlockedMerge` nor `RedHasFixer` says a fix can
ever land. In particular, two global-input fixes, each exempt only from its
own red, can block each other forever without violating either invariant.

`mergegate_owned.tla` **extends the same model**, sharing its record,
ownership, landed set and safety history. It models the multi-step policy
approved by russ on 2026-10-28: "Do your recommendation to break the
deadlock". Its rule file is still to come; this model documentation does
not create or ratify that rule file. This is **not an implemented merge_lane
feature**. A group is the exact
set of owning steps represented in the merged range, not a list of human
operators or an exemption request. Abstraction assumes that set is derived
correctly from the range; it does not verify commit parsing. The group's
affected set is the union; it is global if any member is global, docs-only
only if every member is docs-only. Each red is exempt only if its recorded
fixing step is actually in that group. Missing owners, unrelated owners and
incomplete groups get no exemption from the other reds.

`GroupLand` requires both the generalized gate and successful validation of
all affected tests, all represented owned reds, and (for a global change)
every modelled target at **one combined candidate tip** (`landed \cup g`).
Validation and publication are one atomic policy action: partial results
cannot publish anything, and failure is `GroupRefuse`. This abstracts a
stable base, validation completing, and publication of precisely the tested
content. It does not prove a staged implementation, concurrent-main race
handling or test-runner termination. `MergedTipGreen` checks the published
content independently of the acceptance predicate. Individual-branch greens
are not interchangeable with combined-tip greens.

The finite incident (`testonly/MergeIncident.tla`) starts with two marked
reds, `t246`/`t247`, owned by `F246`/`F247`, both ready global-input fixes.
Targets are marked once, no new generations arrive, and no external repair
oracle is allowed. `GreenAt` abstracts each ready fix as sufficient and
non-regressing in the combination; it is a content fact, not an assumption
that progress occurs. `ObserveMain` records a successful test at published
main separately from the known-red record. Only `ClearGreenRed` may remove
that record, requiring both this observation and green current main.
`NoNonGreenClear`, `NoBlockedMerge`, `RedHasFixer` and the type invariant
remain checked. A landed owner alone does not clear a red.

`OwnedRedClears` says every recorded red eventually leaves the record.
`FairMerges` is identical for the singleton and grouped policies: weak
fairness of each group's available attempt, each main observation and each
clear opportunity. Refused attempts flip per-group bits, so a fair refusal
cycle contains actual attempts by both owners. It is not unfair idle
stuttering. The full group is unavailable under the old singleton mechanism;
no fairness rule asserts an unavailable merge must occur. With grouping it
is continuously enabled and must eventually be attempted; its successful
publication enables observation and then clearing. These claims apply only
to this finite, ready incident, not arbitrary future or conflicting fixes.

```sh
bazel test //formal:mergegate_owned_liveness_test
bazel test //formal:known_bug_merge_owned_singleton_test
bazel test //formal:mergegate_owned_safety_test //formal:mergegate_owned_conflict_test
```

The singleton known-bug test must find the temporal counterexample (TLC
status 13), not a built-in deadlock or a parse error. The first regression
was committed unmasked and failing before the extension. The final tree
retains it as a known bug with the same fairness/property. Further mutations
must detect early clearing, missing owner exemption, global-input bypass,
and accepting individual greens when the combination fails. The conflict
configuration instead uses correct validation and verifies no partial
publication; it deliberately makes readiness false and claims no liveness.
The five-step/two-target safety configuration reuses the `F246`/`F247` names
with mixed `Global` flags: `F246` is global, `F247` is non-global. It adds
unrelated affected-only (`aff`), global-only (`glob`) and docs-only (`doc`)
steps and checks singleton decision equivalence. This deliberate decision
diversity differs from the two-global-owner `IGlobal` liveness incident;
the wider safety slice does not recheck an identical incident.

**Implementation and trace gap.** `merge_lane.check_red_main` still exempts
only `step_of(branch)`; there is no group mechanism here in the Python tool.
`merge_lane.clear_red` blindly pops the record: green-on-main is presently
an actor contract, not a tool-enforced guard. The policy extension must not
be read as an implementation proof. `mergegate.tla`, `MergeTrace.tla`, their
configurations and `merge_actions.txt` keep the existing four-action recorded
interface unchanged. Their positive/negative traces still test exactly the
record-only decisions and record edits, including clears with no evidence.
They cannot attest group membership, validation or green-on-main: no such
fields/events are emitted. Policy actions are in the extension module, not
silently mapped to invented trace events; old action coverage stays intact.

### Trace validation of the merge gate

`MergeTrace.tla` validates a recorded run of `merge_lane.py` against
`mergegate.tla`, with the tool of the gate's trace validation
(`tools/gate_trace_validate_main.cc`; its options `spec`, `model` and
`trace_env` name the trace spec, the model and the variable). When
`DCFS_MERGE_TRACE` names a file `merge_lane` appends one JSON line per event:
`mark` and `clear` (`t`: the target, `s`: the step the record names), `land`
and `refuse` (`s`: the step of the branch `step-NAME`; `affects`, `global`,
`docs`). The model's constants come from the lines.

```sh
bazel test //formal:trace_merge_test       # merge_lane's red-main tests, traced
bazel test //formal:trace_merge_ignore_red_test \
           //formal:trace_merge_ignore_global_test \
           //formal:trace_merge_exempt_docs_test
```

`trace_merge_test` runs `//tools/agents:merge_lane_test` with
`DCFS_MERGE_TRACE_DIR` set (each `RedMainTest` test traces to its own file)
and runs TLC on each file with `MergeTrace.cfg`, every invariant included; the
map `trace_tests/merge_actions.txt` must name every action of the model and of
the trace spec, and some test must take each. The others check a recorded
refusal against the model with a bug (`trace_tests/merge_<bug>.cfg`) and must
reject it at the `refuse` line: the model that ignores the record has no
refusal to explain. The trace tests exercise the tool's decision, not the
graph: `affects` is what the tool computed.

## The combined merge gate model

`mergegate_combined.tla` puts every merge gate, the results ledger, the
verifier, CI and the culprit pipeline in one model, so that TLC shows which
gate rule to choose (F305 and F306, slices 1 and 2 of
`docs/plan/notes/test-regime-2026-10-29.md`; russ, 2026-10-30: "for stateful
or concurrent mechanisms the model is the first draft of the design, and the
prose note explains it afterwards"). It was built from that note,
`mergegate.tla`, `mergegate_owned.tla`, `merge_lane.py` (and its bound on
unverified merges, deleted 2026-10-30, russ's ruling; the tree of commit
b61dce2b has it), the rule `broken-main-blocks-merges`, and the followups F167,
F186, F299 and F298. No code is traced against it yet; the
trace spec is a later slice.

**The world.** A large test has fingerprint *versions* 0, 1, 2, ...; only a
code merge that lists the test in `FP` makes one. A test is a set of *cases*;
a bug breaks one case, and a case is red while one of its bugs is live. A
result (unknown, pass or red) attaches to a (test, version). A merge is code
or a record (no fingerprint, always lands) and brings `Evid[m]`: the lane's
run of the tests it changes, on a tree (`ev[m]`: the merges it had, and its
shape). `Touch[m]` is the cases whose inputs it changes.

**The gate rule is the parameter `Gate`** (a bound rule and a red rule):

| `Gate` | Bound | Red rule |
|---|---|---|
| (a) `count` | refuse a code merge once N landed since a pass at a commit on main (only a full CI or manual run credits one) | strict |
| (b) `pertest` | refuse a merge that gives a test more than N changes since its last pass, whatever evidence it brings | strict |
| (c) `proposed` | refuse only if some test's *unknown* changes (since its last pass or red; the merge's own evidence resets the count) would exceed N | no new red test |
| `freeze` | as (c) | F167 as written: no new red test, and a merge onto a test the ledger knows red must turn a red test green (the control) |
| (d) `guarded` | as (c) | no new failing *case*; a merge onto a known-red test must turn one of its cases green, or is capped at `PileCap` such merges since the test went red (counted by event, no clock) |
| (e) `percase` | as (c) | no new failing case; a merge that touches a case the ledger knows red must turn a failing case green by its own evidence; merges that touch no failing case are unaffected ((d) with its cap at zero, per case) |
| `none` | no bound (a known bug) | strict |

The strict red rule is today's: a code merge touching a test the escape record
names red is refused unless it is the recorded fix, and so is one whose own
evidence shows a test red after it. `ForceStrict` gives (c) that rule, as a
control. The gate knows a test is red when the ledger's last known row for it
is a red (`KnownRed`), and a case red when its test is and the case fails
(`KnownRedCase`: a run reports its cases). A red the ledger does not know
freezes nothing.

**The environment.** The verifier records the true result of a stale test
(`VStart`, `VFinish`); `Preempt` drops its runs and loses no ledger row, and a
flaky red is believed only after `Rerun`. A full CI run records every test at
the commit it started at. `VerifierCreditsTip` records a run at the tip's
version instead of the one it tested.

*False evidence* (`BadShapes`, at most `BadBudget` of them; F299, F277 and
the incident history):

| shape | what happened | the part of `Check` that catches it |
|---|---|---|
| `flaky` | a run of a truly red fingerprint passes (lane evidence or a verifier run) | none: the run executed, on the right tree, and passed |
| `stale` | the evidence is for another version of the test (the lane ran before a rebase) | `fp`: evidence is for the candidate's fingerprint |
| `empty` | the listing is empty (F299: the shard listed 0 targets) and is read as a pass | `list`: the listing is not empty |
| `cachedzero` | nothing executed, cached results read as a pass ("Executed 0 out of 19") | `exec`: executed == listed |
| `nomarker` | the run was killed before its completion marker, partial results read as a pass | `marker`, and `exec` (a killed run prints no count) |

`Check` is the gate's evidence check, a set of the four parts (`{}` is off,
all four is on). Evidence the check refuses counts as none: the merge is
judged as one that brought no run, and the lane re-runs honestly (`Redo`)
when the gate has refused its evidence. The CI shapes are the last three; a
credited one rewrites ledger rows (`ResultsKept` fails).

*The candidate-tree race* (`MainMoves`): the lane's evidence is taken on
`After[m]`, its base, and main moves before the fast-forward (other merges
and ledger commits). A ledger commit changes no fingerprint, so evidence
stays exact; a merge that changes the test makes it stale. Without the `fp`
part the gate accepts it as taken on the base.

*Revert against fix forward* (Main's proposal, russ 2026-10-30). When the
pipeline names the culprit, `PrepareRevert` makes the revert (`RevertOf`) and
tests it on its own tree, and `SubmitForwardFix` may happen in parallel;
whichever has admissible evidence first lands, and the other is dropped (what
it repairs is gone: `Wanted`). A revert is inadmissible if it makes a case
worse (the culprit also fixed something) or does not apply cleanly (a later
merge touched the same cases). If every remedy is inadmissible on an honest
run, `Escalate` puts the test in `esc`, visibly. The culprit re-lands as a new
merge with its own evidence.

**The culprit pipeline** (F186). A confirmed red whose nearest known version
below is a pass opens an episode; `BisectStep` halves the versions between
them, running the test unless the ledger knows the midpoint; the merge that
made the first red version is the culprit; `MarkRed` records it with a
remedy it names, and `ClearRed` drops the record once the test passes at the
tip. The bisection is bounded by `CeilLog2(N)` runs (4 for N = 16,
constant-checked). Under (c) a landing leaves `Ver - LastKnown` at most N, so
the gap between the known pass and a red is at most N versions.

**Properties.**

- S1 `PassBacked`: a ledger pass is backed by a run that passed at that very
  (test, version). `PassIsTrue`: a ledger pass is a version that is green (a
  flaky pass is backed and false). `RedIsReal`: a flaky red is never recorded.
- S2 `ExposureBounded`: no test has more than N changes since its last
  *sound* row (a false row does not count); `UnknownBounded` is the same on
  the ledger alone, which a false row satisfies.
- S3 `PileBounded`: at most `PileCap` non-fixing merges onto a test the ledger
  knows red.
- S4 `NoRegression`: no merge with accepted evidence broke a case that
  passed on main.
- S5 `NoNonFixingOnRed`: no non-fixing code merge landed on a case the ledger
  knows red.
- `BisectWithinBound`, `CulpritIsTransition`, `BisectsConfirmedReds`,
  `ResultsKept`.
- L1: every merge in `L1Set` eventually lands, `<>` under fair landing
  attempts: the finite scope retries every merge for ever, so a merge that
  only a refusal keeps out is a cycle TLC finds. `L1Set` is derived: merges
  that introduce no bug and bring evidence for every test they change, minus
  the reverts, the forward fixes and the merges that wait for a revert (the
  scenario's own list, `Good`, must be inside it). It is checked under
  `FairSpec` and, for (c), under `LandFairSpec` (the verifier may stall for
  good). L1 is conditional on the gate's own freeze: a gate that holds
  non-fixing merges off a red test fails L1 for them when nothing in scope
  fixes it, by design.
- L2: every test is eventually known at the tip, under a fair verifier.
- C1: `C1Opens`, `C1Hands`, `C1FixLands` (the remedy the record names lands).
- `RedsResolve`: a failing case the ledger knows red turns green unless its
  test is escalated. `ConditionalLands`: after a revert the corrected culprit
  lands. `RemedyIsNotRevert`, `RemedyIsNotForward`, `NoEscalationT1` are
  reachability checks: their violation shows the revert wins, the forward fix
  wins, a red is escalated.

**Scenarios** (`testonly/Combined*.tla`):

1. `CombinedDeadlock`, 2026-10-29: `c` breaks t1, `x` changes it again, `fix`
   repairs it with t1's result. The count is at the bound and a red main has
   no pass to credit, so (a) refuses `fix` for ever, and (b) does too.
2. `CombinedF167Origin`: F167's origin ("Arose when 25.170 and 25.178 each
   could affect the other's red tests"). The row says no more, so this is the
   nearest sound reading: two reds, and each fix affects the other's test.
   F246 and F247, which slice 1 cited, are two reds of main and do not say
   which check refuses which fix.
3. `CombinedTwoFixes`: two bugs in two cases of one test, fixed on separate
   branches; each fix leaves the test red.
4. `CombinedCases`: `w` breaks a second case of a test that is red already.
5. `CombinedPile`: two non-fixing merges onto a red test.
6. `CombinedRace`: the lane ran `fix` on `c` alone and `w` landed first.
7. `CombinedFalseEvidence`: `b` breaks a test and its run is false.
8. `CombinedRevertRace`, 9. `CombinedRevertWorse`, 10. `CombinedNoRemedy`:
   the revert and the forward fix; the revert makes another test fail again;
   neither is admissible.
11. `CombinedCaseFreeze`: a merge that touches no failing case, with a red
    case unfixed in the scope.

**What the runs show** (every cell is a target, listed and run as in the
command below):

- (a) and (b) fail L1 and C1 on scenarios 1, 2 and 3. (c), (d) and (e) hold
  all three; the freeze control holds 1 and 2 and fails 3 (L1 and C1: neither
  partial fix turns a test green), so F167 as written would deadlock the
  two-bugs case when the second bug landed before the first red was known.
- Scenario 4: (c) and the freeze lose S4 (the test is red before and after);
  (d) and (e) hold it. Scenario 5: (c) fails S3 and S5, (d) holds S3 and fails
  S5 (its cap lets one in), (e), the freeze and (d) with cap 0 hold both.
  Scenario 11: (e) and (c) land `z`; the freeze and (d) with cap 0 fail L1.
- Scenarios 6 and 7: every gate without the `fp` part credits the stale
  result (S1 fails; with it the stale evidence is none, and the fix lands
  after a re-run). The shape by check table is `combined_matrix_*`. Only
  `flaky` passes every part: S1 (`PassIsTrue`), S4, S2 (with N = 1) and the
  culprit fail under every gate and every check, and no gate can tell.
- (e) without the check can stall a fix: a stale or empty run that shows
  nothing improved is not refused as evidence, and nothing makes the lane
  re-run (`deadlock_ci_e` fails L1); with the check the re-run happens.
- Scenarios 8, 9, 10: both remedies can win scenario 8 and the corrected
  culprit lands after the revert; in 9 only the forward fix can; in 10
  Escalate is reached under (d) and (e), while (c) lands a fix that makes
  t1b fail (S4) and never escalates (`RedsResolve` fails).

```sh
bazel test //formal:combined_deadlock_test      # (c) on scenario 1
bazel test //formal:known_bug_combined_deadlock_count_test
bazel test $(bazel query 'filter("combined", kind(_tlc_test, //formal:all))')
```

The targets are "long"; liveness is checked once, at the end
(`-lncheck final`), as TLC's command-line options say: "If `param` equals
`final`, TLC does liveness checking only after it has computed the complete
state graph" (Current Versions of the TLA+ Tools, Command-Line Options,
https://github.com/tlaplus/tlaplus/blob/master/general/docs/current-tools.md).

**Sizes.** N is 2 or 4 where the bound matters or is kept out of the way
(16 in `merge_lane.py`; the bisection bound is checked at 16), `PileCap` is 1
(the smallest cap that lets one merge in), `BadBudget` is 1 (one false result
shows the effect; two only repeat it), and the flaky-red and pre-emption
budgets are 1 or 0 as in slice 1: the liveness graph grows with each.

**What runs by default.** 26 of the 222 cells run by default (the
wildcard `bazel test //...`, presubmit, CI): `HEADLINE` in
`formal/combined.bzl` lists them, one headline per claim (each gate rule
holding or failing on the three scenarios, each known bug, the evidence check
holding). The other cells are the per-property and per-check matrix behind
those claims and carry the tag `manual`. Run them when the model changes, by
name (a name on the command line runs a manual target), with
`bazel test $(bazel query 'filter("combined", kind(test, //formal:*))')`;
the whole set took about an hour on the machine of the F306 run.

**Left out.** The gate learns a case's state from the test's last known row
and the model's truth (a run reports its cases); a fingerprint never comes
back (no reverts of a fingerprint: a revert is a merge with a new one); two
bugs in one case cannot be told apart; a merge's candidate tree is main plus
the merge, and evidence is a run on a tree in the shape list; evidence the
check refuses counts as none (the merge may land as one without evidence);
the baseline of a lane's run is main as the lane saw it, reported truthfully;
a cached result read as a pass is rejected by `exec`, though a Bazel cache hit
on the same action key is sound (the check is conservative); `MarkRed` needs a
remedy in scope; the trace spec of `PrepareRevert`, `SubmitForwardFix` and
`Escalate` is a later slice.
