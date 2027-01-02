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
behind dcfs's back, for both kinds of nodeid: see
[The identity model](#the-identity-model).

A fifth, `durability.tla`, gives the cache database's durability a clock:
how old a cache commit a power loss can take away, given when sync points
make the cache durable: see [The durability model](#the-durability-model).
Two more, `writeback.tla` and `writeback_clock.tla`, put the kernel's
writeback and the disk beside dcfs's sync points: see
[The writeback model](#the-writeback-model).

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

`gone_rows.tla` covers a file's recorded link count, by which rows are
deleted: it is never below the file's links, and the row of a removed file
goes though the file could not be read: see
[The gone rows model](#the-gone-rows-model).

`names_below.tla` covers what dcfs caches while `mountpoints` has a name
below which programs change things natively, with no request to dcfs: see
[The names below model](#the-names-below-model).

`handle_walks.tla` covers how a handle that leads below such a name is opened,
though the name lists as an empty directory to every program: see
[The handle walks model](#the-handle-walks-model).

`nfs_removal.tla` covers the removal and the replacement of a file on an
NFS backing, where the server forgets a file with its last name and the
kernel's client changes the directory with no request of dcfs's: see
[The NFS removal model](#the-nfs-removal-model).

`hidden_names_order.tla` covers several requests at once that change hidden
names there: see [The hidden names order model](#the-hidden-names-order-model).

`late_requests.tla` covers what an NFS server does of a killed run after the
next start: see [The late requests model](#the-late-requests-model).

`listing.tla` covers a directory that is listed in parts, with changes of it
and a reader in between: see [The listing model](#the-listing-model).

`full_cache.tla` covers an open for reading that the cache cannot record,
its disk being full, and what the next start knows of it: see
[The full cache model](#the-full-cache-model).

`kcache.tla` covers the kernel's caches between a client and dcfs (its
dentries, negative dentries and attributes, field by field): what the kernel
serves with no request is what the backing holds, for any timeout. Today's
code holds it only without six client behaviours, each a red
configuration, and the proposed fixes close all but 26.40b's: see
[The kernel cache model](#the-kernel-cache-model).

`kept_listing.tla` covers the directory listings that the kernel is to keep
(row F3259, not built yet), and when dcfs has to make it drop one: see
[The kept listing model](#the-kept-listing-model).

`cached_answer.tla` covers an answer from the cache that is checked by a
clock and marks (row F4160, not built yet): see
[The cached answer model](#the-cached-answer-model).

`overflow_ids.tla` covers a change of the ids by which a stat shows the owners
that an idmapped SOURCE does not map (row F4281): see
[The overflow ids model](#the-overflow-ids-model).

`kept_read.tla` covers a reader that keeps its read transaction between
requests until the cache changes (row F4162, not built yet): see
[The kept read model](#the-kept-read-model).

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
16. [Spin-ups (step 25.28g)](#spin-ups-step-2528g)
17. [Mechanical checks of the model](#mechanical-checks-of-the-model)
18. [Changing the model](#changing-the-model)
19. [The revalidation model](#the-revalidation-model)
20. [The lifetime model](#the-lifetime-model)
21. [The identity model](#the-identity-model)
22. [The durability model](#the-durability-model)
23. [The writeback model](#the-writeback-model)
24. [The cache filesystem's WAL](#the-cache-filesystems-wal)
25. [The instance model](#the-instance-model)
26. [The pinned subvolume roots model](#the-pinned-subvolume-roots-model)
27. [The NFS removal model](#the-nfs-removal-model)
28. [The hidden names order model](#the-hidden-names-order-model)
29. [The listing model](#the-listing-model)
30. [The gone rows model](#the-gone-rows-model)
31. [The names below model](#the-names-below-model)
32. [The handle walks model](#the-handle-walks-model)
33. [The kernel cache model](#the-kernel-cache-model)
34. [The kept listing model](#the-kept-listing-model)
35. [The cached answer model](#the-cached-answer-model)
36. [The overflow ids model](#the-overflow-ids-model)
37. [The kept read model](#the-kept-read-model)
38. [The flight-recorder model](README-flight-recorder.md)

## Running it

```sh
tools/bazel test //formal/...                    # everything (about 20 minutes)
tools/bazel test //formal:small_test             # the real model, small bounds (~7 min)
tools/bazel test //formal:known_bug_crash_f1_phase1_not_durable_test
tools/bazel test //formal:reval_test             # the revalidation model (~20 s)
tools/bazel test //formal:lifetime_test          # the lifetime model (~40 s)
tools/bazel test //formal:ident_test             # the identity model (~15 s)
tools/bazel test //formal:full_cache_induction_step_test  # a proof (~5 s)
tools/bazel test //formal/spec_check/...         # the mechanical checks (~2 min)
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
tools/bazel build //formal:small_test    # fetches the jar and the JDK
OB="$(tools/bazel info output_base)/external"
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
later module extends only its predecessor. `MC` and `Trace` extend `dcfs`;
`MClitmus`, `MCview`, `spinup`, `InterruptReach`, `LateCloseReach` and the
dcfs model's known-bug and limitation modules extend `MC` (or `MClitmus`).

| Module | Section |
|---|---|
| `dcfs_base.tla` | constants, variables, values, cache reader, request-step primitives |
| `dcfs_ns_reads.tla` | readdir, readdirplus, getattr of D |
| `dcfs_phase1.tla` | mutations, phase 1 |
| `dcfs_ns_mutations.tla` | create, D's attributes, unlink, rmdir, rename |
| `dcfs_sync.tla` | sync point, fsync, write |
| `dcfs_interrupt.tla` | FUSE_INTERRUPT |
| `dcfs_atime.tla` | access times |
| `dcfs_borndirty.tla` | born-dirty create |
| `dcfs_steps.tla` | arrival, `RequestStep`, crashes, recovery, shutdown, `Init`, `Next`, `Spec` |
| `dcfs.tla` | properties (general, born-dirty, effect points, replies, rename, interrupts) |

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
  object, `absent`, `unknown`, `listed`, or no row), `children_complete` and its
  `epoch`, D's attributes and `attrs_valid`, D's row in the `dirty` table,
  and `clean_shutdown`;
- for both disks, every state a crash may leave: for the database one of the
  states since its last fsync (`dbOpts`, chosen at each commit, so that the
  behaviours together have them all), for the backing filesystem the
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

- `KernelDirLock`: the kernel holds D's lock across a lookup that asks dcfs, a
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
- A getdents64 gives all of D's names in one step, or with `FillMayEnd` those
  up to any name (`PDCommit`, `PDWaitsFrom`). It probes none: a name with a
  known row keeps it, and any other is unknown until a reply or a lookup needs
  it. A change behind dcfs is not modelled: one of a name with a known row, that
  dcfs has not noticed, is not found by a listing.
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
  12.14, `test/qemu/guest/sqlite_durability_test.cc`) in one regime: one WAL
  generation after a forced restart, frames overwriting old ones in place,
  no checkpoint, restart or growth of the WAL meanwhile; dm-log-writes
  replays of the cache disk (ext4, xfs, btrfs) to every FLUSH after the
  start, write subsets between FLUSHes that keep every FUA write, and torn
  multi-block writes (the WAL's writeback among them). The database's last
  sync is its last kSync commit, the clean shutdown's flag
  (`StopFlag`), or the cache's durable point (an fsync of the WAL, step
  25.28b): the periodic sync point's (`CacheDurable`), which
  `fault_power_test` checks on real disks (a fill before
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
  `MC_atime_writable_some.cfg`, one run split by where D starts; 8,727,436
  distinct states each, about 17 min on remote alone and 28 with the
  executors shared, 2026-12-19, so large with the eternal timeout; 3.3 and
  4.5 min with 16 workers, 2026-12-23). They
  are that long because of stops and the crash-free prefix, not crashes:
  splitting each by the kind of crash (a power loss, or a daemon crash
  with F idle, read or written) gave parts of 7.8M to 8.7M distinct
  states, 10 to 22 min each, since every part keeps the crash-free
  behaviours and the stops; splitting by how the first run ends (a
  ghost of the first end, disjoint and covering every behaviour) gave
  1.7M with no end, 6.0M to 6.9M for each crash, and about 10.4M, more
  than the whole configuration, for each of the three kinds of stop
  (2026-12-19). So the two stay whole. The model: the open's phase 1
  (`BeginWriting`), the kernel's passthrough writes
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
- F1555, and option 1 (russ, 2026-12-19: "Ok to option 1"): the stop may
  come with F open for writing (`BeginShutdown`'s `DestroyWriting`: the
  writes end, F's `held_inodes` row is written, and its mutation's row
  stays, so the stop is not clean and the next start forgets F's
  attributes and capability, `StopFlag`), and so may a
  daemon crash; the dead mount keeps every open of F (`fm.dlive`, of which
  `fm.dw` writable), and the kernel reads and writes F through them at
  any moment, the daemon up, down, recovering or stopping (`DeadRead`,
  `DeadWrite`), a write removing the capability on the backing; each
  ends at its holder's close (`DeadEnd`). dcfs looks
  for no holder: it sees only whether a dead connection of its cache
  lives, through a fusectl it mounts for itself at its start
  (`DeadConnectionMayLive`; a start that cannot mount it refuses, russ,
  2026-12-19). A start that finds F's row marked open at the crash (a
  `held_inodes` row or a mutation's row: `OpenAtCrash`) while a dead
  connection lives makes it a mutation's, durably, forgets the
  capability, and keeps F's attributes unknown, its row dirty and its
  capability unrecorded (`dheld`: `FAttrs`, `SyncKeepsWriting`,
  `CapFillable`) until the connection goes (`DeadGone`), which delivers
  the late close; with no dead connection it delivers the late close at
  the start (`LateClose`). `DeadConnUnknown` checks that no row of F is
  current while a dead mount holds F. A late close after a power loss
  (`reboot`) reads nothing: the hold ends and F's attributes stay
  unknown, the row no dirtier than it was, since every access time the
  backing has is then on its disk and F's first fill records it (the
  code's is the start's re-read, `RereadRecovered`: a getattr here). On
  the same boot it reads and compares as the last release would; the
  shortcut there is `known_bugs/recovery_skips_late_close` (`CrashSafe`).
  A writer's hold needs no durable flag of its own: it is
  a `held_inodes` row with a mutation's row. Until the start,
  `DirtyBeforeChange`, `ClearOnlyAfterSync` and `ClearedMeansSynced` leave
  F's clauses out (`DeadUnadopted`), and `DeadRowUnknown` says why that
  is safe. Row F3014 adds writable mappings of F, with "fmap" in
  `Requests` only (`dcfs_atime.tla`, "Writable mappings"): a mapping
  made through a writable open stores or punches a hole (MADV_REMOVE,
  which removes the capability on the backing) after the last writable
  release (`FMapStore`), lives on a dead mount after a crash or a stop,
  or is made there by a dead writer (`dmap`, `DeadMap`,
  `DeadMapStore`), and keeps that connection alive; F stays in the
  written-file set (`kh`) until the kernel's last FORGET (`FForget`),
  its attributes and capability unrecorded, and its `held_inodes` row,
  of the written kind (`fWHold`), stands from the writable open's phase
  1 to that FORGET. The FORGET is a guard event, and its fill comes, in
  one commit, with an unseen store's mark if a sync point cleared F's row
  since the open, unless F reads as its last release read it, or the
  phase 3 of a later mutation (`rel`, `NotedAgain`: mode, size, blocks, the
  three times), and its capability is recorded absent (`ForgetMarks`). A
  store or a punch in the clock tick of that statx moves none of the six
  on a coarse clock
  (`FHides`), and is a step of the model where it changes anything
  (`HiddenPunch`: the capability goes). An absent capability is recorded
  while F is open for writing and at a mutation's phase 3, where F's row
  covers it, not while F is only mapped (`AbsentCapFillable`); the last
  writer's release reads and records it first (`WriterCap`), a reader left
  or not, and a reader's last release records none. A row kept
  for a dead connection drives no periodic sync point (`DrivesWhileKept`,
  row F3020; `PeriodicPointHasWork`). The stop ends the hold as that
  FORGET would if no open file and no mapping of F is left
  (`StopEndsHold`, row F3038; what the code asks for that, a write
  lease, is a kernel fact: `kernel_facts_lease_test`), and else keeps it;
  the same goes for an open's hold, whose program has closed F and whose
  RELEASE the daemon never read, which then ends as its last release would
  have ended it (`known_bugs/stop_keeps_closed_open`).
  A stop that sees the mount's superblock gone (`StopSeesGone`, row
  F3038; `kernel_facts_fusectl_test`) also ends the opens it still counts,
  whose RELEASE the connection's abort dropped (`GoneRow`); it may miss
  the end, and never takes an aborted connection for one
  (`known_bugs/stop_trusts_abort`). The stop is clean all the
  same (`CleanMeansNoWriterRow` leaves a written hold's row out: it holds
  nothing a mapping can make wrong); the next start's one question is
  whether a dead connection lives (`DeadConnectionMayLive`): if so it
  keeps F; if not, the late close
  reads nothing and, on the same boot, marks the row an unseen store's
  ("store": recovery forgets F's attributes and capability; it drives
  no sync point). The mark leaves the clean flag alone, so a start that
  trusts distrusts F alone and carries every other row. `WrittenHeld`
  (F's attributes and capability unknown with that row) stands for a
  mutation's mark in `DirtyBeforeChange`,
  `ClearOnlyAfterSync` and `ClearedMeansSynced`, as an open's held row
  does for its access time; `WrittenUnknown` and `WrittenKindExact`
  check it. A start may see an earlier run's connection alive with no
  holder left (`stale`, Restart): it then only keeps F until its first
  look, which every invariant allows. `MC_atime_mapping.cfg` (857,208
  distinct states, 58 s) and `MC_atime_mapping_cap.cfg`, with the
  capability and F's name read (719,030, 47 s),
  `MC_atime_mapping_cap_reader.cfg`, with read-only opens (605,062,
  40 s), `MC_atime_mapping_cap_sync.cfg`, with a sync point in flight while
  a request fills (88,194, 3 s),
  `MC_atime_mapping_cap_two_opens.cfg`, with two opens at once (96,992,
  3 s), and `MC_atime_mapping_cap_sync_two_opens.cfg`, with both
  (8,012,083, 5 min 33 s; a manual test), on remote,
  2026-12-23. ReleaseCap is a set of records, of which leaving the
  record as it was is always one: the code's read may fail (ERANGE), and
  it reads nothing once the set is recorded whole (a capability found
  present at an earlier release kept unknown, which a punch since could
  only remove: review F1 of F3014); an unknown record is never served
  wrong.
  Known bugs:
  `mapping_only_unmarked` (the code before F3014: `DeadConnUnknown`),
  `written_close_unmarked`, `forget_marks_nothing`
  (`ClearedMeansSynced`), `forget_trusts_store_fields`,
  `forget_not_a_guard_event`, `absent_cap_filled_while_mapped` and
  `reader_release_records_absent_cap`, `absent_cap_by_mutation_row`
  (`CrashSafe`), `sync_kept_row_drives` (`PeriodicPointHasWork`),
  `cap_filled_while_written` (`CacheNeverWrong`),
  `release_records_present_cap` (the last release's record of the
  xattrs it reads, which spares later requests the backing, keeping a
  present capability, which a mapping's punch removes:
  `CacheNeverWrong`)
  and `dead_open_keeps_written_kind` (`WrittenKindExact`); a reach
  witness, `MC_atime_mapping_reach_deadmap.cfg`, shows a dead writer's
  mapping made after the crash (`DeadMapUnreached`). Limits: no
  retirement or relink with mappings (ASSUME), so the relink's
  written hold (`RelinkHeldMark`'s `Mapping` arm) is unchecked; the
  FORGET's fill has no bad-time arm (the code's ReconcileWritten records
  nothing for a statx time that is no time: LogBadTimes), and no mapping
  configuration sets `BadTimeMayBeChosen`, so that case is unexplored;
  `WrittenBitSound`'s second clause cannot hold for a mapping's stores,
  which dcfs never
  sees, so the configurations with "fmap" check its first,
  `WrittenBitRows`, alone. The sync arms of step 25.28f are checked with
  mappings and a dead mount's writers in `MC_sync_*_mapping.cfg` (row
  F3025): arm A was sound as it was, arm C (a commit covers a row with no
  written bit) needs the bit on every row of F made while stores may come
  with no request (`UnseenStoresMark`, `DeadOpenRow`; `UnseenStoreBit`
  checks it; `known_bugs/sync_unseen_store_no_bit` and
  `sync_dead_open_no_bit`). No row has to be kept for it: F's written
  hold stands for a row a point has cleared (`WrittenHeld`). Two
  crashes: `MC_atime_mapping_crashes2.cfg`, 1,486,924 distinct states,
  171 s. Without "fmap" the states are as before F3014 but for those of a
  sync point that ran for a kept row alone (F3020).
  `MC_cap_dead.cfg` checks every invariant with dead opens, a
  crash included, `MC_dead_write_power_loss.cfg` a power loss after a dead
  write the next run read, and `MC_dead_close_before_start.cfg` a dead
  writer that writes and closes before the next start (formerly a
  limitation). A stop may also leave read-only opens: they join the dead
  mount (`BeginShutdown`), F's held row stays, the stop may be clean, and
  the next start treats them as a crash's. The boot mark survives a crash
  during the start's recovery, as the code's boot id does
  (`MC_atime_reboot_crash.cfg`). Known bugs: a capability recorded while
  the dead connection lives (`known_bugs/adopted_cap_recorded` and its
  two siblings), the distrust ended before the connection has gone
  (`known_bugs/late_close_before_gone`), the stop recording clean over a
  writer's row (`stop_clears_writer_row`), a sync point clearing a row
  kept for a dead connection (`sync_clears_dead_held`), the late close
  recording clean after a daemon crash (`late_close_always_clean`), and
  the start keeping the row a reader's while a dead connection lives
  (`dead_open_unmarked`). Gone with the adoption scan:
  `Adopt`, `DeadClose`, `ScanSeesNoHolder` and the limitations
  `scan_misses_a_holder` (row F1605) and `dead_writers_no_fusectl` (row
  F1561). Not delivered yet: the start after a fresh
  database, which has no record of what was open (every inode is to be
  served uncached while a dead connection of the cache lives; row F1607,
  witnessed by `limitations/dead_conn_fresh_db`, `DeadConnUnknown`). The
  model bounds the opens of F, a dead mount's included, by the slots.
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
  record (`cache_state.source_identity`) holds the filesystem's UUID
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
  positively gone or names another handle; an object with no present name
  is ESTALE, as the backing says, and its row stays; `dir_cache_fs_test`'s
  `EstaleWith*` tests and `fault_recover_test` check it).
- Failed cache writes are not modelled but where this item says so: every
  `Commit` succeeds. A rename's phase 1 may fail (row F330:
  `RenamePhase1Failed`, gated by `Phase1CanFail`, on in the rename
  configurations of one directory): nothing is marked, no syscall is made
  and it replies `ENOSPC`; an unlink's, which has the same shape, has no
  such step. A create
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
- A `syncfs` that succeeds without making anything durable is outside the model,
  whose sync makes the backing filesystem's current state the only one a crash
  may leave (F1442's `BackingStop` models the stop itself: a sync point over it
  fails, as the code's guards below make it). A filesystem that went read-only
  by itself after an error does that (step 11.5), and so does Linux 6.12's ext4
  once it is shut down or stopped by an error (step 24.4); the code guards these
  two cases instead, so that for them the model's sync stays what a sync point
  that succeeds did: a sync point fails when the source went read-only during
  the run, or when a writable source's root fails the fsync that follows its
  `syncfs` (made before Linux 6.13 only: from 6.13 that `syncfs` fails itself),
  and dcfs refuses to start over a superblock read-only under a read-write mount
  (`docs/design.md`, "A crashed backing filesystem" and "A filesystem that went
  read-only by itself").

## Variables

| Variable | Meaning | In dcfs |
|---|---|---|
| `bCur` | The backing filesystem now: D's `names` (name -> object or `"-"`), `ver` (D's attributes), `f` (F's attributes, step 23.8), `fs` (F's last change that was not a read, a ghost) and `fn` (F exists, under its name in D; step 23.11), and `data` (object -> its contents: 0 empty, else a stamp; only the `write` requests of step 12.8 change it) | the real directory and its files |
| `bSeq` | The backing filesystem's states since its last durable point, in the order the syscalls made them: `bSeq[1]` is durable, the last is `bCur` (step 12.8). Which states a power loss may leave of them is the regime's (`BCrash`, `MetaCrash`) | the backing filesystem's page cache and journal |
| `dbCur` | The cache database now (for D): `dent`, `complete`, `epoch`, `attrValid`, `attr`, `dirty`, `clean`; for F (steps 23.8, 23.11): `fRow` (its row exists), `fDent` (its dentry in D), `fValid`, `fAttr`, `fDirty` | `dentries`, `directories.children_complete`/`epoch`, `inodes.attrs_valid` and attributes, `dirty`, `cache_state.clean_shutdown` |
| `dbOpts` | The database state the next power loss leaves, a set of one: the last fsynced commit or a later one, chosen at each commit (`CommitAfter`). Until 2026-12-24 it held them all, which told apart histories with the same futures: 78.0 million states in the 41 configurations of `tlc_classes.bzl` it changed, 42.3 now | the WAL at `synchronous=NORMAL`, since its last fsync (a kSync commit, a checkpoint or a durable point) |
| `mode` | `"up"` (serving), `"down"`, `"recover"`/`"start"` (startup), `"stop_*"` (shutdown) | `main.cc`'s lifecycle |
| `seq` | The fill guards' logical clock | `FillGuards::seq` |
| `inflight` | Mutations of D between phase 1 and their end | `FillGuards::inflight[D]` |
| `durableD` | D's dirty row is known durable since the last sync point | `Context::dirty.durable` |
| `running` | The request running code between two syscalls (others wait) | the thread itself |
| `ps[p]` | Request slot `p`: program counter `pc`, request `kind` and names `n`/`m`, whether it holds the kernel's lock, and locals (see `IdleProc` in `dcfs.tla`); and the reply ghost (step 12.7b): `eff` (what the backing filesystem answered at the request's syscall), `win` (the answers its queries had at earlier instants since its call), and on an idle slot `rep` (the last request's reply) and `rb` (flipped at every reply); `intr`, whether its FUSE_INTERRUPT has arrived, and the ghost `nsys`, its backing syscalls since (step 22.5) | a FUSE request being served (the ghost fields: checking only) |
| `servedWrong` | History: an answer served from the cache was wrong when served | (checking only) |
| `stamp` | The next fresh object identity / attribute stamp | (checking only) |
| `muts`, `crashes` | How many mutations and crashes so far, for the bounds | (checking only) |
| `bStop` | F1442: `{}` (`NoStop`), or the set of the one backing state a remount after a stop by `FS_IOC_SHUTDOWN` will find (`StopState`); while it is not empty the backing filesystem is stopped (`Stopped`) | the backing filesystem's shutdown flag, and what its log holds at the stop |

A dentry value is an object (`"o1"`, ...: present), `"absent"`,
`"unknown"`, `"listed"` (an unknown row with a `d_ino`: a readdir gives the
name, everything else probes it, `Unprobed`), or `"none"` (no row: absent if
`complete`, else unknown; `ReadState` in `dcfs.tla`).

## Actions

Each request is a chain of steps; the step names are what a counterexample
prints. A request's first step runs inside `Arrive`.

| Action | What it does | `docs/design.md` | dcfs |
|---|---|---|---|
| `Arrive` | A request arrives and runs its first step (taking D's lock if `KernelDirLock` and the request needs it) | Concurrency | `fuse_dispatch.cc` dispatch |
| `LookupStep` | Cache lookup of a name: serve a known answer, else resolve it alone | Population policy | `LookupOrPopulate`, `CachedLookup` |
| `ResolveProbe` | Fill snapshot and probe of one name | Population policy, Concurrency (fill guards) | `ResolveName`, `ResolveNames`, `BeginFill`, `ProbeChild` |
| `ResolveCommit` | Record the name if `CanFill(D)`; answer from the probe either way. A listing records the names of a reply in one transaction (`ResolveNames`); here each has its own, which allows more | same | `ResolveName`, `CanFill`, `SetNegative`/`LinkDentry` |
| `PopulateRead` | Fill snapshot, D's epoch, and getdents64: names alone | Population policy | `PopulateDirectory` phase A, `DirEpoch` |
| `PopulateCommit` | If `CanFill(D)` and the epoch is unchanged: each name read that has no known row is listed, the rest go, and D is complete (`PDCommit`); the listing then looks again. With `FillMayEnd` a getdents64 may give a part of the names: those are recorded in the same way, nothing goes, and D stays incomplete (`PDWaitsFrom`) | Population policy, Concurrency (compare-and-set completeness) | `PopulateDirectory` phase B, `PruneDentriesNotIn`, `MarkDirComplete` |
| `ReaddirStep` | If every name is known (a readdir, which gives the names alone, does with a listed one), serve the listing (the present rows, and a readdir the listed ones) at once, before any syscall. If the listing is complete but a name is unknown, serve what is known as a part, or resolve an unknown name alone and look again (`RDPartFrom`); a name just found gone counts as known, also if its record failed (`JustGone`), and one kept out by an overlap is `EAGAIN`. Else read names once and check again (still nothing to reply, `EAGAIN`; with `FillMayEnd` a listing whose part gave it no name reads the next one). Readdirplus then refreshes D's attributes if unknown | Population policy | `DirCacheFS::ListCached`, `Readdir`, `Readdirplus`, `ListUntilComplete`, `ListUnknownRows`, `ListDir` |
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
| `RenamePhase1Failed` | With `Phase1CanFail` (row F330: the cache database's disk is full): phase 1's durable transaction fails; nothing is marked, no renameat2 is made, and the reply is `ENOSPC` | Phase 1 | `BeginRename`'s error in `DirCacheFS::Rename` |
| `RenameSyscall` | renameat2 on what the names hold now (`RenamedNames`): `ENOENT` if the source is gone, or the destination for an exchange; `EEXIST` if the destination exists for `RENAME_NOREPLACE`; with `RenameCanRefuse`, `"EREFUSED"` (every other error, changing nothing). P6-S7: `ENOTDIR` or `EISDIR` if the destination exists and is not of the source's type (not for an exchange); the kernel answers those itself before FUSE (`vfs_rename`'s `may_delete_dentry`), here the backing does after phase 1, which is more than the code does. A rename across D and E changes E's attributes too | Phase 2 | `RenameAt` |
| `RenamePhase3` | If `Owns(D)`: destination -> the resolved (and verified) source, source name absent (an exchange: the resolved destination; a whiteout: left unknown, `WhiteoutEntry`); `End`. P6-S7: each name on its own directory's guard (`R3Owns`: E's name on `OwnsE`), and `End` of E's guard too for a rename across D and E (`EndMutationOf`) | Phase 3 | `Rename`'s phase-3 transaction |
| `RenamePhase3Failed` | With `Phase3CanFail`: phase 3's transaction fails; nothing is recorded, `End`, and the reply is 0 | Phase 3 | `LogPhase3Failure` in `DirCacheFS::Rename` |
| `RenameDirStat`, `RenameDirStatE` | Row F1513: D's statx, then (across D and E) E's, with the mutation in flight; the phase-3 transaction records each directory's attributes on its own guard | Phase 3 | `ReadPhase3Attrs` |
| `RenameFailed`, `RenameFailed2` | As for create (a failure re-resolves both names) | | `ReresolveAfterFailure` |
| (sync, syncfs, ffsync, first step) | The periodic sync point, or (step 25.28f) a client's `FUSE_SYNCFS` or `FSYNC` of F: snapshot of the fill guards' clock, then the backing steps (`SyncSteps`): syncfs, every backing write so far durable (`SyncBarrier`), or step 25.28f's arm A or C, each step able to fail (`SyncCanFail`), what succeeded persisted (`StepsPersist`) | Sync points | `SyncBacking`, `BeginSync` |
| `SyncClearDirty` | Clear D's dirty row (normal durability) unless no step that persists it succeeded (`CoversD`, `DoneSteps`), or a mutation of D began or ended since the snapshot or is in flight; likewise E's and F's rows; forget `dirty.durable`; a client's request commits as the durable point and replies; a failed step's sync point replies `EIO` | Sync points | `ClearDirty` |
| `CacheDurable` | Step 25.28b: the periodic sync point's durable point of the cache (an fsync of its WAL): every commit so far is durable (`dbOpts` becomes `{dbCur}`). At any moment no request is between two syscalls, which covers where the code runs it: at the end of a sync point, after a request's reply and before the next request is read | Sync points (the cache's durable point) | `MakeCacheDurable`, `RunDueSyncPoint`, `sqlite3::Connection::MakeDurable` |
| (fsync, fsyncdir, first step), `FsyncReply` | Step 25.28b: the kernel's FSYNC of the file a name holds (`fsync`, step 12.8) or its FSYNCDIR of D (`fsyncdir`): the fsync passed through (`FsyncOnly`: what the regime's fsync makes durable, nothing more), then the cache's durable point (`CacheDurable`'s effect; `FsyncedCacheDurable` checks it, `known_bugs/fsync_skips_durable_point` leaves it out) and the reply. A sync point of a file, with no syncfs, the dirty set stays (`FsyncSyncPoint` is FALSE; `known_bugs/sync_by_file_fsync` sets it) | Sync points (fsync) | `DirCacheFS::Fsync`, `Fsyncdir`, `FsyncFd`, `FsyncDir` |
| (write, first step), `WriteSyscall`, `WriteReply` | Step 12.8: a write of new contents to the file a name holds, through its writable open (passthrough; `ENOENT` if the name holds none), then the reply. It changes the file's data only, which no record of D's covers (the open's phase 1 and release are the file's, not modelled); it gives the crash regimes data to reorder | | `fuse_dispatch.cc` WRITE through passthrough |
| `InterruptArrives` | With `Interrupts` (step 22.5): the kernel's FUSE_INTERRUPT for a request in flight arrives, at any step, once (in the safety configurations, only where its next step reads it: `CanArriveWhereItMatters`). Nothing changes but the request's `intr`; it goes on to its next interruption point | Cancellation | libfuse's `do_interrupt` (`SessionLoop::Drain`) |
| `Interrupt` | An interruption point finds the request's interrupt arrived (`RN_probe` of a listing that has an entry: `AtInterruptionPoint`). It probes no further name and replies what is known (`ListingEndsFrom`). Nothing else ends early: a lookup or a mutation resolves its one name, and a listing its first. An obligation (step 22.5): at an interruption point an interrupted request has no other step (`Proceeds`, in `At`). No other step looks for an interrupt, and no request of the model replies `EINTR` (row F3068) | Cancellation | `CheckInterrupted` (`dcfs/interruption_point.h`), `SessionLoop` |
| `Crash` | A kernel crash or power loss (`PowerLoss`: each disk keeps any of its possible states, the backing filesystem's from `BCrash` under its regime, and that is now all there is) or a daemon crash (`DaemonCrash`: the disks keep everything, but nothing more is durable than before, step 12.6b); memory is lost. `Next` takes it as `CrashServing`, `CrashRecovering` (from `Restart` to `ProbesDone`) and `CrashStopping`, so that coverage shows each fires. On `MC_small.cfg` (one crash, starting up) `CrashRecovering` can only follow a clean shutdown, an empty recovery; `MC_recovery.cfg` (two crashes) has a crash during the recovery of a dirty database (step 12.6). The locks a crashed daemon held go in this one step; `instance.tla` releases them one at a time ([The instance model](#the-instance-model)) | Crashes, power loss and recovery | |
| `Restart`, `Recover`, `StartRun`, `ProbesDone` | Start again. After a clean stop on the same boot (`~fm.reboot`) over the same instance of the backing filesystem (`~fm.newinst`: the unique mount id), the start is as if dcfs had never stopped (`StartTrusts`): it forgets nothing and makes no request to the backing device; the dirty rows it carries are cleared by the running rules (a sync point at a request; an atime-only row by its own). Otherwise (an unclean stop, a power loss, a remount) `RecoverDirty` (one transaction; it may also make unknown any present dentry, standing for those that point at dirty children, which the model does not track: `RecoverForgetting`; after a crash of the daemon alone, on the same boot and instance with no dead connection alive, only for the rows the crashed run touched: the ones it carried from an orderly stop and never marked again, `carried`, are carried once more (`CarriedAcross`; `known_bugs/carry_touched_row`, `known_bugs/crash_rows_carried`); it keeps the dirty set, which only a sync point clears: step 12.6b). Then `clean_shutdown = 0` with kSync, then (after `InitRoot`'s fill) the probe of the recovered rows ends (russ, 2026-12-22: "Ok to your option 2 recommendation") | Recovery; Startup | `StartRun`, `RecoverDirty`, `Startup` |
| `BeginShutdown`, `StopFlag` | Unmount, `clean_shutdown = 1` with kSync unless a writer's hold outlives the stop (`StopKeepsF`: then it only syncs the commits before it), exit. No checkpoint: SQLite's own, when the last connection closes, decides nothing here. No sync of the backing filesystem: the dirty set stays (russ, 2026-12-22: "One thing we should optimize around here is avoiding spinups during shutdown") | Shutdown; What the clean-shutdown flag adds | `FinishRun` |
| `BackingStop(flag)`, `Remount` | F1442: `FS_IOC_SHUTDOWN` through dcfs, at any moment no request is between two syscalls (`StopFlags`, none outside `MC_stop.cfg`): it fixes the state a remount will find (`StopStates`: `{bCur}` for `default`, which freezes first; `BCrash` for `logflush` and `nologflush`) and counts against `MaxCrashes`. While stopped, a sync point's steps all fail (`FailOpts`). The administrator's remount, while dcfs is down, makes the backing filesystem the stop's state and a new instance (`fm.newinst`); a power loss while stopped does the same (`PowerLoss`); a start over a filesystem still stopped counts against `MaxCrashes` too. The model keeps `bCur` moving after the stop (a mutation may still succeed in it), which only adds behaviours: neither a remount nor a power loss keeps it | `docs/plan/notes/fs-ioc-shutdown-2026-12-19.md` | `DirCacheFS::Ioctl`, `SyncfsMadeDurable`, `StartRun` |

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
| `CleanMeansNoWriterRow` | invariant | `clean_shutdown = 1` is never durable together with a writer's row (a held_inodes row with a mutation's row) a dead mount may still write through. Since the stop makes no sync, it no longer means an empty dirty set |
| `StopSafe` | invariant (F1442) | While the backing filesystem is stopped, every database state a crash may leave recovers to a correct cache of the state the stop left (`StopState`), which the remount gives the next start. A remount is not a `CrashStep`: `DirtyBeforeChange` and `ClearOnlyAfterSync` check it as any other step, and it passes them (it rewinds `bCur` only over changes whose marks are already dirty, and changes no mark) |
| `NoClearWhileStopped` | action property (F1442) | While the backing filesystem stays stopped, a dirty mark goes only at the `ClearDirty` of a sync point whose steps ran before the stop (`sstop`, recorded at `S1From`) |
| `GuardsBalanced` | invariant | `FillGuards::inflight` is the number of requests between their phase 1 and their `End` (an interrupted mutation releases its guard) |
| `RecoveryIdempotent` | invariant | Recovery may crash and start again (FSCQ's crash condition for recovery, step 12.6): while it runs (from a crash to `ProbesDone`), every database state a crash may leave recovers to a correct cache whatever a crash left of the backing filesystem. It is `CrashSafe` restricted to the recovery modes, named for what a crash during recovery relies on (recovery's own commits never leave a state it cannot start from again: `known_bugs/recover_clears_dirty_first`). Checked by `MC_small.cfg` and `MC_recovery.cfg` (in the large configurations `CrashSafe` already covers it) |
| `TypeOK` | invariant | Every variable has the expected shape |
| `EffectAtSyscall` | action property (`[][A]_vars`, step 12.7) | SibylFS's call, effect, return: what another request would see of D (`Observed`: each name and D's attributes from the cache where it knows them, else from the backing filesystem) changes only at a step that is a mutation's backing syscall, the actions `CreateSyscall`, `UnlinkSyscall` and `RenameSyscall` themselves (not merely a step from their pc: an interrupt there would be no effect point); never at a phase 1, a phase 3, a fill, or a step of a request with no syscall. A request takes its syscall at most once, so it has at most one effect point (a failed syscall has none). Checked on every transition: the observer reads D between any two steps. It follows from `CacheNeverWrong` and `BackingAtSyscall` (where the cache is correct, `Observed` is the backing filesystem); stated for what it says about requests, and for a change that breaks the cache's correctness at the wrong step |
| `BackingAtSyscall` | action property | While serving, the backing filesystem changes only at a mutation's syscall (a crash may undo unsynced changes: no request's effect). It holds by construction (only the syscall actions write `bCur`); it is the statement the other two rest on |
| `CacheLearnsAtCommit` | action property | The cache learns (a name it did not know, D's attributes) only at a commit of what a request read: a resolve's, a population's, an attribute fill's, a mutation's phase 3 (the actions), or, in trace validation, the fills the code makes outside a request slot (`OutOfSlotFill`, `Trace.cfg`: `GetattrWhole`). With `EffectAtSyscall`, a fill's effect is on the cache only and changes nothing anyone sees |
| `ReplyObservable` | action property (step 12.7b) | SibylFS's observation: every reply is one the backing filesystem gave. A mutation that reached its syscall replies that syscall's result (success, `EEXIST`, `ENOENT`); an answer (a lookup's entry or negative entry, a listing, D's attributes, an unlink's or rename's `ENOENT` from its resolve) is what the backing filesystem answered at some instant between the request's call and its reply; `EAGAIN` comes only from a request that had no effect (and `EINTR` from none: `NeverEintr`). See [Replies](#replies-what-replyobservable-quantifies-over) for the exact quantifier and the errno classes |
| `RefusedOnlyForAnOverlap`, `NotRefusedUnderTheLock` | action properties | An unlink's or rename's phase 1 does not verify (`Refused`: it waits to resolve again, or replies `EAGAIN` in the known bugs) only where a change of D's entries overlapped its resolve; with the kernel's lock, never |
| `UnlinkNeverRefused`, `RenameNeverRefused` | action properties (P6-S1) | No unlink, no rename replies `EAGAIN`, with the kernel's lock or without it (`docs/design.md`, "waiting or ... retrying without bound"). On the reply step: the VIEW forgets an idle slot's reply |
| `RenameObservedAtomic` | action property (P6-S1) | At a rename's syscall, what other requests see of D's names (`Observed`) changes exactly as the backing's renameat2 changes them (`RenamedNames`: the swap for an exchange, a new object at the source name for a whiteout; nothing on failure); at any other step of an in-flight rename, its two names change only at another request's syscall. No partial rename is ever visible |
| `RenameErrorAtomic` | action property (P6-S1) | From a rename's failed syscall to its reply, what other requests see of its two names is the backing's, and the reply is the syscall's error; a rename whose syscall succeeded replies success, whatever phase 3 could record (row F330) |
| `RenameCrashAtomic` | invariant (P6-S1) | `CrashRefines` with equality on the names: whatever a power loss leaves, what dcfs serves of D's names after recovery is exactly what the backing was left with |
| `DotDotFollows` | invariant (P6-S7) | The `..` of a moved directory: for every directory object the backing names, the cache holds at most one present row of it, and that row is in the directory (D or E) the backing has it in; while serving, and after any recovery of any state a crash may leave. It follows from `CacheNeverWrong` and `CrashSafe`; stated for what it says (`known_bugs/rename_recover_keeps_e` breaks it) |
| `RenameReplies` | temporal (P6-S1; `MC_rename_liveness.cfg`) | `\A p \in Procs : ps[p].kind = "rename" ~> ps[p].pc = "idle"`: every rename replies, under `RequestFairness` (`MaxMutations` bounds the renames that can make it wait) |
| `RecoveryTerminates` | temporal | `(mode # "up") ~> (mode = "up")`: after any crash or shutdown, the daemon gets back to serving (recovery always terminates) |
| `InterruptBound` | invariant (over the ghost `nsys`, step 22.5) | After its interrupt arrives, a request takes at most `Run(kind)` more backing syscalls before it replies (4 for a rename, 3 for a create, an unlink and a readdirplus, 2 for an attribute change and a readdir, 1 for the rest, a lookup among them); a listing without the kernel's lock one more for each mutation beside it. See [Timely interrupts](#timely-interrupts-step-225) |
| `NeverEintr` | invariant (row F3068) | `\A p \in Procs : ps[p].rep.e # "EINTR"`: no request replies `EINTR`, as no wait on a local disk ends for a signal (but for an open on NFS, which is not in the model: "Timely interrupts") |
| `QuietStepsUncounted` | action property (step 22.5, round 3; `MC_interrupt_liveness.cfg`) | no step from a pc of `QuietPcs` counts a backing syscall, which `CanArriveWhereItMatters` relies on (`<=`: a reply or a crash resets the slot) |
| `InterruptedReplies` | temporal (step 22.5) | `\A p \in Procs : ps[p].intr ~> ps[p].pc = "idle"`: an interrupted request eventually replies (or goes with a crash), under `RequestFairness` |
| `InterruptActedOn` | action property (step 22.5; restated for rows F3068 and F3120) | a listing that is interrupted at its interruption point does not probe the name: `RNProbe` is not its next step |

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
`ENOENT`, `EEXIST`, `EAGAIN`, `EINTR`, `EREFUSED` and `ENOSPC`.
`EREFUSED` (P6-S1) is every other error of a rename's syscall
(`ENOTEMPTY`, `EACCES`, `EXDEV`, a full backing filesystem's `ENOSPC` or
`EDQUOT`, ...), which changes nothing and which the model does not tell
apart (`RenameCanRefuse`). `ENOSPC` is a rename whose phase 1 a full cache
database refused (`Phase1CanFail`). Every other errno (`ENOTEMPTY`, `EACCES`,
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
- **`EAGAIN`** reports that nothing happened: it is allowed only from a
  request that had no effect point, that is no syscall that succeeded (a
  readdir that gave up, and no unlink or rename since P6-S1, whose phase 1
  waits instead). **`EINTR`** is held to the same, for the known bugs: an
  interrupt after a syscall that succeeded (`BugInterruptAfterSyscall`)
  breaks it. The model's own requests never reply it (`NeverEintr`).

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
missing End stays visible only to the harness's tests of a `Setattr` and
to the proofs of the other two
(`//tools/parser_proof:change_copy_two_files_proof_test` and
`change_fallocate_proof_test`). Reaching them needs a trace of each
file's attributes against this model (a file as an inode with no names),
not only of each directory's.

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

**Barriers.** A completed barrier makes durable what it orders. A
sync point of this model (a program's `DCFS_IOC_SYNC`; the periodic one ran it
too before row F3061) runs `syncfs` (`SyncBarrier` =
`Syncfs`: the sequence becomes `<<bCur>>`, in every regime), unless a
configuration picks one of step 25.28f's arms (below), `"each"` the code's. The
kernel's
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
  tests found it: one kind of sequence first used an fsync of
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

**The sync arms (step 25.28f).** `SyncArm`
picks the periodic sync point's backing steps: `"syncfs"` (the code before row
F3061), `"A"` (an fsync of each directory whose row is dirty, under
`"ext4"`, `"xfs"` or `"btrfs"`), `"C"` (a btrfs transaction commit,
`BTRFS_IOC_START_SYNC` then `BTRFS_IOC_WAIT_SYNC`) or `"each"` (row F3061,
the code: a point is the fsync of one object, D, E or
F, and `ClearDirty` of its row alone, so that requests run between two
objects; only that object leaves `Context::dirty.durable`,
`StaysDurable`). `Trace.tla` replays both a program's `syncfs` and a point of
one object (a `sync_begin` line with `object`, then `fsync`). A client's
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

**The kernel's writeback clock (step 25.28f).** ([The writeback
model](#the-writeback-model) has the write, the commit and a failure of
either apart, for every object.) `"aged"` needs it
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
| `limitations/idle_journal_abort` (`limitation_idle_journal_abort_test`, small; 137 states, host TLC, 2026-11-16) | create f; a sync point; power loss | the sync point's `syncfs` returned and cleared the dirty set, yet the create is lost | ext4 | a `syncfs` that persists nothing (`SyncBarrier <- AbortedSyncfs`) | `CrashSafe` violated: the case is an ext4 whose journal aborted while idle and no journal handle started since. In Linux v6.18, a journal's own abort sets no emergency state until the next handle starts (`ext4_journal_check_start`), and `ext4_sync_fs` looks at that state; taking every `syncfs` so over-approximates, soundly for a limitation. Measured (`test/qemu/guest/kernel_facts_test.cc`, `AbortedJournalFactsTest`, Linux 6.12, 6.18 and 7.3): `sync_blockdev` reports the failed write once per device, to whichever `syncfs` reaches it first, by any process; the root's fsync and `statfs` report nothing. So the sync point has a signal only if nothing else synced the device first |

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
times in the tables below are from the full run of `tools/bazel test
//formal/...` on 2026-10-18, at load 19 (all 250 tests passed); the
earlier values some rows quote ("on the earlier base") date from before
steps 22.5 and 25.28b and the rebase onto 25.34.

Only a listing makes D complete (step 22.7), so in a configuration without
`readdir` and `readdirplus` D is never complete: `MC_phase1.cfg`,
`MC_rename2.cfg`, `MC_rename2_small.cfg`, `MC_rename2_small_nolock.cfg`,
`MC_rename2_twice_nolock.cfg`, `MC_rename2_erename.cfg`,
`MC_rename_liveness.cfg`, `MC_rename_fail_liveness.cfg` and
`MC_probe_fail.cfg`.

`LongNames` (step 12.24) is the set of names longer than the backing's
`f_namelen` (`Context::name_max`). A lookup of one never reads the cache:
it is resolved alone (`RN_probe`) whatever the listing, and nothing is
populated. Every configuration but `MC_long_names.cfg` sets it to `{}`.

| Configuration | Test (tier) | Bounds | States | Time |
|---|---|---|---|---|
| `MC_small.cfg` | `small_test` (medium) | 2 names, 2 slots, 2 mutations, 1 crash, kernel lock, all request kinds (the attribute change included, step 12.11), all invariants, the three effect-point properties (step 12.7; also in `MC_recovery.cfg`, `MC_liveness.cfg` and `MC_interrupt.cfg`, and in `Trace.cfg`: every recorded trace is checked for them) and `ReplyObservable` (step 12.7b; also in `MC_recovery.cfg`, `MC_large.cfg`, `MC_nolock.cfg`, every `MC_interrupt*.cfg` and `Trace.cfg`), and `NotRefusedUnderTheLock` | 1,942,244 (1,869,733 before D's entries clock `eseq`) | 7 min at load 14 (2026-10-25; 6.1 min at load 19 for 1,869,733; 12 min at load 13 for 1,479,307, 2026-10-08) |
| `MC_phase1.cfg` | `phase1_test` (medium) | 2 names, 2 slots, 2 mutations, no crash, kernel lock; unlinks and renames with the guard events that hold no lock of D (`UnlockedDKinds`, F's opens, releases and setattrs); `NotRefusedUnderTheLock` (also in `MC_small.cfg`, with every kind that holds the lock), all invariants of D and F and the four action properties | 730,599 | ~3 min at load 7 (2026-10-25) |
| `MC_recovery.cfg` | `recovery_test` (medium) | 1 name, 1 slot, 2 mutations, 2 crashes (one can come during the recovery of a dirty database: steps 12.6, 12.6b), all request kinds, all invariants and properties | 42,479 | ~12 s |
| `MC_stop.cfg` | `stop_test` (medium) | F1442: as `MC_recovery`, with 2 crashes, `StopFlags <- AllStopFlags` (a stop, the daemon serving over it, its failed clean shutdown, the remount, the next start); plus `StopSafe` and `NoClearWhileStopped`. Every remount reaches only states a power loss also reaches (TLC's coverage: 0 new of 1,160 at 2026-12-19): a stop adds no outcome to the next start while its sync points fail | 65,329 | ~6 s |
| `MC_stop_ext4.cfg` | `stop_ext4_test` (medium) | F1442: `MC_stop.cfg` with `Reorder = "ext4"` | 77,402 | ~15 s |
| `MC_stop_atime.cfg` | `stop_atime_test` | stop, F open | 161,722 (2026-12-20, the late close after a power loss reading nothing; 161,740 before) | ~11 s |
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
| `MC_rename2_twice.cfg` | `rename2_twice_test` (medium) | P6-S7: `MC_rename2.cfg` with one slot, renames, readdirs and sync points and 2 plain renames (`PlainRenameOnly`): phase 1's fast path across D and E, after a first rename makes D durably dirty; from the mutation run (`Phase1Known`) | 167,664 (35,382, depth 50, without a readdir, when a lookup listed D) | 10 s (2026-12-28) |
| `MC_rename2_twice_nolock.cfg` | `rename2_twice_nolock_test` (medium, long) | P6-S7: `MC_rename2_nolock.cfg` with lookups and renames (`RenameLivenessRequests`) and 2 plain renames (`PlainRenameOnly`): a lookup of E's name overlapping a rename across D and E after a first rename moved D's guard clock ahead of E's; from the mutation run (`RNProbe`'s snapshot) | 587,254, depth 51 | 3 min 28 s (2026-11-03) |
| `MC_interrupt.cfg` | `interrupt_test` (medium) | as small with `Interrupts`, 1 mutation; plus `GuardsBalanced` and `InterruptBound` (step 22.5) | 2,020,001 (2,128,304 while an interrupt ended a population) | 82 s (2026-12-28) |
| `MC_long_names.cfg` | `long_names_test` (medium) | as small with `LongNames = {"b"}`, 1 mutation | 535,805 (429,426 on the earlier base) | 1.8 min at load 19 (2026-10-18) |
| `MC_bad_time.cfg` | `bad_time_test` (small) | a statx of D may report a time that is no time (`BadTimeMayBeChosen <- BadTimeCanBeChosen`, the slot's `rdBad`) next to a create, two getattrs, no kernel lock; the fill takes D's attributes to unknown and the reply is the raw value; `NoBadTimeRow` | 3,592 | a few seconds (2026-11-18) |
| `MC_bad_time_file.cfg` | `bad_time_file_test` (small) | as `MC_bad_time.cfg` for the file F: a statx of F may report a time that is no time (`rdBad`): the held fill and the refresh record nothing of it and take F's row to unknown; opens, releases, getattrs and a create (of D's name), 2 changes, no crash; `FileExact` among the invariants, and `NoBadTimeRow` over D's, E's and F's rows | 13,120 | 1 s (2026-12-10) |
| `MC_bad_time_borndirty.cfg` | `bad_time_borndirty_test` (small) | as `MC_bad_time_file.cfg` for F's create (`RecordNewChild`) and lookup (`RecordChild`) fills: F not yet there, its create, lookups and getattrs, the kernel's lock, 2 changes, no crash; `BornDirty` and `NoBadTimeRow` among the invariants | 792 | under 1 s (2026-12-10) |
| `MC_probe_fail.cfg` | `probe_fail_test` (small) | a lookup's probe may fail with EIO (`ProbeMayFail <- ProbeCanFail`) next to a create, no kernel lock; the lookup records nothing and replies EIO | 3,151 | about 7 s (2026-11-08) |
| `MC_fill_ends.cfg` | `fill_ends_test` (medium) | a getdents64 may give a part of the names (`FillMayEnd <- FillCanEnd`; F3068, F3120), so a listing goes out in parts; the record of an absence may fail (`AbsenceMayGoUnrecorded`; without the look for a change since, `CanFill` in `JustGone`, `ServedFromCacheIsCurrent` is violated); lookups, both listings, creates and unlinks, 1 change, 1 crash, no kernel lock | 3,654,166, depth 54 | 3.8 min (2026-12-28) |
| `MC_fill_ends_change.cfg` | `fill_ends_change_test` (medium) | the same with 2 changes, no crash and no readdirplus | 1,209,649, depth 39 | 41 s (2026-12-28) |
| `MC_interrupt_muts2.cfg` | `interrupt_muts2_test` (large) | as small with `Interrupts`, no crash (a mutation after an interrupted one); `ReplyObservable`, `InterruptBound` | 3,601,778 (4,065,817 while an interrupt ended a population; 2,309,161 before F3068's never an `EINTR`; 892,708; 3,908,815 with arrival anywhere) | 2.4 min (2026-12-28) |
| `MC_interrupt_nolock.cfg` | `interrupt_nolock_test` (large) | as nolock with `Interrupts`, 1 mutation; `ReplyObservable`, `InterruptBound` | 9,443,027, depth 48 (15,642,358 while an interrupt ended a population) | 8.3 min (2026-12-28) |
| `MC_interrupt_liveness.cfg` | `interrupt_liveness_test` (medium) | step 22.5: `FairSpec`, no VIEW; 2 names, 1 slot, every kind, 1 mutation, 1 crash; `InterruptBound`, `InterruptedReplies`, `InterruptActedOn`, `NeverEintr` (the reply ghost keeps only `EINTR`: `RecordReply <- RecordEintr`) | 658,150 | 102 s (2026-12-28) |
| `MC_interrupt_liveness_slots.cfg` | `interrupt_liveness_slots_test` (large) | as `MC_interrupt_liveness.cfg` with 2 slots (another request can hold the thread), 1 name (so no rename), no crash | 196,629 (110,435 on the earlier base) | 6.1 min at load 19 (2026-10-18; 14.5 min at load 55) |
| `MC_interrupt_erename.cfg` | `interrupt_erename_test` (small) | row F1513: as `MC_interrupt_liveness.cfg` for a rename of E within its parent: one slot, that rename alone, interrupted before or after its syscall; no VIEW | | |
| `MC_phase3_fail.cfg` | `phase3_fail_test` (medium) | row F1513: a phase 3 that fails whole (`Phase3CanFail`) for a create, a linkcreate, an unlink and an attribute change of D (and a rename of D in its parent), kernel lock, 2 slots, 1 crash; every property, lookups and listings reading what the failure left | | |
| `MC_phase3_control.cfg` | `phase3_control_test` (small) | row F1513: the passing control of `known_bugs/phase3_attrs_unowned` and `_seq_only`, in their bounds (a create and a rename of D in its parent, 2 slots, 2 mutations) | | |
| `MC_interrupt_files.cfg`, `MC_interrupt_borndirty.cfg` | `interrupt_files_test`, `interrupt_borndirty_test` (medium) | step 22.5: as `MC_atime.cfg` (with writes and FSYNCs) and `MC_borndirty.cfg` with `Interrupts`, 2 changes, no crash: with `InterruptBound` and every invariant of the two | 318,519; 92,664 | 47 s; 9 s (2026-12-28) |
| `MC_atime.cfg`, `MC_atime_concurrent.cfg`, `MC_atime_crash.cfg` | `atime_test`, `atime_crash_test` (medium), `atime_concurrent_test` (large) | the file F (step 23.8; [Access times of a file](#access-times-of-a-file-step-238)) | 2,257,586; 2,232,692; 316,876 on 2026-12-19, unknown on read with the late close and the dead connection (334,826; 373,534; 29,322 at step 23.11: F's setattrs also move the ghost `fs`; 260,871, 292,824, 29,322 at step 23.8b's corrected `View`; before it 263,848, 297,308, 29,950, the first two depending on TLC's workers) | 2.3 min; 5.2 min; 1 min on remote, 2026-12-19 |
| `MC_borndirty.cfg`, `_ext4`; `MC_borndirty_nolock.cfg`, `_nolock_ext4`; `MC_borndirty_recovery.cfg` | `borndirty_*_test` (medium; `borndirty_ext4_test` large) | step 23.11 ([Born-dirty create](#born-dirty-create-step-2311)) | 326,482; 444,106; 116,224; 138,762; 3,288 (275,962; 382,710; 89,998; 108,724; 3,054 on the earlier base) | 39 s; 1.4 min; 32 s; 44 s; 7 s (load 19, 2026-10-18) |
| `MC_crash_ext4.cfg`, `MC_crash_metaprefix.cfg` | `crash_ext4_test`, `crash_metaprefix_test` (medium) | step 12.8: the two weaker backing regimes; 2 names, 1 slot, 3 mutations, 1 crash, lookups, readdirs, getattrs, creates, unlinks, renames, attribute changes of D and syncs (the litmus configurations have the writes and FSYNCs); all invariants, `CrashRefines`, the effect-point properties and `ReplyObservable` | 1,768,005 (ext4), 1,472,227 (metaprefix) (402,796 and 335,050 without a readdir, when a lookup listed D; 356,954 and 292,044 on the earlier base) | 1.1 min, 41 s (load 19, 2026-10-18) |
| `MC_sync_ext4_a_keep.cfg`, `MC_sync_ext4_a_fsync.cfg`, `MC_sync_xfs_a_keep.cfg`, `MC_sync_xfs_a_fsync.cfg` | `sync_ext4_a_keep_test` and the others by name (medium) | step 25.28f's arm A under ext4 and xfs, `WrittenFileSync` `"keep"` and `"fsync"`, every backing step able to fail; 1 name, 2 slots, 2 mutations, 1 crash, D's creates, F's setattrs, sync points, the client's FSYNC of F (and `FUSE_SYNCFS` in ext4's `"keep"`); every safety invariant and property, `ClientSyncCacheDurable`, `CleanNotBehind` and `ClearedMeansSynced` (step 25.28f's clock), `PeriodicPointHasWork`, and `SyncPointEmpties` under `"fsync"` | 164,227, 151,633, 74,244, 137,549 | 2.1 min, 1.6 min, 1.6 min, 2.6 min (ten at once, 2026-11-16) |
| `MC_sync_btrfs_c_keep.cfg`, `MC_sync_btrfs_c_fsync.cfg`, `MC_sync_btrfs_c_flush.cfg`, `MC_sync_btrfs_c_setattr.cfg` | `sync_btrfs_c_keep_test` and the others by name (medium) | arm C under btrfs: every fset a write without flushoncommit (`"keep"`, `"fsync"`), with it, and a setattr; otherwise as arm A's; `WrittenBitSound` in `"keep"` and with flushoncommit; `SyncPointEmpties` but in `"keep"` | 83,631, 88,624, 46,864, 46,864 | 2.6 min, 1.8 min (ten at once), 43 s, 58 s (thirty at once, 2026-11-16) |
| `MC_sync_btrfs_c_keep_mixed.cfg` | `sync_btrfs_c_keep_mixed_test` (medium) | arm C under btrfs, `"keep"`, each fset a write or a setattr (`FSetWrites <- WriteOrSetattr`: the row's written bit decides what the commit covers); 1 name, 2 slots, 2 mutations, 1 crash, F's fsets, sync points, the client's FSYNC of F, every backing step able to fail; every safety invariant and property, `WrittenBitSound` | 34,938 | 44 s (thirty at once, 2026-11-16) |
| `MC_sync_ext4_a_keep_born.cfg`, `MC_sync_ext4_a_fsync_born.cfg`, `MC_sync_btrfs_c_keep_born.cfg` | `sync_ext4_a_keep_born_test` and the others by name (medium) | step 25.28f with born-dirty create: F not yet created (`FInitExists <- NotYet`); 1 name, 1 slot, 2 mutations, 1 crash, F's create, lookups, setattrs, getattrs, a cold open, reads, its release, sync points, the client's FSYNC of F, every backing step able to fail; arm A under ext4 `"keep"` and `"fsync"`, arm C under btrfs `"keep"`; every safety invariant and property, `BornDirty`, `LostRowProbed`, `CleanNotBehind`, `ClearedMeansSynced`, `PeriodicPointHasWork` (and `SyncPointEmpties` under `"fsync"`) | 62,282, 179,156, 80,360 | 1 min, 1.1 min, 1 min (ten at once, 2026-11-16) |
| `MC_sync_ext4_a_keep_bound.cfg`, `MC_sync_xfs_a_keep_bound.cfg`, `MC_sync_btrfs_c_keep_bound.cfg` | `sync_ext4_a_keep_bound_test` and the others (small) | reach witnesses: 1 slot, D's create (its row drives the point: F's row alone drives none), F's setattr (on arm C, F's write: `FSetWrites`, no flushoncommit), sync points, no crash; expected: `SyncPointEmpties` is violated (F's row left dirty by a sync point with nothing in flight) | 158 each | 3-4 s (thirty at once, 2026-11-16) |
| `MC_sync_ext4_a_aged.cfg`, `MC_sync_xfs_a_aged.cfg`, `MC_sync_btrfs_c_aged.cfg` | `sync_ext4_a_aged_test` and the others by name (medium) | step 25.28f: `WrittenFileSync` `"aged"` with the kernel's writeback clock (`WritebackClock`), its test the clock's (`AgedByClock`), F's row a write (arm C without flushoncommit), every backing step able to fail; 1 name, 2 slots, 2 mutations, 1 crash, F's writes, sync points, the client's FSYNC of F; no create of D's (with it and 2 slots, 328,615 states under btrfs in 5 min 09 s on one worker, load 18, 2026-11-16: the `aged_free` ones have it with 1 slot); every safety invariant and property, `CleanNotBehind`, `ClearedMeansSynced`, `SyncPointEmpties` and `PeriodicPointHasWork` | 21,454, 21,454, 32,026 | 25 s, 27 s, 32 s (twenty-six at once, 2026-11-16) |
| `MC_sync_ext4_a_aged_free.cfg`, `MC_sync_xfs_a_aged_free.cfg`, `MC_sync_btrfs_c_aged_free.cfg` | `sync_ext4_a_aged_free_test` and the others by name (medium) | `"aged"` with its test free (`FsyncChoices`: each periodic point may fsync F or keep its row, whatever the clock says), every fset a write (arm C without flushoncommit), every backing step able to fail; 1 name, 1 slot, 2 mutations, 1 crash, D's create (its row drives points that keep F's row), F's writes, sync points, the client's FSYNC of F; every safety invariant and property, `CleanNotBehind`, `ClearedMeansSynced`, `WrittenBitSound` and `PeriodicPointHasWork` (with `SyncPointEmpties` added, ext4's is violated at 1,926 states: the choice bites) | 9,650, 8,366, 9,411 | 11 s, 7 s, 10 s (fifteen at once, 2026-11-16) |
| `MC_sync_ext4_each.cfg`, `MC_sync_xfs_each.cfg`, `MC_sync_ext4_each_born.cfg`, `MC_sync_ext4_each_mapping.cfg` | `sync_ext4_each_test` and the others by name | row F3061: arm `"each"` in the bounds of `MC_sync_ext4_a_fsync.cfg`, `MC_sync_xfs_a_fsync.cfg`, `MC_sync_ext4_a_fsync_born.cfg` and `MC_sync_ext4_a_mapping.cfg`; every safety invariant and property of theirs but `SyncPointEmpties` (a point empties one object's row) | 127,410, 113,966, 1,412,654, 1,047,569 | 9 s, 8 s, 99 s, 30 s (on remote, 2026-12-23) |
| `MC_sync_ext4_a_mapping.cfg`, `MC_sync_xfs_a_mapping.cfg`, `MC_sync_btrfs_c_mapping.cfg` | `sync_ext4_a_mapping_test` and the others by name (large) | row F3025: `"aged"` with its test free, so that a point may fsync F or keep its row, with writable mappings of F and a dead mount's writers and mappings ("fmap"); 1 name, 1 slot, 2 mutations, 1 crash, D's create, opens for writing, writes and setattrs of F, sync points, the client's FSYNC of F, every backing step able to fail; every safety invariant and property of `MC_sync_*_aged_free.cfg` and `MC_atime_mapping.cfg`, and `UnseenStoreBit` | 1,355,821, 1,212,290, 1,262,499 | 33 s, 40 s, 34 s (16 workers, on remote, 2026-12-23) |
| `MC_sync_ext4_a_aged_atime.cfg`, `MC_sync_xfs_a_aged_atime.cfg`, `MC_sync_btrfs_c_aged_atime.cfg` | `sync_ext4_a_aged_atime_test` and the others by name (medium) | as the `aged` ones with 1 slot and F's access time: getattrs, opens, reads, releases, writes, sync points, the client's FSYNC of F; the exception of `CleanNotBehind` is taken | 30,930, 30,930, 32,684 | 32 s, 30 s, 23 s (thirty at once, 2026-11-16) |
| `MC_sync_ext4_a_aged_window.cfg`, `MC_sync_xfs_a_aged_window.cfg`, `MC_sync_btrfs_c_aged_window.cfg` | `sync_ext4_a_aged_window_test` and the others (small) | reach witnesses: 1 slot, F's write, sync points; expected: `ClearDropUnreached` is violated (F's write durable through `KernelWriteback`, the point's fsync of F and its `ClearDirty`, which a power loss may still drop) | 91 each | 2-4 s (twenty-six at once, 2026-11-16) |
| `MC_sync_ext4_a_aged_atime_window.cfg`, `MC_sync_xfs_a_aged_atime_window.cfg`, `MC_sync_btrfs_c_aged_atime_window.cfg` | `sync_ext4_a_aged_atime_window_test` and the others (small) | reach witnesses: 1 slot, a getattr, a cold open, reads, sync points; expected: `AtimeLossUnreached` is violated (every power loss keeps an access time the database may drop the mark of) | 460 each | 3 s (load 14-18, 2026-11-16) |
| `MC_sync_ext4_a_clock_*.cfg`, `MC_sync_xfs_a_clock_*.cfg`, `MC_sync_btrfs_c_clock_*.cfg` | `sync_ext4_a_clock_wb_loss_test` and the others by name (small) | reach witnesses of the kernel's clock, `"aged"` with its test free: 1 slot, F's writes, sync points; expected, one each: `WritebackInPointLossUnreached` (`KernelWriteback` between a young point's steps and its `ClearDirty`, then a power loss), `YoungPointsUnreached` (two points while F's change stays young; `ClockWitness`), `WritebackTwiceUnreached` (two `KernelWriteback`s with no point between; `ClockWitness`) is violated | 137, 155, 251 each | 3-7 s (nine at once, 2026-11-16) |
| `MC_litmus_*.cfg` | `litmus_*_test` (small) | step 12.8: the litmus tests that must hold (`MClitmus.tla`; [the table](#the-backing-filesystems-crash-consistency)); 1 slot, 1-2 names, a fixed program of 2-3 mutations and an fsync or FSYNCDIR, 1 crash; every invariant and property besides | 761-1,874 each | seconds |
| `no_stronger/*.cfg` | `no_stronger_than_*_test` (small) | step 25.28b: what those fsyncs do not guarantee, pinned ([Changing the model](#changing-the-model)); the same bounds, `LitmusOK` alone, the counterexample expected | 761-1,037 each | seconds |
| `MC_durability.cfg` | `durability_test` (small) | step 25.28b: [The durability model](#the-durability-model) | 66350 (18580 before a point had steps, 2026-12-23; 578 before row F1062's writeback settings, 2026-12-18; 472 before the owed sync, 558 before step 25.28d's poison, 2026-12-18; 764 before row F1581's `stuck`, 2026-12-17; 440 before the sticky `failed` and `fsynced`, 2026-10-18) | seconds |
| `MC_durability_zero.cfg` | `durability_zero_test` (small) | row F1062: the same with the kernel's periodic writeback off and on | 66650 (18635 before a point had steps, 2026-12-23) | seconds |
| `MC_cachefs_wal_ext4.cfg`, `MC_cachefs_wal_xfs.cfg`, `MC_cachefs_wal_btrfs.cfg`, `MC_cachefs_wal_btrfs_nocow.cfg` | `cachefs_wal_ext4_test` and the others by name (small) | [The cache filesystem's WAL](#the-cache-filesystems-wal): 2 database pages, 3 frame slots, 3 commits, 2 power losses, repeated commits, the start's checkpoint | 58,103, 58,103, 38,398, 58,103 | 4-5 s (remote, 2026-12-17) |
| `limitations/cachefs_wal_ext4_writeback.cfg`, `limitations/cachefs_wal_ext4_nojournal.cfg` | `limitation_cachefs_wal_ext4_writeback_test`, `limitation_cachefs_wal_ext4_nojournal_test` (small) | [The cache filesystem's WAL](#the-cache-filesystems-wal), regimes the contract does not name: 1 database page, 2 frame slots, 3 commits, 1 power loss; `CrashSound` expected violated | see the tests | seconds |
| `MC_cachefs_wal_ext4_larger.cfg` | `cachefs_wal_ext4_larger_test` (medium) | the same on ext4 with 4 slots and 4 commits | 1,142,506 | 58 s (remote, 2026-12-17) |
| `MC_cachefs_wal_ext4_sync_fails.cfg`, `MC_cachefs_wal_btrfs_sync_fails.cfg` | `cachefs_wal_ext4_sync_fails_test`, `cachefs_wal_btrfs_sync_fails_test` (medium) | row F3273: the first bounds where an fsync may fail and dcfs may end with no record of it (`SyncFails`, `Kills`; [A sync that fails](#the-cache-filesystems-wal)) | 3,341,208, 1,839,941 | 129 s, 91 s (remote, 2027-01-01) |
| `MC_instance*.cfg` | `instance_test`, `instance_kill_test`, `instance_hand_test`, `instance_start_test` (small) | step 12.30: [The instance model](#the-instance-model) | see there | see there |

`small_test` (large) and `nolock_small_test` (medium,
step 12.12a) run `MC_small.cfg` and `MC_nolock_small.cfg` with TLC's
`-coverage` and fail if an action that the committed report in
`coverage/` shows taken is taken by no step any more (`tlc_test`'s
`coverage` attribute); `rename_nolock_test` (P6-S1, 2 min 56 s
alone) does it for `MC_rename_nolock.cfg`, where a rename's syscall fails
(`RenameFailed`, `RenameFailed2`), its phase 3 fails
(`RenamePhase3Failed`) and its phase 1 waits (`RenameWait`; `UnlinkWait`
is in `nolock_small`'s report). `rename2_small_nolock_test` and
`rename2_small_test` (P6-S7, 3 min 08 s and 1 min 07 s alone)
do it for the two small two-directory configurations: the refresh of E
in a rename's phase 3 across D and E (`RenameDirStatE`) and a
rename's failures, with lookups overlapping it in the first and E's sync
point and recovery in the second. `atime_concurrent_test`
(large) and `phase3_fail_test` (medium), row F1513, do it for
`MC_atime_concurrent.cfg` (F's setattrs' phase 3, `FileSetPhase3Stat` and
`FileSetEnd`) and `MC_phase3_fail.cfg` (`CreatePhase3Failed`,
`UnlinkPhase3Failed`, `AttrChangePhase3Failed`), which no other report
reaches. The reports list the actions taken by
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
anywhere: fairness can tell the two apart. `nsys` stops at more than
`InterruptBound` allows any request (`MostCounted`), so that a model whose
request reads on without end has an end itself. With
`Interrupts` off, `intr` and `nsys` stay `FALSE` and 0, and the other
configurations' state counts are unchanged.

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
| `effect_before_syscall` | a phase 1 that records a removal's outcome (the names absent) instead of marking them unknown (step 12.7; `MarkUnknown <- MarkAbsentEarly`) | `EffectAtSyscall` | a lookup finds a; an unlink of a runs phase 1: a reads absent while the backing filesystem still has it |
| `commit_with_the_syscall` | not the code (row F3273): a create whose phase 1 and syscall are one step (`C1From <- CommitWithTheSyscall`) | `CommitChangesNoBacking` | the create of a |
| `effect_after_syscall` | crash F3 again (`BugCreateKeepsParentAttrs`), checked for its effect point (step 12.7) | `EffectAtSyscall` | a getattr records D's attributes; a create of a: phase 1 leaves them valid, so its syscall changes nothing others see; the refresh's fill does, after the syscall |
| `reply_after_failed_syscall` | not historical (step 12.7b): a failed mutation that replies success after re-resolving its name (`FailedReply <- FailedReplyOK`) | `ReplyObservable` | a exists (o1); a create of a: phase 1, its syscall fails with `EEXIST`; it ends and re-resolves a; it replies success, while the backing filesystem answered `EEXIST` at its only effect point. Every record stays right, so no invariant sees it |
| `bad_time_recorded` | not historical (F799): a fill records the attributes of a statx whose time is no time, as valid ones (`BadTimeRecorded <- BadTimeIsRecorded`, with `BadTimeMayBeChosen <- BadTimeCanBeChosen`) | `NoBadTimeRow` | a getattr's statx reports a bad time (`rdBad`) and its fill commits the row with those attributes and the ghost `attrBad`; `CacheNeverWrong` cannot say it, the value being the backing's own. Every fill commits a row's attributes through `DAttrs`, `EAttrs` or `FAttrs`, which set the ghost from what was committed and the read's `rdBad`, whatever chose to commit; `BadTimeRecorded` only selects the recording |
| `bad_time_recorded_file` | not historical (F799): `bad_time_recorded` with only F's requests (opens, releases, getattrs) | `NoBadTimeRow` | an fgetattr's refresh (or a release's held fill) reads a bad time and commits F's row with those attributes and the ghost `fattrBad` |
| `probe_error_as_absent` | not historical (step 24.10, D2): a lookup whose probe of the name fails with EIO records the name absent and answers ENOENT (`ProbeErrorSurfaces <- ErrorAsAbsent`, with `ProbeMayFail <- ProbeCanFail`); without the kernel lock | `CacheNeverWrong` | a lookup finds a absent; a create of a makes a; a second lookup of a probes it, the probe fails, and the lookup records a absent while a exists |
| `fill_ends_unprobed_absent` | not historical (F3068): a listing's record leaves the names it did not probe with no row (`UnprobedRow <- NoRowOfTheUnprobed`, with `FillMayEnd <- FillCanEnd`) | `CompleteNeverHides` | a exists; a readdir reads D's names and records them; D is complete and a has no row |
| `fill_ends_part_as_all` | not historical (F3068): the known names of a listing with unknown ones replied as the whole (`KnownPart <- ListRes`, with `FillMayEnd <- FillCanEnd`) | `ReplyObservable` | a and b exist; a readdir has probed a alone, and the reply says that a is all |
| `recovery_keeps_listed` | not historical (F3120): a start after a crash leaves the listed names of a dirty directory as they are (`UnknownIfRow <- UnknownUnlessListed`) | `CrashSafe` | a readdir lists D after a create of a, so a is listed; the crash undoes the create, and the recovery keeps a |
| `listed_for_known` | not historical (F3120): a request that needs a name's object takes a listed name for a known one (`Unprobed <- UnprobedIfUnknown`) | `ServedFromCacheIsCurrent` | a exists; a readdir lists D; a lookup of a is answered from its row, which says nothing of the object |
| `reply_unknown_as_negative` | not historical (step 12.7b): a lookup whose probe the guard refuses to record answers from the cache, its unknown row taken for a negative entry (the `kUnknown` that `LookupOrPopulate` must never return; `ResolveCommit <- ResolveUnknownAsNegative`); without the kernel lock | `ReplyObservable` | a exists (o1); a lookup of a probes it (reads o1); a create of a runs phase 1 (a unknown); the probe cannot be recorded (a mutation in flight), and the lookup replies a negative entry: a existed at every instant between its call and its reply. The answer is not served from a known record and changes none, so no invariant sees it |
| `recovery_clears_dirty` | the start takes the recovered rows out of the dirty set when its probe ends, with no syncfs since the crashed run's backing syscalls (step 12.6b's first version; `ProbesDone <- ProbesDoneClearing`) | `CrashSafe` | a lookup finds a; an unlink of a: phase 1, syscall; a daemon crash (the unlink not yet durable); the start, whose probe clears D's dirty row; a lookup records a absent: a power loss may now bring a back while D is not dirty |
| `stopped_sync_clears` | not historical as a stop (F1442), historical as 6.12's ext4 (step 24.4): a sync point over a stopped backing filesystem whose steps count as done (`StoppedSyncFails <- StopIgnored`) | `StopSafe` | a create of a (phase 1, syscall, phase 3); a stop with `logflush` or `nologflush` that keeps the state without a; a sync point's steps and its `ClearDirty` take D out of the dirty set: the remount brings back the state without a while the cache says a is present |
| `recover_clears_dirty_first` | `RecoverDirty` in two transactions, the first emptying the dirty set (step 12.6; put in by overriding `Recover` with `RecoverClearsDirtyFirst` from the configuration, no `VIEW`) | `RecoveryIdempotent` | a create of a: syscall, probe, phase 3 (a recorded present); a crash keeps that database and the backing filesystem before the create; the start's first transaction empties the dirty set: a crash may now keep a database that says a is present, with nothing left to make recovery forget it |
| `sync_during_mutation` | a sync point cleared the dirty rows of mutations in flight (a [finding](#findings) of this model, fixed in plan step R4) | `CrashSafe` | a create of `b`: phase 1 (D dirty, kSync); a sync point: syncfs; the create's syscall, probe and phase 3 (`b` recorded), and its end; the sync point clears D's row. A crash may now keep that database and lose the unsynced create, and recovery has nothing to forget. (Keeping only the inodes in flight at `ClearDirty` would not help: the create had ended.) |
| `readdirplus_unlocked` | Readdirplus listed after a suspension point without checking completeness again (a finding, fixed in R4); without the kernel lock | `ServedFromCacheIsCurrent` | a readdir populates D (`a` present, complete); a readdirplus finds D complete with its attributes unknown and goes to statx D; a create of `a` begins (phase 1: `a` unknown); the readdirplus fills D's attributes and lists the present rows: none, while `a` exists |
| `rename_stale_source` | Rename's phase 3 linked a source resolved before phase 1 without verifying it (a finding, fixed in R4); without the kernel lock | `CacheNeverWrong` | a rename of `b` over `a` resolves `o2` and runs phase 1; a rename of `a` over `b` probes `a` (`o1`); the first rename's renameat2 and phase 3 (`a` -> `o2`); the second's probe cannot be recorded but answers `o1`; it resolves `b` (absent), runs phase 1 and renameat2 (which moves `o2`), and phase 3 records `b` -> `o1`. Found in `MC_nolock_small.cfg`'s bounds and, since P6-S1, in `MC_rename_nolock.cfg`'s (`known_bug_rename_stale_source_rename_nolock_test`, 99,496 states, 16 s) |
| `interrupt_after_syscall` | not historical (Phase 22): interruptible between the backing syscall and phase 3, cancelling by putting the resolved name back | `CacheNeverWrong` | a rename of `a` over `b` resolves `a`, runs phase 1 and renameat2; interrupted before phase 3, it puts `a` back, which the backing filesystem no longer has |
| `interrupt_undo` | not historical: an interrupt before the syscall puts the resolved name back instead of leaving it unknown; without the kernel lock | `TriState` | a rename of `a` runs phase 1; a create of `a` runs phase 1 (in flight); the rename, interrupted before its syscall, puts `a` back while the create is in flight |
| `interrupt_leaks_guard` | not historical: an interrupted mutation that never `End`s | `GuardsBalanced` | a create's phase 1; interrupted before its syscall, it replies without `End` |
| `interrupted_listing_goes_on` | not historical (rows F3068, F3120): a listing that has an entry probes the next name though it is interrupted (`Sees <- ListingGoesOn`) | `InterruptBound` | a readdir reads D's names, a and b; its interrupt arrives; it probes both |
| `interrupt_ignored` | not historical (step 22.5): interruption points that never see the interrupt (`Sees <- SeesNothing`): Phase 22's model, whose `Interrupt` was a step that may happen | `InterruptActedOn` (action property) | a readdir has probed one of two names; its interrupt arrives before the other's probe (`RN_probe`, the interruption point); it probes it all the same |
| `interrupt_not_replied` | not historical (step 22.5): an interruption point that stops the request, which never replies (`InterruptReplies <- InterruptNeverReplies`; the kernel waits for a reply even for a SIGKILLed caller); deadlock checking off (`CHECK_DEADLOCK FALSE`; `stuck_request_is_a_deadlock.cfg` has one slot and expects the deadlock): every listing can end up stuck; no `VIEW` | `InterruptedReplies` (temporal) | a readdir has probed one of two names; its interrupt arrives; at the interruption point it has no step left |
| `phase1_reads_every_guard_event` | The phase-1 verification an unlink and a rename had (every guard event of D since the resolve, none in flight; `ResolveSnapshot <- GuardSnapshot`, `Phase1Verifies <- Phase1VerifiesGuards`); with the kernel lock | `NotRefusedUnderTheLock` | an unlink of `a` resolves it; a rename of D within its parent begins (no lock of D); the unlink's phase 1 does not verify and waits to resolve again (`U_wait`) though `a` holds what it resolved |
| `rename_drops_dst_early` | not historical (P6-S1): a rename's phase 1 records the destination absent instead of unknown (`RenameMarks <- DropDstEarly`); without the kernel lock | `RenameObservedAtomic` | a rename of `a` over an existing `b`: its phase 1 makes `b` missing in a step that is no syscall, while the backing filesystem has `b` until the renameat2 |
| `rename_keeps_src_known` | not historical (P6-S1): a rename's phase 1 marks only the destination unknown (`RenameMarks <- KeepSrcKnown`); without the kernel lock | `RenameObservedAtomic` | a rename of `a` to `b`: at its renameat2 the backing filesystem moves `a`, but the cache still answers `a` with the object it resolved, so `a` is seen in both places |
| `rename_whiteout_records_absent` | not historical (F321): a RENAME_WHITEOUT's phase 3 records the source's name absent as for a plain move (`WhiteoutEntry <- AbsentWhiteout`); one crash-free run | `CacheNeverWrong` | a whiteout rename of `a` to `b`: the backing filesystem leaves a whiteout at `a`, the cache answers `a` missing |
| `rename_phase3_before_syscall` | not historical (P6-S1): phase 3's outcome written at phase 1, never undone when the renameat2 fails (`RenameMarks <- Phase3AtPhase1`); without the kernel lock | `RenameErrorAtomic` | a rename with `RENAME_NOREPLACE` over an existing name (or one that fails with `EREFUSED`): phase 1 writes the renamed names, the renameat2 fails, the backing filesystem keeps both names and the cache serves the rename that did not happen |
| `rename_stale_source_observed` | `rename_stale_source` again, in `MC_rename_nolock.cfg`'s bounds, checked for `RenameObservedAtomic` alone (P6-S1's mutation run: the property's second conjunct had no cell of its own; `known_bug_rename_stale_source_observed_test`) | `RenameObservedAtomic` | phase 3 of a rename links the source another rename moved: the rename's name changes in a step that is no syscall, though its syscall step, and so the first conjunct, was right |
| `rename_reply_ok_after_failure` | `reply_after_failed_syscall` (`FailedReply <- FailedReplyOK`) in `MC_rename_nolock.cfg`'s bounds, checked for `RenameErrorAtomic` alone (P6-S1's mutation run: the second conjunct had no cell of its own; `known_bug_rename_reply_ok_after_failure_test`) | `RenameErrorAtomic` | a rename with `RENAME_NOREPLACE` over an existing name: its renameat2 fails with `EEXIST`, it re-resolves and replies success |
| `phase1_reads_every_guard_event_eagain` | the same bug with the refusal as the model had it before P6-S1 (`Phase1Refusal <- ReplyEagain`; P6-S1's mutation run: `Refused`'s EAGAIN disjunct had no cell; `known_bug_phase1_reads_every_guard_event_eagain_test`), with the kernel lock | `NotRefusedUnderTheLock` | as above, but the unlink's phase 1 replies `EAGAIN` instead of waiting |
| `rename_ignores_failed_phase1` | not historical (row F330): with the cache database full, a rename whose phase 1 could not be recorded is made all the same (`Phase1Failure <- Phase1FailureIgnored`); without the kernel lock | `CacheNeverWrong` | a rename of `a` to `b`: phase 1 fails, the renameat2 moves `a`, and the cache still knows both names as they were |
| `rename_reply_enospc_after_success` | not historical (row F330): with the cache database full at phase 3, a rename that happened replies `ENOSPC` (`R3FailedReply <- R3FailedReplyFull`); without the kernel lock | `RenameErrorAtomic` | a rename of `a` to `b` whose renameat2 succeeded and whose phase 3 failed replies an error |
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
| `phase3_attrs_unowned`, `phase3_attrs_seq_only` | not historical (row F1513): a mutation's phase 3 records D's attributes without asking whether it still `Owns` D (`DirAttrsOwned <- DirAttrsUnowned`), or with the guard's `seq = mseq` half alone (`<- DirAttrsSeqOnly`), in `MC_phase3_control.cfg`'s bounds | `CacheNeverWrong` | a create reads D's attributes after its syscall; a rename of D in its parent (`drename`) runs phase 1 and its syscall; the create records what it read |
| `phase3_f_attrs_unowned`, `phase3_f_attrs_seq_only` | not historical (row F1513): the same for a setattr of F (`FAttrsOwned <- FAttrsUnowned`, `<- FAttrsSeqOnly`) | `CacheNeverWrong` | two setattrs of F; one records the statx it read after the other's syscall changed F |
| `linkcreate_failed_phase3_eexist` | not the code (row F1513): a linkcreate whose phase 3 fails replies `EEXIST` as a create's does, where `DirCacheFS::Link` replies 0 (`CRecFailedReply <- CRecFailedEexist`) | `ReplyObservable` | the linkcreate's syscall succeeds, so only its success is a reply the backing witnesses |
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
| `sync_each_keeps_durable` | not the code (row F3061): arm `"each"`, the object whose row a point cleared stays in `Context::dirty.durable`, as the others rightly do (`StaysDurable <- NeverLeaves`) | `CrashSafe` | a create in D, D's fsync and its row cleared, another create, whose phase 1 takes the fast path at normal durability |
| `sync_unseen_store_no_bit` | not the code (row F3025, the plan before it): arm C under `"btrfs"`, the row's written bit set by the writes dcfs sees alone (`UnseenStoresMark <- NoUnseenStoresMark`) | `ClearedMeansSynced` | F opened for writing, mapped and closed, a point fsyncs F and clears its row, a setattr marks it again with no bit, a store through the mapping, its munmap and the last FORGET, a point whose commit clears the row |
| `sync_dead_open_no_bit` | not the code (row F3025, the plan before it): arm C, the start's row for a file a dead mount may store to made without the bit (`DeadOpenRow <- DeadOpenRowNoBit`) | `ClearedMeansSynced` | the same mapping, the row cleared, a daemon crash, the start, a store through the dead mapping, the dead connection gone, a point whose commit clears the row |
| `sync_mark_no_allowance` | not the code (step 25.28f): `CleanNotBehind` without its exception (`AtimeMarkDropped <- NoMarkAllowance`), `"aged"` under `"ext4"`, arm A | `CleanNotBehind` | F's getattr (its row clean), a cold open marks the row at normal durability, a read stamps the access time; a power loss may keep the stamp and the database before the mark, clean and behind |

### Premises: every property bites (step 12.12a)

A property that nothing shows can fail may be vacuous or mis-stated (the
audit's G8). Each `premise_*_test` (small) runs a configuration of a
module that breaks the property, checking that property alone, and
expects its violation. Most reuse a known bug or a limitation, whose own
test checks another property first; eight needed a new variant.

| Property | Module | Bites on |
|---|---|---|
| `CompleteNeverHides` | dcfs | `tristate_f4_restore_complete` |
| `CrashRefines` | dcfs | `crash_f1_phase1_not_durable` (two names, two mutations): it is not redundant by construction, as the audit feared it might be in one-name configurations |
| `DurableSetSound` | dcfs | `borndirty_sync_keeps_durable` (F's clause) |
| `CleanMeansNoWriterRow` | dcfs | `stop_clears_writer_row` (the stop recorded clean though a writer outlives it; its configuration checks what the rule is for, `CacheNeverWrong`) |
| `CacheLearnsAtCommit` | dcfs | `interrupt_undo` |
| `InterruptBound` (on a mutation) | dcfs | new `interrupt_run_one_lower` (`Run` one lower for a create, 47 states, and for an unlink, 97), with the arrival of `CanArriveWhereItMatters` |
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
which checks that property alone (`NeverEintr` on `interrupt_undo`,
`QuietStepsUncounted` on `quiet_pc_counted`, `QuietPcs` with a syscall
step's pc; and `known_bug_interrupt_after_syscall_reduced_test` finds that bug
under `CanArriveWhereItMatters` too): `InterruptBound` on
`interrupted_listing_goes_on`, `InterruptActedOn` on `interrupt_ignored`,
`InterruptedReplies` on `interrupt_not_replied`.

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

## Trace validation

Model checking shows that the model keeps its promises; it says nothing
about whether the code does what the model says. Trace validation closes
that gap: the code records its protocol steps while tests run, and TLC
checks that each recorded run is a behavior of the model (the method of
Cirstea, Kuppe and Merz, "Validating traces of distributed programs against
TLA+ specifications", 2024). A trace the model cannot explain fails its
test and names the first event it cannot explain.

```sh
tools/bazel test //dcfs:dir_cache_fs_trace_test     # the forged-request harness (~3 min)
tools/bazel test $(tools/bazel query 'filter("trace_fault_", //dcfs:all)')  # the faults
tools/bazel test //test/qemu:trace_crash_test //test/qemu:trace_power_test \
           //test/qemu:trace_rename_test //test/qemu:trace_create_test \
           //test/qemu:trace_write_test //test/qemu:trace_setattr_test \
           //test/qemu:trace_removed_test
tools/bazel test //test/qemu:trace_crash_test_uml  # a suite on UML, exact (below)
```

Each guest-script suite also has a UML twin, `trace_<suite>_test_uml`
(`tla_trace_test(uml = True)`, rows F4018, F3024): the same traced initramfs
under `uml_runner` with `time-travel=ext`, seeded disks and randomness, as
`cancel_test_uml` runs. The virtual clock drives writeback, FORGET batching
and the sync points, so the recorded traces are the same bytes in every run
(measured 2026-12-21: five runs of each of the seven suites gave one md5 of
the `DCFS-TRACE` lines each), where a QEMU run's counts move by a few. The
runner is the recording's launcher (`uml=true` in the validator's options),
and its output is the serial log. The twins run in the plain build only.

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
  recorder itself (`StartTrace()` in `dcfs/testonly/dir_cache_fs_test_fixture.h`) and
  writes to stdout, which in a unit-test guest is the serial console too.
- `formal/Trace.tla` and `Trace.cfg`: the trace-validation spec. It extends
  `dcfs.tla` and takes one step per event (`TraceNext`'s actions are named
  `T_<model action>`), reading the trace with the CommunityModules `Json`
  module (`ndJsonDeserialize`).
- `formal/trace.bzl` (`tla_trace_test`), in two halves:
  - The recording, the build action `TlaTraceRecord`
    (`tools/trace_record_main.cc`): boots the recording guest and writes its
    serial log, `<test>.serial.log`, and the recorder's lines of it alone,
    `<test>.traces.log`. A guest that fails fails the action: Bazel shows the
    end of its output, says that the test failed to build, and boots the
    guest again the next time.
  - The check, the test itself (`tools/trace_validate_main.cc`): splits
    `<test>.traces.log` into traces, runs TLC on each, and summarizes (valid,
    invalid, where each trace was cut, action coverage).

A change of the model does not boot the guests again. A change of dcfs does, but
where a UML guest then records the same lines, its test is not run again.
`trace_halves` in `test/qemu/BUILD.bazel` pins what each half reads. What is
asked of a test's run (`--test_env`, `--runs_per_test`,
`--nocache_test_results`) does not reach the recording: with
`--//formal:trace_guest_in_test` the test boots the guest itself, as the `noisy`
job has it. A trace that TLC refuses is in a recording that Bazel keeps, so only
that flag tells whether another run of the guest fails too. The whole serial log
of a passing guest:

    tools/bazel build --output_groups=serial_log //test/qemu:trace_create_test

### What a trace is

The model describes one directory. A run touches many, so the recorder
projects it onto every directory at once: each directory has its own
trace, and each trace is checked on its own. A line of the serial log is

```
DCFS-TRACE <trace> <dir> {"i":7,"c":"LookupDecided","ev":"lookup","p":"p1","req":{"k":"unlink","n":"a","m":""},"n":"a","out":"found","key":"k:15.1791271592.42903629","db":{...}}
```

`<trace>` names the run (a harness test, or for a guest boot `e2e` and the
cache database's path, `e2e:/cache/dcfs.db`: every daemon process of the
boot that uses the database appends to one trace, each stamping its lines
with its run number, `"run"`), `<dir>` the directory's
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
(`bedrock/escape.h`), as a JSON string.

### Events

Each event, the model action it stands for (in its directory's trace), and
where `docs/design.md` describes the step. The call sites are commented
with the model step they mark; the rule they follow is that a call comes
right after the code the model's step stands for, with no backing syscall
(under coroutines: no suspension point) in between.

| Event (`ProtocolEvents::`) | Call site | Line | Model action (`Trace.tla`) | `docs/design.md` |
|---|---|---|---|---|
| `RequestBegin` / `RequestEnd` | `fuse_dispatch.cc` (`Serve`): dispatch, reply | `reply` (`errno`, and a lookup's `ans`) | which steps are one request; `T_Reply`: the model's request has replied, with the same errno class and answer (step 12.7b) | Concurrency |
| `Replied` | `fuse_dispatch.cc` (`Serve`), after the reply: the errno sent (`FuseRequest::errno_sent`) | the `reply` line's `errno` | the class of the model's reply | Concurrency |
| `LookupAnswered` | `LookupOrPopulate`, before it returns | the `reply` line's `ans` (a lookup's) | the entry the model's lookup replied | Population policy |
| `GetattrBegin` / `GetattrEnd` | `DirCacheFS::FreshAttr` | `attr_check`, `rdp_attr_check` | `Arrive` of a getattr (`GAFrom`); for Readdirplus's ".", part of its `RDFrom` (`T_ReaddirplusAttrCheck`) | Population policy; Concurrency (fill guards) |
| `LookupBegin` / `LookupEnd` | `LookupOrPopulate` | | a LookupOrPopulate of a lookup, an unlink's or rename's resolve, or a failed mutation's re-resolve | Population policy |
| `RefreshBegin` / `RefreshEnd` | `RefreshAttrs`, `RefreshAttrsFromFd` (also the refresh that ends `DirCacheFS::ReconcileWritten`, step 23.1: a file's, never a directory's, so no directory's trace has a line for it) | `attr_check` (a refresh of unknown attributes that no request of the directory expects) | the statx and fill that end a getattr, readdirplus or mutation; otherwise a getattr of its own | The write-through protocol: Phase 3 |
| `SyncBegin` / `SyncEnd` | `SyncBacking` | | a sync request | Sync points |
| `RereadBegin` / `RereadEnd` | `Startup`'s `RereadRecovered`, around each re-read listing (`ListUntilComplete`) and the names it resolves together (`ResolveNames`), after `RecoveryDone` and only at a start that recovered | the readdir's own lines (`list_check`, `list_resolve`, `populate_read`, `populate_commit`, `reply`) | a readdir (one that only reads the names) or a `readdirmore` (one that probes each) that arrives after `ProbesDone` and is answered (`T_ArriveReaddir` ... `T_Reply`): no action of its own | Startup |
| `LookupDecided` | `LookupOrPopulate`, after the cache read | `lookup` | `LookupStep`, or the `Arrive` of a lookup, unlink or rename (`LKFrom`): served, or `RN_probe` next | Population policy |
| `ResolveProbed` | `ProbeChild` (for `ResolveName`, `ResolveNames`), after its openat and statx | `probe` | `ResolveProbe` | Population policy; Concurrency |
| `ResolveCommitted` | `ResolveName`, `ResolveNames`, after the transaction, for each name | `resolve_commit`; then the `child_fill` lines of its `ChildRowRecorded` | `ResolveCommit`; `T_GetattrWhole` (below) | Population policy |
| `ChildRowRecorded` | `RecordChild` (in a listing's or resolve's transaction), with the code's decision `filled` | `child_fill` (written once the transaction committed), or `unexplained` if it filled against the guard's rule | `T_GetattrWhole` | Population policy |
| `PopulateStarted`, `PopulateRead` | `PopulateDirectory`: after its snapshot and epoch; after its getdents64 | `populate_read` (placed at `PopulateStarted`), each name `unprobed` | `PopulateRead` | Population policy |
| `PopulateCommitted` | `PopulateDirectory`, after phase B | `populate_commit`, with D complete or not; then its `child_fill` lines | `PopulateCommit` | Population policy; Concurrency (completeness epoch) |
| `ListChecked` | `DirCacheFS::ListCached`, when it takes the reply's names from the cache (`complete`) or cannot; `ListUntilComplete`, before and after its population | `list_check` | `ReaddirStep`, or the `Arrive` of a readdir (`RDFrom`) | Population policy (Readdir) |
| `NamesReadAlone` | `ReadNamesAlone`, before it reads: a read for the listing failed (F3126) | a cut, "failed" | none here: `listing.tla`, `ReadAlone` | Population policy (Readdir) |
| `ListResolves` | `ResolveNames`, before each name's probe | `list_resolve`; the names of a transaction one after the other, as the model has them: the lines of each but the first are written with its record, until which it counts as unknown (`TraceRecorder::ResolveCommitted`) | the same, with `RN_probe` next (`RDPartFrom`) | Population policy (Readdir) |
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
| `MutationEnding`, `MutationEnded` | `Mutation::End`: before and after it changes the guards | `end` (`owned`: what `Owns` said; `unrecorded`, row F3291: a removed object's LINK that gave it no row back, so phase 3 recorded nothing) | `CreatePhase3` (`unrecorded`: `T_LinkcreateUnrecorded`, `CreatePhase3Failed`'s effect), `UnlinkPhase3`, `RenamePhase3`, `AttrChangePhase3` (step 12.11: the end of an attribute change); `CreateFailed`, `UnlinkFailed`, `RenameFailed` | Phase 3; Concurrency (`Owns`) |
| `Reresolve` | `ReresolveAfterFailure`, per name | `reresolve` | `RenameFailed2` for a rename's second name | Phase 2 |
| `WritesEnded` | `EndWrites` | | not modelled (a file's; the model has no writable opens) | Writable opens |
| `FileOpened`, `FileReleased` | the end of `DirCacheFS::Open`, `Release`, and of a successful `Create` or `Tmpfile` | (a file's trace: `open`, `release`) | none in `dcfs.tla`; `reval.tla`'s `OpenF`, `ReleaseF` ([below](#trace-validation-of-files)) | Writable opens and the flags |
| `SyncSnapshotTaken` | `SyncBacking`, after `BeginSync` | `sync_begin` | a sync's `Arrive` (`S1From`) | Sync points |
| `SyncfsStarting` | `SyncBacking`, before the syncfs calls | (`unexplained` unless the snapshot came right before) | none: the recorder requires `SyncSnapshotTaken` to be the callback right before it | Sync points |
| `SyncfsDone` | `SyncBacking`, after the syncfs calls | `syncfs` | nothing (the model's syncfs takes effect at S1) | Sync points |
| `SyncCleared` | `SyncBacking`, after `ClearDirty` | `sync_clear` | `SyncClearDirty` | Sync points |
| `CacheMadeDurable` | `MakeCacheDurable`, after the cache's durable point: the periodic sync point's, or an FSYNC's or FSYNCDIR's (step 25.28b) | `cache_durable`, in every directory's trace | `CacheDurable` | Sync points (the cache's durable point) |
| `RunStarting` | `StartRun`, first | `crash` (if the clean-shutdown flag is 0), `restart` | `Crash`, `Restart` (`instance.tla`'s steps, a dying daemon's releases and the umount helper's wait, have no event: the code records none, and `StartRun` comes after the start's instance lock check) | Crashes, power loss and recovery |
| `Recovered` | `StartRun`, after `RecoverDirty` | `recover`, with the keys of the inodes that were dirty (read at `RunStarting`), and `late_close` if a late close read its file ([below](#the-projection-and-why-it-is-sound)) | `Recover`, a dentry made unknown in a clean D only if its object's key is among them; its `LateClose` that of a held F if the line has the field (`TraceLateClose`) | Recovery |
| `RunStarted` | `StartRun`, after its kSync commit | `start_run` | `StartRun` | Startup |
| `RecoveryDone` | `Startup`, after the probe of the recovered rows (step 12.6b) | `recovery_done` | `ProbesDone` | Startup |
| `ShutdownBegin`, `CleanShutdownRecorded` | `FinishRun` | `shutdown`, `clean` | `BeginShutdown`, `StopFlag` | Shutdown |
| `BackingStopped` | `DirCacheFS::StopBacking`, after a forwarded `FS_IOC_SHUTDOWN` stopped the backing filesystem (F1442) | `backing_stop` (`flag`: `default`, `logflush` or `nologflush`) | `BackingStop(flag)`; the next run's `crash` line `T_ExitedUnclean` (only after a run that did not end clean: `trace_crash_after_clean_test`); a `restart` may follow the remount (`RemountRestart`) | A crashed backing filesystem |
| `LifetimeChanged` | after every `++lookups_` (`ReplyEntry`, `Readdirplus`'s entries, `Create`, `Tmpfile`), a successful `Open`, the end of `Release`, each `Forget` and `ForgetMulti` entry, phase 3 of `RemoveChild` and of a rename over an object (`RefreshAfterRename`), and `Startup`'s probe of a recovered row | (a nodeid's trace: `lookup`, `create`, `tmpfile`, `open`, `release`, `forget`, `removed`) | none in `dcfs.tla`; `lifetime.tla`'s ([below](#trace-validation-of-nodeids)) | Row lifetime; mmap after close |
| `Destroyed` | the end of `DirCacheFS::Destroy` | (every nodeid's trace: `destroy`) | `lifetime.tla`'s `Destroy` | mmap after close |
| `Interrupted` | `CheckInterrupted` (`dcfs/interruption_point.h`), when the request being served was interrupted | `interrupt_arrives`, of a listing whose names are not checked yet (`list_check`): the model takes the act with the check; none for a request whose model request has replied, a listing's later entries: the code replies a short listing | `T_InterruptArrives`; an `interrupt` line of a hand-written trace is the arrival and the act (`T_Interrupt`) | Cancellation |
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
  a readdirplus, at a later offset a `readdirmore`, which only traces have (a
  continuation has no "." entry, so it never refreshes D's attributes, but it
  probes the listed names as a readdirplus does); MKNOD/MKDIR/SYMLINK/CREATE
  in D a create; a LINK into D of an unnamed `O_TMPFILE` file a linkcreate
  (`Op::kLinkTmpfile`, which `fuse_dispatch.cc` picks when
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

A step that depends on an object no directory's trace follows:

- a late close (`TraceLateClose`, row F3022). A start ends the holds of
  files that were open when the last run ended (`LateClose`), and one that
  finds its file changed takes the clean-shutdown flag, which every
  directory's `db` shows. A directory's trace has no file, so the `recover`
  line says what the late closes that read their file found, which the
  recorder reads from the rows (`held_inodes` at `RunStarting`, `inodes` at
  `Recovered`), not from what dcfs decided: `"late_close":"moved"` if a file
  has other attributes than the copy its open kept, or the hold has no copy,
  else `"same"`; no field if none read its file. The step is then the
  model's own `LateCloseCode` with an F held so, so the flag must go exactly
  if the field is `"moved"` (`//formal:trace_late_close_*_test`).
  `//formal:late_close_reach_test` (`LateCloseReach.tla`) shows that the
  model has such a start after a clean stop, and
  `AtimeTest.ALateCloseThatMarksTheRowEndsTheCleanShutdown` makes the code
  take it in every run of `//dcfs:dir_cache_fs_trace_times_test`. A late close
  whose statx fails also takes the flag; the model has no failing statx
  there, and such a trace is refused.
- a file kept for a dead connection (`TraceDeadOpen`). A start that finds
  one takes the flag in the commit that makes the file's row a mutation's
  (`DeadOpenRow`), and recovers whatever the last stop. The `recover` line
  says `"dead_open":true` if a hold outlived the recovery, and the step is
  then the model's with a dead connection and an F held; the flag must go
  (`//formal:trace_dead_open_*_test`).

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
  while dcfs is down (`power_test` recreates an unlinked file to stand for a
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
Only steps the model *lacks* are cuts, and each test lists what its traces
may end at: a guest suite each of its cuts, exactly, in
`test/qemu/trace_cuts.txt` (`cut_list` of `tla_trace_test`, a list that
only shrinks: a new cut fails the run, and so does a listed one the run no
longer reaches; each keyed on its category, its detail and the path where
its trace began, not on the event it falls at, whose count differs by a
few from one QEMU run to the next), another test the categories
(`allow_cuts`): any other cut fails it. A daemon's run (its lines carry
run numbers) must also have at least one valid trace of each kind
(`tools/trace_validate.h:CheckRun`), so that a guest that stops writing a
kind fails. A UML run repeats exactly, so it is held to more
(`CheckExact`, row F3024): `test/qemu/trace_exact.txt` pins, per UML suite,
the valid traces and the validated events of each of the four kinds and the
events before each cut, and the run must show exactly those, in both
directions; the failure names the suite, the kind or cut, the expected
number and the actual one. A UML suite with no line there, a kind without
its line, a pin of 0 and a cut not pinned each fail, and the options of a
`uml` test need `exact_list` (and no other test has it), so the check
cannot be dropped silently. The file is neither shrink-only nor grow-only:
a number moves only by an edit that review sees. Still inexact: the QEMU
twins (counts move by a few), and the fault controls and unit guests, which
have no UML path yet. A step the model *forbids* is never a cut: it
is written as a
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
rename's errno from its syscall and its `ENOENT` before phase 1,
`EAGAIN`); otherwise it replies, and `T_Reply`
requires its model request to have replied, so a frame that skipped a step
is rejected there. The reply line carries the errno the request sent
(`errno`: `FuseRequest::ReplyErrno` keeps it and `fuse_dispatch.cc`'s `Serve`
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
`CleanMeansNoWriterRow`: the harness's database never has `StartRun`'s
`clean_shutdown = 0` (DirCacheFSTest starts with `Migrate` and
`InitRoot`), so every harness trace begins with the flag set and goes on
to open files for writing. The
guest tests also name the root directory's trace (`root`), which must have
events and reach the end of the run, its last line the run's final event
(`clean`, with no later line of the run but that step's
for other directories), or end at one of the cuts listed for it
(`root_cuts`; a `gone` line or a cut whose category does not parse never
qualifies). `formal/trace_tests/root_*.log` test these rules. The
categories:

| Category | Why the model cannot follow | Listed for (`trace_cuts.txt`, 2026-12-21) |
|---|---|---|
| `cross-directory-rename` | the model has a rename between D and E since P6-S7 (`MC_rename2*.cfg`), but `Trace.tla` follows one directory's trace, and the recorder writes each directory's trace alone: a rename across two needs the two traces merged into one, with E's attributes, which neither does yet | crash (2), rename |
| `rename-flags` | the model's rename has flags 0, `RENAME_NOREPLACE` and `RENAME_EXCHANGE` (`RenameFlags`, P6-S1) and, in `MC_rename_whiteout.cfg`, `RENAME_WHITEOUT` (F321: not with `RENAME_NOREPLACE`, not across directories, and the old name stays unknown, as in the code), but the trace has not the last (the recorder cuts it), and it never renames a name onto itself | none |
| `link` | the model's objects never get a second name (an unnamed `O_TMPFILE` file's first one is a linkcreate, not a cut); P6-S7's rename moves or swaps names and gives none a second | crash, rename, create, removed |
| `dir-itself` | D named as an object (removed, moved) by a request that resolved one of its names to D (else `unexplained`). P6-S7's directory objects (`DirObjs`) are D's and E's children, never D itself. (`dir-attrs`, a change of D's own attributes, was a category until step 12.11 made it the model's attrchange) | crash, rename (5), removed (6) |
| `boundary` | a refused mount or subvolume boundary is not modelled: a rename never meets a stub in the model (P6-S7 reconsidered it: a stub is a refused name, not a directory a rename moves) | none |
| `out-of-band` | not modelled (`ReconcileAttrs`); also a create whose new name was gone before its probe (it replies `ENOENT` after its syscall succeeded, which the model's guards make unreachable and `ReplyObservable` rejects; only an out-of-band change can do it) | none |
| `invalidated` | a forgotten inode's dentries became unknown (`InvalidateInode` after `ESTALE`) | none |
| `failed` | a syscall error other than create's `EEXIST`, unlink's `ENOENT` and any of a rename's (`EREFUSED`, P6-S1), or a frame that returned an error: the model's syscalls fail only that way, and its requests always finish | none |
| `overlapping-listings` | a listing of D during another listing's reads (the reordering of `populate_read` cannot place both) | none |

The root traces (`e2e:/cache/dcfs.db@1`): `power_test`'s and
`removed_test`'s reach the end of the run; `crash_test`'s ends at its first
cross-directory rename, `rename_test`'s and `create_test`'s at their first
link. `setattr_test`'s and `write_test`'s reach the end too. Following
them further needs the model (or the projection) to have links and
cross-directory renames (renames with flags and syscall failures it has
since P6-S1; the model checks a rename between two directories since P6-S7,
but the trace does not follow one yet).

### The traces

- `//dcfs:dir_cache_fs_trace_test` runs the DirCacheFS tests
  (`dcfs/dir_cache_fs_test.cc` and those of `DIR_CACHE_FS_TRACED_SUBJECTS`) and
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
- `//test/qemu:trace_{crash,power,rename,create,write,setattr,removed}_test`
  run the C++ bodies of those guest tests on the traced daemon
  (`//test/qemu:rename_test_traced` and its like), with the kernel's lock
  (`KernelDirLock` TRUE). Each validates every kind of trace: directories',
  files', nodeids' and identities'. `crash_test` and `power_test` cover crashes
  (a SIGKILLed daemon), recovery and clean shutdown.
  `trace_lifecycle_test` runs `lifecycle_test`; in most runs one of its starts
  after a clean stop has a late close to make (below, "a late close").
- The guests' negative controls: each
  `//test/qemu:trace_daemon_fault_<fault>_test` runs
  `guest/trace_fault_driver_test.cc` on the traced daemon built with one
  link-time fault (`//dcfs`'s `TRACE_DAEMON_WRAPS`), and passes only if
  validation rejects the trace of the kind it breaks: `forget_one_more`
  (a FORGET takes a lookup more) a nodeid's at its `forget`,
  `recheck_blind` (the backing's refusal of a writable open of an
  immutable file hidden) a file's at that `open`, `generation_moves` (a lookup
  gives its row a new generation) an identity's at its next `reply`.
  `//test/qemu:trace_daemon_unfaulted_test` runs the same driver on the
  unfaulted daemon, whose every trace must be valid. The driver drops the
  caches twice and waits, with no timer, until the daemon holds no lookup
  (`lookup_nodes` 0), so every FORGET comes before f's next lookup. Twice
  is enough (Linux v7.3-rc7): a dentry referenced since the last pass
  survives one pass with its reference bit cleared and the next frees it
  (`fs/dcache.c:dentry_lru_isolate`, `DCACHE_REFERENCED`); a parent whose
  last reference a child's kill drops is killed with it
  (`fs/dcache.c:dentry_kill`); and a FUSE inode is evicted, its FORGET
  queued, with its last dentry (`fs/fuse/inode.c`: `drop_inode` is
  `inode_just_drop`). A pass skips an unused dentry only when the trylock
  of its `d_lock` fails (`LRU_SKIP`), and nothing else in this guest takes
  these: an argument about this guest, not a construction, until the UML
  runs of row F4018 repeat exactly.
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
  | `interruption_point_ignored` (step 22.5): an interruption point sees the request's interrupt, and its caller, a listing, carries on to its next probe | `TraceScenarioInterruptedListing` | the next name's `list_resolve`: the model's interrupted listing replies there |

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
| `ResolveProbe`, `ResolveCommit` (of a lookup or a readdir) | harness, power |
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
| `BeginShutdown`, `StopFlag` | crash, power, rename, create |
| a recovering start's re-read (`T_ArriveReaddir` ... `T_Reply`, after `T_ProbesDone`) | crash, power |
| composite `T_GetattrWhole` | harness, crash, power, rename, create |
| `Arrive`: attrchange (`T_ArriveAttrChange`), `AttrChangeSyscall`, `AttrChangeDirStat`, `AttrChangePhase3` (step 12.11; phase 3 one transaction since row F1513) | harness (a chmod and an xattr set of a directory in `CommonRequestsMatchTheModel`), crash |
| `Interrupt` (`T_Interrupt`) | harness (the cancellation tests: a listing before each probe but its first) |

Never taken: **`UnlinkFailed`, `RenameFailed`, `RenameFailed2`**. They need
the name to vanish between the resolve and the syscall, which nothing in
the model can do (see [Changing the model](#changing-the-model): they
report 0 in every configuration too but the rename ones, P6-S1, whose
syscall can fail otherwise), and in the code only an out-of-band
change can, which the model does not have either. The code's failure path
for other errors (`ENOTEMPTY`, `EACCES`, ...) ends the trace with a cut
instead (a finding below).

### How much of the guests' runs is checked

Slice 0 of row F2004 measured it (its note's "Slice 0",
`docs/plan/notes/pure-core-trace-validation-2026-12-21.md`): each traced
guest run prints a table (`TraceTally::Table`, `tools/trace_validate.h`):
of each kind of trace, its lines, traces and events, the events valid
traces hold, the cuts and the lines after them, the lines of no trace, and
TLC's time and states. The share is the events valid traces hold over
every event the traces recorded (before a cut, the cut itself, and after
it); the lines of no trace (a run's lines of a nodeid no process began, a
directory's before its begin) are not in it. Five uncached runs of each
suite, 2026-12-21 (invocation bb0b535b), all kinds together and
directories alone; every trace was valid except `lifecycle`'s (row F3022),
and each suite's cuts were the same in all five runs:

| Suite | Events checked, all kinds | Directories | Cuts | TLC wall s | Guest wall s | Test s |
|---|---|---|---|---|---|---|
| create | 416 of 451, 92 % | 235 of 270, 87 % | 1 | 24 to 33 | 5 to 8 | 44 |
| rename | 1,536 of 1,675, 92 % | 429 of 568, 76 % | 7 | 62 to 77 | 17 | 95 |
| crash | 613 of 617, 99 % | 237 of 241, 98 % | 4 | 43 to 66 | 4 to 9 | 77 |
| power | 842 of 842, 100 % | 465 of 465, 100 % | 0 | 40 to 63 | 4 to 9 | 75 |
| write | 1,103 of 1,103, 100 % | 444 of 444, 100 % | 0 | 100 to 174 | 9 to 16 | 193 |
| setattr | 486 of 486, 100 % | 253 of 253, 100 % | 0 | 21 to 29 | 8 to 12 | 44 |
| removed | 1,021 of 1,028, 99 % | 602 of 609, 99 % | 7 | 142 to 170 | 6 | 177 |
| lifecycle (manual) | invalid in 4 of 5 runs | 104 of 277 in those | 0 | 57 to 67 | 16 to 17 | 86 |

The wall times are the measuring build's, which timed the guest and TLC
(the validator no longer reads the clock); "Test s" is Bazel's time for the
test, the longest of the five.

The counts are run 1's; the events vary by a few from run to run (the
kernel's `FORGET` batching, sync points that follow the writeback clock:
the guests run under QEMU, not UML), the cuts did not. Every file, nodeid
and identity trace of the seven suites was valid and uncut. Each cut is a
step the model lacks (cross-directory rename, link, a mutation of the
directory itself); no run hit `failed`, `out-of-band` or `boundary`.

### Findings of trace validation

Instrumenting the code and validating its traces exposed these places where
the code takes a step the model does not have. None is a safety problem
(each makes the cache know less, never more); each is a gap in the model,
reported here rather than fitted silently.

- **Recovery forgets more than the model's did** (now in the model).
  `RecoverDirty` marks unknown every dentry that points at a dirty
  inode, wherever it is (the inode may have been renamed or unlinked); the
  model had no child objects in the dirty set, so its recovery never
  touched a clean D's dentries. `power_test`'s root trace hit it (the root
  was clean; `a`, `b` and `f` were dirty, so the root's dentries for them
  became unknown). The model's `Recover` now may also make any of D's
  present dentries unknown (`RecoverForgetting`: those whose objects were
  dirty, which the model does not track), and `Trace.tla`'s `T_Recover` is
  that action, restricted by the `recover` line's `dirty_keys` (the keys of
  every inode that was dirty) to dentries pointing at one of them
  (`formal:trace_recover_forgets_*_test`). The new behaviours are a
  superset of the old (`RecoverForgetting(d, {}) = RecoverDirty(d)`), so
  more states are reachable (`MC_small.cfg` reached 687,731 distinct
  states then, more than before) and no invariant or `Bug*` configuration is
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
| `fm.rm` | with `"fretire"`: F is a removed object (no row, the kernel holds it) | `DirCacheFS::removed_` |

| Action | What it does | dcfs |
|---|---|---|
| `fopen` (in `Arrive`) | A cold open makes F's attributes unknown and writes F's `held_inodes` row (with a copy of the attributes if they were current), at normal durability, marking nothing dirty and touching no guard (`OpenMark`); a warm one only counts, unless no writer holds F and the row is missing (`WriterLeavesMark`) | `DirCacheFS::OpenInode` |
| `FRead` | The kernel reads F through an open file: the backing filesystem stamps a new access time, in memory (durable only after a `syncfs`) | passthrough |
| `DeadRead` | `FRead` through a dead mount's open, any mode | passthrough |
| `frelease` (`Arrive`), `FileReleaseStat`, `FileReleaseFill` | The kernel's file is gone. Not the last: only the count (a last writer while a reader stays writes F's `held_inodes` row, `WriterLeavesMark`). The last: `statx` of the held descriptor, then in one transaction the attributes and the end of the hold (the row deleted), clean if they are what the open found current (`ReleaseClean`), else with the row dirty, atime only, and F's guard touched (`HeldFillMark`) | `DirCacheFS::Release`, `FillReleasedAttrs` |
| `fgetattr` (`Arrive`), `FileGetattrStat`, `FileGetattrFill`, `FileRefreshStat`, `FileRefreshFill` | Served from the cache if valid (never while held: `HeldUnknown`); while held, a `statx` of the held descriptor that records nothing (`HeldRead`); else a refresh by handle (a fill, kept unknown if F is held by then: `FAttrs`) | `DirCacheFS::FreshAttr`, `ReadAttrsFromFd` |
| `fset` (`Arrive`), `FileSetSyscall`, `FileSetEnd`, `FileSetStat`, `FileSetFill` | A setattr of F: phase 1 (unknown, a mutation's row, kSync unless durable), the syscall, `End`, the refresh as a fill | `DirCacheFS::Setattr` |
| `SyncClearDirty` | Also clears F's row if it was in the snapshot (`fdirty`), on the same terms as D's, held or not (F's attributes are unknown while held), but not while F is open for writing or kept for a dead connection (`SyncKeepsWriting`) | `ClearDirty` |
| `AtimeExpiry` | Time passes: F's atime-only row reaches the kernel's dirtytime expiry (`fm.expired`), after which it drives a sync point too | `Context::dirty.atime_since`, `atime_expiry`, `PeriodicSync::SyncDue` |
| `KernelWriteback` | Step 25.28f, with `WritebackClock`: F's young change reaches the kernel's writeback horizon, and the inode's writeback and the backing's periodic commit make F's attributes durable (`fm.young` ends) | the kernel (`wb_check_old_data_flush`, then jbd2's commit, xfs's log worker or btrfs's `transaction_kthread`) |
| (sync, first step) | Enabled only if D's or E's row or a mutation row of F may exist, or F's atime-only row has expired (`SyncDriven`): an atime-only row does not drive a sync point before that; step 25.28f: F's row drives one only if the point's steps cover it (`PointSteps`, `HasWork`) | `Context::dirty.any`, `RunDueSyncPoint` |
| `FRetire` | With `"fretire"`: nothing of dcfs's holds F and its last link has gone: its row goes with its dirty, held and xattr rows (`RowGone`): after an unlink's durable phase 1 at normal durability, or, a last release's of a row already unknown, durably (an abstraction: F keeps its name); a removed record answers for it; a guard event of F's; at most `MaxRetires` a run, not counted against `MaxMutations`. From then on `fopen` and `fopenw` of F (through `/proc/self/fd`) commit nothing and only count, a release records nothing, and `FRead` and `FPWrite` change F with no row | `Release`'s `delete_row`, `RetireRemoved`; `OpenInode`, `BeginWriting`, `RecordHeldAttrs` |
| `FRelink` | With `"frelink"`: a LINK of the removed F: its row back, dirty for a mutation, at normal durability, its attributes unknown (a written file's), its held_inodes row exactly when dcfs holds F (`RelinkHeldMark`, no copy; with mappings always, its written hold, and F joins the written-file set: row F3014), its written bit (`RelinkWrittenBit`); a guard event of F's. Also a later resolve's reinstatement after `FRelinkFails` (a relink whose record failed: F stays removed, its name noted, `fm.nm`), and `DestroyReinstates` at DESTROY | `LinkRemoved`, `RecordRelinked`, `ReinstateInode`, `RecordNamedRemoved` (row F3004: the rule, not main's code) |

Properties: `Correct` (so `CacheNeverWrong` and `CrashSafe`) also says
F's cached attributes are never ahead of the backing filesystem's
(`FileOK`: stamps only grow, and a power loss takes the backing filesystem
back to an earlier one); `FileExact` that while F is not held they are
exact, unless a power loss left them behind (`fm.lost`), which a daemon
crash never does; `ServedFromCacheIsCurrent` checks F's cached answers the
same way; `DurableSetSound` and `CleanMeansNoWriterRow` cover F's row.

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

The bisection's question is answered, so its variant views (without
`FSnapView`, with it over the raw clock, without `IdleView`, without
`CrashImage`, and `FSnapView` alone) and their ten runs at 1 and 4
workers were removed (2026-12-20). They had become stale besides: they
copied the 2026-10 shape of `View`, before `ViewWith`, `OptImage` and
`DownImage`. Each run's verdict was its invariants and action properties
on the states it reached, and a `VIEW` only merges fingerprints: every
state and transition TLC checks under one is a real one of `Spec`.
The ground truth had each variant's constants, invariants (and
`FSnapNotAhead`) and action properties, with no `VIEW`, so it checked every
state and transition any of them checked. What stays:

- `atime_view_view_w1_test` and `_w4_test`: `View` itself; under a `VIEW` that
  merged states that are not equivalent, the two worker counts would be
  different explorations.
- `atime_view_unfolded_w16_test`, the ground truth. It had no `VIEW` until
  the stop stopped syncing (2026-12-22). Since then the states without one
  have no end: a start that recovers D's dirty row moves D's epoch if D was
  listed, and nothing bounds how often dcfs stops and starts over a row that no
  sync point cleared. So `UnfoldedView` keeps every variable whole but the
  number of that epoch, of which it keeps whether it is 0, and the slots'
  snapshots of it (`EpochView`'s comment in
  `MC.tla`).
- `atime_view_epoch_w16_test`: that one fold, checked with no `VIEW` at all
  over every state whose path moved the epoch at most three times. One move
  already makes a snapshot differ from the epoch, and more keep it so.

**What runs when.** The two ground truths take 13,807,048 and 25,760,819
distinct states, 3 min 16 s and 3 min 45 s at 16 workers on the executors
(2026-12-24), so the history gate runs them like every other manual test
(`//:presubmit`; Bazel's cache serves them until a file they depend on changes),
and CI's nightly job `formal-nightly` runs them with the rest. Both have the
invariants and properties of `MC_atime.cfg`, and `FSnapNotAhead`.

Neither uses `View`, so neither sees an edit of `View` itself; the pinned
counts do (`atime_view_view_*`, `atime_test`). What they see is a change of
`dcfs.tla` after which a step reads a value `View` forgets. Each fold has a
plant that does so (`known_bugs/view_fold.tla`, `known_bug_view_fold_*_test`),
under smaller constants: `MaxMutations` 2, not 3, and D's epoch at most 2, not
3 (`EpochBoundedSmall`). Every state of the model under those is one of the
full model's. Each plant was run under both sizes, and each configuration found
each of the eleven (steps to the violation at 16 workers, full and small):

| Plant | The fold | Violated | Full | Small | Under `View` |
|---|---|---|---|---|---|
| `epoch` | `EpochView`: the epoch's number, once it is not 0 | `CacheNeverWrong` | not run | 29 | not run |
| `snapshot` | `ESnapView`: a slot's snapshot of it | `CacheNeverWrong` | 14 | 13 | found |
| `clock` | `FSnapView`: F's guard clock and a slot's snapshot of it | `FileExact` | 19 | 17 | not found |
| `idle` | `IdleView`: an idle slot's last reply | `ReplyObservable` | 4 | 4 | found |
| `crash_names` | `CrashImageD`: a dirty D's row after a daemon crash | `CacheNeverWrong` | 11 | 11 | found |
| `crash_attrs` | `CrashImage`: a dirty F's attributes, likewise | `CacheNeverWrong` | 10 | 10 | found |
| `crash_copy` | `CrashImage`: the copy (`fKnown`) of a mutation's row | `CacheNeverWrong` | 13 | 13 | found |
| `reboot_names` | `OptImage`, `DownImage`: a dirty D's row after a power loss | `CacheNeverWrong` | 11 | 11 | found |
| `reboot_attrs` | the same: a dirty F's attributes | `CacheNeverWrong` | 9 | 9 | found |
| `reboot_copy` | the same: every row's copy | `LateCloseIsAClose` | 9 | 8 | found |
| `reboot_carried` | `Uncarried`: the rows a run carried, after a power loss | `CacheNeverWrong` | 13 | 13 | not found |

"Under `View`": the same plant with `VIEW View` and `MaxMutations` 2. Two
are hidden from it whole, which is what the ground truth is for; it finds the
others by a path on which another variable keeps the two states apart.

Why two mutations: the smallest bound that reaches a state where every fold
matters. F's clock needs two: a stale snapshot is taken as current by its
number only if the clock moved in the same run before the snapshot (a setattr;
a release while a dead connection lives does not move it), and it is wrong
only if F changes after the statx (a read). With `MaxMutations` 1 that plant
passes whole (2026-12-23). The others need one or none, and one crash is
enough for all. The epoch's bound of 2 is the 1 at which a snapshot can first
differ, and one recovery more.

**What the pair does not reach** (row F3063). Neither has a mapping, a
second directory, F's name, its capability, a remount or a second slot, so
the folds of those have configurations of their own, each with the variables
whole (`view_*_unfolded_test`), under the view the model's configurations
use, its count pinned (`view_*_folded_test`), and with a plant:

| Configuration | What it adds | Whole | Folded | Plant | Violated | Under the view |
|---|---|---|---|---|---|---|
| `mapping` | `"fmap"`, `"fopenw"`, `"fgetcap"`: `rel` kept as `FHides` | 1,126,252, 11 s | 298,786 | `mapping_rel` | `CrashSafe` | found |
| `dirs` | `ENames`, `"rename"`: `CrashImageE` | 169,100, 3 s | 57,335 | `dirs_names` | `CacheNeverWrong` | not found |
| `born` | `"fcreate"`, `"flookup"`: F's dentry, in a dirty D's row and in a dirty F's | 29,821, 1 s | 16,639 | `born_absent`, `born_present` | `CacheNeverWrong`, `CrashSafe` | found |
| `cap` | `"fgetcap"`: F's capability | 158,402, 2 s | 47,050 | `cap_kept` | `CacheNeverWrong` | found |
| `stop` | `StopFlags`: `Uncarried` after a remount | 547,103, 6 s | 68,069 | `stop_carried` | `CacheNeverWrong` | not found |
| `slots` | two slots: `SlotsView` | 220,580, 4 s | 30,852 | `slots_named` | `TriState` | found |

(Distinct states and TLC's time at 16 workers, 2026-12-27.) The history
gate runs them all (`//:presubmit`). In `mapping` and `cap`, "whole" is
`UnfoldedButClockView`: a writable open moves F's guard clock and nothing
bounds how many there are, so there the clock is folded as in `View`.

The clock's own ground truth in those two is `view_mapping_clock_test` and
`view_cap_clock_test`: the clock whole as well, while it is at most 4
(`ClockBounded`; 2,549,808 distinct states in 34 s and 432,384 in 5 s; the
second also has `"fsetcap"`, without which F has no capability left to lose
once the clock has moved). The plants `mapping_clock` and `cap_clock` have the
clock saturate, as `clock` above, and are found in 12 and 17 steps
(`CacheNeverWrong`). The bound is the least that a snapshot taken after a
writable open, its release and its held fill needs to be overtaken by the last
FORGET: with 3, and `MaxMutations` 1, `mapping_clock` passes. What the
constraint leaves out: what a run of dcfs does once the clock has passed 4
since its start, a second writable open of F after a FORGET for one. Those
states are checked with the clock folded only.

What is left with no ground truth is `SlotsView` with F open: with `"fopen"`
and `"frelease"` too, one mutation and one crash, the slots kept whole had not
ended after 213 million distinct states and 55 minutes (7,983,284 under
`SlotsView`).

`View` forgets a slot's snapshot of D's epoch whole: it is the epoch wherever
it is read, since the population takes it on its way to `PD_commit`, only a
recovery moves the epoch (`RecoverD`), and every slot is empty by then.
`EpochSnapshotCurrent` checks that, in every configuration with the view but
the known bugs (`formal/spec_check/subsumed_runs.h`), whose tests
show that they still find their violation. It is a property of steps: the view
does not tell a state where a snapshot had fallen behind from the one before
it, and TLC checks an invariant only in a state new to the view, but a
property of steps on every step it takes. It has two ways to fail, each shown:
a step moves the epoch under a population
(`premise_epoch_snapshot_overtaken_test`), or a population comes to its commit
with an old snapshot (`premise_epoch_snapshot_entry_test`).

The view also forgets the copy of F's attributes in its `held_inodes` row
(`fKnown`) where nothing will read it: a mutation's row (`CrashImage`),
every state a crash may leave (`OptImage`), and the down state after a
power loss (`DownImage`). Only the late close and the last release read
the copy, and both only from F's held row; `KnownCopyOnlyWhenHeld`, in
every configuration with the view, checks that premise (a copy exists
only in a row with F's held mark). The counts are the same at 1 and 4
workers for every gated access-time configuration (2026-12-19).

`HeldMarkExact` (in `MC_atime.cfg`, `MC_atime_concurrent.cfg`,
`MC_atime_crash.cfg` and both relink configurations) states the held
row's bookkeeping: while dcfs serves with no writer of F, no dead
connection's hold and no last release between its statx and its record,
F has a held_inodes row exactly when it has a row and dcfs holds it. (The
last condition is needed: a writer's last release in flight still holds
F with no held row.)

**Removed F and the relink** (row F3004). A file whose last link goes
keeps its row while dcfs has it open (`Release`'s `delete_row`;
`lifetime.tla`'s `AfterSettle`): a removed F held for reading arises only
by opening the removed object again, through `/proc/self/fd` of a
descriptor that holds it. The relink is of an `O_TMPFILE` file only
(`kcache.tla`, gap 5). Abstractions: F keeps its name in the model (the
names are D's and `kcache.tla`'s business; here F's row, held row, written
bit and access time are at stake), each of the two is one step, F's ctime
and link count are not modelled, the retirement comes with no F request in
flight and no dead connection, and the configurations with it have no
`"fcreate"` or `"flookup"` (an ASSUME). The retirements (at most
`MaxRetires`, 2, per run) and relinks do not count against
`MaxMutations`, so a configuration's reads and writes all fit around a
relink. The retirement is an unlink's (its phase 1 durable, then the
delete at normal durability, as in the code) or a last release's of a
row already unknown (durable, an abstraction: `FRetire` says why). A
relink whose record fails (`FRelinkFails`) leaves F removed with its name
noted; a later resolve gives the row back, which is `FRelink` again at a
later moment, its mark from the holds then; DESTROY gives it back too
(`DestroyReinstates`). What the model decides:

- The relinked row needs F's held_inodes row when dcfs holds F: without
  it a sync point clears the row, a read moves the access time, the
  daemon dies, the start finds no held row and a refresh records the
  unwritten access time clean (`known_bugs/relink_held_unmarked`). The
  rule is "mark iff held": with "and no writer" too it passes as well
  (the mark beside a writer is harmless: the writer's mutation row covers
  F, and the mark is there when the last writer leaves), and DESTROY's
  reinstatement needs the mark for a writer's hold anyway.
- DESTROY's reinstatement of a relink whose record failed
  (`RecordNamedRemoved`) needs both the unknown attributes and the mark.
  With the row current and unmarked
  (`known_bugs/relink_destroy_reinstated_current`) the stop is recorded
  clean though a writer is left; the writer writes and closes; the next
  start finds no dead connection, trusts the row and serves F's old
  attributes.
- A held row with no hold is no error of the cache's: it only makes the
  late close mark F's row atime-dirty. `known_bugs/relink_held_mark_unheld`
  is red on `HeldMarkExact` alone; every other invariant and property of
  `MC_atime_relink_crash.cfg` held with it (2026-12-20, before the second
  round's changes).
- Row F3014: with mappings a relinked F is a written file as a writable
  open's is, so the relink writes F's written hold whoever holds F, and F
  joins the written-file set (`RelinkHeldMark`'s `Mapping` arm, `FRelink`'s
  `kh`): a mapping made through the O_TMPFILE file's writable open
  outlives every open and stores to the relinked F unseen. The code
  cannot tell whether a mapping exists, so it writes that row at every
  relink; the configurations without "fmap" leave the written hold out,
  as `FOpenW`'s, and there the row with no hold is
  `known_bugs/relink_held_mark_unheld`'s bookkeeping finding, harmless as
  said above. No configuration has both (the ASSUME of "Writable
  mappings"), so the `Mapping` arm is unchecked: a limit.
- Reach witnesses (`MC_atime_relink_reach_*.cfg`, each expected
  violated): a relink with a writer open (`RelinkWriterUnreached`), a
  second retirement after a relink with a read or write between
  (`SecondRetireUnreached`), a relink whose record failed
  (`RelinkFailedUnreached`).
- The reads while F has no row need no mark of their own when the row
  comes back: the relink's row is a mutation's, which no sync point
  clears before a syncfs that began after it, and which recovery forgets
  (`MC_atime_relink_crash.cfg` passes with no atime mark at the relink).
- The relinked row's written bit (step 25.28f's `WrittenBitSound`): a write
  not yet written back, made before the retirement or through a writable
  open of the removed F, needs it (without it: retirement, a writable open
  of the removed F, a write, the relink). The code has no such column
  yet: the bit is step 25.28f's design for its arm C, standing for
  "written since the row was last cleared", which a `written_` entry
  implies; with "a relinked object is always a written file" it is set
  at every relink.

Abstractions: F has no names; reads and setattrs both count against
`MaxMutations` and take their stamps from `stamp`; writable opens are
modelled for F only (see above). A shutdown with F open leaves its opens
to the dead mount (`BeginShutdown`: `fm.dlive`, `fm.dw`), whose reads and
writes go on (`DeadRead`, `DeadWrite`) and whose row the stop keeps when a
writer's (`StopKeepsF`); the next start treats F as a dead connection's.

| Configuration or variant | Test | Expected | |
|---|---|---|---|
| `MC_atime.cfg` | `atime_test` (medium) | no error | 1 name, 1 slot, 3 changes (reads, setattrs, D's create), 1 crash; every invariant, `FileExact`, `ReplyObservable`, and step 23.11's three conditions per inode. 2,257,586 distinct states with unknown on read, the late close and the dead connection, 2.3 min on remote, 2026-12-19 (before: 373,304 distinct states at step 25.28b, 37 s at load 19, 2026-10-18 (334,826 on the earlier base; 260,871 at step 23.8b, before the ghost `fs`; 1,457,405 with no `VIEW` then), ~2.5 min at load 15 (2026-10-09)) |
| `MC_atime_concurrent.cfg` | `atime_concurrent_test` (large) | no error | 2 slots, 2 changes, no crash: F's requests and sync points interleaving. 2,232,692 distinct states, 5.2 min on remote, 2026-12-19 (before: 488,270 distinct states at step 25.28b, 1.6 min at load 19, 2026-10-18 (373,534 on the earlier base; 292,824 at step 23.8b). (2 slots with the crash and D's create passed a million states without finishing)) |
| `MC_atime_crash.cfg` | `atime_crash_test` (medium) | no error | `atime_held_fill_no_touch`'s bounds: 2 slots, opens, releases and sync points, 1 read, 1 crash. 316,876 distinct states, 1 min on remote, 2026-12-19 (before: 35,362 distinct states at step 25.28b, 15 s at load 19, 2026-10-18 (29,322 on the earlier base, step 23.8b)) |
| `MC_atime_relink.cfg` | `atime_relink_test` (large, eternal timeout) | no error | a removed F and its relink: 2 slots, opens, writable opens, releases, sync points, one retirement, the relink and its failed-record road, one read or write, no crash; every invariant of `MC_atime_crash.cfg` and `HeldMarkExact`, `WritableOpenUnknown`, `WrittenBitSound`. 3,105,290 distinct states, 8 min 19 s on remote with the executors shared, 2026-12-20 |
| `MC_atime_relink_crash.cfg` | `atime_relink_crash_test` (large, eternal timeout) | no error | with getattrs, 1 slot, two retirements, 4 changes (a read and a write before and after a relink) and 1 crash. 14,005,930 distinct states, 21 min 18 s on remote, 2026-12-20 |
| `MC_atime_relink_reach_*.cfg` | `atime_relink_reach_{writer,second,failed}_test` (small) | each its witness | a relink with a writer open (4 states); a second retirement after a relink with a read between (9); a relink whose record failed |
| `known_bugs/relink_destroy_reinstated_current` | `known_bug_relink_destroy_reinstated_current_test` | `CacheNeverWrong` | DESTROY gives a relink whose record failed its row back current and unmarked: retirement, a writable open of the removed F, the failed relink, the stop (clean), a write through the dead mount, its close, a start that trusts the row |
| `known_bugs/relink_held_unmarked` | `known_bug_relink_held_unmarked_test` | `CrashSafe` | the relink of a removed F held for reading writes no held_inodes row (`RelinkHeldMark <- FALSE`): 15 states: retirement, an open of the removed F, the relink, a sync point (clears the row), a read, a daemon crash, the start (no held row, no late close), a refresh that records the unwritten access time clean |
| `known_bugs/relink_held_mark_unheld` | `known_bug_relink_held_mark_unheld_test` | `HeldMarkExact` | the relink writes a held_inodes row with no hold (`RelinkHeldMark <- TRUE`): 3 states, retirement and the relink |
| `known_bugs/atime_held_fill_no_touch` | `known_bug_atime_held_fill_no_touch_test` | `CrashSafe` | the held fill records and marks the row dirty, but does not touch F's guard (`HeldFillMark <- HeldFillMarkNoTouch`): a sync point that took its snapshot before the release clears the row |
| `known_bugs/atime_fill_while_held` | `known_bug_atime_fill_while_held_test` | `HeldUnknown` | a refresh records F's attributes current while F is held (`FillF <- FillFWhileHeld`) |
| `known_bugs/atime_open_keeps_attrs` | `known_bug_atime_open_keeps_attrs_test` | `FileExact` | a cold open leaves F's attributes current (`OpenMark <- OpenMarkKeepsAttrs`): a read, a daemon crash, and the restart serves the old access time |
| `known_bugs/atime_release_always_clean` | `known_bug_atime_release_always_clean_test` | `CrashSafe` | the last release records clean whatever it read (`ReleaseClean <- ReleaseAlwaysClean`): a read's unwritten access time recorded clean, a power loss |
| `known_bugs/recovery_skips_late_close` | `known_bug_recovery_skips_late_close_test` | `CrashSafe` | the start drops a `held_inodes` row without the late close: a refresh after it records an unwritten access time clean |
| `known_bugs/held_mark_cold_unknown_unmarked`, `known_bugs/held_mark_writer_leaves_unmarked` | `known_bug_held_mark_*_test` | `CrashSafe` | the cold open of a row already unknown, or a writer leaving a reader, writes no `held_inodes` row: the same |
| `known_bugs/late_close_before_gone` | `known_bug_late_close_before_gone_test` | `DeadConnUnknown` | the run stops distrusting F while the dead connection lives (`DeadGoneWhen <- DeadGoneAnyTime`) |
| `known_bugs/stop_ends_live_holds` | `known_bug_stop_ends_live_holds_test` | `CacheNeverWrong` | the stop ends F's written hold without asking whether a mapping of F is left (`NoOpenFileLeft <- NotAsked`): a store through the mapping after the stop is not in what the next start trusts |
| `known_bugs/stop_trusts_abort` | `known_bug_stop_trusts_abort_test` | `CacheNeverWrong` | the stop takes an aborted connection for a superblock that is gone (`StopSeesGone <- AbortIsTheEnd`): a write through an open left on the dead mount is not in what the next start trusts |
| `known_bugs/stop_clears_writer_row` | `known_bug_stop_clears_writer_row_test` | `CacheNeverWrong` | the stop is recorded clean though a writer's hold outlives it (`StopKeepsF <- StopKeepsFNever`): a write through the dead mount removes F's capability, the writer closes, and the start trusts F's row and serves the capability |
| `known_bugs/forget_marks_nothing` | `known_bug_forget_marks_nothing_test` | `ClearedMeansSynced` | the last FORGET of a written F never marks a row a sync point cleared (`ForgetMarks <- NoForgetMarks`) |
| `known_bugs/absent_cap_filled_while_mapped` | `known_bug_absent_cap_filled_while_mapped_test` | `CrashSafe` | a getxattr records F's capability absent while F is only mapped (`AbsentCapFillable <- AbsentCapFillableIfMapped`): a power loss undoes the punch that took it |
| `known_bugs/absent_cap_by_mutation_row` | `known_bug_absent_cap_by_mutation_row_test` | `CrashSafe` | so does a getxattr of one whose row is a mutation's (`AbsentCapFillable <- ByTheMutationsRow`): a sync point in flight clears that row without having flushed the punch |
| `known_bugs/reader_release_records_absent_cap` | `known_bug_reader_release_records_absent_cap_test` | `CrashSafe` | so does a reader's last release of a file only mapped (`ReleaseCap <- ReleaseCapWhileMapped`) |
| `known_bugs/sync_kept_row_drives` | `known_bug_sync_kept_row_drives_test` | `PeriodicPointHasWork` | F's row, kept for a dead connection, drives a periodic sync point (`DrivesWhileKept <- KeptRowsDrive`), which cannot clear it |
| `known_bugs/sync_clears_dead_held` | `known_bug_sync_clears_dead_held_test` | `ClearedMeansSynced` | a sync point clears F's row while the run keeps F for a dead connection (`SyncKeepsWriting <- SyncKeepsWritersOnly`) |
| `known_bugs/late_close_always_clean` | `known_bug_late_close_always_clean_test` | `CrashSafe` | the late close after a daemon crash records clean whatever it read (`LateClose <- LateCloseAlwaysClean`) |
| `known_bugs/reboot_kept_past_start` | `known_bug_reboot_kept_past_start_test` | `CrashSafe` | the boot mark kept past the start, so a later daemon crash's late close records an unwritten access time clean (`StartRun <- StartRunKeepsReboot`) |
| `known_bugs/dead_open_keeps_clean` | `known_bug_dead_open_keeps_clean_test` | `CleanMeansNoWriterRow` | the start that keeps F for a dead connection leaves the clean flag to its last commit (`DeadOpenRow <- DeadOpenRowClean`), as the code did until 2026-12-24: a crash between the two leaves a clean database with a mutation's held row |
| `known_bugs/dead_open_unmarked` | `known_bug_dead_open_unmarked_test` | `ClearedMeansSynced` | the start keeps F's row from becoming a mutation's while a dead connection lives (`DeadOpenRow <- DeadOpenRowNoMut`) |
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
| `LostRowProbed` | invariant | Its consequence: whatever a crash leaves, a row of F whose object the crash may have lost is in the dirty set for a mutation, so the start's probe (`RowsToRecover::mutated`) finds it and deletes it |
| `DirtyBeforeChange` | action property | The dirty set's condition (i) per inode (step 23.10's, re-expressed): every change of the backing filesystem that D's records (its names, its attributes, F's name) or F's (its attributes but the access time) cover comes when every database state a crash may leave has that inode dirty for a mutation, or (for F) no row; an access time when F's mark is committed |
| `ClearOnlyAfterSync` | action property | Condition (ii): a mark goes (or F's becomes atime-only) only when nothing it covers is unsynced and nothing of the inode is in flight; F's whole mark only when F is not open either |
| `CommitChangesNoBacking` | action property (row F3273) | A step that commits changes nothing of the backing filesystem. So a COMMIT that fails, but that a power loss leaves, comes to a state that the same commit comes to when it succeeds: the run serves nothing after the failure (`durability.tla`) |
| `RecoveryForgetsDirty` | invariant | Condition (iii): recovery forgets D's names, F's name and D's attributes for a dirty D, F's attributes for a dirty F, and its dentry for one dirty for a mutation (row F3029) |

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
`sync_during_mutation` (D's) and on `atime_release_always_clean`'s
`ReleaseClearsMark` (F's);
`RecoveryForgetsDirty` on `borndirty_recover_keeps_file`. Not modelled: the audit's G15
(`RecordTmpfile`'s mark, and now a fill's born-dirty mark, against
`ClearDirty`'s fast path; the model has no `O_TMPFILE` and only the per-row
clear). The code closes it: every insert into the dirty table stamps its
row with the next value of `Context::dirty.seq`, and `ClearDirty` deletes
only rows stamped at or before `BeginSync`'s value
(`metadata_cache_test`'s `ClearDirtyKeepsARowMarkedAfterTheSnapshot`).
That stamp is how the code holds the model's snapshot of the dirty set
(`S1From`'s `ddirty` and `fdirty`: whether a row was there at that step)
without reading it: a row's stamp is at most the snapshot's exactly when
the row was in the table then, as every later insert, and every row a
sync point keeps, takes a later value (row F150).

**Configurations** (counts and times in
[Configurations](#configurations)). Every one lets a phase 3 fail after
its syscall (`Phase3CanFail`). There is no `"metaprefix"` configuration:
without data writes (the `write` requests, which touch only D's names'
objects) that regime leaves exactly the states `"seq"` does, as
`MC_crash_metaprefix.cfg` already shows for D (a first version had one:
the same 261,688 states as `"seq"`).

| Configuration | Test (tier) | Bounds |
|---|---|---|
| `MC_borndirty.cfg`, `_ext4` | `borndirty_seq_test` (medium), `borndirty_ext4_test` (large) | F not yet created; its create, lookups, setattrs and writes, getattrs, opens, releases and reads, sync points; 1 slot, the kernel's lock, 3 changes, 1 crash |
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

Step 22.5 had an interruption point before every backing syscall that a
request could be stopped at, where it replied `EINTR`. A local disk does not:
no wait on it ends for a signal, and `getdents` gives a name whatever comes
(row F3068; russ, 2026-12-27: "Under "behave like the backing", if the backing
guarantees one page of results, then we should do the same"). Since
step 22.7 a request reads only what its own answer needs, so all that an
interrupt can still end is a listing's probes after its first entry: it replies
a short listing. The properties below say so.

**Arrival, apart from acting on it.** `InterruptArrives(p)` marks the
request in slot `p` interrupted (`intr`), at any step while it is in flight:
before or after any of its backing syscalls, while another request holds
the thread, during its own phase 3. A request interrupted before its
dispatch is the same as one interrupted right after its first step, which
makes no backing syscall for any request but a sync point and a lookup of
F (their syncfs and probe are in the first step in the model). At an
interruption point (`AtInterruptionPoint`: a listing with an entry, before it
probes another name) an interrupted request's only step is `Interrupt`: `At`,
which every request step takes, requires `Proceeds(p)`, false there. Anywhere
else the request goes on. The safety configurations take the arrival only where
it can matter (`CanArriveWhereItMatters`, above under the configurations); the
liveness ones anywhere.

**The bound, counted in work, per kind of request.** `InterruptBound`:
after its interrupt arrives, a request takes at most `Run(kind)` more
backing syscalls before it replies. The ghost `nsys` counts them
(`Counted`, in `AfterSyscall` and `MutSyscall`, through which every backing
syscall step of a slot goes; a request's first step is never after its
arrival). `Run(kind)` is the most that a request of that kind takes: its own
syscalls, the probe of each name that it resolves, and a listing's read of the
names and the probe of its first:

| Kind | `Run` | The run, from where the interrupt arrives |
|---|---|---|
| rename | 4 | each name's probe, the renameat2, D's statx (`R_dstat`) |
| readdirplus | 3 | as a readdir, and `RDP_stat`, the refresh of "." |
| unlink | 3 | its name's probe, the unlinkat, D's statx (`U_dstat`) |
| create, linkcreate, F's create | 3 | the syscall, the new name's probe, D's statx |
| readdir | 2 | the names' read, and the probe of one name |
| attribute change, a rename of E, F's setattr | 2 | the syscall, and the statx after it |
| the rest | 1 | its one syscall |

Without the kernel's lock another request's mutation may run beside a listing.
While it is in flight the listing can record nothing of what it reads, and
asks again: such a call is not counted (`RecountedAt`). And it may make a name
unknown that the listing has resolved: one call more for each mutation. The
code has one request at a time.

The bound bites: `known_bugs/interrupted_listing_goes_on` has a listing probe on
after its interrupt, and `premise_interrupt_bound_create_test` and
`premise_interrupt_bound_unlink_test` have a `Run` one lower than the mutation
needs. `interrupt_reach_RN_probe_test` (`InterruptReach.tla`) shows that an
interrupted request reaches the interruption point, so that no property is
vacuous there.

**What the bound does not count.** Work with no backing syscall: cache
queries and commits (on the cache's own disk). The syscall the request is
in when the interrupt arrives: a model step is atomic, so an arrival comes
before or after it; in the code a syscall blocked in the kernel (a disk
spinning up, a hung network mount, `syncfs`) runs to its end first, until
the coroutine and io_uring rewrite (`README.md`, future work). How many of
the code's syscalls a step stands for: a few on one object for every step
(`OpenNode`'s open by handle and identity statx; a statx; a probe's
openat, statx, name_to_handle_at, generation ioctl, a symlink's readlink,
listxattr and a getxattr for each xattr, so not a fixed number), and for
`PopulateRead` one or two getdents64 (`ReadPart`). How many parts of D's names
a listing reads where it may read one at a time (`FillMayEnd`): the model's
reading begins anew with each, so it may read parts without end, and no
configuration has that with `Interrupts`. The code's goes on where it was
(`formal/listing.tla`), and `InterruptSweepTest` has it over several parts. And
what the code does after
the model's request has replied, on objects other than D (the review's S1),
under one rule (the re-review's S3): such a backing read has an interruption
point only where a short reply is possible, a listing with entries already built
(a `READDIR`'s or `READDIRPLUS`'s "..", a `READDIRPLUS`'s entries after its
first).

`InterruptSweepTest` (`dcfs/dir_cache_fs_sweep_test.cc`, its own target) is the
bound in the code's own calls: each scenario's request (a lookup, its reply
entry refreshed, a readdir of an uncached directory, an empty one and one of
more than 64 KiB of names, a readdirplus with "."'s and an entry's
attributes unknown, with ".." unknown, a getattr, a held getattr, an
OPENDIR, a create of a directory and of a file, an unlink, a rename, a
setattr, a write, a release, a sync point), on a fresh tree and cache,
interrupted from each of its backing calls on (`ProtocolEvents::
BackingCall`), must reply its answer, a listing at least one name, after at most
its case's run of getdents64, of probes, and of other calls, each case's run
written out in the calls of the model's run.

**Liveness.** `InterruptedReplies`: an interrupted request eventually
replies (`intr ~> idle`; a crash empties the slots, which counts), under
`FairSpec`: `Spec` and `RequestFairness`, the weak fairness of each slot's
own steps (`RequestStep(p)`): a request that can step is not postponed
forever by the others. The code gives more: today one thread serves a
request to its reply before it reads the next; under coroutines the loop
resumes every ready one. `known_bugs/interrupt_not_replied` (an interruption
point that stops the request without its reply, `InterruptReplies <-
InterruptNeverReplies`) violates it. `InterruptActedOn`, an action property, is
the act: `known_bugs/interrupt_ignored` (interruption points that never see the
arrival, `Sees <- SeesNothing`) violates it. Each override is defined in its
known bug's module.

An open on NFS that asks for the names that the cache lost (`AskForLostNames`,
row F3219) is not in the model, and three of these do not hold of it. It acts on
a signal that ends the program, and on no other, as it must find the name: so
`InterruptActedOn` does not, and after a signal that the program outlives it
goes on with any number of calls (`InterruptBound`). And it replies `EINTR`
after one that ends the program (`NeverEintr`). The model has one kind of
signal.

**Trace validation.** The code sees an interrupt only at an interruption
point, and acts there. The recorder writes the arrival as the
`interrupt_arrives` line; the model's listing then replies where it would probe
another name. `trace_fault_interruption_point_ignored_test` (a caller that
ignores what its interruption point says) is rejected there.
`trace_tests/interrupt_*`
check hand-written traces: an unlink that is interrupted before its syscall and
replies `EINTR` is rejected; one that makes its syscall all the same, or is
interrupted after it, is valid. `trace_tests/population_in_parts` is a
directory whose names two requests read. A population that records as known a
name it did not probe is rejected (`populate_records_unprobed`), and so is a
readdirplus that gives a listed name (`plus_gives_unprobed`; a readdir may,
`plain_listing`), and a listing that calls an incomplete directory complete
(`list_complete_of_incomplete`).

**A mechanical check, proposed.** Tie every backing call reachable from a
FUSE handler to an interruption point or to the named runs above, in the
style of the matchers under `tools/style_matchers/`. A static matcher cannot
follow calls into `backing.cc` or check order. The complete check is dynamic,
on the harness, where every backing call already passes
`ProtocolEvents::BackingCall` (each with a name): an observer that counts, per
request, the backing calls after its interrupt, and fails when that count
exceeds the run allowed for the request's kind.
`InterruptSweepTest` is that check for the scenarios it lists; run under
every harness test, the observer would find a new backing call beyond the run
in any test that reaches it. Not built in step 22.5.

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
`AtimeMode` (`StampsF`, `fresh`); `KRead` under `StampsF` spends
the mutation budget (`muts < MaxMutations`), so the kernel's reads of F
stop once it is spent.

Every protocol step's backing syscall reads what `SlotReads` says (a miss
of `kc` is I/O); the periodic sync point's `syncfs` and
an fsync are barriers, which ext4 sends to the disk even when nothing is
dirty (ext4's `ext4_sync_fs`, Linux v6.18). The device's own
steps are `IdleTimeout`, `Evict` (not F's inode while dcfs holds F),
`KWriteback` (the flusher, the dirtytime expiry and the journal's
commit, of anything the kernel holds dirty), `KRead` (the
protocol's `FRead`, with the mount's access-time policy, which
`AtimeMode` chooses) and `RelatimeDay`. Whether a flush wakes a disk in
standby is the disk's choice; the model counts it as a spin-up. The
protocol model lets a sync point run on any row (it then changes
nothing); here one arrives only when `PeriodicSync::SyncDue` would run it
(`SyncRuns`). The cache database is on the SSD and is never I/O of the
disk's. A power loss reboots the machine: the kernel's caches are empty
and the disk is idle.

Step 25.28f's clock, `dcfs_sync.tla`'s `KernelWriteback`, is the same
kernel event seen from F's row, but it is not this module's step:
`spinup.tla` assumes `~WritebackClock`, so the clock never runs here.
`KWriteback` runs whenever the kernel holds anything dirty (`kdirty`: any
backing write, or a stamp of F's access time) and only counts its
spin-up; `KernelWriteback` runs only for F's young write or setattr
(`fm.young`) and makes F's attributes durable (`ForceKinds`). One step
for both would need the two tests reconciled; that merge is a follow-up
of step 25.28g's.

Whether a read stamps an access time is the kernel's `atime_needs_update`'s
(with `relatime_need_update`, Linux v6.18). A request dcfs serves from its
cache makes no backing syscall, so it stamps nothing on the backing (a
listing and a readlink stamp only the cache's own access time). Nor does what
dcfs reads to fill the cache: a population lists, and a
symlink's target is read, through a mount that is noatime
(`CloneSourceNoAtime`). The backing's stamps come from the kernel's reads of
a file's pages through passthrough (the page cache's `filemap_read`).

| Configuration or variant | Test | Expected | |
|---|---|---|---|
| `MC_spinup_meta.cfg` | `spinup_meta_test` | no error | `NoSpinup` under noatime, a full cache, two slots, the kernel's caches starting with any items and evicted between requests, the disk starting spun or idle; lookup, readdir, readdirplus, getattr of D and F, and the code's cache-only readlink, getxattr, listxattr and access (`CachedServe`), with sync points and the kernel's timers: `NoSpinup`, `NothingToWriteBack`. 12,800 distinct states: the view keeps each slot's last reply (`ViewReplies`). A cached request replies in one step, so two slots interleave only between requests; the periodic sync point never arrives, since nothing is dirty (`SyncRuns`; `known_bug_spinup_sync_without_due` shows what one would cost) |
| `MC_spinup_meta_reach.cfg` | `spinup_meta_reach_test` | `ColdMixUnreached` | `spinup_meta_test`'s reach witness: a protocol request's reply on one slot and a cache-only one's on the other, the disk idle and the kernel's caches empty. 2,438 distinct states |
| `MC_spinup_dir.cfg` | `spinup_dir_test` | no error | relatime, D's attributes only, a cold kernel that evicts, 2 slots, no lookup: `DirSpinOnce`. Its listings ask for the attributes too (readdirplus) |
| `MC_spinup_dir_plain.cfg` | `spinup_dir_plain_test` | no error | the same for listings of the names alone (readdir) |
| `MC_spinup_recovery.cfg` | `spinup_recovery_test` | no error | noatime, a create and opens before a power loss, reads after it: `RecoverySpinBound`. 24,855 distinct states, 27 s |
| `MC_spinup_clean_start.cfg` | `spinup_clean_start_test` | no error | relatime, F opened for reading and writing, read, and closed at any moment, one change, no crash. The stop asks once whether a program has F open, at some moment before its checkpoint (`LateCloses`). `CleanStartReadsNothing`: a start that trusts the clean stop reads nothing, unless a program closed F after the question; `StopWithNoOpenIsClean`: with no open left at the question the stop is clean, a writer's RELEASE read or not |
| `limitations/spinup_closed_after_the_question` | `limitation_spinup_closed_after_the_question_test` | `CleanStartAlwaysReadsNothing` | the exception: a program that closes F after the stop's one question (one in close(2) lets go only once the connection's end has woken it) leaves the start a late close, one read of F's inode; a writer's makes the stop unclean. Safe, and row F3022 |
| `known_bugs/stop_keeps_closed_open` | `known_bug_stop_keeps_closed_open_test` | `CleanStartReadsNothing` | the stop asks only of the files written in the run (`StopEnds <- WrittenHoldsOnly`), as the code did until 2026-12-24: the start's late close reads the inode of a file that nobody had open |
| `known_bugs/spinup_getattr_reads_backing` | `known_bug_spinup_getattr_reads_backing_test` | `NoSpinup` | a cached getattr of D calls `statx` (`GAFrom <- GAFromAlwaysStat`) |
| `known_bugs/spinup_sync_without_due` | `known_bug_spinup_sync_without_due_test` | `NoSpinup` | a sync point runs with nothing dirty (`SyncRuns <- On`) |
| `known_bugs/spinup_readdir_repopulates` | `known_bug_spinup_readdir_repopulates_test` | `DirSpinOnce` | every readdir populates (`RDFrom <- RDFromAlwaysPopulates`): after an idle timeout and an eviction, a second spin-up |
| `known_bugs/spinup_recover_forgets_clean` | `known_bug_spinup_recover_forgets_clean_test` | `RecoverySpinBound` | the recovery forgets D's clean attributes |
| `limitations/spinup_strictatime_writeback` | `limitation_spinup_strictatime_writeback_test` | `NoWritebackSpinup` | an open and a read from the page cache stamp F's access time; its writeback spins the idle disk up |
| `limitations/spinup_lookup_apart` | `limitation_spinup_lookup_apart_test` | `DirSpinOnce` | a lookup in a directory that no program has listed reads its own name alone (russ, 2026-12-28); the disk idles, and the listing after it is a second spin-up |
| `limitations/spinup_plain_listing_apart` | `limitation_spinup_plain_listing_apart_test` | `DirSpinOnce` | a listing of the names alone reads no object behind one, for the same reason; the disk idles, and a readdirplus after it is a second spin-up |
| `limitations/spinup_relatime_writeback` | `limitation_spinup_relatime_writeback_test` | `NoWritebackSpinup` | the same under relatime (the first read after a change, or a day) |
| `limitations/spinup_noatime_open_sync` | `limitation_spinup_noatime_open_sync_test` | `NoBarrierSpinup` | under noatime, an open of F whose attributes were unknown (a cold cache: no copy to compare with) ends with a release that marks the row atime-only; past the dirtytime expiry a sync point's `syncfs` flushes the idle disk |

The bound of `RecoverySpinBound`: D's row costs at most two read spin-ups
after a power loss (its inode, then its blocks and children), each of its
names one more (a lookup reads its own name alone), and F's one (its inode),
for the rows the crash left dirty (the recovery re-checks them) or unknown.
It assumes the kernel's caches stay (no eviction after the loss); the
start's own reads (the root, `statvfs`) are not modelled, and the sync
point's barrier is not a read.

**The access-time design question** (russ: "maybe we should set
atime as unknown on a read instead?"; he chose it on 2026-12-19, "Yes",
and for crashes the same day: "Effectively, reconstruct as much state as
possible after a crash"). The code's design (`dcfs_atime.tla`):

- a cold read-only open makes F's attributes unknown and writes F's
  `held_inodes` row, with a copy of the attributes if they were current
  (`OpenMark`), in one transaction; a writer leaving while a read-only
  open keeps the hold, and an open joining a hold with no row, write the
  row too (`WriterLeavesMark`);
- nothing records F's attributes while dcfs holds it (`FAttrs`); a
  getattr reads the held descriptor (`HeldRead`);
- the last release records them and deletes the row, clean if they are
  what the open found current, else with the row dirty, atime only
  (`HeldFill`, `CloseRow`);
- a start that finds a `held_inodes` row with no dead connection of the
  cache left delivers that close itself (the late close: `dcfs_steps.tla`,
  `LateClose`; `dcfs.tla`, `LateCloseIsAClose`); while a dead connection
  lives F stays unknown, and the close comes when it goes (`DeadGone`;
  option 1, above).

| Design | Test | Result |
|---|---|---|
| the former code's (a cold open marks the row dirty, atime only) | removed with the design (their last results) | staleness: `FileExactStrict` violated (654 states), the open's mark lost and the backing keeping the read's access time; spin-ups: `NoMetaSpinup` violated (25), the mark drives a sync point's flush under noatime; forgetting at the start: holds (139,115), `RecoverySpinBound` violated (259) |
| unknown on read without the late close | `known_bugs/recovery_skips_late_close` | `CrashSafe` violated: a daemon crash while F is open and read; a refresh after the start records the unwritten access time clean; a power loss takes the backing back |
| ... without the row for an already-unknown attributes' open, or for a writer leaving | `known_bugs/held_mark_cold_unknown_unmarked`, `known_bugs/held_mark_writer_leaves_unmarked` | `CrashSafe` violated, the same way |
| ... with the distrust ended while the dead connection lives | `known_bugs/late_close_before_gone` | `DeadConnUnknown` violated |
| the code's | `spinup_choice_unknown_stale_test` | `FileExactStrict` violated: a power loss drops the open's unknown and the old clean row is behind (`limitations/atime_power_loss_while_open`) |
| the code's, forgetting at the start | `spinup_choice_unknown_forget_test` | holds |
| the code's | `spinup_choice_unknown_meta_test` | holds: under noatime, open, reads, getattrs, sync points and evictions spin up only for F's contents |
| the code's, forgetting at the start | `spinup_choice_unknown_forget_recovery_test` | `RecoverySpinBound` violated: F's first getattr after the loss reads its inode though its row was clean |

Two designs were checked on the way (2026-12-19, not kept): a syncfs of
the backing at every start (closes the `CrashSafe` hole, at a flush per
start after an unclean shutdown), and a start that marks every unknown
row dirty, atime only (closes it too, at a sync point per such start
once the dirtytime expiry passes, and cannot tell a read-only open's row
from the other unknown rows).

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
as `dcfs[_direct]_<durability>`). Until russ chose unknown on read
(2026-12-19) the code was `kernel_mark_normal_fstat_trust`, with one
difference: the matrix records a mark only when the mount's rules let the
read stamp, where the code marked every cold read-only open, noatime too.
The code now makes a cold read-only open's attributes unknown and records
them at the last release (or at the start's late close after a crash),
marking the row only if the access time moved; the matrix has no design
with that late close. The 15 environment cells:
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
| `sync_clears_held_mark` | `SyncKeepsHeldMark`: the sync point clears a held file's mark | `kernel_mark_sync_none_trust`, strictatime ext4 | `AtimeEventuallyKnown` | 711 |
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
`tlc_test`) is checked by `//formal/spec_check:model_specs_test` (about 2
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
`//formal/spec_check:spec_check_test` runs the checks over the
committed known-bad and known-good modules in `spec_check/testdata/`.

## Changing the model

A change to the write-through protocol (mutation phases, fills and their
guards, completeness, the dirty set, sync points, recovery) updates this
model in the same change (AGENTS.md). In practice:

- Change the step (or add one) in `dcfs.tla` that stands for the code you
  changed; keep its comment naming the dcfs function.
- Run `tools/bazel test //formal/...`. If a property fails, read the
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
  `//dcfs:dir_cache_fs_trace_test`, every `//dcfs:trace_fault_*_test`
  (above) and the `//test/qemu:trace_*_test` targets.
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
  The targets with a `coverage` report (above, under
  [Configurations](#configurations)) check it for their configurations
  against `coverage/`; a new action shows up in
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
tools/bazel test //formal:reval_test //formal:reval_oob_test //formal:reval_liveness_test
tools/bazel test //formal:known_bug_reval_no_recheck_test    # and the other known_bug_reval_*
tools/bazel test //formal:limitation_out_of_band_mode_test   # and the other limitation_*
tools/bazel test //formal:trace_reval_chattr_through_dcfs_test  # and the other trace_reval_*
```

By hand, as above, with `MCreval` (or a variant module) instead of `MC`:
`-config MC_reval.cfg MCreval`.

### What is in it

| Variable | Meaning | In dcfs |
|---|---|---|
| `bF` | F's permission state on the backing filesystem: `w` (its mode bits and ACL let the caller write), `imm`, `app` (`FS_IMMUTABLE_FL`, `FS_APPEND_FL`) | the backing file |
| `cF` | dcfs's cached attributes of F: `valid`, and `w` | `inodes.attrs_valid`, the cached mode and owner |
| `kAttr` | the kernel's cached attributes of F (model-only: no event observes them) | the FUSE inode's attributes, kept until dropped (`kKernelCacheTimeout` is infinite) |
| `sfd` | F's shared backing fd: none or `"ro"`; `pt`: the kernel's own open files alone say who writes F (passthrough, on a filesystem that tells no write error at a close); `chg` is only for `BugRecheckOnlyIfChanged` | `BackingFile::fd`, `KeepsWriteFd` |
| `wfd` | the write fd beside the shared fd, without `pt`: none, `"plain"`, `"append"` | `BackingFile::write_fd`, `write_fd_appends` |
| `hs` | dcfs's open handles of F: `"open"`, or `"closing"` (the program's close(2) has returned, its RELEASE has not come); mode (`"r"`, `"w"`, `"wa"`: with `O_APPEND`), and whether the backing filesystem's flags (`fl`) and mode (`ml`) allowed it when it was granted | `open_files_` |
| `lastOpen`, `writeErr` | history: the last OPEN's outcome (who refused it, if anyone, and what the backing filesystem would have said at that moment), and whether a write through dcfs went wrong | (checking only) |
| `bD`, `cD` | D on the backing filesystem (its casefold flag, the names stored in it: `"a"` and `"A"`, which casefold makes one), and dcfs's cached answer for each name (a complete listing records the names it did not list as absent) | the backing directory; `dentries`, `children_complete` |
| `changes` | changes of the backing state so far (the bound) | (checking only) |

| Action | What it does | dcfs |
|---|---|---|
| `Open(h, m)` | The kernel's `default_permissions` check (its cached attributes, or a GETATTR that dcfs answers from its cache or a fresh statx); then a fresh shared fd (`O_RDONLY`), or the existing one. A writable open reopens it with the open's mode, which the backing filesystem may refuse (EPERM on immutable, or append-only without `O_APPEND`); without `pt` that becomes the write fd (the first writer's, replaced only by one without `O_APPEND`). A writable open marks F's attributes unknown | `DirCacheFS::Open`, `MakeBackingFile`, `BeginWriting` |
| `Close(h)` | The program's last close(2) of `h` returns: with passthrough the kernel's own open file is gone; dcfs has heard nothing | |
| `Release(h)` | The last writable release reads F's attributes from the fd (for the last FORGET) and drops the write fd; the last release closes the shared fd | `DirCacheFS::Release`, `EndWriting`, `ReadAttrsFromFd` |
| `Write(h)` | dcfs writes for an open through the write fd, or with `pt` through one opened for the call (EBADF with none; an appending one for an open without `O_APPEND` writes at the end) | `Write` (fallback), `Fallocate`, `CopyFileRange` |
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
| `WriteFdOnlyBesideWriters` | invariant | The write fd exists only beside writable opens, without `pt` (it goes with the last writable release) |
| `ExecRefusedWhileWritten` | invariant | While a program has F open for writing, an exec of F from the backing's own path is refused (ETXTBSY), as natively |
| `ExecRefusedOnlyWhileWritten` | invariant | ... and at no other time; without `pt`, not before the last writer's RELEASE, which close(2) does not wait for |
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
flags part does not break (`MC_reval_oob.cfg`): the reopen asks the backing
file, so it sees a `chattr` made by anyone.
The mode part and D's cached answers do (`limitations/`).

### Configurations

Distinct states from TLC's report (run of 2026-12-26 on russ's machine; a
violating run's count varies a little with the workers' order).
`MCreval.tla` adds the symmetry of the handles, for safety checking only.

| Configuration | Test (tier) | Checks | States | Time |
|---|---|---|---|---|
| `MC_reval.cfg` | `reval_test` (medium) | 2 handles, 3 changes, through dcfs only; every invariant | 192,688 | ~8 s |
| `MC_reval_oob.cfg` | `reval_oob_test` (medium) | as above with `OutOfBand`; the flags part: `OpenFlagsExact`, `HeldFlagsLegit`, `WriteFd*`, `WritesUseAWritableFd` | 1,008,072 | ~17 s |
| `MC_reval_liveness.cfg` | `reval_liveness_test` (medium) | 2 changes, no symmetry; `CachedDecisionsConverge` and `NothingGrantsMore`. A smoke check: without `OutOfBand` the safety invariants already force the property in every state, so it holds trivially here; its content is `limitations/out_of_band_stale` | 223,936 | ~11 s |
| `known_bugs/reval_recheck_if_changed_exclusive.cfg` | `reval_recheck_if_changed_exclusive_test` (medium) | `BugRecheckOnlyIfChanged` without `OutOfBand`: no violation | 192,688 | ~8 s |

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
| `known_bugs/reval_no_recheck` | a writable open beside a writer was not asked about again (before step 23.7; review L-b) | `OpenFlagsExact` | open `O_WRONLY`; `chattr +i` through dcfs; open `O_WRONLY` granted |
| `known_bugs/reval_recheck_if_changed` | the declined fix: re-check only after a flag change through dcfs; with `OutOfBand` | `OpenFlagsExact` | open `O_WRONLY`; `chattr +a` (and `chmod a-w`) behind dcfs's back; open `O_WRONLY` granted |
| `known_bugs/reval_casefold_passed_through` | `SETFLAGS` changing `FS_CASEFOLD_FL` forwarded (review M1) | `DirCacheNeverWrong` | `a` cached absent; `chattr +F` of the empty D; create `A`; `a` still absent while the backing finds `A` |
| `known_bugs/reval_no_write_fd` | no write fd beside the shared fd (review L1) | `WriteFdHeld` | open `O_WRONLY` without passthrough: the open is allowed, nothing can carry its writes |
| `known_bugs/reval_write_fd_last_writer` | each writable open replaced the write fd (review L-a) | `WriteFdKeepsOffsets` | a read-only shared fd; open `O_WRONLY` (write fd plain); open `O_WRONLY \| O_APPEND`: the write fd appends, for both |
| `known_bugs/reval_write_fd_never_dropped` | not historical: the write fd kept past the last writable release (before `WriteFdOnlyBesideWriters`, such a model passed every configuration; only trace validation caught it) | `WriteFdOnlyBesideWriters` | a read-only shared fd; open `O_WRONLY` (a write fd); release it with the read-only open still there: the write fd stays |
| `known_bugs/reval_shared_fd_writes` | the shared fd was opened `O_RDWR` (F3096) | `ExecRefusedOnlyWhileWritten` | open `O_RDONLY`: an exec of F from the backing's own path is refused |
| `known_bugs/reval_write_fd_beside_passthrough` | not historical: the write fd kept with passthrough too, until the RELEASE | `WriteFdOnlyBesideWriters` | open `O_WRONLY` with passthrough: a write fd is there, which outlives the program's close(2) |
| `limitations/out_of_band_mode` | `OutOfBand`: a chmod behind dcfs's back | `OpenModeNeverGrantsMore` | the kernel has F's attributes cached (writable); `chmod a-w` on the backing file; open `O_WRONLY` granted (dcfs's own cached mode does the same once the kernel asks it, and dcfs opens as root) |
| `limitations/out_of_band_casefold` | `OutOfBand`: `chattr +F` behind dcfs's back | `DirCacheNeverWrong` | as the casefold bug, with the flag set directly on the backing directory |
| `limitations/out_of_band_stale` | `OutOfBand`: nothing revalidates a cached record | `CachedDecisionsConverge` (liveness) | a change behind dcfs's back, after which nothing has to happen that invalidates the stale cached mode |

### An exec beside a writer

`reval_exec.tla` extends `reval.tla` with an exec of F through dcfs beside
programs that write F (row F4243). It is ahead of the code, which does not ask
yet. In `reval.tla` an exec is one from the backing's own path, and each request
is one step. Here both an exec and an open for writing are several, as what
happens between them is the point:

| Step | What it is |
|---|---|
| `WriterBegins`, `WriterHandled`, `WriterOpened` | open(2): the FUSE inode counts the writer; dcfs handles the OPEN (`OpenF`) and has its write fd, if it keeps one, before it replies; the kernel has the reply and, with passthrough, opens the backing file |
| `Map`, `Unmap` | a shared mapping of the backing file, which lives on after the close |
| `WriterCloses`, `Released` | close(2) returns; dcfs handles the RELEASE |
| `ExecBegins`, `ExecAsks`, `ExecHandled`, `ExecStarts`, `ExecEnds` | the exec's OPEN is queued; dcfs asks whether anyone may write the backing file; it replies; the kernel looks at the FUSE inode, which then denies writers; the program ends |

`OnNfs` says that dcfs keeps a write fd beside passthrough.
`ReleaseInOrder` says that, with passthrough, a RELEASE is handled before an
OPEN that began after the close. One thread on `/dev/fuse` does so while no
more than `max_background` wait (`CloseOrder`). On a local file system that is
the kernel's 12 today: `MC_reval_exec.cfg` holds only once the code raises it
wherever there is passthrough. Without passthrough nothing keeps the order: a
readahead on its way holds the RELEASE back.

The rule that holds, when dcfs handles the exec's OPEN:

- With passthrough, beside a writer that dcfs has counted (its OPEN is
  answered, its RELEASE has not come): refuse, and ask nothing. The kernel's
  open of the backing file for that writer may be on its way. While dcfs asks,
  writers are denied there (`AT_EXECVE_CHECK`) or have to wait (a read lease),
  but not with `O_NONBLOCK`: the program's open would fail with EIO.
- With no writer counted: ask whether anyone may write the backing file. What is
  left to find is a mapping that outlived its close.
- Without passthrough, beside dcfs's own write fd: do not ask. That would
  answer, also after the close. The FUSE inode counts the writer.

| Invariant | Says |
|---|---|
| `NoStartBesideAWriter` | No program starts if another can write it from the exec's beginning to its end, with one exception (`reval_exec_passthrough_lost` below) |
| `NoRefusalWithoutAWriter` | No exec is refused if no program can write F, or is opening it to, at any time in it |
| `NoOpenMeetsTheQuestion` | No open for writing fails because dcfs asks |
| `OnlyALateWriterWritesWhatRuns` | If a program can write what runs, a writer's OPEN came after dcfs's answer to the exec (but for the same exception) |

| Configuration | Test | Result |
|---|---|---|
| `MC_reval_exec.cfg` | `reval_exec_test` | the four hold on a local file system; 2 writers; 2,266 states (2027-01-02) |
| `MC_reval_exec_nfs.cfg` | `reval_exec_nfs_test` | the four hold on NFS; 2,266 states |
| `known_bugs/reval_exec_not_asked` | `known_bug_*` | dcfs before the question: `NoStartBesideAWriter` is violated |
| `known_bugs/reval_exec_asked_only_with_passthrough` | `known_bug_*` | not historical: `NoStartBesideAWriter`, beside a mapping of an earlier open, when the kernel refuses passthrough to the next one (out of memory) |
| `known_bugs/reval_exec_own_fd_answers` | `known_bug_*` | not historical: dcfs asks beside its write fd without passthrough, `NoRefusalWithoutAWriter` |
| `known_bugs/reval_exec_blind_beside_own_fd` | `known_bug_*` | not historical: on NFS dcfs neither counts nor asks beside its write fd, `NoStartBesideAWriter`. No local file system shows it |
| `known_bugs/reval_exec_not_counted` | `known_bug_*` | not historical: dcfs asks beside a counted writer, `NoOpenMeetsTheQuestion` |
| `limitations/reval_exec_release_overtaken` | `reval_exec_release_overtaken_test` | with `ReleaseInOrder` FALSE, `NoRefusalWithoutAWriter` is violated, as dcfs still counts the writer after its close. Several threads or the io_uring ring have to make it hold |
| `limitations/reval_exec_passthrough_lost` | `limitation_*` | `NoStartWithoutException` is violated: a mapping made with passthrough lives, the kernel refused it to the opens there are now, and the last writer of those closes during the exec, or its RELEASE still waits. dcfs cannot tell the mapping from its own write fd. To close that for the question would lose it: a flag set since (`chattr +i`) refuses the reopen, and on NFS the close takes the errors of the writes that no program has been told |
| `limitations/reval_exec_late_writer` | `limitation_*` | `NobodyWritesWhatRuns` is violated: dcfs handles the writer's OPEN after its answer to the exec, and the mmap and the close come before the kernel's look at the FUSE inode. Only the kernel can look later |

### Trace validation of files

`RevalTrace.tla` validates one file's trace against `reval.tla`, as
`Trace.tla` does a directory's against `dcfs.tla` (same validator, same
depth rule). The recorder writes files' traces only when made with `files`
(the forged-request harness's `StartTrace()` does, and so does the guests'
recorder), on lines `DCFS-REVAL <trace> <file> <json>`. A file's trace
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
(`fd`: none or `ro`, the write fd, the outstanding opens and writable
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
  {"i":5,"c":"FileOpened","ev":"open","mode":"w","shared":true,"errno":1,"fd":{"sfd":"ro","wfd":"plain","refs":1,"wrefs":1}}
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
tools/bazel test //formal:lifetime_test //formal:lifetime_stubs_test
tools/bazel test //formal:known_bug_lifetime_nonfinal_forget_drops_held_test  # and the other known_bug_lifetime_*
tools/bazel test //formal:trace_life_nonfinal_forget_test                     # and the other trace_life_*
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

The model is of a local backing. On NFS `HoldForRemoval` holds nothing, and a
file's `written_` entry lets go of its descriptor before a removal, the refused
one too, and takes none until the last `FORGET` (`WrittenFiles::LoseName`):
from `held` to `nofd` there is no step here, so a trace recorded on NFS would be
refused at the next event. The traces validated are of local file systems.

| Action | What it does | dcfs |
|---|---|---|
| `Lookup(n)` | the row of n's object, found or made (a new id), handed out | `Lookup`, a `READDIRPLUS` entry (`ReplyEntry`) |
| `Create(n, w)`, `Tmpfile` | a new object, its new row (`Tmpfile`'s with nlink 0 and no name), handed out and open | `Create`, `Tmpfile` (`RecordTmpfile`) |
| `Link(i, n)` | a new name for a nodeid the kernel holds (an `O_TMPFILE` file's first: nlink no longer 0), handed out | `Link` |
| `Open(i, w)` | an open of a nodeid the kernel holds, of its row or its removed record; a writable one puts it in `written_` (not for a removed record) | `Open`, `BeginWriting` |
| `Release(i, w)` | the last release of a row with no link left retires it (into a removed record if dcfs counts lookups); that of a written file otherwise takes the held descriptor, or none (the cap) | `Release`, `RetireRemoved` |
| `Remove(n, src)`, `Settle` | an unlink of n (or a rename of src over it): the resolve, `HoldForRemoval` if dcfs counts lookups, the syscall; then phase 3: an open object keeps its row (nlink 0 if no link is left), otherwise the row goes if no link is left, into a removed record if held, and the `written_` entry with it | `RemoveChild`, `RefreshAfterRename`, `SettleUnlinkedFile`, `RetireRemoved` |
| `Forget(i, n)`, `ForgetMulti(f)` | the kernel gives back n lookups (all of them only with no file open); dcfs takes them off, and at its last ends the removed record and the `written_` entry (a batch: each entry's count, in one step) | `Forget`, `ForgetMulti`, `DropLookups`, `ReconcileWritten` |
| `Destroy` | unmount: the kernel holds nothing (no `FORGET`s), dcfs's memory is cleared; the shutdown is always clean here (`Destroy` ends the writes of a writable open still outstanding, its attributes left unknown: F1555. The code records a stop that leaves a writer as not clean, on purpose, `dcfs_steps.tla`'s `StopKeepsF`, which this model leaves out). With `DestroyWithOpens`, files may still be open | `Destroy`, `FinishRun` |
| `Crash`, `Restart`, `ProbeRow(i)`, `ProbesDone`, `SyncPoint` | the daemon dies (also between a removal's two steps, and during the start's probe): the kernel's and dcfs's memory go, the database stays; the next start sweeps rows with nlink 0 and no name and, after an unclean shutdown, lists the recovered rows (the row of a removal the crash cut), which stay dirty; it probes each listed row by handle (it goes if its object has no link left, and stays if the handle says `ESTALE`) and serves; a sync point takes the row out of the dirty set (step 12.6b) | `StartRun`, `ProbeRecoveredRows`, `ForgetUnnamedRows`, `SyncBacking` |
| `LookupSub(m)`, `SubDeleted(m)`, `SubMade(m)` | the stub of the subvolume at m, its nodeid derived (`SubBase` + tree id, nothing stored), handed out; with `OutOfBand`, the host deletes a subvolume, or makes one on the next tree id btrfs hands out (with `BugTreeReuseWhileUp`, on any tree id no live subvolume has), running or not; a start (`Restart`) may find the superblock mounted again, which hands tree ids out from past the highest live one (`NewTreeCounter`) | the plan's slices S5a and S5c (`docs/plan/notes/clone-of-source-plan-2026-12-15.md`) |

| Property | Says |
|---|---|
| `NodeidStable` | (1) a nodeid the kernel holds resolves to the object it was handed out for, or to `ESTALE`, never to another (subvolumes' derived nodeids included) |
| `ReferencedServed` | ... and never to `ESTALE`: the kernel's reference keeps a removed object reachable, as on a local filesystem (step 23.2); not for a subvolume the host deleted (`ESTALE` is its answer) |
| `NotRetiredWhileReferenced` | (2) an object's row or removed record goes only when the kernel holds no lookup, no file is open and no held descriptor is left; a removed record never stands beside a row, but in a removal whose resolve gave the row back |
| `HeldOnlyWhileWritten` | (3) a `written_` entry (so a held descriptor) exists only for a file with a writable open since `k` last rose from 0, whose last `FORGET` has not come, and which still has its row (dcfs's own removal of its last link drops it) |
| `WrittenUntilLastForget` | ... and such a file keeps it until its last `FORGET`, the only later event at which a store through a mapping after close can be seen (one whose removed record is still there has no entry yet: `RemovedIdentities::Reinstated`) |
| `ForgetKnown` | (4) no `FORGET` forgets a lookup dcfs did not count (`DropLookups`'s error path is unreachable) |
| `LookupsExact`, `NothingLeaks` | (5) dcfs's count is the kernel's; a removed record and a `written_` entry exist only while the kernel holds the nodeid |
| `KernelForgotAfterCrash`, `UnnamedRowsSwept` | (6) after a crash the kernel holds nothing and dcfs's memory is empty; once started, no row with nlink 0 and no name is left that nothing has open |
| `RowsNameLiveObjects` | stronger than `UnnamedRowsSwept`: no row of a freed object (since step 12.4b's probe of the recovered rows), but one whose probe said `ESTALE` |
| `RecoveryIdempotent` | (7) recovery may crash and start again (step 12.6): every row the start still has to probe is still in the dirty set, so a crash during the probe leaves it to the next start (since step 12.6b) |

Two of them hold by construction and are there to say so: `NodeidStable`
for rows (ids come from a counter that never goes back, `AUTOINCREMENT`,
and a crash resets the kernel), and `KernelForgotAfterCrash` (`Crash` and
`Destroy` reset every nodeid). Their content is the subvolumes' nodeids,
which stand for one subvolume each only because btrfs does not hand a tree
id out again while dcfs's clone keeps its superblock mounted
(`known_bugs/lifetime_stub_nodeid_reused`), and the variants that break the
counting.

A limit: the lifetime model has no database failures, so
`HeldOnlyWhileWritten` does not cover the code's path for a last `FORGET`
whose record fails to commit: `DirCacheFS::ReconcileWritten` puts the
file back in `written_` (no descriptor) with no lookup left, keeping its
written hold for the next start's late close (row F3014).

### Configurations

Distinct states from TLC's report (run of 2026-10-07 on russ's machine, 2
workers; a loaded machine takes up to three times as long).

| Configuration | Test (tier) | Checks | States | Time |
|---|---|---|---|---|
| `MC_lifetime.cfg` | `lifetime_test` (medium) | names a, b (o1, o2), o3 to create, 2 row ids, lookups to 2, 2 opens per nodeid, 1 crash; every property | 404,052 (2026-12-29, with a removal of a name that a failed relink gave; 384,684 on 2026-12-25, with the rows a start keeps; 362,988 on 2026-12-20, with the relink, its failed record and its retry, and without a link of an unlinked non-O_TMPFILE object, which the kernel refuses; 317,992 before) | ~9 s |
| `MC_lifetime_destroy_opens.cfg` | `lifetime_destroy_opens_test` (medium) | as above with 1 open per nodeid and `DestroyWithOpens`; every property | 110,745 (2026-12-29; 105,813 on 2026-12-25; 94,029 on 2026-12-20, with the relink and without the kernel-refused link; 107,281 before) | ~3 s |
| `MC_lifetime_stubs.cfg` | `lifetime_stubs_test` (medium) | 1 row id; the subvolumes of tree ids 1 and 2 at names 1 and 2, deleted and made again by the host (on tree id 3, with a new uuid) while dcfs runs or not, and a remount between runs that may hand a deleted one's tree id out again (`OutOfBand`; `ReferencedServed` then excludes subvolumes, whose answer once deleted is `ESTALE`). 358,330 on 2026-12-25. Run of 2026-12-15 on BuildBuddy's remote executors (`--config=remote`), when the stub counter gave way to derived nodeids; 344,314 on 2026-12-20, with the relink and without the kernel-refused link | 401,602 | 21 s |
| `MC_lifetime_recovery.cfg` | `lifetime_recovery_test` (medium) | as `MC_lifetime.cfg` with 1 lookup and 1 open per nodeid and 2 crashes (one can come during the start's probe: steps 12.6, 12.6b); every property, `RecoveryIdempotent` included (every configuration checks it) | 33,108 (2026-12-25; 23,994 on 2026-12-20, with the relink; 23,082 before) | ~1 s |

`dcfs/testonly/lifetime_machine.h` is the same model in C++, without the
subvolumes, and with `LifetimeTable` in it: each step gives the table the inputs
that the request gives it. The daemon uses that table for the counts of lookups
alone as yet, and keeps `written_` and `removed_` itself (row F2004), so of
those two the machine says nothing about the daemon. `lifetime_machine_test`
goes through all its states, with the bounds of the first, second and last row
above, and with three row ids. It has as many states as TLC finds, so a change
of one of the two models shows there until the other has it too. With three row
ids TLC finds 2,647,974 as well (2026-12-29, about a minute, not a test).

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
| `known_bugs/lifetime_crash_before_settle` | found by this model (formerly a finding), fixed in step 12.4b: a crash between an unlink's (rmdir's, rename's) backing syscall and its phase 3 left the row of an object with no name left, its nlink column still not 0, so the start's sweep kept it. Fixed by `ProbeRecoveredRows` (`backing.cc`), which `Startup` runs after `InitRoot`: at a start after an unclean shutdown, every row recovery found dirty is probed by handle, and goes if its object has no link left, directories included | `RowsNameLiveObjects` | unlink a (nothing held); crash; start: a's row stays, its object freed |
| `known_bugs/lifetime_probe_list_in_memory` | found by this model (step 12.6, formerly `findings/lifetime_crash_during_probe`), fixed in step 12.6b: the start's probe worked from a list in memory, `RecoverDirty` having emptied the dirty set, so a crash during the probe lost the rows not yet probed (`Restart <- RestartForgetsProbeList`) | `RowsNameLiveObjects` (with two crashes; `RecoveryIdempotent` already at the first unclean start) | unlink a (nothing held); crash before its phase 3; the start lists a's row (no longer dirty); crash before the probe; the next start probes nothing |
| `known_bugs/lifetime_destroy_with_open_files` | found by this model (formerly a finding), fixed in step 12.4b: DESTROY with a file still open (SIGTERM, a lazy unmount) and a clean shutdown (no writable open left: one keeps its row durably dirty); the start swept unnamed rows only after an unclean shutdown, so the row of an unlinked file open only for reading (nlink 0 since its phase 3), or of an `O_TMPFILE` file reopened read-only after its writable descriptor closed, stayed. Fixed by sweeping at every start, through the partial index `inodes_unlinked` (`nlink = 0`) | `UnnamedRowsSwept` (with `DestroyWithOpens`) | look a up; open it read-only; unlink it (phase 3 keeps the row, nlink 0); DESTROY; the start (clean, no sweep) |
| `known_bugs/lifetime_relink_untracked` | the code on main (row F3004): the row a relink of a removed object gives back (`RelinkRemoved`, or a later `Lookup` after its record failed) has no `written_` entry (`RelinkWr <- {s.wr}`) | `WrittenUntilLastForget` | `TMPFILE`; its release (retired); a removal of another name; the relink |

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
`RowsNameLiveObjects` leaves out the rows whose probe said `ESTALE`, which
stay (`left`). A probe that fails (an I/O error) leaves its row too, dirty,
until an access finds it gone; the model has none. `known_bugs/lifetime_probe_list_in_memory` puts
the old start back (`Restart <- RestartForgetsProbeList`). `findings/` is
empty again.

### Trace validation of nodeids

`LifetimeTrace.tla` validates one nodeid's trace against `lifetime.tla`, as
`RevalTrace.tla` does a file's against `reval.tla` (same validator, same
depth rule), through the same per-nodeid operators the model's actions
apply (`AfterLookup`, `AfterRelease`, ...), so a `Bug*` constant changes
both. The recorder writes nodeids' traces only when made with `lifetimes`
(the forged-request harness's `StartTrace()` does, and so does the guests'
recorder), on lines `DCFS-LIFE <trace> <nodeid> <json>`. A trace begins at
the entry reply dcfs counts first (with what dcfs kept before it), or at the
`CREATE` or `TMPFILE` that made the nodeid; one first seen with lookups
counted is not traced, and neither is a stub's.

A LINK of a removed object (row F3004; `lifetime.tla`'s `RelinkRemoved`)
writes a `lookup` line with `"via":"link"` while the model has a removed
record and no row: `T_LifeRelink` takes it (the row back, in `written_`
with the record's descriptor held or none, or, if the record failed, the
record kept with the lookup counted); a later `lookup` of the name gives
a kept record's row back (`T_LifeLookup`), and the last FORGET and
DESTROY do too (`AfterForgetNamed`, `AfterDestroy`).
`trace_tests/life_relink.log` is the code fix's
`ARelinkOfAReopenedRemovedObjectIsTraced`; before this step the model
rejected its link line (event 4). `IdentTrace.tla` likewise lets a nodeid
whose row was retired while the kernel held it (`retired`: not after a
stale or mismatched reopen) be handed out again with its own generation,
by a link or a resolve only (`trace_tests/ident_relink.log`; rejected:
another generation, `ident_relink_other_generation.log`; a stale reopen's
row, `ident_stale_then_same_generation.log`; a create's reply,
`ident_relink_by_create.log`). A LINK that could not record the object
(`T_IdRelinkUnrecorded`, row F3291) answers with the same generation and
no row; the row then comes back with the next resolve of the name, also
a removal's, which has no reply, or as the kernel lets go
(`ident_relink_unrecorded*.log`, `ident_row_back_without_relink.log`). A
retried LINK after EEXIST (the kernel's
inode still `I_LINKABLE`) is `RelinkRemoved` again; `LinkableKept`
drops `I_LINKABLE` with the kernel's inode at the last FORGET.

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

The guests (slice 0 of row F2004): the traced daemon writes the nodeids'
traces too, so the real kernel's `LOOKUP`, `FORGET` and `BATCH_FORGET`
counts are validated in every traced guest suite, `removed_test`'s among
them (its own check that no `FORGET` exceeds dcfs's count stays until its
audit). A guest boot's daemon processes each make their own recorder
(`TraceRecorder::Recording::kDaemonProcess`): at each start every nodeid
with a row is carried, so that the traces a killed process began go on
with its crash, and the splitter drops the lines of a nodeid no process
began. Each process stamps its lines with its run number (`"run"`, one more
than the last process's of that database, kept in the guest's /tmp), and a
second begin of a trace within one run fails the run: the recorder begins
each trace once per process.

### The lifetime table's walk

`dcfs/lifetime_table.h` decides what DirCacheFS keeps for each nodeid
(lookups, written files and their held descriptors, removed records) with no
I/O: each input returns the effects the shell must carry out (row F2004,
slice 1; DirCacheFS does not use it yet). `dcfs/testonly/lifetime_walk.h`
drives one nodeid's table through every state it reaches with two lookups
and two opens, inside a fake of the kernel, the database and the backing
filesystem that offers each request only where `LifetimeTrace.tla`'s step
for it is enabled and answers each hold both ways, at a cap of one held
descriptor and of none; a covering walk takes every edge once and writes the
recorder's lines (`dcfs/testonly/life_lines.h`). Run of 2026-12-29: 105
states and 736 edges at cap 1, 83 and 548 at cap 0; 390 traces of 4,251 lines,
all valid, in `//formal:life_walk_{0..7}_test` (34 to 50 s each,
nearly all of it one JVM start per trace). The variants whose bug is a
decision of the table's must reject it, each at a named event:
`life_walk_drops_held_test`, `life_walk_drops_rec_test`,
`life_walk_counted_as_one_test`, `life_walk_relink_untracked_test`.

What that proves: every step the table takes from every state it reaches
within those bounds is a step of `lifetime.tla`'s per-nodeid operators, for
what the table projects (`lk`, `rec`, `wr`: `LifetimeTable::Of`, the
projection the recorder's lines carry). What it does not: larger bounds;
several nodeids at once (the cap they share, a batch of several, DESTROY's
order across them); the shell that will call the table and its effects'
executors; failures the model has no step for (a failed `HoldForRemoval`, a
failed read of a reinstated row); and the fake itself beyond what each
line's `row`, `nl0` and the kernel's count let the spec check. The walk's own
checks (`//dcfs/testonly:lifetime_walk_test`): no input the fake offers is
refused, every input kind a model step makes is given, every descriptor
given to the table comes back once in an effect where the table stops
keeping it, and two walks are byte for byte the same.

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

- **Counted ids** (`Target = FALSE`; every filesystem but ext4, xfs and btrfs,
  and the only kind before phase 14): a nodeid is a row id (`AUTOINCREMENT`),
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
- **Ids made from the inode number** (`Target = TRUE`, "Phase 14's identity"
  below; ext4, xfs and btrfs): the nodeid is the backing inode number (in the
  code 2^62 more) and the generation the one in the backing handle; rows are
  keyed by inode number; a `LOOKUP(nodeid, ".")` for a nodeid without a row
  opens the inode by number (any generation) and replies with the generation it
  finds, which the kernel compares. Not in the model: a file that such a lookup
  finds may be outside SOURCE, and then nothing is recorded of it until it has
  a name (`docs/design.md`, "A handle without a row"; `HandleOfNoRowTest`).

Either identity can sit on a **network backing** (step 14.10,
`docs/design.md` "Backings without a filesystem UUID"; the evidence an NFS
client gives, measured by `//test/qemu:nfs_backing_test_uml`, is `NfsEvidence`:
the server's generation inside the handle, enforced by the server's
decode). Three things only a network backing does are in the model: the
backing replaced by another whose objects have byte-identical handles
(`Swap`, `SwapBName`), which the start refuses when the root's handle
differs, the administrator then deleting the database (`StartRefused`). It
often does not differ (`SameIdentity`): knfsd's handle of an export's root
holds the `fsid=` number and no inode (`fs/nfsd/nfsfh.c:_fh_update`,
`FILEID_ROOT`, Linux v6.12 and v6.18), root inode numbers are constants, and
an NFS client gives no generation and, before 6.17, no birth time. So the
start also has to find something of the cache as it was left (`Proven`; row
F1628): SOURCE's mount is the last start's (the same boot and mount id,
`dbAt.mnt`), or the root's change time is its row's, or that of a row whose
attributes are known and which is not dirty (`MayTry`), opened by its handle
(`Unchanged`). Without that it refuses, calling the
cache another's only if the root's current row or an object that opened has
another change time (`CallsAnother`). If none opened (`NoAnswer`) the server may
only be out: an `ESTALE` is all that `open_by_handle_at` makes of any failure
(`RightSourceNotCalledAnother`, `known_bugs/ident_net_estale_is_another`). With
nothing to try (`NothingToTry`) it starts cold, since a recovery's probe by
handle could not tell another backing's object with the same handle
(`known_bugs/ident_net_unproven_kept`). What stays undetected is a copy of the
filesystem, whose change times are the original's
(`limitations/ident_net_same_identity`). A row's change time is its object's by
construction: dcfs reads it after each change of its own (phase 3), nothing
else changes an object, and one that may change with no request (open for
writing, mapped) has no known attributes. An outdated one, as after a server
that lost its last changes, only sends the start to the next row. Second, a
server outage, during which a
request reaching the backing gets `EIO` or, with `TransientEstale`, an
`ESTALE`, and no row goes for it because the parent check cannot confirm
anything while the server is out (`ServerDown`, `ServerUp`, `Confirmed`;
`BugUnconfirmedEstale` is the depth-two parent check before row F1628),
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
tools/bazel test //formal:ident_test //formal:ident_oob_test //formal:ident_power_test \
  //formal:ident_btime_test //formal:ident_subvols_test //formal:ident_target_test \
  //formal:ident_net_test //formal:ident_net_same_root_test \
  //formal:ident_target_net_test \
  //formal:ident_btime_drop_test //formal:ident_mounts_test \
  //formal:ident_subvol_redrawn_test //formal:ident_files_subvols_test \
  //formal:ident_subvol_rollback_test //formal:ident_decode_test \
  //formal:ident_net_root_btime_test //formal:ident_net_root_btime_drop_test
tools/bazel test //formal:known_bug_ident_skip_identity_statx_test   # and the other known_bug_ident_*
tools/bazel test //formal:limitation_ident_wipe_test                 # and the other limitation_ident_*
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
the stubs: a cache of a schema before v0.3's starts fresh, so no handle of
an old stub is modelled. The kernel side, at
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
| `sid`, `dbSid` | the identity the backing presents (1, or 2 after a swap to a backing with another one): for a network backing `f_type` and the root's handle; the one the database recorded (0 after a wipe, until the next start records it) | `RootIdentity` (`ProbeRoot`), `cache_state.source_identity` and the root row. No row or handle carries a filesystem of its own |
| `srv`, `hep`, `swaps`, `outages` | the server answers or is out; the epoch of its handles (bumped when a server with volatile handles comes back); the bounds' counts | the NFS server (model-only) |
| `rootBt`, `dbRootBt`, `dbRootOf` | the backing root's birth time (0 without `btime`; another after a `Swap` with `SwapRootBt = "other"`); the root row's; the `rootBt` the root row was last written from (checking only) | the root, `UpsertRoot`'s row 1 |
| `dbAt` | the backing (`fs`) and the mount of it (`mnt`) the last start was over; a swap or a power loss gives another mount | the root row's change time; `cache_state.boot_id` and `mount_id` |
| `cmpSplit` | the listing's birth-time compare once disagreed with `BtAgree` (history) | `RecordChild` |
| `mnt`, `cview` | the host's mount on each name below SOURCE; the mounts dcfs's clone shows (none, unless a bug of `SubvolBugs`) | the host; `open_tree`, `mount_setattr` |
| `treeSeen`, `mntServed` | the tree ids live at the last start or handed out since (model-only: the assumption above); dcfs served a mount's root (history) | |
| `redrawn` | the subvolumes of `OldRootItems` whose uuid a start drew again (once at most), so whose generation is another (`SubGen`) | the kernel (model-only) |
| `srcMounted`, `srcHeld` | SOURCE's own mount is there, in the caller's namespace; dcfs holds a descriptor on it (taken by a start, closed with the process) | the host; dcfs's descriptor (row F1346 step (d)) |
| `nsMnt`, `hostMntMoved` | the mounts of the namespace dcfs's requests run in where it is not the host's (only with `"requests_in_private_ns"`: the copy its start made); a request of dcfs's removed or moved a name the host has a mount on (history) | the plan's slice S4a |
| `fsNew`, `rolled` | (row F1416) the subvolumes made behind dcfs's back since the last power loss, whose create btrfs may not have committed; those a power loss took back (history) | btrfs (model-only) |

| Action | What it does | dcfs |
|---|---|---|
| `Lookup(n)` | the probe of n, a file (one step: one descriptor); `UpsertInode`: the row that matches (inode number, generations agreeing, handle bytes, birth times agreeing), else the stale rows of that inode number go and, if a removed record holds the object (`HeldAt`), its nodeid gets its row back and the record goes (row F1632), or else a new row takes the next id and a fresh generation (Phase 14: the row of the inode number); the entry reply | `LookupOrPopulate`, `ResolveName`, `ProbeObject`, `UpsertInode`, `ReplyEntry` |
| `SubLookup(n)` | the lookup of a subvolume: nodeid `SubBase` + its tree id, generation `SubGen` (`GenOf`, until a start draws its uuid again), no row; refused (no reply) for a tree id from `PlaceBase` - `SubBase` (2^62) up | (row F1346, step (c)) |
| `PlaceLookup(n)` | the lookup of a snapshot placeholder (the plan's B9): the nodeid and generation of its row, or a new row: the next nodeid of the counter (`PlaceBase` up) and a random generation (`PlaceGen`) | (slice S5a) |
| `MountLookup(n)` | a lookup that would serve a mount's root: only a bug of `SubvolBugs` lets the clone show one | |
| `Refresh(r)` | a statx of the object a held nodeid's identity-verified descriptor reaches, written into its file row | every `WriteAttrs` of a file row: `RefreshAttrs`, `RefreshAttrsFromFd`, `FillHeldAttrs`, `RecordNewLink`, `ReconcileAttrs` |
| `Relink(r, n)` | LINK of the object a removed record holds to a free name: a new row for it with the nodeid's generation; the removed record goes | `LinkRemoved`, `RecordRelinked`, `ReinstateInode` |
| `RelinkUnrecorded(r, n)` | (row F1632) the same LINK whose record fails after the linkat: the name holds the object, r keeps its removed record and no row | `LinkRemoved` when `RecordRelinked` fails (`Removed::named`) |
| `RefreshRoot` | a statx of the root written into the root row (no identity check) | `RefreshAttrs` of `kRootInode` through `OpenRoot` |
| `Create(n)` | a new object, maybe on a recycled inode number, recorded and replied | `RecordNewChild` |
| `Unlink(n)`, `Rename(n, m)` | of a name with no mount on it in the namespace the request runs in (`Blocked`: `EBUSY`, `fs/namei.c:vfs_rmdir` and `fs/namei.c:vfs_rename`, Linux v6.18; a host's mount that is not refused goes with the name, `detach_mounts`, or moves with it); phase 1 marks the row dirty (a durable commit unless it already was); an unlink's removed record holds the object if the kernel holds the nodeid, and phase 3 deletes the row; a rename keeps the row and nodeid | `RemoveChild`, `HoldForRemoval`, `Rename` |
| `Access(r)` | a request on a nodeid the kernel or a handle names reaches the backing filesystem and resolves to an `ESTALE` the parent check confirms (`Confirmed`: only while the server answers): the row goes | `OpenNode`, `VerifyBackingIdentity`, `ForgetStale` (and through `OpenNode`: `ParentOf`, refreshes, opens) |
| `DotLookup(h)` | the client presents a handle the kernel has no matching inode for (one it took, or one it built for a subvolume elsewhere, `Forged`): `LOOKUP(id, ".")`, answered from the row (Phase 14 without a row: by inode number; a nodeid at or above `SubBase`: the live subvolume of that tree id if it is `Below` SOURCE, else `ESTALE`); the kernel makes its inode and compares generations | `Lookup` of `"."`, `EntryFor` (the plan's slice S5b) |
| `NfsTake(r)`, `Evict(r)` | the client takes a handle of an inode the kernel holds; the kernel evicts an inode (its removed record goes; one whose object has a name again first gives r its row back, dirty, while the server answers: row F1632) | `fuse_encode_fh`; `Forget`, `ForgetRecord`, `RecordNamedRemoved` |
| `Sync`, `Persist` | a sync point empties the dirty set (not durable by itself); a durable commit (a phase 1 elsewhere, a durable point, a WAL checkpoint) | `SyncBacking`, `ClearDirty` |
| `OobUnlink(n)`, `OobCreate(n)`, `OobRename(n, m)` | with `OutOfBand`, changes behind dcfs's back, running or not (a create may recycle an inode number, or make a subvolume, on a tree id no live subvolume has, and, while dcfs runs, none live at the start or handed out since (`treeSeen`); a subvolume with another nested in it is not deleted, `ENOTEMPTY`) | |
| `OobMount(n)`, `OobUmount(n)` | with `OutOfBand`, the host mounts one of `MountRoots` on the directory at n, or unmounts it; the clone sees it only with `"shared_propagation"` (while dcfs runs) or `"clone_then_private"` (in the window) | |
| `MadePrivate` | with `"clone_then_private"`, the start's `mount_setattr`: the window ends and dcfs serves | |
| `SourceUmount`, `SourceMount` | with `OutOfBand` and `MountRoots`, the host unmounts SOURCE's own mount (`EBUSY` while a mount is below it or dcfs holds its descriptor, the kernel's rule), or mounts it again; dcfs starts only with it mounted, and takes the hold (not with `"no_source_hold"`) | dcfs's descriptor on SOURCE (row F1346 step (d)) |
| `Crash`, `PowerLoss`, `Stop`, `Wipe`, `Start` | the daemon dies (the database keeps its commits) or the power goes (it rolls back to `dur`; the backing filesystem keeps what it did, but btrfs may take back subvolume creates it had not committed, `fsNew`, row F1416); a clean stop; the database deleted while stopped; the start, which after an unclean shutdown probes the dirty rows by handle | `StartRun`, `ProbeRecoveredRows`, `FinishRun` |
| `ProbeStat(n)`, `ProbeRead` | with `ProbeByName` (not the code): the statx, then the handle and the generation in `ProbeOrder`, each read resolving the name again | |
| `Swap` | the backing replaced by another (`SwapBName`), between runs or, with `SwapWhileUp`, while dcfs runs; its objects may have byte-identical handles to this one's, which are out of reach (dead) from then on; it presents another identity (root handle) unless `SameIdentity` | (the administrator, the server) |
| `StartRefused` | the start finds another identity than the database's, or a root birth time that disagrees with the root row's, and refuses; the administrator deletes the database and starts again, cold (`Start` itself requires the identity the database recorded, unless `BugNoSourceCheck`) | `main.cc`'s source-identity and root checks |
| `ServerDown`, `ServerUp` | a server outage: requests that reach the backing get `EIO` (soft mount) or wait (hard), or with `TransientEstale` an `ESTALE` (an export not loaded yet), and requests that probe or mutate it are not taken; `Access` does not forget a row for either (unless `BugForgetOnError` for `EIO`, `BugUnconfirmedEstale` for the `ESTALE`); with `VolatileHandles` every handle changes when it comes back | `ForgetIfGone` |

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
| `OneObjectOneNodeid` | (row F1632) no two nodeids the kernel holds stand for one live object |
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
way. Row F1632 (`MC_ident_relink`; the others' counts were unchanged): a
run of 2026-12-19 from lane-107, the same way.

| Configuration | Test (tier) | Checks | States | Time |
|---|---|---|---|---|
| `MC_ident.cfg` | `ident_test` (medium) | counted ids, ext4's evidence, names a, b (o1, o2), o3 recycling o1's inode number, 3 row ids, 2 handles, 1 crash; every property | 14,361 | 15 s |
| `MC_ident_relink.cfg` | `ident_relink_test` (medium) | row F1632: as `MC_ident.cfg`, with a LINK of a removed object whose record fails after its linkat (`"relink_record_fails"` in `Unassume`), no crash; every property, and `OneObjectOneNodeid` | 9,922 | 3 s |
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
| `MC_ident_decode_own.cfg` | `ident_decode_own_test` (medium) | slice S5b's review: SOURCE the root of subvolume s3 and a directory inside s5; the client's built handles of s3 and s5, a crash and a cache wipe; `OnlySourceDecoded` (dcfs answers neither) and every other property | | |
| `MC_ident_placeholder_subvol.cfg` | `ident_placeholder_subvol_test` (medium) | slice S5a's review: p1 at a, s1 at b on tree id 5, from `PlaceBase` - `SubBase` up but below `SubBase` (refused); the identity properties and `NodeidKindsDisjoint`. Run of 2026-12-16 on BuildBuddy's remote executors | 8 | 0 s |
| `MC_ident_placeholders.cfg` | `ident_placeholders_test` (medium) | the clone-of-SOURCE plan's slice S5a: snapshot placeholders p1 at a and p2 at b, each a nodeid from `PlaceBase` up from a counter and a random generation; a power loss (which rolls the counter back) and a wipe (which resets it); every property but `ServedWhileLive`, and `NodeidKindsDisjoint`. Run of 2026-12-16 on BuildBuddy's remote executors | 2,830 | 0 s |
| `MC_ident_files_subvols.cfg` | `ident_files_subvols_test` (medium) | row F1416: o1 at a, s1 at b, o3 on o1's inode number and s3 on s1's tree id later, s5 refused; changes behind dcfs's back, a power loss that may take back a subvolume create; every property but `ServedWhileLive`, and `NodeidKindsDisjoint` | 1,074,402 | 1 min 23 s |
| `MC_ident_subvol_rollback.cfg` | `ident_subvol_rollback_test` (medium) | row F1416: s1 made while dcfs runs, a power loss that may take its create back, s3 on its tree id later; every property, and `NodeidKindsDisjoint` | 640 | 0 s |
| `MC_ident_target.cfg` | `ident_target_test` (medium) | Phase 14's identity, a crash, a power loss and a cache wipe; every property | 255,351 | 1 min 30 s |
| `MC_ident_net.cfg` | `ident_net_test` (medium) | step 14.10: counted ids on an NFS client (`NfsEvidence`), a server outage answering a transient `ESTALE`, a crash, and the backing swapped between runs for one with another identity whose o4 has o1's handle bytes (refused, then cold); every property | 63,030 | 26 s |
| `MC_ident_net_same_root.cfg` | `ident_net_same_root_test` (medium) | row F1628: as above with a backing whose root is equal in all the start compares (`SameIdentity`), a crash, a power loss and an outage answering `ESTALE`: the start's proof refuses it; `RightSourceNotCalledAnother` and every property but `ServedWhileLive` (with nothing to try the start goes cold on the right backing too) | 325,047 | 13 s |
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
| `known_bugs/ident_decode_own_subvolume` | slice S5b's review: the decode without its refusal of a root on SOURCE's own `st_dev` (`"no_own_check"`) | `OnlySourceDecoded` | the client presents its built handle of s3, SOURCE's own subvolume: its `..` is SOURCE itself, and the reply is s3, the root directory at a second nodeid |
| `known_bugs/ident_relink_unrecorded_new_row` | row F1632: a resolve that finds an object a removed record holds makes it a new row and nodeid (`"relink_unrecorded_new_row"`) | `OneObjectOneNodeid` | look a up (o1, nodeid 1); unlink a (a removed record holds o1); link nodeid 1 to a, its record failing; look a up: o1 at nodeid 2 too |
| `known_bugs/ident_relink_unrecorded_evict_drops` | row F1632: the last FORGET of a removed record whose object has a name again leaves its nodeid no row (`"relink_unrecorded_evict_drops"`) | `ServedWhileLive` | look a up (o1, nodeid 1); the client takes its handle; unlink a; link nodeid 1 to a, its record failing; the kernel evicts nodeid 1: o1 lives at a, its handle is not accepted |
| `known_bugs/ident_tree_limit_at_subbase` | S5a's review: tree ids refused only from `SubBase` (`"tree_limit_at_subbase"`), not `PlaceBase` - `SubBase` | `NodeidKindsDisjoint` | look b up: s1, tree id 5, gets nodeid 13, a placeholder's |
| `known_bugs/ident_placeholder_fixed_generation` | S5a's review: generation 1 for every placeholder (`"placeholder_fixed_gen"`, as 7109adc31 had it) | `HandlesResolveToTheirObject` | look p1 up (nodeid 12, generation 1); the client takes its handle; stop, wipe, start; look p2 up (nodeid 12 again, generation 1): the handle of p1 is accepted and reaches p2 |
| `known_bugs/ident_files_subvols_wrap` | row F1416: `MC_ident_files_subvols` with a tree id at or above 2^63 served (`"no_tree_limit"`) | `NodeidKindsDisjoint` | behind dcfs's back, s1 at b deleted and s5 made there; look b up: s5 at nodeid 1 |
| `known_bugs/ident_subvol_otransid_rollback` | row F1416: `MC_ident_subvol_rollback` with the `otransid` as every subvolume's generation (`"otransid_generation"`, the design before russ's ruling of 2026-12-04) | `HandlesResolveToTheirObject` | s1 made at a while dcfs runs; look a up; the client takes its handle; a power loss takes s1's create back; start; s3 made on its tree id with its `otransid`: the client's handle of s1 reaches s3 |
| `limitations/ident_wipe` | counted ids: a cache wipe | `ServedWhileLive` | look a up; the client takes its handle; stop; wipe; start: `ESTALE` for a live object (docs/limitations.md: such handles do not survive deleting the database) |
| `limitations/ident_relink_crash` | row F1632: a crash after a LINK whose record failed, before a lookup of the name or the last FORGET gave the nodeid its row back (the removed record is in memory only) | `ServedWhileLive` | look a up; the client takes its handle; unlink a; link the nodeid to a, its record failing; crash; start: `ESTALE` for o1, which lives at a |
| `limitations/ident_power_loss` | counted ids: a power loss | `ServedWhileLive` | look a up (its row not yet durable); the client takes its handle; power loss; start: `ESTALE` for a live object (docs/limitations.md: such handles of objects first recorded since the last durable commit) |
| `limitations/ident_no_generations` | no generation in the handle, no `FS_IOC_GETVERSION`, no birth time | `ReuseDetected` | look a up; unlink a; the kernel evicts it; create o3 on o1's inode number; power loss (the deletion of a's row is lost, the dirty mark is not); the start's probe reaches o3 and keeps the row for it |
| `limitations/ident_target_out_of_band` | Phase 14 with a recycling behind dcfs's back | `NoBadInode` | look a up (inode 1, o1's generation); a unlinked behind dcfs's back; create b: o3 gets inode 1, and the reply's generation makes the kernel mark the old inode bad (`EIO`). Counted ids give o3 a new nodeid (`MC_ident_oob.cfg`) |
| `limitations/ident_target_uncached_nodeid` | Phase 14 with a recycling behind dcfs's back, a held nodeid whose row went | `HeldResolvesToItsObject` | look a up; a replaced behind dcfs's back by o3 on the same inode number; a request finds the row stale (`ESTALE`, the row goes); the next request opens inode 1 by number and reaches o3. Only `LOOKUP(".")` has the kernel compare generations: dcfs answers `ESTALE` to every other request on a nodeid without a row, and on a held one whose row is another object's (`Context::held_generations`), so this cannot happen in it |
| `known_bugs/ident_net_no_source_check` | step 14.10: a start that does not compare the backing's identity | `HandlesResolveToTheirObject` | look a up (o1, row 1); the client takes its handle; stop; the backing is swapped (o4 at a, with o1's handle bytes); start without the check: the client's handle is accepted from row 1 and decodes to o4 |
| `known_bugs/ident_net_root_alone_proves` | row F1628: the start takes the root row's check alone for proof (the design of 2026-10-17) | `HandlesResolveToTheirObject` | look a up (o1, row 1); the client takes its handle; stop; the backing is swapped for one with an equal root (o4 at a, with o1's handle bytes); start: the client's handle decodes to o4 |
| `known_bugs/ident_net_handle_alone_proves` | row F1628: a row's handle that opens is proof, its change time not compared (btrfs's generations are transaction numbers, `fs/btrfs/inode.c:btrfs_create_new_inode`, v6.18) | `HandlesResolveToTheirObject` | look a up; the client takes its handle; dcfs crashes, the root not known; the same swap; the start tries row 1, which opens o4, and serves the cache |
| `known_bugs/ident_net_estale_is_another` | row F1628: a row whose handle does not open is taken for another backing's | `RightSourceNotCalledAnother` | look a up; a sync point; a power loss, the root not known; the server goes out; a start would try row 1, get `ESTALE` and call the cache another server's |
| `known_bugs/ident_net_unproven_kept` | row F1628: a cache with nothing to try is served, its rows left to the recovery's probes by handle | `HandlesResolveToTheirObject` | look a up; the client takes its handle; dcfs crashes; the same swap; start: the rows stay, and the client's handle reaches o4 |
| `known_bugs/ident_net_forget_on_error` | step 14.10: a row forgotten on any error during a server outage, not only on a confirmed `ESTALE` | `ServedWhileLive` | look a up; the client takes its handle; the server goes down; a request on row 1 fails and the row goes; the server comes back: the client's handle of the live o1 is `ESTALE` |
| `known_bugs/ident_nameless_estale` | row F1628: an `ESTALE` believed for an object with no cached name, as nobody can be asked (the code since step 11.3b) | `ServedWhileLive` | look a up; the client takes its handle; the server goes out answering `ESTALE`; a request on row 1, its name not cached, forgets the row; the server comes back: the client's handle of the live o1 is `ESTALE` |
| `known_bugs/ident_net_unconfirmed_estale` | step 14.10's review: a row forgotten on an `ESTALE` the parent check did not confirm (the code before row F1628, at depth two: a parent's `ESTALE` taken as "gone", while on NFS a parent opens from the client's inode cache and its statx gets the transient `ESTALE`) | `ServedWhileLive` | look a up; the client takes its handle; the server goes out answering `ESTALE`; a request on row 1 forgets the row; the server comes back: the client's handle of the live o1 is `ESTALE` |
| `limitations/ident_net_same_identity` | the backing swapped between runs for a copy of itself (a replica, a disk image): the same root, handles and change times (`Unassume`'s `"copied_change_time"`; the guarantee of no replacement by another copy) | `HandlesResolveToTheirObject` | as `ident_net_root_alone_proves`, with the start's proof passing |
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
`identities` (the forged-request harness's `StartTrace()` does, and so does
the guests' recorder), on lines `DCFS-IDENT <trace> <nodeid> <json>`.
A trace begins at the entry reply dcfs counts first; a subvolume's nodeid
(row F1346: it has no row) is not traced. The first line says `"derived":true`
for a nodeid made from the inode number (ext4, xfs, btrfs), and then the rules
for such a nodeid below hold for it, under any configuration.

| Line | From | Model step (`IdentTrace.tla`) |
|---|---|---|
| `reply` (`via`, `fgen`) | `LifetimeChanged` `kLookup`, `kCreated`, `kTmpfile`: an entry reply; `fgen`, the generation it carried, is the row's (read from the database: nothing writes it between `EntryFor` and the event), or with no row the removed record's (row F3291) | `T_IdReply`: the row exists, and every reply of one incarnation carries the same generation (`NoBadInode`). A row id's row never went in this trace (no nodeid is handed out twice: `AUTOINCREMENT`). A nodeid made from the inode number (`derived`, or `Target = TRUE`: `trace_tests/ident_target.cfg`) comes back: after its row went and the kernel holds no inode for it, a reply may carry another generation (`ident_nodeid_reused`; `ident_derived_nodeid_reused` with the mark; without either the same trace is rejected, `ident_nodeid_reused_today`); while the kernel holds it, or when its row never went, it may not (`ident_nodeid_reused_while_held`, `ident_generation_changed_after_forget`); the return resets "gone", so a third generation needs another row going (`ident_nodeid_reused_twice`) |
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

The gaps: the traced guest suites write identity traces (slice 0 of row
F2004), but none of them is `handles_test` or `nfs_test`, so the real
kernel's `LOOKUP(".")` reconnections and its NFS handles are still checked
only by those, not against the model; no traced run has
a power loss, a wipe or a recycling the handle does not show (the harness
fakes one by changing the row's recorded generation). And `IdentTrace.tla`'s
run steps (`T_IdRun`: `destroy`, `crash`, `restart`, `start`) take the row
and its birth time flag from the line (`Step`), where `LifetimeTrace.tla`'s
compare what the line carries with the model's state: a row lost, or a
birth time forgotten, across a start is not checked by the identity trace.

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
| `since` | ticks since the last sync point | `PeriodicSync::last_sync_` |
| `oldest` | ticks since the first commit a power loss may lose (`None`: nothing to lose) | the WAL frames since its last fsync |
| `dirty` | the dirty set may be non-empty | `PeriodicSync::SyncDue` |
| `busy`, `due` | a request is being served; a sync point is under way, its durable point to come | `SessionLoop::ServeMessage`; `DirCacheFS`'s sync point |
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
| `AutoCheckpointFails` | The same, failing (an I/O error of the cache disk): sets `failed`, and `poisoned` (row F1581; not under `BugCheckpointErrorIgnored`) | `CheckpointAfterCommit` in bedrock's `sqlite.cc` |
| `Start` | A request starts; not in a `poisoned` run | `SessionLoop::ServeMessage` |
| `Fsync` | An FSYNC or FSYNCDIR (step 25.28b): a sync point of a file that runs no `syncfs` (the clock and the dirty set stay), but the cache's durable point before its reply; only while not `poisoned` | `DirCacheFS::Fsync`, `Fsyncdir`, `MakeCacheDurable` |
| `FsyncFails` | The same with a durable point that fails (its fsync, or the failure the connection holds): the request replies `EIO`, and the run is `poisoned` | the same |
| `Finish` | The request ends: its reply; if a sync point is due (`PointDue`: a period since the last; with a period of zero, only for a due row, at most once an expiry) and none is under way, one begins, with the rows as old as the expiry (`RowDue`, `PointBegins`); not in a `poisoned` run, whose request ends the run | `DirCacheFS::RunDueSyncPoint`, `SyncDue` |
| `PointStep` | The sync point syncs one object and clears its row (a normal commit); requests are served between two steps | the same |
| `PointEnds` | The sync point ends with its durable point | the same, `MakeCacheDurable` |
| `DurablePointFails` | The same with a durable point that fails (an I/O error of the cache disk): the run is `poisoned`, and its request's end is the run's | its WARNING, `SessionLoop::Run` |
| `DeleteAndRestart` | A `poisoned` run ends, the administrator deletes its cache, and the next start makes a fresh one: nothing is left to lose, and no dirty row; the backing's changes not yet durable stay, so it owes a sync (`owedSync`; not under `BugDiscardSkipsSync`) | `RefuseFailedCache` of an empty database, the first mount's path |
| `RestartOverFailed` | Not the code (`BugFailureNotRecorded`): a start on the same boot over the cache that a `poisoned` run left; its connection holds no failure, and the gap stays (`failed`) | what `RefuseFailedCache` refuses |
| `StopAndCarry` | An orderly stop and a start on the same boot over the same instance of the backing: neither syncs it, so its changes not yet durable stay, and so does the dirty set (`CarriedDirty`), its age counted from the start; the stop's checkpoint and the start's kSync commit make every commit durable | `FinishRun`, `StartRun`'s `CarryDirty` |
| `OwedSync` | A fresh database's start syncs the backing before it caches anything or serves (`Commit`, `Phase1` and `Start` wait for it) | `InitRoot`'s `SyncIfOwed` |
| `Tick` | One tick of time passes (saturating at `MaxAge`) | the clock |
| `Change` | The kernel's settings change (a write to `/proc/sys/vm`), queuing an event on dcfs's watch | an administrator's `sysctl` |
| `MissedChange` | The same through another proc mount: no event (only with `ChangesMissed`) | the same |
| `SeeChange` | Between requests, dcfs reads the queued event and both values again | `WritebackWatch::OnChanges` |
| `PowerLossAndRestart` | The commits a power loss may lose are lost; the next process's clock starts | `StartRun` |

Commits may come at any moment, not only inside
requests, in any number: a request may run for many intervals on a slow
backing. That only adds behaviors. Requests do not overlap: dcfs serves
one at a time, and none during a sync point's step.

A durable point that fails is not repaired by a later one. Linux reports
a writeback error to one fsync only: "After an error has been reported on
one request, subsequent requests on the same file descriptor should
return 0, unless further writeback errors have occurred"
(`Documentation/filesystems/vfs.rst`, Linux v6.18), and the pages it
could not write may never reach the disk (ext4 ends their writeback
without dirtying them again, `fs/ext4/page-io.c:ext4_finish_bio`). SQLite's recovery
stops at the first WAL frame whose checksum chain breaks, so every commit
after the gap is lost with it, kSync commits included. So `failed` stays
set until the run ends, and every durable point after a failure leaves
`oldest` as it is (`Durable`). So the first failure poisons the run
(`poisoned`, step 25.28d; row F1581 made the connection hold it): the
request it failed in replies `EIO`, the run serves no other request,
makes no kSync commit and replies OK to no FSYNC, and it ends with its
cache database left for the administrator (russ, 2026-12-28). On the same
boot no start takes it, only a fresh one once the administrator has deleted
it (`DeleteAndRestart`): the kernel would show the new run every commit, and
the gap would stay (`known_bugs/durability_failure_not_recorded`). A power
loss or a reboot is an ordinary one: recovery stops at the gap,
which comes after the last durable point that succeeded, so it loses
only what `oldest` says a power loss may lose. The failure may be a
kSync commit's, which SQLite rolls back, or SQLite's
own checkpoint after a commit, which fsyncs the
WAL before it copies a frame (`walCheckpoint` in `wal.c`): SQLite's hook
for it, `sqlite3WalDefaultHook` (`main.c`, SQLite 3.53.4), returns
`SQLITE_OK` whatever the checkpoint returned, and the error it consumed
is gone from the next fsync, so dcfs runs that checkpoint from a hook of
its own that records a failure of the cache's storage
(`CheckpointAfterCommit` in bedrock's `sqlite.cc`; `sqlite_durable_test`'s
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
(`oldest = None`), or with a sync point under way (`due`), whose end makes
them so: the point is as many steps as it has objects, and the loop does one
after each request; `LostOnlySinceSync`, the reason, says that between
requests every commit a power loss may lose came after the last sync
point began (`oldest <= since`), or that point has yet to end;
`FsyncedDurable` says that once an FSYNC has
replied OK, and
until the next commit, a power loss loses nothing (`oldest = None`): what
the FSYNC's durable point is for, the inode rows an NFS client's handles
name among it. (`dcfs.tla`'s
`FsyncedCacheDurable` says the same of `FsyncDurable`, in the
`MC_litmus_fsync_*` configurations.) The bound is at requests, not at
every moment: the sync timer is set for a change alone (docs/style.md, "No
timers"), so an idle daemon's last interval's commits of reads wait for its next
request.
Row F1062 adds the rule [A dirty row drives no sync before the kernel's
own writeback](/docs/rules/design/dirty-row-no-sooner.md): `NoEarlySyncfs`
says that no syncfs runs for a row younger than the kernel's expiry, and
`NoPeriodicPointAtZero` that with the kernel's periodic writeback off no
sync point runs but for a row past it; both except while a change of the
settings is queued and dcfs has not read it yet. The settings change at any
moment; the safety properties hold whatever they are, and with a change the
watch misses too (`limitations/durability_missed_change.cfg` checks them
there); only the rule can then fail, in the direction of a sync sooner than
the kernel's. `MC_durability.cfg` checks all eight with periods of two and
three ticks and expiries of none and two (578 distinct states before row
F1062); `MC_durability_zero.cfg` with periods of zero and
two, all but `BoundAtRequestEnd`. Before row F1062,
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
| `durability_carry_drops_dirty` | not the code: the start after an orderly stop on the same boot and instance drops the dirty set, though the stop synced nothing (`CarriedDirty <- NothingCarried`) | `UnsyncedIsDirty` | a phase 1, the stop, the start |
| `durability_failure_not_recorded` | not the code: a start on the same boot takes the cache whose disk failed, as after a kill of the daemon (`BugFailureNotRecorded`) | `BoundAtRequestEnd` | a fill, a failure, the start, and a request whose sync point ends with the fill still losable |
| `durability_discard_skips_sync` | not the code (review finding 1 on step 25.28d): the start after a poisoned run caches before it syncs the backing (`BugDiscardSkipsSync`) | `UnsyncedIsDirty` | the backing holds a change not yet durable at the first start, an autocheckpoint fails, and the fresh start leaves the change undirtied |
| `durability_fill_before_owed_sync` | not the code (the poison's review): a fresh database's start fills before it pays the sync it owes, as `InitRoot` filled the root before `SyncIfOwed` (`BugFillBeforeOwedSync`) | `NoFillOfUnsynced` | the first start over a backing with a change not yet durable, and a fill |
| `durability_durable_point_error_forgotten` | before row F1581: a durable point's failed fsync reported once, the next one fsyncing again (`BugDurablePointErrorForgotten`) | `FsyncedDurable` | a fill, a request whose FSYNC fails and then replies OK to a second FSYNC with the fill still losable |
| `durability_sync_before_expiry` | before row F1062: the periodic sync point's syncfs ran for any dirty row, however young (`BugSyncBeforeExpiry`) | `NoEarlySyncfs` | a dirty row recovery kept, a period's ticks, a request whose sync point syncs it before the expiry |
| `durability_zero_period_every_request` | not the code: a period of zero taken as a period, so every request runs a sync point (`BugZeroPeriodEveryRequest`) | `NoPeriodicPointAtZero` | a request whose start runs a sync point with nothing due |

`premise_lost_only_since_sync_test` checks `LostOnlySinceSync` alone on
the second. Its links to the code: `CacheDurable` is the periodic sync
point's durable point in `dcfs.tla` and its traces (the
`CacheMadeDurable` event), `FsyncDurable` an FSYNC's or FSYNCDIR's;
`fault_power_test` cuts the power on real
disks with a fill on each side of a periodic sync point, with a dirty set
and without: the one before survives, the one after does not; and
`sqlite_durability_test` judges the crash states of the durable points
(an FSYNC's, the periodic sync point's).

```sh
tools/bazel test //formal:durability_test //formal:known_bug_durability_never_checkpoint_test \
           //formal:known_bug_durability_sync_point_skips_checkpoint_test \
           //formal:known_bug_durability_fsync_skips_durable_point_test \
           //formal:known_bug_durability_checkpoint_error_ignored_test \
           //formal:known_bug_durability_commit_error_forgotten_test \
           //formal:known_bug_durability_durable_point_error_forgotten_test \
           //formal:known_bug_durability_poisoned_run_goes_on_test \
           //formal:known_bug_durability_failure_not_recorded_test \
           //formal:known_bug_durability_carry_drops_dirty_test \
           //formal:known_bug_durability_discard_skips_sync_test \
           //formal:known_bug_durability_fill_before_owed_sync_test \
           //formal:premise_lost_only_since_sync_test \
           //formal:limitation_durability_idle_test
```

## The writeback model

`writeback.tla` (row F3061) puts the kernel beside dcfs's sync points:
the flusher, the filesystem's own commit, a failure of either, other
programs, the holders of a file and the disk are actors of their own. It
came from russ (2026-12-23: "Make sure the formal model properly covers
the behavior for all possible phases of the two timers of dcfs's and the
kernel's writeback. Also make sure that the kernel's high-water mark
early-writeback is covered too"; "and also the model in covering those
should reason about disk spinups"), and it decided what replaces the
sync point's `syncfs` (`dcfs/sync_point.h`;
`docs/plan/notes/sync-timer-design-2026-12-23.md`, step 2).

There is no clock, so every phase of one timer against another is an
interleaving, and safety rests on none. A change is not kept as a value
but as how far it has got: in memory (`"dirty"`), written with its size
in no transaction yet (`"wrote"`), in the filesystem's transaction
(`"trans"`) or durable (`"clean"`). That is all a clean row can be wrong
about, and it makes the state space finite with no bound on changes,
points or kernel steps. The items are D's and E's entries and attributes,
F's name in each (`ND`, `NE`; `names`: where it is), F's metadata (`M`),
F's size and blocks (`S`) and ext4's test write (`P`). dcfs caches no
contents, so a row stands for none.

| Action | What it does |
|---|---|
| `KWrite` | the flusher writes one dirty item, whatever its age: the high-water mark's background writeback, or an expired inode's; on a `lazytime` mount also times held back in memory |
| `KSizes` | with `SizeLate` (btrfs), a written file's size joins a transaction, a step after its pages' writeback |
| `KCommit` | the filesystem commits any part of its transaction |
| `KCommitFails`, `KNotices` | a commit's I/O fails, at any moment; ext4 notices only when a journal handle next starts |
| `KForgetsError` | the kernel drops the inode of a file it could not write, and the error with it |
| `KDirFails` | a directory's block is not written (`DirsCanFail`, generic), which one `fsync` is told |
| `KWriteFails`, `OtherSync` | a file's data is not written; another program's sync call is told of a failure in dcfs's place |
| `Store`, `LastClose`, `Forget`, `DeadEnd`, `DeadGone` | what changes a file with no request, and its end (row F3025) |
| `Phase1`, `Syscall`, `Phase3` | a mutation of dcfs's, the kernel's steps between them |
| `FlightStart`, `FlightEnds` | a change of an object outside the model, under way while a point runs (`Overlap`) |
| `SyncBegin`, `SyncNext`, `SyncStep`, `Clear`, `Durable` | a sync point: its objects, then for each the backing calls, a step each, and its row cleared; requests run between two objects (`left`). On ext4 F's own call is one and the commit the next |
| `SweepsCreated` | the rows of new objects go together once their directories' `fsync`s have covered them |
| `Dies`, `Starts`, `Carries`, `Remounts`, `PowerLoss` | the daemon's crash and start, an orderly stop and start over the same mount and over another one of the same boot, and a power loss, at any moment |
| `Records` | the mark of a failed `fsync` that the cache's database refused is made after all (`Unrecorded`) |
| `KShutdown` | btrfs shuts down: every transaction fails, and `statvfs` does not say so |
| `FsyncTold`, `FsyncdirTold` | a program's `FSYNC` or `FSYNCDIR`, passed on, is told of what was not written |
| `KEvict`, `DiskIdle` | the kernel drops an inode from memory; the disk goes idle, at any moment (`disk.tla`, which `spinup.tla` shares) |

**The filesystems.** `"generic"` is any Linux filesystem: `fsync(2)`
makes a file's data and attributes durable and a directory's entries,
`syncfs(2)` everything. An entry made durable does not bring its object, and
on an ext4 without a journal it is lost (row F4234). On the others, and on
NFS, it does, no older than its create (`BornWithName`, which `ForceKinds` in
`dcfs_base.tla` takes too). Nothing else covers anything, in no order, and
a failure shows only as an error returned (russ, 2026-12-23: a fourth,
generic one, "even if we have to have a few more spinups in the generic
case"). The other three are that filesystem with more promises, which the
module's header lists where each is used; what their calls answer after a
failure is from `docs/plan/notes/fsync-without-spinups-2026-12-23.md` and
the measurements of `24.8-remembering-a-failed-sync.md`.

| Filesystem | The scheme (`Scheme = "new"`) | When rows go |
|---|---|---|
| generic | an `fsync` of each object with a row (russ, 2026-12-23: "For syncing, I think we can still do fsync") | when each succeeds |
| ext4 | each written file's data waited for (`sync_file_range`), then one `fsync` of the root | when a later change of dcfs's that must start a journal handle succeeds (`Proofs`), if it began after that `fsync` returned; a file that had its own call only if nothing has changed it since then (`ChangeEndsOwnCall`, row F3233) |
| xfs | as generic, the shutdown signal read after each `fsync` | when both succeed |
| btrfs | each written file's data waited for (`sync_file_range`); `START_SYNC` and `WAIT_SYNC`; an `fsync` of each written file; `START_SYNC` again | when all succeed: every row waits for the last `START_SYNC` (`WaitsForCommit`), and one whose object has changed since the commit for the next point |

**What a file's row needs** (`Needs`, the dirty table's column; a later
value covers the earlier): `created`, a new object not changed since;
`changed`; `written`, its data may have grown it; `failed`, an `fsync` of it
failed. Which step clears it, on generic and xfs:

- its directory's `fsync` a `created` row (a rename or a link makes the row
  `changed`: `NeedOf`), on xfs and NFS alone (`BornWithName`); on generic a
  `created` row needs what a `changed` one does;
- the object's own `fsync` any row but a `failed` one, if the names of it that
  the cache knows (`Holders`; if none, any directory's) are durable
  (`NameDurable`: an `fsync` of a file or a directory makes no name of it
  durable). They are if their directory had no row at some moment of the
  point since the object last changed (`Tag`), whatever has come into the
  directory after. So the directories come first, each after the one above it
  (a directory says its own by `..`: `DotDot`), and one point clears all;
- a symlink, a FIFO, a socket and a device node have no `fsync`
  (`~Openable`): the row of one changed after its create stays until a
  program's sync on xfs, and that of any on generic until another boot
  (`limitations/writeback_unsyncable_row`), at the cost of a
  re-read after a crash. ext4's and btrfs's commits cover it.

A new object may have no row when the point comes, as the create's phase 3
failed (`Phase3Fails`; row F4253). No step then covers it, and the directory's
mark goes. Its name is still as phase 1 left it, and on generic the row that a
later lookup makes of such a name is marked (`MarksUnmade`).

A program's own sync (`Asked`) is one `syncfs` on every filesystem. On ext4 it
proves no more than the root's `fsync`, so the program has the `syncfs`'s own
answer, as natively, and the rows wait for a later change's proof. dcfs makes
none for that alone: a change waits for as long as the filesystem is frozen
(`fs/super.c:sb_start_write`, v6.18), and with dcfs's one thread every request.
On btrfs the sync ends with a
`START_SYNC`. It leaves written files' rows to their own `fsync`
(`SyncfsLeavesWritten`): a `syncfs` does not say whose data it could not
write.

**A directory that could not be written** (generic alone: with no journal its
block is written as a file's page is, `fs/buffer.c:mark_buffer_write_io_error`,
v6.18) is told once too, so the same holds for its row: `failed` at an `fsync`
that fails, dcfs's or a program's (`MarksDirs`); every dirty directory's after a
death of the daemon (`DoubtsDirs`), until another boot, so the table grows till
then; no name it holds durable; and a program's `syncfs`, which may have been
told by an earlier call, clears no row there (`SyncfsClearsNone`).
`MC_writeback_generic_directory_error.cfg` holds with that. ext4 with a journal,
xfs and btrfs stop as a whole when they cannot write metadata.

**Data that could not be written** never brings its size to the disk on
generic, xfs and btrfs, and may not on ext4 (its blocks could not be allocated,
or the call told of an older error and wrote nothing); the kernel tells of it
once. So a failed `fsync`
of a written file, dcfs's own or a program's passed on (`FsyncTold`), makes
its row `failed`, in the database: it stays, and drives no point, until a
start on another boot. Another mount of SOURCE is not enough: it may show the
same superblock. A start after the daemon died takes every `written` row for a
failed one (`DoubtsWritten`): the daemon may have died between the error and
the mark. If the kernel drops the inode it drops the error too; the point's own
open then reads the inode back from the disk and dcfs sees another size than
its own (`SeesTheDisk`). Its blocks alone it does not see: `ReconcileAttrs`
compares no blocks, so after a power loss `st_blocks` may be too high until the
file is changed.
`MC_writeback_FS_data_error.cfg` holds with that. What the model leaves open
(`limitations/writeback_error_taken`): a program's `msync` of a mapping, or its
`O_SYNC` write, reaches the backing file with no request of dcfs's and is told
first; a descriptor opened after that hears nothing (`errseq_sample`,
`lib/errseq.c`, v6.18). The code asks a descriptor older than every such store,
the one all opens share, at the last writer's close (`UnheardWriteError`), which
leaves a mapping that outlives the close, and a store through SOURCE on
overlayfs, whose error stays with the file of the layer below.

**A cache made anew on the same boot** (`Deletes`, rows F3151 and F3226) has no
row that says any of this, and the sync that its first start owes may hear
nothing: the kernel has told its error, or ext4's journal aborted with nothing
running. So that start asks the filesystem whether one may have failed
(`MayHaveFailed`), which ext4 alone can tell. If one may have, the cache says of
itself that it was made on this boot (`fresh`), and a start on another boot
knows nothing that it says (`DoubtsFresh`): one cold start in its life. A start
over another mount in the same boot may see the same superblock, so it forgets
too, and the cache stays `fresh` (`RemountedFresh`). `ClearedMeansSynced` leaves
a fresh cache out, and `CrashSafe` holds of what the next boot keeps of it
(`Kept`). `MC_writeback_new_cache_FS.cfg` holds with that. Where the write of a
file's data failed, xfs and btrfs each have the size of the disk beside the one
that the kernel shows. So they are asked when a file's row is made
(`AsksTheDisk`), and the row of one that differs is born as after a failed
`fsync`: dirty until another boot. `MC_writeback_new_cache_xfs_data.cfg` and
`_btrfs_data.cfg` hold with that. It does not hold on ext4, which tells of each
such write but that of data it found no blocks for
(`limitations/writeback_new_cache_ext4_data`), nor for a type that dcfs knows
nothing of (`limitations/writeback_new_cache_generic`, and `_generic_synced` of
`ClearedMeansSynced`): of that one `MC_writeback_new_cache_generic.cfg` leaves
out the two and checks the rest.

Outside the model too, each in README.md, "Limitations" ("Who is told of a
failed write"): an error that dcfs alone was told is forgotten over another
mount of SOURCE; the first `fsync` after a failed `O_SYNC` write is told once
more than natively; on ext4 without a journal a new file's `fsync` writes its
directory (`fs/ext4/fsync.c:ext4_sync_parent`, v6.18) and may use up that one's
error.

On each, a row of a file made while stores may come with no request has
the written bit (`UnseenMark`, row F3025), and on a `lazytime` mount
an ext4 file with any row gets its own `fsync` (`WrittenStep`, `NeedsOwnStep`):
nothing else writes times the kernel holds back, an access time's among them.
btrfs holds none back (`Lazy`).
A row its point would keep whatever it did (a file open for writing, or
kept for a dead connection) gets no step and drives no point
(`Clearable`).

Safety: `ClearedMeansSynced` (no state of the cache a power loss may
leave has a row clean while a part of its object is not durable, but for
a file whose hold says it is unknown), `CrashSafe` (what the recovered
cache knows is what the backing kept, whatever that is),
`UnseenIsUnknown`, `UnseenHasBit` and `DirtyBeforeChange`. Distinct
states, each run on remote on 2026-12-23:

| Configuration | Distinct states | Time |
|---|---|---|
| `MC_writeback_generic.cfg` | 3,833,298 | 34 s |
| `MC_writeback_generic_names.cfg` (F moved, linked, unlinked) | 528,100 | 5 s |
| `MC_writeback_generic_directory.cfg` (F a directory) | 368,096 | 4 s |
| `MC_writeback_generic_unsyncable.cfg` (F a symlink, a FIFO, a socket or a device node) | 78,769 | 2 s |
| `MC_writeback_generic_unsyncable_names.cfg` | 248,999 | 3 s |
| `MC_writeback_generic_data_error.cfg` (2026-12-25) | 12,664,183 | 237 s |
| `MC_writeback_generic_directory_error.cfg` (F a directory, and a directory's write may fail; 2026-12-24) | 533,514 | 7 s |
| `MC_writeback_generic_unmade.cfg` (the cache may fail to record what a create made) (2027-01-02) | 24,990 | 1 s |
| `MC_writeback_nfs_unmade.cfg` (the same where a durable name brings its object, without the mark) (2027-01-02) | 21,212 | 1 s |
| `MC_writeback_generic_syncfs.cfg` (one `syncfs`, for comparison) | 713,838 | 10 s |
| `MC_writeback_ext4.cfg` (2026-12-26) | 2,695,293 | 40 s with 4 workers |
| `MC_writeback_ext4_names.cfg` (2026-12-26) | 376,263 | 5 s with 4 workers |
| `MC_writeback_xfs.cfg` | 2,715,222 | 33 s |
| `MC_writeback_xfs_names.cfg` | 687,040 | 12 s |
| `MC_writeback_xfs_unsyncable.cfg` | 95,997 | 2 s |
| `MC_writeback_xfs_data_error.cfg` (2026-12-25) | 4,220,341 | 58 s |
| `MC_writeback_btrfs.cfg` | 6,181,906 | 75 s |
| `MC_writeback_btrfs_names.cfg` | 603,222 | 9 s |
| `MC_writeback_btrfs_data_error.cfg` (2026-12-25) | 7,071,645 | 82 s |
| `MC_writeback_ext4_lazytime.cfg` (2026-12-26) | 4,295,222 | 80 s with 4 workers |
| `MC_writeback_xfs_lazytime.cfg` | 3,874,427 | 68 s |
| `MC_writeback_btrfs_failures.cfg` (the commit may fail too) | 2,989,471 | 25 s |
| `MC_writeback_btrfs_lazytime.cfg` | 6,490,376 | 64 s |
| `MC_writeback_ext4_overlap.cfg` (`Overlap`) (2026-12-26) | 7,826 | 1 s with 4 workers |
| `MC_writeback_ext4_data_error.cfg` (2026-12-26) | 2,877,693 | 69 s with 4 workers |
| `MC_writeback_ext4_failures.cfg` (the commit may fail too) (2026-12-26) | 1,440,055 | 23 s with 4 workers |
| `MC_writeback_new_cache_generic.cfg` (the cache deleted; a directory's write may fail too) (2027-01-02) | 6,521,583 | 129 s |
| `MC_writeback_new_cache_xfs.cfg` (the commit may fail, no data) (2027-01-01) | 290,941 | 5 s |
| `MC_writeback_new_cache_btrfs.cfg` (as of xfs) (2027-01-01) | 1,317,826 | 21 s |
| `MC_writeback_new_cache_ext4.cfg` (as of xfs) (2027-01-01) | 579,159 | 8 s |

**Why `dcfs.tla` needs no kernel step.** A kernel step that succeeds only
takes away states a power loss may leave; every property quantifies over
all of them, and no step of dcfs's reads how far a change has got. So a
behaviour with such steps breaks a safety property only if the same
behaviour without them does, and `BCrash` (what a power loss may keep) is
enough. That is not so for a step that fails, since what a later call
answers depends on it, nor for spin-ups, since a call's I/O depends on
what is left to write. Hence this model.

**Every phase is explored, not only allowed.** For each of the four
filesystems a witness (`MC_writeback_reach_FS_PHASE.cfg`, expected
violated) reaches: the kernel's write of a file as young as can be, not
committed, before the point (`early_write`); a commit that leaves a dirty
file behind (`commit_without_write`); the kernel's write between two
calls of one point (`write_in_point`); a commit between the last call and
`ClearDirty` (`commit_before_clear`); a failed commit between two points
(`failed_between`); a point before any kernel step (`point_first`) and
after all (`point_last`).

**Known bugs** (`known_bugs/writeback_*`, each `ClearedMeansSynced`, the two
`fresh` ones `CrashSafe`): the plans that were written down first, and what only
one phase catches.

| Variant | What it does | The counterexample |
|---|---|---|
| `clears_at_fsync` | ext4: the rows go at the root's `fsync`'s 0 | the journal's own commit fails with nothing running; the `fsync` finds no transaction |
| `chmod_proves` | ext4: a chmod is taken as the proof | the same, then a chmod, which returns 0 the first time |
| `open_proves` | ext4: an open is taken as the proof, as of a create whose name is there (F4237) | the same, then an open, which starts no handle |
| `old_proof` | ext4: a change that began before the `fsync` returned is taken as the proof | its handle starts, then the commit fails |
| `signal_before`, `signal_before_ext4` | 24.8's order: the signal read before the `fsync`s | the signal, the failed commit, a directory's `fsync` returning 0 |
| `dir_covers_file` | xfs: a directory's `fsync` covers a file's row (the log is one order) | the file's size is logged at its writeback, after the directory's last change |
| `dir_covers_unsyncable` | generic: the same for a symlink changed since its create | a chown after the create's directory entry |
| `name_not_durable` | generic: a file's own `fsync` clears its row though the directory that got its name is dirty | a create, and the file's `fsync` |
| `holder_unknown` | generic: a created row goes with any directory's `fsync` if the cache knows of none that holds the object | a start after a crash forgets the names of the directories the run had changed |
| `rename_leaves_created` | generic: a rename leaves a new object's row `created` | a create in D, a rename to E, E's `fsync`: F's ctime since is in memory |
| `failed_forgotten` | xfs: a file's failed `fsync` leaves its row as it was | the next `fsync` returns 0 |
| `failed_in_memory` | xfs: the mark is in memory alone | the same across an orderly stop and start |
| `remount_trusted` | xfs: a start over another mount in the same boot takes the mark away | the superblock is the one that failed: the next `fsync` returns 0 |
| `failure_unrecorded` | xfs: the database refuses the mark, and nothing remembers it | the same |
| `evicted_size` | xfs: a point does not look at the size of a file it opens | the inode, read back from the disk, has the old size and no error |
| `moved_in_point` | generic: a directory `fsync`ed in a point covers a name that came into it later | F moves into E after E's `fsync` |
| `crash_forgets_failed` | xfs: a start after a crash of the daemon trusts written rows | the daemon dies between the error and the mark |
| `syncfs_clears_written` | xfs: a program's `syncfs` clears written files' rows | F's data was not written, and the `syncfs` does not say so |
| `syncfs_failure_unmarked` | xfs: a program's `syncfs` that fails leaves written files' rows to their own `fsync`s | the `syncfs` has used up the file's error |
| `syncfs_failure_held` | xfs: ... and one that fails marks no file that has no row, though a mapping may store to it | the row its last FORGET makes hears nothing |
| `dir_failed_forgotten` | generic: a directory's failed `fsync` leaves its row as it was | the next one returns 0 |
| `dir_crash_forgets_failed` | generic: a start after a crash of the daemon trusts dirty directories | as `crash_forgets_failed` |
| `syncfs_clears_dirs` | generic: a program's `syncfs` clears a directory's row | the failure was told to an earlier call |
| `name_without_object` | generic: a new object's row goes with its directory's `fsync` (row F4234) | a create and its directory's `fsync`: the name is durable, the object not |
| `unmade_unmarked` | generic: a row that is made by the name a failed create left is marked only while its directory is (row F4253) | the create's phase 3 fails, the directory's `fsync`, a lookup: the row is clean and the object not on the disk (`CrashSafe`) |
| `wait_alone` | btrfs: only `WAIT_SYNC` is looked at | a failed commit; it returns 0 for a transaction already past |
| `one_start_sync` | btrfs: one `START_SYNC` and `WAIT_SYNC` | the commit `START_SYNC` finds under way fails and is off the list before it looks: both return 0 |
| `statvfs_signal` | btrfs: `statvfs` in place of the last `START_SYNC` | a shutdown in the same race; the filesystem stays writable |
| `range_error_dropped`, `range_error_dropped_ext4` | btrfs, ext4: an error of the `sync_file_range` before the `fsync` is not counted | it used up the file's error, and the `fsync` returns 0; on ext4 there is none |
| `changed_since_commit` | btrfs: the last `START_SYNC` clears every row that was there at the commit | a directory changes between the two |
| `written_between`, `written_between_lazytime` | ext4: a file's row goes though it was written between its own call and the commit (the code until row F3233) | F's data is written out, F is written again, and the root's `fsync` commits its new time without its new size |
| `fsync_trusted` | btrfs: a written file's row goes at its `fsync`'s 0 after the commit | the commit fails under `START_SYNC` and `WAIT_SYNC`, and the `fsync` returns 0 over it |
| `commit_before_size` | btrfs: `sync_file_range`, then the commit, and no `fsync` | the pages' writeback has ended and the size has joined no transaction |
| `commit_before_size_ext4` | not ext4: its scheme, if sizes came as late there | the root's `fsync` before the size is in a transaction |
| `lazytime_no_fsync` | ext4 with `lazytime`: no `fsync` of a written file | an overwrite in place changes times in memory alone |
| `lazytime_read` | the same: none of a file whose access time alone has changed | a read, the root's `fsync`, a change that proves it |
| `unseen_no_bit`, `unseen_no_bit_btrfs` | row F3025: no written bit on a row made while a mapping may store | a row cleared, marked again by a chmod, and cleared by the root's `fsync` (the commit) with a store's size in memory |
| `fresh_trusted` | ext4: a start on another boot believes a cache made on the last one (the code until row F3151) | the journal aborts with nothing running, the cache is deleted, and the sync it owes returns 0 |
| `new_file_trusted`, `new_file_trusted_btrfs` | xfs, btrfs: a file's first record says nothing of what the disk has (the code until row F3151) | F's data is not written, the cache is deleted, and F is recorded with the size that the kernel shows |
| `fresh_until_remount` | ext4: the first start that doubts a fresh cache, also over another mount in the same boot, ends the doubt | the journal aborted with nothing running; after the remount the kernel still shows the change |
| `trusts_expiry` | (never built) a row goes because the expiry has passed | a point before the kernel has written |
| `trusts_write` | (never built) a row goes once the kernel has written its object | a point after the write and before the commit |

**What no scheme gives** (`limitations/writeback_*`, `ClearedMeansSynced`):
`generic_untold`, a filesystem that fails and tells no call (ext4's idle
abort is one, known only by its journal); `no_journal`, ext4 mounted
without one, where no later change is a proof; `error_taken`, above;
`flags_apart`, an xfs asked between its log's failure flag and its mount's, two
neighbouring statements in the kernel; `error_unheard`, a btrfs whose error of
a file's data reaches no `fsync`, dcfs's or any program's. Not in the model: an
ext4 with `journal_async_commit` ignores the answer to the cache flush after its
commit record (`fs/jbd2/commit.c:jbd2_journal_commit_transaction`, v6.18), so a
drive that fails that flush tells nobody.

*What waiting costs.* On ext4 the rows of a server that only reads (an access
time each) wait for a change that never comes. A power loss then has the start
read each such inode again: at most 4 reads of a cold disk for one
(`test/qemu/guest/spinup_ratchet_test.cc`), fewer for neighbours, 16 inodes to a
block. Safe, and no more than a start with no cache pays.
`syncfs_idle_abort`
is a program's sync on ext4 (`DCFS_IOC_SYNC`): another program's `syncfs` is
told of the abort and dcfs's returns 0, as natively. A failed write of a block
to its final place, after
the commit that logged it, is not modelled: no `fsync` tells it, `syncfs`
once.

**Spin-ups.** With `Disk` each step does the I/O its state asks for, with
its cause. Two questions.

*Does a point wake a sleeping disk once the kernel has written and
committed everything?* (`PointWhen = "settled"`, at once after an early
high-water write or hours later: the same states.) Not on ext4 and btrfs,
whatever the rows (`MC_writeback_spin_ext4.cfg`, `spin_btrfs`), nor on xfs
for directories (`spin_xfs_dirs`), if dcfs holds a descriptor of each
object with a row (`HoldsDirs`). What does, each a counterexample by its
cause:

| Configuration (`limitations/`) | Cause |
|---|---|
| `writeback_spin_xfs_file` | xfs: a file's own `fsync` sends a cache flush |
| `writeback_spin_lazytime_file` | ext4 with `lazytime`: the same |
| `writeback_spin_dropped_inode` | no descriptor held: an inode dropped from memory is read back |
| `writeback_spin_test_write` | ext4: 24.8's test write, whose transaction the journal commits |
| `writeback_spin_syncfs` | ext4: a `syncfs` in place of the commit flushes |
| `writeback_spin_generic` | generic: any `fsync` may flush |

*Does a point that comes before the kernel has finished make more
spin-ups than the kernel makes alone?* No on ext4 and btrfs: a create costs
at most two (the change's own read, the commit) and a file opened and
stored to once at most four, with points at any moment
(`count_FS_create`, `count_FS_store`) as with none (`count_baseline`
shows the four). On xfs a file's flush comes on top
(`limitations/writeback_count_xfs_chmod`: three for one chmod, where the
kernel makes two). All of this lets the disk idle at any moment, which is
right for a point at a request, hours after the change. With the timer it
is the next model's question.

### The timer's wait

`writeback_clock.tla` is the only model of the two with a clock, and says
only what a clock can: how long after a change (`Wait`) the timer's point
may come and always find the disk awake, if the disk sleeps no sooner than
60 s after its last I/O (russ, 2026-12-23: "we should assume some minimum
spin-down timer. Let's say 60 seconds"). Ticks are 5 s. The flusher's and
the commit's phases are free in `Init`, a high-water write may come at any
tick, a write may last a tick (`WriteTime`), and up to three changes come
at any tick. A point covers the rows the expiry has passed for and leaves
the younger; the timer is then due for the oldest of those. `NeverWakes`:
every I/O of a point finds the disk awake. `NotSooner`: no point covers a
change before its expiry and one flusher period.

**The answer: 35 s to 57.5 s with the defaults** (expiry 30 s, flusher
every 5 s), whatever the point sends, if the commit interval is shorter
than the wait. With a longer one (`commit=60`) a change of metadata alone
may still be in memory when the point comes, and the point wakes the disk
for it (row F3260). The same three conditions are enough at any setting of
the clocks: the wait is longer than the commit interval, at least the
expiry and a flusher's period, and shorter than the spin-down ("The proofs
by induction"). With the defaults,
`shortest` and `longest` hold, one tick less finds the kernel's write
still to come (`limitations/writeback_clock_too_short`), and 60 s finds
the disk asleep after a high-water write and its commit right after the
change (`too_long`). A chain of changes and rows left for a second firing
change nothing: each row's own change is what may have been the disk's
last I/O.

| Configuration | The wait | A point sends I/O | Distinct states |
|---|---|---|---|
| `MC_writeback_clock_ext4.cfg` | the kernel's sum and a margin, 45 s (commit every 5 s) | always | 879,398 |
| `MC_writeback_clock_capped.cfg` | 55 s (commit every 30 s: xfs, btrfs) | always | 6,376,446 |
| `MC_writeback_clock_btrfs_sum.cfg` | the sum, 70 s (commit every 30 s) | if something is left | 8,194,417 |
| `MC_writeback_clock_shortest.cfg` | 35 s | always | 3,089,618 |
| `MC_writeback_clock_longest.cfg` | 57.5 s | always | 6,775,156 |
| `MC_writeback_clock_long_expiry.cfg` | the sum with an expiry of 65 s | if something is left | 1,100,293 |

So the cap below 60 s is for the points that send I/O though nothing is
left: an xfs file's flush, a `lazytime` file's, any call on generic. The
sum, 70 s, wakes the disk for those (`known_bugs/writeback_clock_sum`);
ext4's and btrfs's points then find nothing to write and send nothing,
however long the wait.

`known_bugs/writeback_clock_young`: a point that covers every row the
expiry has passed for writes some of them sooner than the kernel, whose
flusher wakes up to a period later; a point covers a row once its expiry
and a period have passed (`OldEnough`).

Limitations: with the expiry or the flusher's period
(`vm.dirty_writeback_centisecs`) set above about 50 s no wait is both past it
and under the disk's 60 s, so a point that always sends I/O wakes the disk
after an early high-water write (`limitations/writeback_clock_long_expiry`;
one that sends only what is left does not: `MC_writeback_clock_long_expiry.cfg`).
And an expiry lowered while a change waits makes the timer due before the
flusher's next wakeup (`writeback_clock_setting_lowered`): the point then
wakes the disk in the kernel's place, once, not once more.

## Application sync calls

`app_sync.tla` (row F1643) states the contract a program relies on when it
asks for durability through a dcfs mount, as russ ruled it on 2026-12-19:
once such a call returns success, the changes it covers are durable on the
backing filesystem, so a power loss right after it loses none of them. The
model has one action per kind of call with its return, the backing's page
cache as the set of objects with a change not yet durable (`pending`: a
write through dcfs reaches the backing before it returns, as dcfs never
grants `FUSE_WRITEBACK_CACHE`), the kernel's own writeback, and a power
loss, which records every kind whose promise covered a change it dropped
(`broken`). A promise covers what was written before the call returned. A
writable shared mapping of a passthrough file stores with no request to
dcfs (`MappedWrite`) until it ends, through a dead mount too, and leaves the
object covered by no promise. While it lasts the kernel refuses a read-only
remount of its own mount, not of a later one. Each property
says that a kind's promise was never broken:

| Kind | Property | How dcfs keeps it |
|---|---|---|
| `fsync`, `fdatasync` of a file or a directory | `FsyncKept` | passed through: the backing's fsync of the object, no more (`dcfs.tla`'s `FsyncOnly`; `no_stronger/` pins the "no more") |
| `sync(2)` | `SyncKept` | a premise: the kernel syncs every superblock, the backing's included (`ksys_sync`, `iterate_supers`) |
| `mount -o remount,ro` through `mount.fuse.dcfs` | `RemountKept` | the kernel's remount first (no writer of the mount left, none can start), then the daemon's sync point by `DCFS_IOC_SYNC`; a failed sync fails the remount, leaving the mount read-only over a read-only backing and as it was otherwise |
| `DCFS_IOC_SYNC` | `IoctlKept` | `syncfs` of every backing filesystem now ([two on NFS](#sync-calls-on-an-nfs-mount)), then the cache's durable point; which rows it clears is [the writeback model](#the-writeback-model)'s |
| `syncfs(2)` of the mount | `SyncfsKept` | not kept: the kernel answers 0 without asking dcfs (`fuse_sync_fs`, no `fc->sync_fs` for a `/dev/fuse` server) |
| unmount | `UnmountKept` | not kept: the stop (`FinishRun`) makes no request to the backing's device (russ, 2026-12-22) |

`MC_app_sync.cfg` checks the first four, with the cache's storage able to
fail. `MC_app_sync_held_stores.cfg` checks `FsyncKept` and `RemountKept`
without passthrough, from Linux 6.16 on, with stores of a shared mapping still
held (`HeldStores`, row F3048). The limitations, small tests that expect their
property violated:

| Configuration | Property | What it shows |
|---|---|---|
| `limitations/app_sync_syncfs.cfg` | `SyncfsKept` | a write, `syncfs` of the mount, a power loss |
| `limitations/app_sync_direct_remount.cfg` | `RemountKept` | a read-only remount by `mount(2)` with no helper (a program's own call, `mount -i`): `fuse_reconfigure` syncs nothing below dcfs |
| `limitations/app_sync_unmount.cfg` | `UnmountKept` | a write, an unmount, a power loss |
| `limitations/app_sync_queued_writes.cfg` | `RemountKept` | Linux before 6.16 without passthrough (`QueuedWrites`): a shared mapping's WRITE waits in FUSE's background queue after its page writeback ended (`fuse_writepage_locked`'s temporary folio, `fs/fuse/file.c`, v6.12; removed by 0c58a97f919c, v6.16), the remount's flip and sync, a power loss |
| `limitations/app_sync_held_stores_sync.cfg` | `SyncKept` | without passthrough (`HeldStores`), before Linux 6.16, in 6.18.68 and from 6.19 on: a store through a shared mapping still held, `sync(2)`, which starts its WRITE and does not wait for the reply, a power loss (`SyncCallTest.KeepsWhatItShould`, `DeclinedSyncReturnsBeforeTheStoresArrive`) |
| `limitations/app_sync_held_stores_ioctl.cfg` | `IoctlKept` | the same store on any kernel, `DCFS_IOC_SYNC`, which does not start its WRITE, a power loss (`SyncCallTest.KeepsWhatItShould`, `DeclinedTheIoctlMissesTheStoresStillMapped`) |

Known bugs:

| Variant | Bug | Expected | The counterexample |
|---|---|---|---|
| `app_sync_fsync_answers_early` | not the code: an fsync answered before what it covers is durable (`BugFsyncAnswersEarly`) | `FsyncKept` | a write, the fsync, a power loss |
| `app_sync_remount_skips_sync` | the code before row F1643: the helper's read-only remount made only the kernel's remount (`BugRemountSkipsSync`) | `RemountKept` | a write, the remount, a power loss |
| `app_sync_remount_syncs_before_flip` | not the code: the daemon's sync first, then the kernel's remount (`BugRemountSyncsBeforeFlip`) | `RemountKept` | the sync, a write, the remount, a power loss |

The guest tests that link it to the code are `remount_ro_durable_test_*`
(a power cut right after the remount, and after `DCFS_IOC_SYNC`, keeps
what was written), `kernel_facts_remount_test_*` (natively, the same
remount of ext4, xfs and btrfs does) and `kernel_facts_sync_calls_test`
(each call of a dcfs mount, `syncfs(2)` and an unmount among them, whose
cut loses what was written).

Who is told that a change could not be written is `sync_error_told.tla`'s, for
when two requests overlap (row F4257). The kernel tells an error once to each
open file that was there when it came, and to one opened later only if nobody
had asked (`errseq_sample`, `lib/errseq.c`, Linux v6.18). A sync point and an
`FSYNCDIR` each open a file for the call, and all opens of a file share one
open file of dcfs's, made when the first of them comes. So one request can take
the error that another's program has to be told. That program is told by what
dcfs has noted in memory (`NoteWriteError`, `TellWriteError`), which the first
request does as soon as it hears the error. But dcfs may hear the second
request's 0 before that: io_uring promises no order of completions, and threads
have none. Today one request is served whole, and the note is always there.

The rule is an order for each object: one request at a time asks for its error,
from before the open of the file that it asks until the error is in the
object's dirty row (`MarkSyncFailed`). For the programs the note alone would
do. The row is for a sync point that comes next: one that hears 0 deletes it,
unless it says that the object has failed (`ClearSynced`), and a start after a
crash would know nothing of the failure. Who takes the order: the sync point,
`FSYNCDIR`, `FSYNC`, the `RELEASE` of a last writer (`UnheardWriteError`), and
on NFS a `FLUSH`, which looks at the note (`UntoldWriteError`) and is not in
the model. The open of a program does not ask. Two `FSYNC`s of one file, or two
`FSYNCDIR`s of one directory, the kernel keeps apart (`fuse_fsync`,
`fuse_dir_fsync`).

`ToldTrue` says that no `fsync` of an open that was not told answers OK for a
change that is lost, and `RowKept` that a lost change has a row.
`MC_sync_error_told.cfg` has a directory (121 states) and
`MC_sync_error_told_file.cfg` a file (268 states), each with two programs and
the order. The witness `MC_sync_error_told_reach.cfg` shows a program whose
`fsync` said 0 and that the note alone tells. The first three known bugs have
no order and violate `ToldTrue`, as dcfs hears the 0 first. The last one ends
the order too early and violates `RowKept`:

| `known_bugs/sync_error_told_*` | The counterexample |
|---|---|
| `directory` | an `FSYNCDIR` opens the directory after a sync point was told the error |
| `file` | an `FSYNC` asks the shared open file after the last writer's `RELEASE` was told the error through it |
| `file_opened` | a program opens a file that nobody had open after a sync point was told the error, and syncs it |
| `row_cleared` | an `FSYNC` is told the error and notes it in memory; before it is in the row, a sync point hears 0 and deletes the row |

```sh
tools/bazel test //formal:app_sync_test \
           //formal:app_sync_held_stores_test \
           //formal:known_bug_app_sync_fsync_answers_early_test \
           //formal:known_bug_app_sync_remount_skips_sync_test \
           //formal:known_bug_app_sync_remount_syncs_before_flip_test \
           //formal:limitation_app_sync_syncfs_test \
           //formal:limitation_app_sync_queued_writes_test \
           //formal:limitation_app_sync_held_stores_sync_test \
           //formal:limitation_app_sync_held_stores_ioctl_test \
           //formal:limitation_app_sync_direct_remount_test \
           //formal:limitation_app_sync_unmount_test
```

## Sync calls on an NFS mount

`nfs_sync.tla` (rows F1628 and F3118) says which sync calls dcfs has to make
on an NFS mount before it may conclude that a change is on the server's disk.
A server may take a WRITE into memory alone; the client asks for the disk
later, by a COMMIT, and a server that loses its memory in between loses the
change. A `syncfs` waits for the pages of a WRITE that its second pass sends
or finds under way, and not for the COMMIT that the answer brings, so it may
return 0 with nothing on the disk. The next one waits for that COMMIT, and is
told if it failed. The property, `DurableIfConcluded`: if every call has
returned 0, the change is durable. The client's own writeback, the server's
answers and the inode's eviction come at any moment.

| Configuration | The calls | Expected |
|---|---|---|
| `MC_nfs_sync_start.cfg` | two `syncfs` (`SyncEveryBacking`: a fresh start, a new mountpoint, `DCFS_IOC_SYNC` and the read-only remount) | passes |
| `MC_nfs_sync_point.cfg` | an `fsync` of the file, then a `syncfs` by a descriptor from before the change; the server restarts at any moment. A sync point (`SyncPoint`, `kSyncfs`) | passes |
| `known_bugs/nfs_sync_one_syncfs` | one `syncfs`, as on a disk | violated: the WRITE under way, both passes, its answer, a return of 0 |
| `known_bugs/nfs_sync_fsync_alone` | the `fsync` alone, as a sync point was before row F3118 | violated: the inode went, and with it the failure of its COMMIT |
| `limitations/nfs_sync_restart.cfg` | two `syncfs` over a server that restarts between them: the client has to write the page again, and neither call waits for that | violated |

An `fsync` writes and waits again whenever a COMMIT finds that the server has
restarted (`nfs_file_fsync`, Linux 6.12, 6.18 and 7.3); `syncfs` makes its
passes once. So the `fsync` of each dirty file closes that gap for a sync
point, which knows them, and not for a fresh start, which knows none.

One more gap is left out of the model, and no call closes it: a program
changes the page once more after the WRITE of the first change was answered
and before its COMMIT. The client writes the page anew, and the call, an
`fsync` too, may return 0 with that under way, the first change in it. It is
native: a program's own `fsync` says the same beside another writer. The dirty
rows hold with it: a sync point leaves the row of a file that is open for
writing alone (`IsKept`), and the last FORGET of a file that was written marks
it again if a mapping has stored to it since.

```sh
tools/bazel test //formal:nfs_sync_start_test //formal:nfs_sync_point_test \
           //formal:known_bug_nfs_sync_one_syncfs_test \
           //formal:known_bug_nfs_sync_fsync_alone_test \
           //formal:limitation_nfs_sync_restart_test
```

## The cache filesystem's WAL

`cachefs_wal.tla` makes `dcfs.tla`'s axiom about the cache database a
checked statement. The axiom is `dbOpts`: a crash leaves the last synced
commit or a later one (`dcfs_base.tla`'s `Commit`, `dcfs_steps.tla`'s
`PowerLoss`). Until this model its only evidence was
`sqlite_durability_test`, which samples crash states it cannot enumerate
(`docs/plan/notes/deterministic-sqlite-durability-2026-12-16.md`, section
4.2). The model has SQLite's WAL as dcfs runs it, the cache filesystem's
persistence contract, and SQLite's recovery at open. SQLite is 3.53.4
(`MODULE.bazel`; the symbols are in its `src/`), Linux v6.18.

What dcfs runs (bedrock's `sqlite.cc`): `journal_mode=WAL` and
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
| `WalSyncFails`, `DbSyncFails`, `CommitStep`'s `fails` | With `SyncFails`: an fsync of the WAL or of the database file fails ("A sync that fails", below) | `Connection::StorageFailure`; `walFrames`, `walCheckpoint` |
| `Killed` | With `Kills`: dcfs ends after such a failure with no record of it, and the next start on the same boot reads the files | `walIndexRecover` |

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

**A sync that fails** (`SyncFails`, row F3273). After an I/O error the disk
may have any of the pages. Linux tells one fsync of it and leaves the pages
clean (`stuck`), so a later fsync writes only those written again, and returns
0. A kSync commit whose fsync fails is taken back (`sqlite3WalUndo`), but its
frames stay in the file, so a crash may leave it: `opts` then has it beside the
database that dcfs reads. The model shows that it is there whole or not at
all, and that no later commit is there with it, since a later one is written
over its frames. dcfs makes no kSync commit, no durable point and no
checkpoint after the failure, but NORMAL commits of the same request or of the
stop may follow.

No start on the same boot takes such a cache, if dcfs could record the failure
(`dcfs/cache_failure.h`). It cannot if it is killed before, and nobody hears
of it if the fsync was that of SQLite's own checkpoint at the close, which
drops the error (`sqlite3WalClose`). The next start is then told nothing
(`lib/errseq.c`: `errseq_sample`; an error that was seen is not told again).
`Killed` is that start. It reads of each page that no fsync wrote what the
kernel has, or the disk's if the kernel dropped the page. `CrashSound` holds
as it writes the WAL's own bytes over the WAL and syncs them before it takes
anything from it, so that every page is written (`OpenCacheDatabase`); a start
where that fails is refused. `cachefs_wal_log_not_rewritten` shows what it
costs to leave that out.
The database file needs no such write: after a failed fsync of it
`walCheckpoint` leaves nBackfill as it was, and recovery sets it to 0, so the
next checkpoint writes each of those pages again.

**Properties.**

- `CrashSound`: every database a crash may leave is in `opts`, so never a
  torn or partial commit, and never one older than the last synced.
- `CrashExact`: outside a checkpoint, every database in `opts` is one a
  crash may leave, so the axiom is no looser than SQLite. Inside one the
  WAL is already synced before the checkpoint's end says so. Not after a
  failed fsync: no durable point empties `opts` then.
- `SimulatesAxiom` (a temporal property): every step changes
  `(cur, opts, crashes)` as `AxiomNext` allows, that is as a commit
  (`dcfs_base.tla`'s `Commit`), a durable point or a power loss
  (`dcfs_steps.tla`'s `PowerLoss`, whose database is one of the set) of
  `dcfs.tla` does. So this module simulates `AxiomNext` with
  the states `dbOpts` may be (one at a time, over all behaviours) a superset
  of `opts`: the completed checkpoint is a durable point
  here, and `dcfs.tla` takes one at each checkpoint the code runs: the
  autocheckpoint's at any commit (`dcfs_base.tla`'s `CommitAfter`: the
  model counts no WAL frames, so any commit may be the one that reaches
  1000), the start's at `Recover`. (The stop makes none but SQLite's own
  at the close, behind `StopFlag`'s synced commit.) Here a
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
file in every source list (`spec_check/module_chain_test.cc`). The tie is the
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
- A page that the kernel drops after a failed fsync while dcfs still runs:
  the failure ends the run (`durability.tla`'s `poisoned`).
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
  `dcfs/main.cc`) are both there at the close; and a start that fails
  after `Migrate`'s commits. Not on `FinishRun`'s dirty path: its
  TRUNCATE checkpoint left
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
| `cachefs_wal_ckpt_after_failure` | no checkpoint runs after an fsync of the WAL has failed (bedrock's `CheckpointAfterCommit` and `Connection::Checkpoint`) | a commit; a kSync commit whose fsync fails; a checkpoint, whose own fsync of the WAL returns 0, tears a page of the database file; a crash finds no frame on the disk to mend it |
| `cachefs_wal_log_not_rewritten` | a start writes the WAL's own bytes over it, and syncs them, before it takes anything from it (`OpenCacheDatabase`) | a commit; an fsync of the WAL fails; dcfs is killed before it records that; the next start's checkpoint takes the WAL for durable, and a crash tears the page that it copies, with no frame on the disk to mend it |
| `cachefs_wal_no_ckpt_at_open` | the start checkpoints before its first commit (`Migrate`) | commits 1, 2 and 3 in slots 1 to 3; a crash loses slot 2; a commit repeats commit 2's bytes; a crash recovers commit 3 (above) |
| `cachefs_wal_restart_keeps_salt` | a restart writes a new header, salt-1 plus one (`walRestartHdr`), so its frames never chain from the old one | two commits of page 1, a checkpoint, a restart's commit of both pages under the same header; a crash keeps the old frame in slot 1, which still chains from the header, and loses the new frame in slot 2: recovery replays commit 1 over a database that holds commit 2 |

```sh
tools/bazel test //formal:cachefs_wal_ext4_test //formal:cachefs_wal_xfs_test \
           //formal:cachefs_wal_btrfs_test \
           //formal:cachefs_wal_ext4_larger_test \
           //formal:cachefs_wal_ext4_sync_fails_test \
           //formal:cachefs_wal_btrfs_sync_fails_test \
           //formal:known_bug_cachefs_wal_log_not_rewritten_test \
           //formal:known_bug_cachefs_wal_ckpt_after_failure_test \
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

The model is also of the start russ chose on 2026-12-11 ("Option 1": a failed
start leaves nothing; `docs/rules/design/dcfs-never-unmounts.md`). A start
makes its mount detached, puts its lock file in place, answers FUSE_INIT and
sends the mount to the mount wrapper (`mount.dcfs`), which attaches it as the
last step (row F1453). It has two cache databases, two device numbers and five
daemons: `A` (database a), whose mount the helper unmounts, serving at the
start, or under `AStarts` starting from nothing, the helper running at any
moment once `A`'s mount is attached; `B` (a), started by hand at another mount
point at any moment (`HandStart`; or fsck.dcfs, which takes the same lock);
`R` (a), the start systemd makes once the helper has returned; `C` (b), a
daemon of the second database at any moment (`SecondDatabase`); and `Z` (a),
killed before the model begins, whose lock file on d1 is still there under
`AStarts`. A mount takes a device number no other mount has, attached or not,
so a number is reused once its mount is unmounted or its last descriptor
closed.

A start's lock file in `/run/dcfs` is named by its mount's device number,
which exists only once the mount is made and is given out again as soon as the
mount is gone (docs/design.md, "The wrapper (`mount.dcfs`)"). So the start
makes it before the mount under a name of its own (`pending-TOKEN.lock`, made
with `O_EXCL` and locked; TOKEN 128 random bits), and then renames it to the
device's name, through a held descriptor. No other process uses a start's
pending name; a killed start's stays until `/run` is emptied at boot, and
nothing reads it.

No two starts put a file at one device's name at once, because the daemon
holds a descriptor of its mount until its lock file is there, and the kernel
gives a device number to no other mount while one is open
(`kernel_facts_detached_mount_test`, `TheDeviceNumberIsKeptUntilTheLastClose`).
What may still use the name is an earlier daemon of the number, shutting down,
which removes the file by its name: so the start waits for the lock of the
file it finds. `instance_sends_early` is a start that lets go of its mount too
soon.

| Variable | Meaning | In dcfs |
|---|---|---|
| `pc` | each daemon's step: `"none"`, `"refused"`, `"locked"`, `"prepared"` (before the mount), `"mounted"` (its mount made, detached) and the publication's steps, `"named"` (its lock file at the device's name), `"serving"` (FUSE_INIT answered, its mount sent), `"ended"` (its session ended with the mount attached or the wrapper's: a signal), `"stop_release"` (a shutdown about to close its database and let go of its instance lock), `"failing"` (a start that failed with its mount made, its code still running), `"failed"` (a start that failed), `"exiting"` (killed, crashed or shut down) | `RunDaemon` |
| `held` | which of `"cache"`, `"lockfile"`, `"oldlock"`, `"mount"` each daemon's process still holds. Not `/dev/fuse`, for which nothing here waits | the instance lock (`InstanceLock`), the flock on its own lock file (`PrepareDaemonFiles`), the flock on the lock file it found at its device's name while it replaces it (`PublishDaemonFiles`), the detached mount |
| `lfAt` | whose lock file is at each device number's `/run/dcfs/<major>_<minor>.lock` | `PublishDaemonFiles`, `RemoveDaemonFiles` |
| `pend` | each daemon still has its `pending-TOKEN.lock` | `PrepareDaemonFiles` |
| `oldf` | whose lock file each start found at its device's name | |
| `dev`, `mounted` | each daemon's device number, and whether its mount is attached | |
| `sent` | each daemon's mount is its wrapper's, to attach | the descriptor `StartupReporter::Ready` sends |
| `told` | what each daemon's wrapper has said, as `mount(8)`'s exit status: `"no"`, `"ok"`, `"failed"`; or `"killed"`, before it said anything | `AwaitReportAndExit` |
| `hpc`, `hUnm` | the helper: `"start"`, `"opened"`, `"waiting"`, `"returned"`; whether it has unmounted | `umount.fuse.dcfs` (`UmountAndWait`) |
| `hHolder`, `hBefore` | the maker of the lock file it opened, whose flock it waits for (None: no file there); the daemons that had begun starting when it opened (a ghost, for `WaitsOnlyOnOwn`) | `LockFileToWaitFor` |

| Action | What it does | dcfs |
|---|---|---|
| `Start(i)` | `A` under `AStarts`, `B` and `C` at any moment, `R` once the helper has returned: takes its database's instance lock, or is refused if a process holds it | `InstanceLock::TryAcquire` ("Cache database ... is in use by another dcfs process"); `dcfs.tla`'s `Restart` when it succeeds |
| `Prepare(i)`, `PrepareFails(i)` | makes and locks its pending lock file; a failure removes it, its code lets go of the instance lock, and the start fails | `PrepareDaemonFiles` |
| `Mount(i)`, `MountFails(i)` | makes its mount, attached nowhere, on a device number no other mount has; a failure makes none and removes the pending file | `MountFuse` (main.cc) |
| `OpenOld(i)` | opens the file at its device's lock name, if any | `PublishDaemonFiles` |
| `LockOld(i)` | one there: takes its flock, waiting while a process holds it (an earlier daemon of the device number, still shutting down) | |
| `RenameOwn(i)` | renames its lock file to the device's name, over the file there if there is one, and lets go of that one | |
| `SendMount(i)` | answers FUSE_INIT, sends its mount to its wrapper and closes its own descriptor of it; to a killed wrapper, the mount goes | `StartupReporter::Ready` |
| `FailsWithMount(i)`, `FailedExits(i)` | what can fail with the mount made (ENOMEM, a signal, the cache's record of the connection, a refused FUSE_INIT, the send): removes its lock file, at the device's name if it is there, and closes its mount, which goes; its code then closes its database and lets go of the instance lock | |
| `Attaches(i)`, `AttachFails(i)` | the wrapper attaches the mount it was sent and says so, whatever has become of the daemon; or cannot (the mount point was removed), and the mount goes | `move_mount` in `AwaitReportAndExit` |
| `ReportsFailure(i)` | `mount(8)` fails, once the daemon's code has let go of everything or the daemon is gone | `AwaitReportAndExit` |
| `WrapperKilled(i)` | under `Kills`, the wrapper is killed before it has said anything, at any step of the start: a mount it was sent goes with it | |
| `Crash(i)` | under `Kills`, a kill or a crash (not `R`), at any step: from here the kernel lets go of what is left, the instance lock included; its files stay | SIGKILL, or any fatal signal |
| `SessionEnds(i)` | the session of a serving daemon ends with its mount attached or sent (a signal): dcfs never unmounts itself | `SessionLoop::Run` returning |
| `StopUnlink(i)`, `StopRelease(i)` | once its session has ended and its mount is gone: the lock file's unlink by name (its descriptor stays open), then the database's close and the instance lock's release in its own code, and the exit. | `RemoveDaemonFiles`, `db.Close` and `InstanceLock::Release` |
| `StopLeaveFiles(i)` | its session ended with its mount still there (a dead mount): it leaves its lock file, as a killed daemon's, and goes to the instance lock's release, so that a helper that unmounts the dead mount meanwhile finds it and waits (`BugDeadMountRemovesFiles`: it removes it) | `RunDaemon`, by `SayHowTheMountIsLeft` |
| `Release(i, r)` | the exiting process's kernel lets go of one resource, in any order | the task work of its `fput` |
| `HelperOpens` | once `A`'s mount is attached, opens the lock file at `A`'s device's name, if any (`BugHelperOpensAfterUnmount`: after the unmount) | `LockFileToWaitFor` |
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
| `OwnerReleased` | invariant | (b) the helper returns only once `A` has let go of its database. Only on orderly exits |
| `HelperReturnedMeansFree` | invariant | (b) once the helper has returned, and until `R` starts, database a's instance lock is free. Only on orderly exits, without `B` |
| `RestartSucceeds` | invariant | (b) `R` is not refused. Only on orderly exits, without `B` |
| `WaitsOnlyOnOwn` | invariant | the helper waits only on `A`, on a start that began after it opened the lock file (during the unmount), or on a start of the device number holding the lock of that file while it puts its own there |
| `NamedToOwn` | invariant | a serving daemon whose mount is mounted has its device number's lock file, so its helper would wait for the right process |
| `FailedLeavesNothing` | invariant | once `mount(8)` has said that a start failed, there is no mount of it, attached or not, and its database's instance lock is free of it; a start that failed left no file, pending or at a device's name; and a wrapper killed before its attach left no mount |
| `LockHeldWhileNamed` | invariant | a live daemon's lock file at a device's name is locked by it: its lock file appears at the name already locked, and no other start puts its own there while it lives |
| `RestartHappens` | temporal (`FairSpec`) | (b) every behavior gets to an `R` that serves with its mount attached, so the helper never returning cannot make the others hold. Only on orderly exits |

| Configuration | Test (tier) | Bounds | States | Time |
|---|---|---|---|---|
| `MC_instance.cfg` | `instance_test` (small) | `A` serving, `C`, no `B`, no kills; every property | 2,594 | under 1 s |
| `MC_instance_kill.cfg` | `instance_kill_test` (small) | as above, with kills; all but the four of an orderly exit | 12,661 | 1 s |
| `MC_instance_hand.cfg` | `instance_hand_test` (small) | `B`, `C` and kills; the same | 1,086,859 | 31 s |
| `MC_instance_start.cfg` | `instance_start_test` (small) | `A` starting, `Z`'s lock file on d1, `C`, kills; the same | 87,755 | 2 s |
| `MC_instance_start_orderly.cfg` | `instance_start_orderly_test` (small) | the same start, no kills; every invariant: an unmount waits for `A` from the attach on | 10,554 | under 1 s |

What is left out, each outside the guarantee:

- A daemon killed or stopped by a signal once it has sent its mount, before
  the wrapper attaches it: the wrapper attaches a dead mount and `mount(8)`
  succeeds, as for a daemon that dies just after its start.
- No helper unmounts `B`'s, `R`'s or `C`'s mount.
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
| `instance_attach_first` | the code before row F1453: the mount attached as it is made | `FailedLeavesNothing` | `A` mounts and fails before its lock file is in place; `mount(8)` says so with the mount there, dead |
| `instance_sends_early` | not the code: a start sends its mount to its wrapper, keeping no descriptor of it, before its lock file is at the name | `NamedToOwn` | `A`'s mount goes before `A` has put its file at the name; `C`'s mount gets the same device number; both put their files there, and `C` serves without its own |
| `instance_dead_mount_removes_files` | an earlier version of the code: a daemon whose session ended with its mount there removed its files before it let go of its instance lock | `OwnerReleased` | `A`'s session ends (a signal); `A` removes its lock file; the helper finds none, unmounts and returns while `A` still holds the instance lock |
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
holds it) and is stated for what it documents; so does `WaitsOnlyOnOwn` now
that the helper waits for the lock file it found before the unmount.
`LockHeldWhileNamed` is stated for the invariant `MakerStopped` rests on;
`FailedLeavesNothing` is broken only by `instance_attach_first`.

```sh
tools/bazel test //formal:instance_test //formal:instance_kill_test \
           //formal:instance_hand_test //formal:instance_start_test \
           //formal:instance_start_orderly_test \
           //formal:known_bug_instance_kill_limit_test \
           //formal:known_bug_instance_helper_opens_after_unmount_test \
           //formal:known_bug_instance_no_lock_file_guard_test \
           //formal:known_bug_instance_attach_first_test \
           //formal:known_bug_instance_sends_early_test \
           //formal:known_bug_instance_dead_mount_removes_files_test \
           //formal:known_bug_instance_release_lock_file_in_user_code_test \
           //formal:known_bug_instance_exit_holding_instance_lock_test \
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
| `MountpointsNeverPinned` | a mountpoint's subvolume (`mountpoints`) is never pinned, so deleting it frees it at once |
| `DeadUnlistedPinDropped` | (liveness, under `Sweep`'s weak fairness) the pin of a deleted subvolume that no row lists is eventually dropped: sync points come with requests, so this holds while requests keep arriving, and an idle dcfs holds the pin until the next request |

| Configuration | Test (tier) | Checks | States |
|---|---|---|---|
| `MC_subvol_pins.cfg` | `subvol_pins_test` (small) | names 1 and 2 holding subvolumes at the start, a third one the host may make, one write inside each, lookups to 2, one `DESTROY` or crash; every property | 103,682 |
| `MC_subvol_pins_mountpoints.cfg` | `subvol_pins_mountpoints_test` (default) | as `MC_subvol_pins.cfg`, with name 2 a mountpoint (`mountpoints`), name 3 below one and a fourth subvolume the host may make; every property, `MountpointsNeverPinned` and `NothingBelowPinned` | 205,676 |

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

## The NFS removal model

`nfs_removal.tla` (row F1628; question 4 of
[`nfs-backing-recheck-2026-12-23.md`](../docs/plan/notes/nfs-backing-recheck-2026-12-23.md))
covers deleting a file, renaming another over it, and removing its directory,
on an NFS backing.

It is a module of its own. In `dcfs.tla` a directory changes only by a step
of a request; here the server's also changes by a step of the kernel's
client, long after the reply, and who holds which dentry decides whether it
does. That state multiplies with everything `dcfs.tla` has, and what that
model is about (requests that overlap, fills and their guards) does not bear
on it. One request is served at a time, as dcfs does.

### What the client does

Measured by `kernel_facts_nfs_test` on each kernel that dcfs is tested with.

- A server forgets a file with its last name, whoever has it open. So an
  unlink of a name whose dentry has another user, an `O_PATH` descriptor of
  dcfs's too, renames the file to a `.nfs` name in the same directory
  (`fs/nfs/dir.c:nfs_unlink`). When the dentry's last user goes, the client
  sends a `REMOVE` of that name, and nobody waits for it
  (`fs/nfs/unlink.c:nfs_complete_unlink`).
- The name is `.nfs`, 16 digits of the file's inode number and 8 of a
  counter. While it exists it is one of the file's links.
- A user on another dentry of the file does not count. An open by handle
  with a cold dentry cache makes one with no name, and the unlink then
  removes a file that is open.
- A rename over a name whose dentry has another user is two requests: the
  file there gets its `.nfs` name, then the rename (`nfs_rename`). Between
  them the name is missing; and if the second fails, it stays missing.
- A `READ` or a `WRITE` that the client has sent holds the dentry until its
  reply, though the file it was sent for is closed
  (`fs/nfs/pagelist.c:nfs_page_create`,
  `fs/nfs/inode.c:alloc_nfs_open_context`; `NfsFactsTest.`
  `AWriteOfNobodysKeepsARemovedName` pins it for a `WRITE`). So the client may
  keep a removed file by a `.nfs` name for a moment that no program has.
- The client counts the names that it makes (`NFSIOS_SILLYRENAME`), and
  `/proc/self/mountstats` says at once whether a removal made one
  (`NfsFactsTest.TheSillyRenameCountSaysWhetherARemovalMadeANfsName`,
  `NfsCpusTest.TheSillyRenameCountIsSeenAtOnceOnAnotherCpu`).
- A mapping of a passthrough file outlives its `RELEASE`: the mapping holds
  the backing file, not the FUSE file
  (`fs/backing-file.c:backing_file_mmap`, `vma_set_file`).

A program that holds a file by an `O_PATH` descriptor on dcfs's mount is
unknown to dcfs until the kernel's `FORGET`, so no use of the client's own
`.nfs` names keeps the file for it. That is why dcfs keeps removed files
itself.

### The rules

dcfs renames a removed file to a hidden name of its own and removes that name
when nobody can need the file any more. It shows no hidden name, and a file's
link count is without them. A `.nfs` name of the client's own, which a few
cases still leave, it shows as an NFS mount does. The head of the module has
the fourteen rules; the variants below name them.

russ, 2026-12-25, on where NFS and a native file system differ: "DCFS is
allowed to pick either behavior, whichever is more reasonable or more
efficient"; and later that day: "Remember the rule with NFS was behave like the
backing can be taken to mean the NFS backing or the file system underneath
NFS." What dcfs picks here, where the two differ or where it is like neither:

| Case | NFS | ext4, btrfs | dcfs |
|---|---|---|---|
| a program holds a removed file by a descriptor, an `O_PATH` one too | it stays | it stays | it stays |
| the name that keeps it | `.nfs*`, shown | none | hidden |
| the file's link count meanwhile | counts that name | without | without |
| the directory's times at the close | move, if the file was opened by the name removed from there | stay | move, if the file has no other name; else they stay |
| `rmdir` of the directory meanwhile | `ENOTEMPTY`, if opened by that name | works | works |
| `rm -rf` of a tree with such a file | fails | works | works |
| the times of the directory above, after such an `rmdir` | - | move by the `rmdir` | the same, and once more at the close (`parent_times`) |
| a rename over the one of two names of a file, which a program has open by the other | one step | one step | for other clients a moment without the name, if dcfs has opened the file by it, and after a crash until dcfs starts (`replace_other_name`) |
| a program killed in its `unlink` of a file it has open | nothing is left (`NfsFactsTest.AProgramKilledInItsUnlinkLeavesNoDotNfsName`) | nothing is left | nothing is left once dcfs has the `FORGET` |

A program opens a file through dcfs by one of its names, and dcfs has one
descriptor for all opens of a file, on one of its names. dcfs therefore cannot
tell what a program opened the file by. A hidden name goes at the last close
and the `FORGET` if the file has no other name. That is what NFS does for who
opened it by the name that was removed
(`NfsFactsTest.ANameIsKeptInItsDirectoryForWhoOpenedItAlone`), and there is no
other one. A file with another name keeps the hidden one until the next change
of the directory, whose times move then anyway: it holds no space by it, and
nothing that dcfs shows has it. When the other name goes too and nobody has the
file, the hidden name goes with it.

A file with another name whose dentry nothing holds is removed by a plain
`REMOVE`. dcfs has it open there for nobody since the kernel's last `FORGET`. A
program may still hold it by an `O_PATH` descriptor on dcfs's mount, of which
dcfs is not told. That is safe: the other name keeps the file, and when that
goes, it is renamed to a hidden one.

The removal of a hidden name moves the directory's times, and nothing sets them
back. dcfs could only write them, and might then write an older time over the
change of another client; and the directory's change time moves all the same.
For a file that a program holds NFS does the same at the close. For any
other it happens at the `FORGET`, which the kernel queues before `unlink(2)`
returns
(`KernelFactsFuseRequestsTest.ARemovedFileIsForgottenOnceNoProgramHasIt`).
Rule 6 therefore has dcfs read `/dev/fuse` until it says `EAGAIN` before it
serves the request that it has in hand, so whoever starts after the `rm` sees
the times that stay
(`KernelFactsFuseRequestsTest.ARequestOvertakesAForgetQueuedBeforeIt`: the
kernel gives out up to 8 requests or more ahead of a queued `FORGET`). That is
one reader of one queue. With FUSE over io_uring requests come by the ring and
a `FORGET` still by the device (`fs/fuse/dev_uring.c`,
`fuse_dev_queue_forget`), and the rule needs another form (row F3161).

An rmdir that the server refuses with `ENOTEMPTY` may have met hidden names.
dcfs lists the directory then. If anything else is in it, the rmdir fails and
nothing has moved. If not, dcfs removes the hidden names that nobody needs,
renames the others to the directory above, and asks again. So `rm -rf` works
over a file that a program has open, as on ext4. That directory is noted in
the notes first, as a crash leaves the name there. The caller may remove
the directory: the client asks that before it sends anything, so an
`ENOTEMPTY` says so. The move is therefore dcfs's own, by its own rights, and
the caller needs none in the directory that goes.

The server may refuse the move, for a reason of its own (a full disk) or
because it never does it (`NfsParentTest`):

- The directory is the root of a btrfs subvolume.
- The directory above hands its project down on ext4 or xfs, and the file's
  project is another, or none.

Whatever the error, the rmdir then says `ENOTEMPTY`, as on NFS, and a name that
has moved stays where it is, noted (`move_refused`).

A rename over the directory is the same. For that the client does not wait for
its own `REMOVE`s on their way, as it does for an rmdir (`nfs_rename` takes no
`rmdir_sem`), so that it may fail over one, as on the NFS mount.

The client's own `.nfs` names cannot go to the directory above: the kernel
refuses to rename one (`NfsFactsTest.ARenameOfADotNfsNameToAnotherDirectory`:
`EBUSY`). So dcfs first removes what it may, looks whether the client has made
a name of its own of one of them, and only then moves the others. One is left
where a file is replaced that dcfs has not open by that name, but a mapping
has. If the file has another name dcfs hides it first (rule 4), so the case is
rare: a program opened a library by one of its names, mapped and closed it,
dcfs's descriptor was on the other, the name that the program used was removed,
and then a file is renamed over the one that is left. dcfs cannot see the
mapping. To hide a file with one name too in every such case would open a
moment without the name, for other clients, in each rename over a file that was
closed not long ago. (`mapped_other`.)

dcfs opens a file by a name and not by its handle, as it has to know where its
descriptor is: an open by handle is on the newest dentry of the file, whichever
name the handle is of (`NfsFactsTest.AnOpenByHandleIsOnTheNewestDentry`), or on
one with no name.

A crash or a power loss leaves hidden names behind. The cache knows nothing of
them; the name itself tells (russ, 2026-12-25, on the four ways to deal with
them: "I approve your recommendation"). It has the file's inode number, a
random number and a checksum, of both and of the handles of the file and of its
directory, that only who has this cache's key can make. A name that fits and is
not of this run is a *leftover*. It is shown nowhere. One of a run that was
killed goes before the next run serves, or once the programs of its mount have
gone: the kill was the close, and this is its `REMOVE`, come late. One of a
power loss goes with the directory's next change, or its rmdir. If the key is
lost, a leftover is a file like any other from then on (`left`). As russ
approved it: "Losing the key does no harm to files: leftovers then show up as
ordinary files that can be deleted". They count among the links of their files,
too, as an ordinary name does. A start lists the directories whose rows are
dirty before it serves, so that it has found the leftovers when the first reply
goes out.

A program whose mount is dead since the kill may still have the file open. So
the note has the number of the FUSE connection that the run had, and while that
lives, the hidden names of its directories stay. dcfs looks as it starts, and
then, while it has such a name, before each request: Linux v6.12 tells nobody
that a connection has ended. A dead mount that is still there, in a container
say, keeps its connection with no program on it, and so the names, until it is
unmounted. Nothing but the number names a connection:
if another file system takes it after the first has gone, the names stay until
that one has gone too. A clean stop leaves the names of files that programs
still have in the same way.

The next run cannot tell which file such a program has. A file that it removes
may be one, and then the client makes a name of its own of it, and moves the
directory's times at that program's end as well as dcfs at its own. And if dcfs
was killed in the very moment it removed a file, that name waits for the end of
the dead mount, though nobody need have the file. The same goes for a name that
the server had refused to remove before the kill. (`killed_times`. A note of
whether dcfs had opened the file since the last `FORGET` would settle it for
those it had not, at the price of another write when one is opened again after
its removal.)

No program changes a directory when a hidden name goes from it, but its times
move. dcfs puts the modification time back, so that only the change time tells
of it, as at a program's last close on NFS. It does so before it next tells
anybody of the directory's times, and before it stops; if another change of the
directory has been made first, as in an `rm -r`, there is nothing to put back.
One that failed does not count (`time_forgotten`), and what dcfs did for it, a
hidden name made or a name brought back, is put back in the same way. So are the
times of the directory above when an rmdir moves a hidden name there and then
fails (the model has no times of that one). If dcfs is killed in between, or the
server refuses, the time has moved (`put_back_cut_off`); a refusal is logged.

A leftover is removed, so it has to be dcfs's. A backup that is restored has
the hidden names too, and the copies are files like any other. Their inode
numbers may even be the old ones: a server gives the number of a removed file
to a new one. The handle is another then
(`NfsFactsTest.AReusedNumberHasAnotherHandle`), as the protocol asks for: the
handle of a file that is gone must answer `NFS4ERR_STALE` (RFC 8881, 4.2.2). So
the checksum covers it, and dcfs's rows rest on the same. It covers the
directory's handle as well: a copy of the tree by hard links (`cp -al`) has the
name with the very same file, in another directory. A listing shows a
name until the file's handle has proved that it is dcfs's. dcfs asks for the
handles of the names that it records anyway.

The client may still have a listing or a name from before. dcfs asks the server
for the directory before it lists it, and then the client's names are the
server's (`NfsFactsTest.NamesAfterAStatxOfTheDirectoryAreTheServers`). That is
not so of a client that takes delegations of directories (Linux v7.3.9,
`NfsDelegationFactsTest.NamesUnderADelegationOfTheDirectory`), and dcfs refuses
one (row F3181), so the model leaves it out. What is replaced after that, by
another mount while dcfs runs, is a change behind dcfs, which it does not
support.

If a file's handle changes, its leftover is a file like any other. That is so on
an export with `subtree_check` for a file that dcfs had found in another
directory, and for a hidden name that an rmdir moved to the directory above: the
server puts the directory into the handle, and dcfs cannot know the new one
before the move. The handle
has the server's name of the export's file system in it, which is the export's
`fsid=`, or the UUID, or without both the device number, which may be another
after the server has started again (read in
`fs/nfsd/nfsfh.c:set_version_and_fsid_type`, not tested).

#### The notes

The cache database has the key, the directories in which there are hidden names
(`noted`), with the connection of the run, and the name that is to come back
(`intent`, below). (russ, 2026-12-28, of a database of their own beside it:
"Just put it in the main db.") The key is written once, synced, and never
again. A start that makes an empty cache by itself leaves the notes there
(`CacheDeleted`). Whoever deletes the cache deletes them too (`KeyLost`): what
is hidden then is a file like any other from then on, and a name that was to
come back does not (`limitations/nfs_removal_key_lost`). After a kill a note is
there, as the page cache is the kernel's; after a power loss it may be, which is
as good: the names of that boot then wait for a change of their directory.

One note is synced (`synced`): that of a file which has another link, or is
being replaced. A start after a power loss that did not know of the name would
record a link too many for as long as nobody lists the directory. It is one
sync of the cache database for each directory, not of SOURCE. The
notes of earlier boots count as well (`before`), until a listing has found no
hidden name there.

A directory is noted before a hidden name is made in it, and a start lists
those too whose listing its cache does not have. (Not only the start that makes
the cache: it may be killed before it has listed them.) If the note cannot be
written, a file with another link is removed by a plain call: its count is what
the note is for, and the call takes nothing from anybody. A file without one is
renamed all the same: a hidden name of it that a later run does not know is
shown to nobody and counts for no other name. One case remains. A rename over a
file makes the hidden name by a link, so that the file has two for a moment; if
the note cannot be written, dcfs is cut off in that moment, and the cache is
deleted too, the count of the file is one too high from the next boot on, until
the directory is listed (`cache_deleted`).

While a file that is hidden first is being replaced, the notes also say
which name is to come back (`intent`, synced). A start that finds the name
missing and the hidden one there gives the old file its name back: the
replacement has not happened. That the name is not to come back any more is
synced as well, before the reply. Without that a power loss could bring back a
file that a program has replaced and then removed (`intent_not_synced`). It is
the second sync of such a replacement; one of any other file has none for this.

The server may also carry the rename over the name out and say that it failed.
So dcfs asks for the name before it renames the old file back: that would remove
the new one (`restore_unasked`). If the server does not answer, or refuses the
old name too, the note and the hidden name stay: neither file is lost, and dcfs
asks and tries again before each change of the directory, one of its times too,
before any removal elsewhere, which may be of the file's other name, and at each
start. A change that finds it refused again fails with the server's
error. Reads go on, without the name; dcfs gives the kernel no entry then that
says that the name is not there.

An rmdir removes the directory at the server before its note. If dcfs is cut
off between the two, the next start finds a directory noted whose handle
answers `ESTALE`, and takes it for gone. Were it there after all (a server says
`ESTALE` too for an inode that it cannot read), a hidden name in it would hold
its space, and count one link too many, until the directory is listed. A
directory that cannot be listed for another reason keeps its note, and the start
fails, as a program could be told a link count with a hidden link in it (row
F3212); later a request that needs it fails, and dcfs tries again at the next.

After a kill something else may still be under way: the client's late `REMOVE`s.
That ends with the machine's boot. A cache that was there before has the boot of
its last run in itself (`begun`) and doubts what it has recorded dirty. A new
cache does not know of an earlier run, and doubts until the next boot
(`db.doubts`): it records no directory's times until
it has listed the directory, and of a file that has other links than the one
name it knows it asks the server each time. That is one `GETATTR` for a stat of
such a file at the most, until the machine starts again, and nothing for files
with one link. (dcfs does not ask here whether a mount of an earlier run lives:
its last program may have just ended, with its `REMOVE` still on the way.)

After an orderly stop on the same boot, with no dead mount left, a start takes
the rows as they are, the dirty ones too (`Carries`; `StartTrusts` in
dcfs_steps.tla). A change that another mount made meanwhile, which dcfs
excludes, would not be seen then; so after the one that the model has (`Copy`)
a start recovers.

A name of the client's form may be one that the client will still remove, or
one from before the machine's boot, which nobody removes. The boot tells them
apart (`earlier`). Without it such a name would keep its directory from being
cached for ever.

#### Errors

A server may carry a call out and say that it failed: it was started again, and
the client sent the call twice. dcfs therefore knows a hidden name before it
asks for it, and after an error it asks the server what is there. If it gets no
answer, or finds neither name, it still knows the hidden one, the request
fails, and it asks again before it serves anything that needs the directory or
the file. A `RENAME` that was carried out and answered `ENOENT` leaves the
client's dentry behind without a name (`fs/nfs/dir.c:nfs_rename`,
`nfs_dentry_handle_enoent`), so that the client no longer keeps the file for a
program of a mount that is dead: when the next run removes the hidden name, the
program loses it (row F3154; not in the model). The records
that a removal makes untrue are gone before the server is asked, and whatever
it answers.

An earlier run's count cannot be trusted either: a crash in the middle of a
removal leaves the row one too high or right, and the server's count may have
hidden names in it. Rule 9 calls such a count doubted, and nothing is recorded
of it until the server's answer leaves one reading.

`ESTALE` is no proof that a file is gone. On an export with `subtree_check` a
file's handle names the directory it was read in; once the file has moved and
the server has dropped its dentry, the handle answers `ESTALE` and the file is
there (`fs/exportfs/expfs.c:exportfs_decode_fh_raw`). On any export the server
also says `ESTALE` for an inode that it cannot read
(`fs/nfsd/nfsfh.c:nfsd_set_fh_dentry`). In the model (`SaysStale`) a read by the
handle may say it at any moment, and the next one not.

dcfs asks for an export with `no_subtree_check`, the default of `exports(5)`.
With `subtree_check` a file that was renamed into another directory answers
`ESTALE` to who has it open, once the server has dropped its dentry. That is so
on the NFS mount too. And one file then has a handle for each directory that it
has a name in, which dcfs takes for a file each, so that it could serve
attributes from before a change (row F3075). dcfs cannot refuse such an export
at the start: what tells it is in the handle of a file, not of a directory,
there may be no file, and the handle's form is each server's own.

A server may promise, in the reply to an `OPEN`, to keep an open file whose
name is removed; the client then removes the name of a held file too
(`NFS_INO_PRESERVE_UNLINKED`, `fs/nfs/dir.c:nfs_unlink`). `Preserves` is that
server; knfsd is none (`fs/nfsd/nfs4state.c`, v6.18).

A rename over a file leaves no moment without the name, unless something holds
the dentry of the name that is replaced: then the client gives the old file its
own name first. If the program opened the file by that name, NFS does so by
itself. But the program may have opened a file by another of its names, while
dcfs's descriptor, on whose dentry the program's file is, sits on this one. No
form of the two requests avoids that: the program's file cannot be moved to
another dentry, the client asks only whether the dentry has a holder, and it
takes no `RENAME_EXCHANGE`.

dcfs therefore renames the old file to a hidden name itself, where it has it
open by the name that is replaced, or has opened it by that name since the last
`FORGET` and the file has another. The moment is as long, but it ends: a start
mends what a kill or a power loss cut off, where the client would leave the
name missing for ever. If the server refuses the rename, dcfs asks whether the
name is there and, if not, renames the hidden name back. (A link back would not
replace what is there, but it needs hard links and space, and leaves a hidden
name behind.)

In two cases the client still makes the name itself. dcfs's descriptor is on
this name, and the program has the file only by a mapping, or the client is
still reading it, and it has no other name left. Or the file would be hidden
first, and the server refuses that or the note cannot be written. A loss of the
client machine's power between the two requests then leaves the name missing for
good. So does a server that carries out the first and refuses the second: the
program's `rename` fails, the name is gone, and the file goes with the last that
has it. NFS does the same to a program that had opened the file by this name
(`mapped_replace`).

A second superblock of the export (`nosharecache`), which holds nothing, could
send the `RENAME` with no moment at all. dcfs would have to mount the export by
itself, with options and an address that it can only read back from
`/proc/self/mountinfo`; the first superblock would know nothing of the change,
so that each such rename needed more requests to make it look; and a delegation
that the client holds is not called back for a request of the same client. That
is much for a moment that no program on this machine can see, as the kernel
holds the directory's lock over both requests. Other clients of the server can.
(`replace_other_name`.)

An open FIFO is an `O_PATH` descriptor to this model: the kernel opens it by
itself and sends dcfs no `OPEN` (`fs/fuse/inode.c:fuse_init_inode`,
`init_special_inode`).

What the model takes as given, and dcfs cannot check: one dcfs at a time has
this SOURCE (the README asks for it: another one, with another key, would show
this one's hidden names as files), it alone writes the cache database, and
nobody changes the export behind the client.

Not in the model: a request of a client that lost its power or of a daemon
that was killed, carried out after the next start has looked ([The late requests
model](#the-late-requests-model)); a
file whose every name the cache has lost while a program can still open it
(row F3154); and the new row that a lookup makes for a file whose handle has
changed.

| Variable | Meaning | In dcfs or the kernel |
|---|---|---|
| `name` | where each entry (a name of a file, and the client's dentry of it) is now | the server |
| `late` | the dentries whose `REMOVE` by the client is on its way | `nfs_do_call_unlink` |
| `reading` | the dentries that a `READ` or a `WRITE` of the client's holds, though the file it was for is closed | `struct nfs_open_context` |
| `dir`, `moved` | the directory: there, removed (the model then goes on in the one above), or that removed too; the hidden names that went up | |
| `asked`, `old` | the client has the file's link count from before a `REMOVE` | `nfs_dentry_iput` |
| `ust`, `uat`, `by` | each program's use of the file (an `O_PATH` descriptor, an open, a mapping, or a file of a dead mount), the dentry it is on, and the name it opened it by, which dcfs does not know | passthrough files |
| `known`, `used` | the kernel can still open the file; the dentries that dcfs opened it on since then | no `FORGET` yet |
| `ending` | a removal has its reply, and its call has not returned | `do_unlinkat` |
| `serving`, `held` | the descriptor for the opens, and dcfs's others | `BackingFile`; the removed file's descriptor |
| `connected` | the FUSE connection of a dead mount is there, perhaps with no program | `/sys/fs/fuse/connections` |
| `kdir`, `kfile` | the attributes the kernel has cached | |
| `pc`, `cur` | the request being served | |
| `mine`, `waits`, `prior` | the entries with a hidden name that dcfs knows; those of them that go with the directory's next change, as a power loss left them or the server refused; those that an earlier run on this boot made | the table in memory |
| `suspect` | the directories that may have a name of the client's | in memory |
| `unsearched` | the dirty directories that the start has yet to list | in memory |
| `begun`, `earlier` | a run began on this boot; one before this run had | the boot in the cache |
| `noted`, `synced`, `before`, `intent` | the directories in which it made hidden names, and which of them are synced; those of earlier boots; a name that is to come back | the notes in the cache database |
| `db`, `disk` | the rows at the last commit, and the commit a power loss leaves | |
| `downs` | the bound | |
| `mtime` | the directory's modification time is a program's, or dcfs has it to put back | the time to put back, in memory |
| `excused`, `off`, `set`, `lied`, `misled`, `plain`, `aged`, `raised`, `blind` | history for the properties; `aged`: the hidden names that a power loss left; `raised`: those that an rmdir moved | |

`LateRemove` (the client's `REMOVE`), `EndUse` (a holder's end, a dead
mount's too), `ReadEnds`, `Unmounted`, `Release`, `Forget`, `ServerForgets`,
`Crash`, `PowerLoss` and `Flush` may come at any moment, or never;
`ReleaseInOrder` serves a `RELEASE` before a removal, a replacement or an rmdir
that began after it.

| Property | Says |
|---|---|
| `DirAttrsTrue`, `FileAttrsTrue` | attributes recorded as known are the server's, and the link count is of the names that dcfs shows |
| `RepliesTrue` | the link count that a stat is told, recorded or not, also an `fstat` of a file with no name left, is that of the names that dcfs shows; while the count is doubted (rule 9) it may have the client's beside them |
| `CountIsABound` | the row's count is never below the names that are left |
| `RetiredUnused`, `RowsGo` | the file's row is deleted when the file has no name and dcfs has it open for nobody, and not before |
| `NoGhostName`, `NoMissingName` | a listing recorded as complete names what is there and nothing else, hidden names and the client's left out |
| `LeftoverIsMarked` | while dcfs has a hidden name, the rows are marked dirty, on the disk too |
| `UsersFilesStay` | no name goes that no program asked to remove |
| `KernelTrue` | what the kernel has cached is true, but for a request under way |
| `UsedFileExists` | a file that a program uses is still there, for a program of a dead mount too |
| `CanReopen` | dcfs can open a file that a program holds by an `O_PATH` descriptor |
| `ReplaceAtomic`, `ReplaceFinished` | the target of a rename is there at every moment, unless a program holds the file replaced by that name (NFS itself has the gap then) or dcfs hides it first (`ReplaceAtomicAlways` has the cases where NFS has no gap); and if dcfs did, it is there again before dcfs serves the next request, after a crash too, or dcfs still knows that it is to come back, where the server refuses that |
| `KeptUntilReplaced`, `RestoresOwn` | a file that dcfs hid first is not lost before another has its name; and a start brings back no name that a program has removed since |
| `RmdirHonest` | an rmdir of a directory with no names fails only if a program has a file by a name that was removed from it, or the client is still reading one, as on NFS, and has moved nothing then (`RmdirHonestAlways` and `RmdirHonestMapped` have the limitations) |
| `TimesStay` | a time that a program gives the directory stays until a program changes it again, or, as on NFS, closes a file that it had opened by a name removed from there (five more have the limitations) |
| `MtimeStays` | the directory's modification time is that of the last change that a program made, once dcfs tells of it (`MtimeStaysCutOff` has the crash, and a server that refuses) |
| `HeldKept` | dcfs removes no hidden name on which something of this run has the file, or, if the file has another name, a program of a dead mount; the client would keep the file by a name of its own for as long |
| `RemovedIsGone` | a removed file that nobody has is gone from the server, but for one that a power loss left |

`UsedFileExists` and `CanReopen` except a file taken by a plain call from a
program that has it by an `O_PATH` descriptor alone (`plain`): the limitations
below that violate `NoPlainLoss`.

### Configurations

Distinct states and TLC's time on a remote executor (3 workers, 2027-01-02;
the programs are symmetric).

| Configuration | Checks | States | Time |
|---|---|---|---|
| `MC_nfs_removal.cfg` | two programs, a file to rename over, a second name, one crash or power loss; every property | 2,250,673 | 64 s |
| `MC_nfs_removal_path.cfg` | with holders of `O_PATH` descriptors; nothing to rename over | 1,119,115 | 32 s |
| `MC_nfs_removal_path_replace.cfg` | the same with a file to rename over, and one program | 1,422,658 | 38 s |
| `MC_nfs_removal_apart.cfg` | with the second name in another directory, and one program | 4,528,299 | 88 s |
| `MC_nfs_removal_twice.cfg` | two crashes or power losses, and one program; a copy may take the place of a name left behind | 2,915,021 | 73 s |
| `MC_nfs_removal_replace_apart.cfg` | as `_apart` with two programs, and no `O_PATH` descriptor | 2,997,595 | 99 s |
| `MC_nfs_removal_times_apart.cfg` | the second name in another directory; two programs, which set the times; nothing to rename over | 3,016,381 | 93 s |
| `MC_nfs_removal_refused.cfg` | a server that refuses calls | 2,516,330 | 108 s |
| `MC_nfs_removal_times.cfg` | programs that set the directory's times | 2,063,105 | 42 s |
| `MC_nfs_removal_preserved.cfg` | with a server that keeps open files whose name is removed | 2,218,717 | 94 s |
| `MC_nfs_removal_served.cfg` | without passthrough: dcfs's descriptor is all that an open has | 780,524 | 23 s |
| `MC_nfs_removal_rmdir.cfg` | one name, so that the directory is removed, and two crashes | 67,923 | 2 s |
| `MC_nfs_removal_rmdir_apart.cfg` | the second name in another directory, so that the directory is removed while the file has a name; programs that set the times | 1,781,617 | 72 s |
| `MC_nfs_removal_overtaken.cfg` | with `RELEASE`s that are passed | 1,118,215 | 28 s |
| `MC_nfs_removal_key_lost.cfg` | two crashes or power losses, and a start with an empty cache, with the notes or without; nothing to rename over | 701,689 | 20 s |
| `MC_nfs_removal_lost_apart.cfg` | the second name in another directory; two crashes or power losses, and an empty cache after them; nothing to rename over | 1,646,390 | 42 s |
| `MC_nfs_removal_note.cfg` | dcfs cannot write a note, and an empty cache after a crash; also that no program loses a file (`NoPlainLoss`) | 1,966,716 | 45 s |
| `MC_nfs_removal_note_replace.cfg` | the same with a file to rename over, and no second name | 2,365,986 | 107 s |
| `MC_nfs_removal_in_flight.cfg` | a `READ` or a `WRITE` of the client's may hold a dentry after the last close; one program | 4,196,294 | 93 s |
| `MC_nfs_removal_in_flight_rmdir.cfg` | the same with one name and nothing to rename over, so that the directory is removed; two programs | 51,415 | 3 s |
| `MC_nfs_removal_mount_stays.cfg` | a dead mount may stay with no program on it; programs that set the times, and an empty cache | 1,053,406 | 36 s |
| `MC_nfs_removal_mount_stays_twice.cfg` | the same with a second name, two crashes or power losses, and nothing to rename over | 646,991 | 15 s |
| `MC_nfs_removal_overtaken_served.cfg` | `RELEASE`s that are passed, without passthrough; one name, so that the directory is removed, and two crashes | 31,976 | 2 s |
| `MC_nfs_removal_times_refused.cfg` | programs that set the times, and a server that refuses calls | 78,252 | 4 s |
| `MC_nfs_removal_restore_refused.cfg` | programs that set the times, a file to rename over, and a server that refuses calls | 2,460,490 | 53 s |

#### What the large configurations leave out

`MC_nfs_removal_path_replace.cfg`, `_note_replace` and `_replace_apart` have a
`VIEW`: TLC takes two states for one that differ only in what no later step and
no invariant reads. After the last crash or power loss that a configuration
allows, that is most of what the disk and the notes have: they are for the next
run, and none comes. `View`'s comments say of each part what could read it.

It is exact. Without it, counting the values of `View`, TLC finds as many as it
finds states with it (2027-01-02, both without `SYMMETRY`, since TLC picks a
state of the symmetric ones before it applies the view):

| Configuration | States without the view | Values of `View` in them | States with it |
|---|---|---|---|
| `_path_replace` | 3,909,966 | 1,422,658 | 1,422,658 |
| `_note_replace` | 14,656,053 | 2,365,986 | 2,365,986 |
| `_replace_apart` | 14,765,453 | 5,296,874 | 5,296,874 |

A new variable, or a step that reads one that `View` leaves out, needs that
count again. The same number of states with one worker and with three is needed
too, but does not show it: a view may hide what an invariant reads. No
configuration with a `VIEW` may check a temporal property.

A handle that dcfs read in another directory (`SubtreeCheck`) is tried in eight
of them, `_path`, `_path_replace`, `_rmdir`, `_rmdir_apart`, `_times`,
`_key_lost`, `_lost_apart` and `_served`, so that the largest end in time. (A
request of the client's that holds a dentry, `InFlight`, and a dead mount that
stays, `MountStays`, are in the configurations named for them alone.) It
is not tried where there is a file to rename over and also a second name in
another directory, a second crash, or a second program (but for `_served`); nor
with a server that refuses calls, a note that cannot be written, or a `RELEASE`
that is passed. What the handle says bears on what dcfs records of the file
alone, and not on who holds what.

The witnesses, `MC_nfs_removal_reach_*.cfg`: a link count that is right while
the server's has a hidden name in it (`lower_count`), a row deleted while an
`O_PATH` descriptor keeps the file (`retired_alive`), a file that the client
keeps for a dead mount's program (`dead_kept`), everything recorded again after
a crash while such a program lives (`suspicion_ended`), and after a power loss
with the name that the client left (`old_name_recorded`), a hidden name left
behind by a crash, with the key and without (`leftover_waits`, `left`), a
directory removed while a program held a file removed from it (`moved`), a
hidden name that waits though nobody has the file (`lingers`), and a
replacement that a start takes back (`restored`).

### Known bugs and limitations

The variants are configurations; the comment of each says what it leaves
out.

| `known_bugs/nfs_removal_*` | Violates | The counterexample |
|---|---|---|
| `open_by_handle` | `UsedFileExists` | an open on a dentry with no name, an unlink, a crash; the next run removes the leftover (rule 1) |
| `not_held` | `CanReopen` | an `O_PATH` descriptor, an unlink (rule 1) |
| `keeps_own` | `ReplaceAtomic` | an open, its close, a descriptor kept; a replacement (rule 2) |
| `unlinks` | `NoPlainLoss` | an `O_PATH` descriptor, an unlink (rule 3) |
| `error_trusted` | `CanReopen` | an `O_PATH` descriptor, an unlink; the server renames the file and says that it failed (rule 3) |
| `link_error_trusted` | `NoPlainLoss` | an `O_PATH` descriptor, a replacement; the server makes the link and says that it failed (rule 3) |
| `look_trusted` | `CanReopen` | an `O_PATH` descriptor, an unlink; the server renames the file and says that it failed, and dcfs cannot find out (rule 3) |
| `no_link` | `NoPlainLoss` | an `O_PATH` descriptor, a replacement (rule 4) |
| `removed_early` | `UsedFileExists` | an `O_PATH` descriptor, an unlink of the only name; the hidden name goes (rule 5) |
| `reaps_by_count` | `UsedFileExists` | a leftover counts as another name; the hidden one goes, and then the leftover (rule 5) |
| `waits_unchecked` | `HeldKept` | an open, an unlink of one of two names; the next change of the directory removes the hidden name, on which the program has the file (rule 5) |
| `forget_passed` | `TimesStay` | an unlink; a program sets the directory's times, and the request passes the `FORGET` (rule 6) |
| `times_kept` | `DirAttrsTrue` | an unlink, the `FORGET` (rule 7) |
| `time_forgotten` | `MtimeStays` | the hidden name goes; before the time is put back an unlink of another file begins, and the server refuses it: the directory keeps the time of dcfs's `REMOVE` (rule 7) |
| `time_not_put_back` | `MtimeStays` | an unlink; the hidden name goes, and the modification time is that of its `REMOVE` (rule 7) |
| `kernel_not_told` | `KernelTrue` | an unlink, a stat of the directory, the `FORGET` (rule 7) |
| `refusal_kept` | `DirAttrsTrue` | an unlink, the `FORGET`; the server removes the hidden name and says that it failed (rule 7) |
| `mark_cleared` | `LeftoverIsMarked` | an unlink, a sync point (rule 8) |
| `suspect_cleared` | `NoGhostName` | the client keeps the name of a mapped file that was replaced; a sync point, a kill: the next run records that name, and the client removes it (rule 8) |
| `stop_trusted` | `NoGhostName` | the client keeps the name of a mapped file that was replaced; a stop: the next run does not expect such a name, records it, and the client removes it (rule 10; row F4235) |
| `not_searched` | `RepliesTrue` | an unlink of one of two names, a crash; a stat is told two (rule 8) |
| `count_kept` | `RepliesTrue` | a file is closed while the client still reads it, and one of its two names is removed: the client keeps a name of its own; a crash; a stat is told the count from before (rule 9) |
| `server_count` | `FileAttrsTrue` | an unlink of one of two names; the server's count is recorded (rule 9) |
| `not_counted` | `RowsGo` | an unlink; the server drops the dentry; phase 3 gets `ESTALE` (rule 9) |
| `failure_not_counted` | `FileAttrsTrue` | an open; the client gives the file replaced its own name and then fails (rule 9) |
| `failure_counted` | `CountIsABound` | an unlink that the server refuses (rule 9) |
| `count_cached` | `FileAttrsTrue` | the same; the count is read from the client's cache, which has it from before the client's own `REMOVE` (rule 9) |
| `not_asked` | `DirAttrsTrue` | the client keeps the name of a mapped file that was replaced; the directory's times are read, and its `REMOVE` moves them (rule 10) |
| `asked_if_used` | `DirAttrsTrue` | a file is closed while the client still reads it, and removed; dcfs knows of nobody who has it and does not ask (rule 10) |
| `records_clients` | `NoGhostName` | the same with a listing (rule 10) |
| `times_unlisted` | `DirAttrsTrue` | the client keeps the name of a mapped file that was replaced; a crash, a new cache, the directory's times are read, and its `REMOVE` moves them (rules 10 and 13) |
| `rows_left` | `RowsGo` | an open, an unlink, the last `RELEASE` (rule 11) |
| `stale_retires` | `RetiredUnused` | an unlink of one of two names; the server drops its dentry; phase 3 gets `ESTALE` (rule 11) |
| `not_live` | `FileAttrsTrue` | the same, with an empty cache: the count is read, and the client's name goes (rule 13) |
| `no_wait` | `TimesStay` | an unlink of one of two names; the times are set, and the program ends (rule 5) |
| `dead_ignored` | `TimesStay` | an open, an unlink, a kill; the next run removes the hidden name while the program goes on (rule 5) |
| `stop_removes` | `TimesStay` | the same with a clean stop (rule 5) |
| `not_synced` | `RepliesTrue` | an unlink of one of two names, a power loss, a new cache; a stat is told two (rule 5) |
| `old_notes` | `RepliesTrue` | the same, and the note is there, of another boot (rule 5) |
| `not_hidden` | `ReplaceFinished` | an open, a replacement; a power loss between the client's two requests (rule 4) |
| `no_intent` | `ReplaceFinished` | the same between dcfs's own two (rule 4) |
| `intent_not_synced` | `RestoresOwn` | an open, a replacement, an unlink of the new file, a power loss: the note of the replacement is there again, and the old file comes back (rule 4) |
| `restore_dropped` | `KeptUntilReplaced` | an open; the server refuses the rename over the file, and then the old name (rule 4) |
| `restore_unasked` | `UsersFilesStay` | an open; the server does the rename over the file and says that it failed, and does not answer the look; before the next change dcfs renames the old file back, over the new one (rule 4) |
| `not_moved` | `RmdirHonest` | an open by the one name, an unlink of the other, an rmdir (rule 14) |
| `move_kept` | `FileAttrsTrue` | an rmdir moves a hidden name, and the file's change time with it (rule 14) |
| `move_not_told` | `KernelTrue` | the same, in the kernel's cache (rule 14) |
| `move_not_noted` | `RepliesTrue` | an rmdir moves a hidden name; a crash, a new cache; a stat is told a link too many (rule 14) |
| `not_noted` | `RepliesTrue` | an unlink of one of two names, a crash, a new cache; a stat is told two (rule 5) |
| `note_dropped` | `RemovedIsGone` | a file loses its names in two directories; a kill, a new cache, one directory is listed, and another kill (rule 5) |
| `noted_once` | `RepliesTrue` | the same, but the new cache's first run is killed before it has listed the directory (rule 13) |
| `records_hidden` | `NoGhostName` | an unlink, a listing (rule 12) |
| `removes_unfit` | `UsersFilesStay` | a file whose name does not fit is taken for a leftover (rule 12) |
| `old_listing` | `UsersFilesStay` | a crash; the hidden name left behind is replaced by a copy of the file, through another mount; dcfs takes the copy for the leftover and removes it (rule 12) |
| `by_number` | `UsersFilesStay` | the same with a copy that has the inode number of the file that went (rule 12) |
| `leftover_counted` | `FileAttrsTrue` | the note of a replacement cannot be written, a crash, a new cache, a power loss, which ends its doubts; the count is read, and then the leftover is found (rule 12) |
| `leftover_unmarked` | `DirAttrsTrue` | an unlink, a kill, an empty cache that lists the directory and records its times; the hidden name goes, and a power loss brings the times of before back (rule 12) |
| `leftover_at_once` | `TimesStay` | a power loss leaves the hidden name of a file with another name; a program sets the directory's times, and a listing removes it (rule 12) |
| `leftover_stays` | `RmdirHonest` | an unlink, a power loss, a new cache, an rmdir (rule 14) |
| `leftover_kept` | `RemovedIsGone` | an unlink, a kill; the name stays (rule 5) |
| `not_doubted` | `FileAttrsTrue` | the same, with an empty cache that doubts nothing (rule 13) |

What dcfs gives up. The first five are one harm, a file that is gone for a
program that has it by an `O_PATH` descriptor alone, and five causes, each with
a switch of its own. russ ruled on the first by itself (2026-12-25, asked "Is
the full-disk case okay, documented in the README?": "Yes") and on the other
four together (2026-12-25, asked "Are all four okay with you?": "Yes"). The
list is closed: a sixth cause is a new question.

| `limitations/nfs_removal_*` | Violates | What happens |
|---|---|---|
| `full_disk` | `NoPlainLoss` | the server's disk is full, so that it refuses the hidden name, and the plain unlink takes the file |
| `quota` | `NoPlainLoss` | the same by the user's quota |
| `project_quota` | `NoPlainLoss` | the same where the directory hands its project down and the file is of another (`fs/ext4/namei.c:ext4_rename`, `EXDEV`), or is encrypted and its key not loaded |
| `replace_refused` | `NoPlainLoss` | no space or quota for the link before a rename over the file |
| `no_links` | `NoPlainLoss` | a rename over the file on a server's file system without hard links (row F3137) |
| `times_race` | `TimesStayRace` | a program sets the directory's times after a removal and before the remover's `unlink` has returned; the removal's time comes back. russ, 2026-12-25, asked "Is this tiny window on NFS okay?": "ok" |
| `cache_deleted` | `CountTrueAlways` | the note cannot be written, a crash cuts off a rename over a file, the cache is deleted, and the machine boots (until then it doubts, rule 13); until the directory is listed, the link count of the file, which had its name back, is one too high. On NFS the client's `.nfs` name and the count stay for ever (`NfsFactsTest.ARenameThatFailsAtTheServerStillSillyRenamedTheTarget` pins what it leaves), so this is no worse |
| `key_lost` | `ReplaceFinished` | dcfs is killed between the two requests of a rename over a file that it hid first, and the cache is deleted before the next start: neither file has the name (which `KeptUntilReplaced` says too), and the old one is an ordinary file named `.dcfs-removed-...` (russ, 2026-12-28: "We're accepting being the source-of-truth for some things with NFS already") |
| `move_refused` | `RmdirHonestAlways` | the server refuses to move a hidden name to the directory above, which it always does out of a btrfs subvolume, and into a directory that hands down a project which is not the file's: `ENOTEMPTY`, as on NFS, until the program ends |
| `mapped_other` | `RmdirHonestMapped` | a program has a file of two names mapped alone, opened by the one, which was removed since, and the file is replaced by the other: the client's own name stays, and an rmdir says `ENOTEMPTY`, until the mapping ends, which moves the directory's times once more (russ, 2026-12-26: "Yes, this limitation seems hard to avoid. I accept it. Document it") |
| `other_times` | `TimesStayOther` | a file loses its names in two directories while a program has it by the one: the times of the other move too when the program ends (russ, 2026-12-26: "Yes, this limitation seems hard to avoid. I accept it. Document it") |
| `parent_times` | `TimesStayParent` | an rmdir moved a hidden name to the directory above, whose times move once more when the program ends (russ, 2026-12-26: "Ok. This case seems strictly better.") |
| `killed_times` | `TimesStayKilled` | dcfs is killed and its dead mount stays, with a program or without; a removed file waits for the mount's end, for all that the next run knows, and then the directory's times move once more (russ, 2026-12-26: "that's fine") |
| `put_back_cut_off` | `MtimeStaysCutOff` | dcfs is killed after it has removed a hidden name, and before it has put the directory's modification time back; or the server refuses that, or does not say what became of a call. On NFS it moves at the last close |
| `replace_other_name` | `ReplaceAtomicAlways` | a file of two names is replaced by the one, by which dcfs has opened it since the kernel's last `FORGET`, and no program has it by that: for a moment, between two requests, other clients do not see the name. A power loss or a kill then leaves it missing until dcfs starts again. (russ, 2026-12-26: "assume no access outside of dcfs. In that case, the missing file is never visible") |
| `mapped_replace` | `ReplaceAtomicOther` | the same, but the program has closed the file and only maps it, and the name it had opened is gone: the client hides the file by a name of its own. No start mends what a power loss leaves, and if the server refuses the rename that follows, the name is gone and the old file goes with its last user. So too where the server refuses the hidden name or its note cannot be written (russ, 2026-12-26: "Yes, this limitation seems hard to avoid. I accept it. Document it") |
| `overtaken_times` | `TimesStay` | with more than `max_background` requests queued (65535; 12 without passthrough; row F3180), a program closes a removed file and sets the directory's times, and the `RELEASE` comes after (row F3139) |
| `overtaken_replace` | `ReplaceAtomicAlways` | with more than `max_background` requests queued (`fs/fuse/dev.c:flush_bg_queue`; as above) a rename is served before the `RELEASE` of an earlier close, and dcfs hides the file first, as if it were open: the same moment (row F3139) |

## The hidden names order model

`hidden_names_order.tla` is for the time when dcfs serves several requests at
once (rows F4184 and F4258). `nfs_removal.tla` has the rules by which a
removed file is kept by a hidden name on an NFS source, with one request at a
time. Here the requests that change such names overlap, and each call to the
server is a step: two `RENAME`s over open files, the last `RELEASE` of each old
file, an `RMDIR` that moves hidden names out of its directory, and a stat.

The rule is one order for the mount. A change of a hidden name holds it alone,
a stat shares it with other stats. A change takes it before it reads anything
that says which names there are (`HiddenFiles::unreturned_`, `NamesOf`), and
ends it once `HiddenFiles` has the server's answer. The last `RELEASE` of a
file reads that early: it removes hidden names only if the file has no name
left, which it knows from the `statx` that `Release` gives `EndFile`
(`released.stx_nlink`; a last writer's is made before `EndFile`). So the order
begins before that look, and if there is a name it lasts until the file counts
as closed. The name that a `RENAME` took may still be taken at the end, if it
could not be given back: a `RELEASE` that has the order next gives it back
first. A `RENAME` in another directory does not, and as the slot is full it
links its file to a hidden name in place of taking the name. A request that
holds the order stats with no order of its own, or it would wait for itself.

Left out are an `UNLINK`, whose steps are the first of a `RENAME`'s; the last
`FORGET`, which removes the hidden names of a file that was closed before; the
doubts after a call that the server refused; and the directory times that a
stat may put back (`SettleStat`). The last two change `HiddenFiles` or the
server within a stat, which shares the order: the model says nothing of that.

| Property | Claim |
|---|---|
| `NewKept` | the file that a `RENAME` moves always has its old name or its new one |
| `OpenKept` | a file that a program has open is on the server |
| `TrueAnswers` | a `RENAME` is answered what became of it |
| `NameThere` | with no request under way, a replaced name leads to a file, or is known to be taken from one that is there |
| `NamesKnown` | with no request under way, dcfs knows just the hidden names that there are |
| `NoneLeft` | and a file whose last `RELEASE` was served has none |
| `StatTrue`, `HolderStatTrue` | a stat counts the names that programs could see at some time while it ran; so does one of the order's holder |

`MC_hidden_names_order.cfg` has all of these, with every request at once:
322,890 states. `MC_hidden_names_order_today.cfg` has one request at a time
and no order, as the code of today: 141,590 states, and nothing is
violated. The witnesses `MC_hidden_names_order_reach_*.cfg` show a name left
taken that another request gives back, a hidden name that is moved and then
removed, and a file that was linked to a hidden name and is not replaced.

| Variant | Bug | Expected | The counterexample |
|---|---|---|---|
| `known_bugs/hidden_names_order_taken_undone` | no order | `NewKept` | a `RENAME` has taken the old file's name; another change (a `RELEASE` elsewhere does) sees that it is taken and that nothing is there; the server does the `RENAME`; the other renames the old file back, over the new one, which is lost |
| `known_bugs/hidden_names_order_name_stranded` | no order, and no `RENAME`s | `NamesKnown` | an `RMDIR` is about to move a hidden name, and a `RELEASE` removes it; the move finds no such name, which dcfs takes for a move that was done |
| `known_bugs/hidden_names_order_after_reading` | the order begins after the hidden names are read, and no `RENAME`s | `NoneLeft` | a `RELEASE` reads the file's hidden name, an `RMDIR` moves it, and the `RELEASE` removes the old name alone |
| `known_bugs/hidden_names_order_after_look` | the order begins after the last `RELEASE` has looked for a name | `NoneLeft` | the file has its name, so the `RELEASE` is to remove no hidden one; a `RENAME` hides the file, finds it open and leaves the hidden name to the `RELEASE` |
| `known_bugs/hidden_names_order_not_settled` | who is next does not give back a name that is taken | `NameThere` | a `RENAME` is refused and cannot give the name back; the old file is closed, and its `RELEASE` removes the hidden name, the only one it has |
| `known_bugs/hidden_names_order_stat_outside` | a stat holds no order | `StatTrue` | a stat reads a file's link count; a `RENAME` is about to hide the file, and has noted the hidden name; the stat takes that off, and shows a link too few |

## The late requests model

`late_requests.tla` (row F3155) covers what dcfs records, and lets the kernel
keep, over an NFS source whose server has yet to do a request of a killed run.
The rules are at the head of the module. It has a directory, a file and one
that a create makes, whose name the file may be moved onto; for each a number
stands for all there is to know of it, and goes up with each change.

| Property | Claim |
|---|---|
| `RowsTrue` | while dcfs runs, what its cache has of an object is what the server has |
| `KernelTrue` | so is what the kernel keeps |

`MC_late_requests.cfg` has three changes and four starts, each after a clean
stop or a kill, with a boot between or none, and with the cache as it was or an
empty one that the start makes in its place, which has the notes. (That somebody
deletes the cache is a limitation.) It has 182,083 states and takes a few
seconds.

Not in the model: how long the kernel keeps names. A rename takes a name's
timeout with it (`FuseHandlesTest.ARenamedNameKeepsItsTimeout`), so while
anything is noted no name has one
(`LateRequestTest.NoNameThatMayMoveThereIsKept`). Nor the requests of the NFS
client's own, the `REMOVE` of a `.nfs` name: [The NFS removal
model](#the-nfs-removal-model) has it.

| Variant | Bug | Expected | The counterexample |
|---|---|---|---|
| `known_bugs/late_requests_not_noted` | a start notes nothing, as until F3155 | `RowsTrue` | a rename is killed, the next run records the directory, and the server does the rename |
| `known_bugs/late_requests_unmarked` | dcfs gives a directory its time back without the mark of a change (rule 1) | `RowsTrue` | it is killed in that |
| `known_bugs/late_requests_read_recorded` | what is read of a noted object is recorded (rule 3) | `RowsTrue` | the request is done after the read |
| `known_bugs/late_requests_change_recorded` | what this run's own change did to one is recorded (rule 3) | `RowsTrue` | the request is done after that change |
| `known_bugs/late_requests_kernel_keeps` | the kernel keeps it (rule 3) | `KernelTrue` | the request is done after the answer |
| `known_bugs/late_requests_found_recorded` | what is found in a noted directory is recorded (rule 4) | `RowsTrue` | a create is killed in its second request, which is done once the file was found |
| `known_bugs/late_requests_put_recorded` | what a run itself makes there is recorded (rule 4) | `RowsTrue` | a create is killed; the next run makes a file of its own with that name, which the request then changes |
| `known_bugs/late_requests_moved_recorded` | what a run moves there is recorded (rule 4) | `RowsTrue` | a create is killed; the next run moves a file onto that name, which the request then changes |
| `known_bugs/late_requests_notes_in_cache` | the notes go when a start makes an empty cache (rule 5) | `RowsTrue` | a kill, a start, a clean stop, a new cache |
| `known_bugs/late_requests_marks_dropped` | a start that makes an empty cache in the place of another does not note what the killed run was changing (rule 5) | `RowsTrue` | a kill, and a start that makes an empty cache |
| `known_bugs/late_requests_one_run` | a note lasts for one run (rule 6) | `RowsTrue` | the run after the next records the directory |

| Limitation | Violates | What happens |
|---|---|---|
| `limitations/late_requests_cache_deleted` | `RowsTrue` | the cache is deleted after a kill, before the machine boots: what the run was changing is not known (russ, 2026-12-28: "We're accepting being the source-of-truth for some things with NFS already") |
| `limitations/late_requests_other_client` | `RowsTrue` | the machine has another hostname after the boot: the server takes it for another client and does not wait for the old one's requests |

## The listing model

`listing.tla` (row F3068) covers one directory whose names are recorded a
part at a time, while a reader goes from offset to offset and names are made,
removed and renamed. A fill may end after any part, as each request's does (row
F3120: one getdents64, and at most 16 probes); each unknown name is probed when
somebody needs it.

An offset is the number of a row (SQLite's rowid), and a new row's number is
the highest there is plus one. `dcfs.tla` has no numbers: there a listing is a
set. Its part of the rule is `FillMayEnd` (`MC_fill_ends.cfg`): what the rows
and the replies say, with overlapping requests, their guards and a crash
between two parts. Here is what the numbers must keep.

The rules:

1. **A listing stops at the first unknown row.** The name behind it may be
   there, and the reader does not come back below its offset; it may be gone,
   so it is not given either. A *listed* row, which a reading of the names left,
   says that the name is there and not what it is: a reader that is given the
   names alone (a plain `READDIR`) gets it as it is, and one that is given the
   attributes too (`Plus`) stops at it as at an unknown one.
   (`ListingPartsTest.AnInterruptedListingStopsAtTheFirstUnknownName`.)
2. **It ends only when the listing is complete.** An empty reply says that
   there is no more.
   (`ListingPartsTest.AListingInterruptedAtEachRequestGivesEveryNameOnce`.)
3. **A row keeps its number for as long as a name may be behind it.** Written
   again it has the one it had, or a reader would get the name twice. What is
   forgotten becomes unknown and is not deleted: the highest number, once
   deleted, is given again, and a reader that is past it misses the name.
   (`MetadataCacheTest.AReaderMissesNoNameAfterNegativeOnesAreForgotten`, and
   for what a start after a crash forgets
   `MetadataCacheTest.AReaderGetsEachNameOnceOverARecovery`.)
4. **A population that has read the names records something, however it
   ends.** So each request brings the listing on, and a program that is
   interrupted at every one comes to the end. One that has probed no name has
   recorded that they are there. (`ProbesOfARequestTest.KeepsWhatItProbed`.)

   One that ends amid the reading of the names (`ReadingWaits`) does not know
   them all, so the directory stays incomplete. It leaves the place it read to,
   in the memory of the daemon, and the next goes on from there
   (`ReadingInPartsTest.EachRequestGoesOnWithIt`). Each request reads at least
   one part first. A change of names meanwhile leaves the place: an open
   directory gives a name that does not change exactly once
   (`kernel_facts_listing_test.cc`), and the row that a change wrote is not
   pruned at the end: the code probes each changed name again then.
   (`ReadingInPartsTest.AChangeOfNamesLeavesIt`.) So a reading is told of each
   change, also while a request uses it.
   (`ReadingInPartsTest.ANameMadeWhileARequestReadsIsThere`.) The place may be
   lost all the same (`ReadingLost`), for the memory it takes; the next
   population then begins again.
5. **After a read that fails, no inode is read for the reader** (F3126). A
   probe that fails ends its request's fill. For the reader
   the directory's names are then read alone, once: getdents64 reads no inode,
   so on a disk with an error it lists them all. Each has a row, an unknown one
   if it had none, and the reader is given the names of that reading, known or
   not. Rule 1 is for a reader for which no read has failed. A known row whose
   name is not in that reading is not given: a power loss took the name, and
   the start after it could not read the directory (`Lose`).
   (`ListingPartsTest.AnOpenDirectoryMeetsOneFailure`,
   `ListingPartsTest.AGoneNameIsNotListedAfterAFailure`.)
6. **If that reading fails too, the reader gets its names and then the error**,
   never an end that says there is no more.
   (`ListingPartsTest.TheNamesBeforeAnErrorAreGivenAndThenTheError`.)
7. **The reader does not pass a name that such a reading lacks** (F3253).
   nfsd opens the directory for each part of an NFS client's listing, and rule
   6's error is kept with the open directory. If the disk works again before the
   next part, nobody has that error any more. So a row after the reader's offset
   that the reading lacks, with a name of the reading behind it, gets a new
   number, the highest: the reader comes to it, and gets the name or, if the
   disk fails again, the error. Rule 3 holds for this reader, which was given
   none of them; another one at that time may get a name twice. No other row is
   written, so a disk that goes on failing costs no more writes.
   (`ListingPartsTest.APartOnAFailingDiskHidesNoNameFromTheNextOpen`,
   `ListingPartsTest.AFailingDiskMovesNoRowThatIsNotPassedOver`.)

   `listing_reopen.tla` is `listing.tla` with a reader that opens the directory
   again between two parts (`OpenedAgain`). It claims the invariants below and
   not that the reader comes to its end: it may open again and again with no
   reply between, which nfsd does not.

8. **A whole listing ends every other reading of the directory** (F4161).
   Two requests at once have a reading each, and both are told of each change
   (`listing_two.tla`, which claims the invariants and not that the reader comes
   to its end). (`ReadingInPartsTest.AWholeListingEndsTheReadingOfAnother`.)
9. **A request looks for unknown rows from its offset each time**, and goes past
   those alone whose names it found gone itself. A reading that another request
   begins after the directory was found changed makes each known row unknown,
   also one that this request has just probed (`TwoStart`).
   (`ReadingInPartsTest.AReadingBegunMeanwhileHidesNoNameFromAListing`; the
   proof `list_two_read_anew_meanwhile` of tools/parser_proof.)

What it claims:

| Property | Says |
|---|---|
| `GivenOnce`, `GivenByTheEnd` | a name that is there from the reader's start to its end is given exactly once |
| `NoneThatNeverWas` | a name that was there at no time in between is not given: one removed before the start, say; nor is one that a power loss took, once the directory was read for the reader alone |
| `RowsTrue` | a known row's name is there, or a power loss took it; an absent one's is not, nor, with the listing complete, one with no row |
| `ReadingEnds` | the reader comes to its end, or to the error of rule 6, however many fills end early or fail, if from some time on no place is lost while it waits (`ReadingsAreKept`, an assumption) |

A name renamed meanwhile may be given under both its names or under neither,
as natively.

What the models leave out of listed names (F3120):

- In the code a reading makes an unknown row a listed one. In `listing.tla` it
  stays unknown, so the reader stops at it where the code would give it.
- In the code a name that may be hidden by dcfs, or be the client's own, stays
  unknown when a reading meets it (`RowOf` in dcfs/listing_part.h). Both models
  list it.
- No configuration has a reader of the names alone whose reads fail.

A change of the directory drops a population under way (`CanFill`;
`ProbesOfARequestTest.IsDroppedIfTheDirectoryChanged`). For these
properties it need not: a change writes its name's row first, so a listed name
with no row is still as it was. The model has both. While the names are
still being read, a change never drops it: a program that changes the
directory at each turn would keep the reader from its end.

Distinct states and TLC's time on a remote executor (2026-12-28):

| Configuration | Checks | States | Time |
|---|---|---|---|
| `MC_listing.cfg` | every property; three names, two changes, one forgetting or recovery; no read fails | 1,222,540 | 214 s |
| `MC_listing_plain.cfg` | the same for a reader that is given the names alone | 991,555 | 156 s |
| `MC_listing_reads_fail.cfg` | `MC_listing.cfg`'s with reads that fail, one change, and one forgetting, recovery or name lost | 5,441,745 | 977 s |
| `MC_listing_reopen.cfg` | the invariants with reads that fail and a reader that opens the directory again; three names, one forgetting, recovery or name lost | 1,973,739 | 85 s |
| `MC_listing_reopen_change.cfg` | the same with two names and one change | 314,560 | 10 s |
| `MC_listing_two.cfg` | the invariants with two requests that list at once; two names, two changes, one forgetting or recovery (2027-01-01) | 500,684 | 16 s |

The witnesses, `MC_listing_reach_*.cfg` (and of `listing_two.tla`
`MC_listing_two_reach_both.cfg`: two requests, each amid the names, and
`MC_listing_two_reach_past.cfg`: a name from behind one that was found gone and
could not be recorded): a reader amid a directory whose
population ended early (`fill_ended`), one that is given a name no probe has
reached after a read that failed (`unprobed_given`), and one that gets a renamed
file under both its names (`renamed_twice`).

| `known_bugs/listing_*` | Violates | The counterexample |
|---|---|---|
| `passes_unknown` | `GivenByTheEnd` | the reader goes past an unknown row, whose name turns out to be there (rule 1) |
| `ends_early` | `GivenByTheEnd` | it gets its end from a directory with names not recorded (rule 2) |
| `forget_deletes` | `GivenByTheEnd` | the code before F3068: the absent rows are deleted, and the highest number goes to a name that the reader, past it, misses (rule 3) |
| `recover_deletes` | `GivenOnce` | the code before F3123: a start after a crash deletes the rows of a changed directory, and an NFS client's reader gets a name again under its new number (rule 3) |
| `prunes_unlisted` | `RowsTrue` | the row of a name made since the names were read is deleted with the listing complete |
| `in_use_misses` | `RowsTrue` | the code before F4161: a name is made while a request goes on with a reading, which is not told of it, and the next request deletes its row with the listing complete (rule 4) |
| `asked_is_known` | `GivenByTheEnd` | the code before, in `listing_two.tla`: another request's reading makes a name unknown that this one has probed, and this one, which looks only behind its last probe, gives the next name (rule 9) |
| `others_go_on` | `RowsTrue` | in `listing_two.tla`: a name is read and removed, another request's whole listing deletes its absent row, and the first request records the name as listed (rule 8) |
| `renumbers` | `GivenOnce` | a row written again gets a new number, as `INSERT OR REPLACE` gives one, and the reader gets its name again (rule 3) |
| `gives_unknown` | `NoneThatNeverWas` | a name removed before the reader's start is given, its row unknown (rule 1) |
| `drops_all` | `ReadingEnds` | the code before F3068: what a population that ended early had probed is dropped, and the next starts from nothing (rule 4) |
| `ends_at_once` | `ReadingEnds` | a population ends before its first probe, at each request (rule 4) |
| `loses_place` | `ReadingEnds` | the code before row F3120: a reading of the names that ended before the last begins again, at each request (rule 4) |
| `reads_none` | `ReadingEnds` | a request ends before it has read a part, each time (rule 4) |
| `part_is_whole` | `RowsTrue` | the listing is complete with names not read, and a name with no row is there (rule 4) |
| `cut_is_end` | `GivenByTheEnd` | the reading of the names fails, the reader gets those before the error, and then the end (rule 6) |
| `probes_on` | `ReadingEnds` | a reader whose probe failed waits for the next one: on a disk that fails each it gets no name and no end (rule 5) |
| `alone_gives_known` | `NoneThatNeverWas` | a name that a power loss took is given from its row after the directory was read without it (rule 5) |
| `passed_over_stay` | `GivenByTheEnd` | the code before F3253, in `listing_reopen.tla`: a failed reading leaves a name out, the reader goes past its row, opens the directory again and gets the end (rule 7) |

| `limitations/listing_*` | Violates | The counterexample |
|---|---|---|
| `reading_dropped` | `ReaderEnds`, which is `ReadingEnds` without the assumption | each request ends amid the reading of the names, and its place is lost each time before the next |

Not covered: a name that one open directory's reader was to get after a failed
reading, which is removed, pruned by another's whole listing and made again
before that reader's next reply. Its new row is the highest; given it, the
reader passes the names that the reading lacks, and if it then opens the
directory again (rule 7) it never gets them. It takes two changes of one name
and a listing amid one request of nfsd, on a disk that failed and works again.

Not covered either: a killed run's late request (row F3155), which changes D's
names itself. dcfs writes no row for that, where the model's changes of names
always write one.

Not covered either: a power loss that takes the last commits, and with them the
numbers given in them, which an NFS client's reader may have got.

## The proofs by induction

TLC checks a model at the bounds its configuration names. Two small models are
also proved at every value of their constants, by Apalache, which gives the
steps to a solver (Z3) as a formula and visits no state (russ, 2026-12-28,
chose "Make them tests" on the decision card that asked "Keep the two Apalache
proofs as tests that every change must pass?";
`docs/plan/notes/apalache-trial-2026-12-28.md`).

| Module | Proves | For |
|---|---|---|
| `FullCacheInd.tla` | `RowTrue`, `NoNeedlessForget`, `UnrecordedHasNoMark` of `full_cache.tla` | any number of reads, crashes and fills, and both start versions |
| `WritebackClockInd.tla` | `NeverWakes`, `NotSooner` of `writeback_clock.tla` | any setting of the clocks with the wait at least the expiry and a flusher's period, longer than the commit interval and shorter than the spin-down; one expiry, which does not change; at most four changes with a row at once |

`Ind` is the invariant with the facts that make it inductive. Each proof is
two tests: `induction_start` (`Init` has `Ind`) and `induction_step` (from any
state with `Ind`, reachable or not, each step leads to one with `Ind`).
`induction_step_fails` shows that the step can fail: with a known bug
(`CBug`), and without the condition on the commit interval (`CNoCommit`).

When a change of the model breaks the step, either the model has a new bug,
which TLC then finds too if its bounds reach it, or `Ind` needs another fact.
Apalache's counterexample says which: a state with `Ind` and a step out of it.
If that state cannot be reached, add to `Ind` what rules it out. To see one:

```sh
tools/bazel build //formal:full_cache_induction_step_test
OB="$(tools/bazel info output_base)/external"
JAVA="$OB/rules_java++toolchains+remotejdk21_linux/bin/java"
JAR="$OB/+http_archive+apalache/lib/apalache.jar"
mkdir -p /tmp/apalache && cp formal/*.tla /tmp/apalache && cd /tmp/apalache
"$JAVA" -jar "$JAR" check --cinit=CInit --init=IndInit --inv=Ind --length=1 \
  FullCacheInd.tla    # it names the file violation1.tla
```

The two models carry Apalache's types in comments. A new constant, variable or
operator with a record for an argument needs its own (`\* @type: Int;`).

`Ind` has to imply all that `IndInit` assumes. The step starts only from states
that `IndInit` allows, so what `Ind` leaves out of it could hide a state that
the model reaches: a new value of `pc` that is missing from `Pcs` would never be
started from. The clock's limit of four changes with a row is the one exception.

## The full cache model

`full_cache.tla` (row F3122) covers an open for reading while the cache's
disk is full. The kernel reads an open file with no request to dcfs, and the
backing moves its access time, so an open first records that the file's
attributes are not known. When that cannot be written the open is answered all
the same (`FileHolds::HoldForReading`; docs/design.md, "An open for reading
that cannot be recorded").

It is a module of its own: one file, its row, and the mark below, whose steps
would multiply with everything `dcfs.tla` has. The row's own protocol is
`dcfs_atime.tla`'s in its least form.

The rules:

1. In the run dcfs remembers the file and answers for its attributes from the
   backing, whatever the row says, until a record of it succeeds. That record
   makes the row unknown too, and so does a last release that could not read
   the file.
2. Beside the database is a file, the mark, made while there was space. Before
   the first such open is answered it is removed, and the removal is made
   durable. That needs no free block (`kernel_facts_full_disk_unlink_test.cc`
   pins it on ext4, xfs and btrfs, a power cut included). A mark that is gone
   already may be gone in memory only, after a crash between the two: the
   directory is synced then too, until this run has done it once.
3. A start that finds no mark takes no row for known. While a dead mount of an
   earlier run may still have readers, it keeps every file so.
4. Such a start owes a sync of the backing before it records anything, and
   again when the last dead reader has gone: the reads that nobody recorded
   may have moved access times that are not on the disk, and a power loss
   would leave the cache ahead of it.
5. The mark is made again once every hold has its row durably and no dead
   reader is left. A crash between the two leaves no mark: the next start
   forgets rows that were right, which costs reads and nothing else.
6. A cache of a version that had no mark gets one, durably, before the commit
   that says its schema has one. A start judges only such a cache by the
   mark's absence. A new cache is made in the same order.
7. Once two requests overlap (row F4256), one at a time has the mark: who makes
   it, from before the look for holds without a row until the mark is durable;
   an open that cannot be recorded, from before the mark is removed until dcfs
   remembers the file. Today one request is served whole, which is the same.
   Who has this order of the mark may wait for the database's write lock, so
   who has that lock may not ask for the order.

| Property | Says |
|---|---|
| `RowTrue` | attributes answered from a row are the backing's, but for what today's protocol already gives up (`limitations/atime_power_loss_while_open`): a power loss that takes the record an open made. One made later than its open is not excused |
| `UnrecordedHasNoMark` | while an open is not recorded, no mark is on the disk |
| `NoNeedlessForget` | a start forgets every row only after such a spell |
| `SpellEnds` | once the disk has space for good, the mark is there again for good |

Distinct states and TLC's time on a remote executor (3 workers, 2026-12-26):

| Configuration | Checks | States | Time |
|---|---|---|---|
| `MC_full_cache.cfg` | the first three properties: three reads, three crashes or power losses, two spells | 3,049,425 | 25 s |
| `MC_full_cache_upgrade.cfg` | the same, from a cache that had no mark | 3,049,535 | 18 s |
| `MC_full_cache_liveness.cfg` | `SpellEnds`: two reads, two crashes, one spell | 261,649 | 5 s |

The witnesses, `MC_full_cache_reach_*.cfg`: a read through an open that was
not recorded, a start with no mark while a dead reader lives, and a mark made
again. Each known bug leaves out one rule:

| `known_bugs/full_cache_*` | Violates | Rule |
|---|---|---|
| `retry_keeps_row` | `RowTrue` | 1: the late record leaves the row known |
| `no_mark` | `RowTrue` | 2 |
| `mark_not_synced` | `RowTrue` | 2: the removal is not durable |
| `row_trusted` | `RowTrue` | 3 |
| `dead_reader_ignored` | `RowTrue` | 3: the dead mount's readers |
| `no_sync_owed` | `RowTrue` | 4 |
| `mark_early` | `RowTrue` | 5: a hold is not recorded |
| `record_not_synced` | `RowTrue` | 5: the records are not durable |
| `mark_with_dead_reader` | `RowTrue` | 5: the dead mount's readers |
| `version_first` | `NoNeedlessForget` | 6 |
| `two_at_once` | `RowTrue` | 7: nothing keeps them apart. The maker finds every hold recorded; an open removes the mark and is answered; the maker makes it |
| `look_again` | `RowTrue` | 7: the open is remembered before it removes the mark, and the maker looks once more right before its call. An open that comes during that call finds no mark, syncs, and is answered; then the call makes the mark |

Rule 7 is in a module of its own, `full_cache_two.tla`, which extends this one:
there the making of the mark is a request with steps, and the opens, releases,
stats and sync points run between them. `MC_full_cache_two.cfg` checks the
first three properties with two reads, two crashes or power losses and two
spells: 863,770 states, 10 s. The witness `MC_full_cache_two_reach.cfg` shows
that an open of a recorded file still comes between two of the maker's steps.

## The gone rows model

`gone_rows.tla` (row F3078) covers `inodes.nlink`, the link count that dcfs
has recorded of a file. A removal's phase 3 deletes the row of a file with no
link left, and every start deletes the rows that say 0 links and have no name
(`ForgetUnnamedRows`: a file unlinked while open, an unnamed `O_TMPFILE`).
With a live file's row its dirty mark would go, and its next row would be a
clean one of a change that the disk may not have. Three rules:

1. **A `LINK` raises the count in its phase 1.** Only what reads the file
   lowers it again. The row of an `O_TMPFILE` file says 0, so a crash between
   its first link and phase 3 would leave a live file to the start's sweep.
2. **A removal that cannot read the file takes one off the count**, and at 0
   the row goes. Nothing else would delete it: a sync point that commits
   everything at once clears its mark and asks no handle, and a start probes
   only the rows that have one. On an NFS backing every removed file is
   read so (`BackingFilesystem::removal_renames_held_files`).
3. **A delete that the database refused is tried again** at the next removal
   and at the stop.

Some rows still outlive their file ("What stays", below).
`fsck.dcfs --with-source -y`, run while dcfs does not, deletes them (row F3220,
`dcfs/fsck_source.cc`). By four rules no row of a file that exists goes:

4. **It has read all of SOURCE with no error**, and no name led to the file.
5. **SOURCE is a whole file system** (or btrfs subvolume), so that the file has
   no link outside. The recorded count cannot stand in for that: by rule 2 it
   may say 1 where the one link left is outside.
6. **The file's handle, opened after the walk, says `ESTALE`.** Alone that is
   not enough, as a file says it too that the disk cannot read.
7. **The backing is synced before the delete**, or a power loss could bring the
   file back without its row.

Where another object has the file's inode number now, the file is gone, and
rules 4 to 6 are not needed. Rule 7 is.

The model has one file and two directories with a place for one name each. The
start is any of their states, with nothing cached. A power loss leaves the
backing in any state since the last sync point, and the database in any since
its last durable commit; the next start is then on another boot, and takes no
recorded 0 for true (`DoubtUnlinkedRows`). A recovering start's probe of a dirty row by its
handle finds the file, or `ESTALE`, which decides nothing: no row goes by it.

| Action | The code |
|---|---|
| `Resolve` | a look-up |
| `Tmpfile` | an `O_TMPFILE` file: a row with no name and no link |
| `Link`, `Remove` | a mutation's phase 1 and its syscall, which may not happen |
| `Phase3` | the file read, or not, or the transaction failed; the delete refused, or not |
| `Sync` | a sync point |
| `Stop`, `Crash`, `PowerLoss` | the ends of a run |
| `StartTrusting`, `StartRecovering` | `StartRun`, with its sweep |
| `Check` | `fsck.dcfs --with-source -y` (`FindGoneRows`, `MakeDurable`, `MakeUnknown`) |

| Property | Says |
|---|---|
| `NoLiveRowGoes` | no live file's row goes by its count, or by the check |
| `CountIsABound` | the recorded count of a file with a known name is never below its links |
| `RemovedRowsGo` | (liveness, no crash) a removed file's row goes at the latest at the next stop, unless its count is above its links (a `LINK` that failed, and no read of the file since) |

**What stays** until the check runs: the row of a file whose count was above its
links, or whose removal a crash cut short: its handle says `ESTALE`, as a live
file's does that the disk cannot read (`docs/design.md`, "Matching a row to a
backing object").

| Configuration | Test (tier) | Checks | States |
|---|---|---|---|
| `MC_gone_rows.cfg` | `gone_rows_test` (default) | four mutations, crashes and power losses; every invariant | 386,437 |
| `MC_gone_rows_orderly.cfg` | `gone_rows_orderly_test` (default) | four mutations, no crash; every invariant and `RemovedRowsGo` | 12,013 |
| `MC_gone_rows_reach_check.cfg` | `gone_rows_reach_check_test` (default) | one mutation: the check deletes a row (`CheckDeletesUnreached` is violated) | |

| Variant | Bug | Expected | The counterexample |
|---|---|---|---|
| `known_bugs/gone_rows_check_asks_no_handle` | rule 6 left out (`BugCheckAsksNoHandle`) | `NoLiveRowGoes` | another program moves f while the check walks SOURCE, so no name leads to it; the check deletes its row |
| `known_bugs/gone_rows_check_no_sync` | rule 7 left out (`BugCheckNoSync`) | `NoLiveRowGoes` | f's only link is removed; crash; the check deletes f's row, which a power loss keeps, and undoes the removal |
| `known_bugs/gone_rows_check_passes_errors` | rule 4 left out (`BugCheckPassesErrors`) | `NoLiveRowGoes` | the disk cannot read f: its name leads the check to no object, and its handle says `ESTALE` |
| `known_bugs/gone_rows_check_trusts_count` | rule 5 left out: a recorded count of at most 1 is taken for no link outside SOURCE (`BugCheckTrustsCount`) | `NoLiveRowGoes` | f has a link outside SOURCE; its link in SOURCE is removed, and phase 3 cannot read f and takes one off the count; the check cannot read f either, whose handle says `ESTALE` |
| `known_bugs/gone_rows_count_outlives_boot` | a recorded 0 deletes the row on another boot too, as until F3078 (`BugCountOutlivesBoot`) | `NoLiveRowGoes` | f's only link is removed, which the database keeps and the power loss undoes on the backing; the next start deletes f's row |
| `known_bugs/gone_rows_link_not_counted` | rule 1 left out (`BugLinkNotCounted`) | `NoLiveRowGoes` | f, an `O_TMPFILE` file, is linked at a; crash before phase 3; its count still says 0, and the start's sweep takes its row, though a names it |
| `known_bugs/gone_rows_no_count_off` | rule 2 left out (`BugNoCountOff`) | `RemovedRowsGo` | f's only link is removed and phase 3 cannot read it (`EMFILE`); a sync point clears its dirty row; no stop or start finds the row |
| `known_bugs/gone_rows_no_retry` | rule 3 left out (`BugNoRetry`) | `RemovedRowsGo` | f's last link is removed and the database refuses the delete; a sync point clears its dirty row; no stop or start finds the row |

## The names below model

`names_below.tla` (row F3078) covers `mountpoints`: below such a name
programs change the backing natively, and no request tells dcfs. No path leads
there through dcfs, but an NFS client's handle does, and so does another link
of a file.

An object is **known to be outside** once a read of it has shown so: of a
directory, that its `..` leads to the root past the set names; of a file, that
the cache has as many names of it as it has links, for a name is recorded only
in a directory that is known to be outside. It stays known, whatever names the
cache loses, until dcfs links or renames the file into or out of a directory
that is not, or until rule B. In the database it is one column: `inodes.nlink`
is `NULL` if the object is not known to be outside. Three rules:

- **A.** While names are set, a row has facts only if its object is known to be
  outside, and a name, present or absent, or a listing, is served only if its
  directory is. Anything else is read from the backing at each request, and the
  kernel gets it with a timeout of 0. A name is recorded only if its directory
  is known to be outside, for which the backing is asked (`..`) first where it
  is not. The kernel gets every file's name with a timeout of 0, wherever it
  is: a `RENAME` has no reply that could end the old one, so the name would
  take it along to a place below. Directories keep theirs.
- **B.** A start with a name that the last had not looks at the names that the
  cache has. A row that they do not show to be outside the last names and the
  new is not known to be so any more: it loses its facts, and a directory the
  names in it, in a durable transaction before anything is read. No row goes,
  so handles stay valid, and no mark. A start that recovers marked objects does
  so too, if either had names, and goes by none of these objects' own names: a
  power loss may have undone the move that took one outside, with all that is
  in it. (An object with no mark is where its name says, though the directory
  that has the name is marked: a move marks what it moves.)
- **C.** While names are set, the record that first shows an object to be
  outside comes with a dirty mark, in one transaction: what it says may be a
  native change of a moment ago, and a power loss may bring back the state
  before. The same until the next boot after a name was taken out. An object
  that dcfs itself makes outside is known to be there, and marked by its
  creation.

Later records need no mark, because nobody but dcfs brings what is outside
below a name. A native `link` or `rename` cannot where the name is a mount of
its own or a btrfs subvolume: the kernel answers `EXDEV`, through
`/proc/self/fd` and with `AT_EMPTY_PATH` too, as it compares the mounts of the
two paths, and a descriptor's is the one that it was opened through. Where it is
a plain directory, or by the source's own path, it can, but it changes the
file's number of links and the outer directory, which are outside: a change of
the backing behind dcfs, which its contract rules out.
A client with a handle may also move things across a set name through dcfs:

- A `LINK` of a file, and its `RENAME`, go through, both ways. Native programs
  see a new name below before dcfs's reply is out, so what is known of the file
  goes before the call: phase 1 takes its number of links from the row, durably,
  and then the kernel is told to drop its attributes and ACLs. The reply, and
  each later one, has a timeout of 0. An exchange does this for both files.
- Such a move records nothing of what the call was meant to do. Phase 1 has made
  the names and the file unknown, and directly after the call dcfs looks up the
  name or names outside, as the next request would (`LookupF`): it records what
  is there, while the disk is awake, and the directory's listing stays whole. If
  that look-up fails they stay unknown. Phase 3 could not tell what it moved, as
  a native program may have put another object in the file's place just before
  the call, or have written to the file by its new name and removed that before
  the record. A `LINK`'s source is a descriptor, so the file is the one that was
  asked for.
- A `RENAME` that takes a directory across gets `EXDEV`, as between two mounts,
  and so does an exchange with a directory on either side: it would move all
  that is in the directory, and dcfs would have to find those rows first.
  (If a native program puts a directory in a file's place just before the call,
  it does come out. No name in it was recorded while it was below, and what is
  read of it and of all below it comes with a mark, by rule C.) Whether a
  rename crosses is decided by what is known of each parent, and where that is
  not that it is outside by the backing's `..`: dcfs never refuses because it
  does not know.

A native `mv` of a directory that is outside is against the contract of
dcfs, so the cached way is right (`SidesTrue`).

**A cache that is deleted** knows no last names. Before it records anything it
syncs the backing once (`SyncIfOwed`, `dcfs/backing.cc`), so that a native
change of a moment ago cannot be undone any more, and needs no mark. That sync
does not hear for certain of a write that has failed, if another program was
told of it: the limitation below, and on a filesystem that dcfs knows no better
sync for, also of one that failed before dcfs ran.

A name that is a btrfs subvolume needs none of the rules: a link does not cross
it, and dcfs has no row below it. It is not in the database's list of names.

The model has two names, one directory below the first (which may be moved away
while its name is not set) and one file with a place for a link outside and one
or two below. A power loss leaves the backing in any state since the last sync
point, and the database in any since its last durable commit.

**The level of a mark** (`dirty.needs`) is a constant. 1 is too low for a
file: a commit of btrfs or ext4 leaves its data unwritten. With 2 (btrfs, xfs,
and ext4 with a journal) a sync point clears the mark once its `fsync`
succeeds; 3 (elsewhere) stays until a reboot. Anything but a regular file has
no data, and its mark is 1 there: a symlink cannot be opened to sync it, and a
FIFO has no `fsync`. That 2 is enough rests on those three filesystems stopping
at a failed write of metadata; where one goes on, a change of a link or a
directory can be lost with nobody told (`Untold`).

**An update from v0.3.0** (`UpdateInit`, row F3228) finds a cache with no
record of the names that the last run had. Its first start syncs the backing,
so that no power loss undoes what was changed below them. A source that is
read-only cannot be synced, and after a disk error it may have changes in
memory alone: that start does as if a name had been taken out, so that what it
reads again gets a mark until the machine reboots.

| Action | The code |
|---|---|
| `LookupF`, `LookupS`, `ByHandle` | requests that read what the row does not know |
| `Write`, `Remove`, `MoveOut` | changes through dcfs |
| `Begin`, `Call`, `Record` | a `LINK` or a file's `RENAME` with names set: phase 1 with the drop of the kernel's attributes, the call, and phase 3 if the move does not cross |
| `RaceOut` | a `RENAME` of a file, in whose place a native program has just put a directory |
| `LoseName` | a removal that was cut short |
| `Sync` | a sync point |
| `NativeStep` | a change below the names, by another program |
| `Configure` | the administrator changes the option |
| `DeleteCache` | the administrator deletes the cache |
| `Stop`, `Crash`, `PowerLoss`, `Start` | the ends of a run, and a start |

| Property | Says |
|---|---|
| `ServedIsTrue` | what a running dcfs has recorded of an object is what the backing has |
| `ServedNamesTrue` | a name that dcfs serves with no look at the backing is there |
| `KeptNamesTrue` | with names set, a name that the kernel has with no timeout is there |
| `OnlyOutsideRecorded` | with names set, nothing is recorded, known to be outside, or kept by the kernel with no timeout, that can change unseen |
| `SidesTrue` | the cached way from a directory to the root is on the same side of the set names as the directory |

**Not covered**: a program that has a file open by its name below, or mapped,
once the file's last link below is gone or the name is taken out. It may write
to the file. It may also link it below again through `/proc/self/fd`, for which
a read-only descriptor is enough: the kernel answers no `EXDEV`, as the
descriptor came through the same mount. (One that was opened by a path outside
did not.) Both change a file that is outside by then, behind dcfs, which its
contract rules out.

| Configuration | Test (tier) | Checks | States |
|---|---|---|---|
| `MC_names_below.cfg` | `names_below_test` (default) | two names, two changes, three starts; level 2 | 8,659,862 |
| `MC_names_below_links.cfg` | `names_below_links_test` (default) | one name, a file with two links below, two changes, three starts | 2,966,823 |
| `MC_names_below_counts.cfg` | `names_below_counts_test` (default) | the same with three changes and two starts | 2,904,421 |
| `MC_names_below_starts.cfg` | `names_below_starts_test` (default) | one name, one link below, two changes, four starts; the cache may be deleted | 4,763,490 |
| `MC_names_below_update.cfg` | `names_below_update_test` (default) | two names, one link below, two changes, three starts, the first of which may be an update from v0.3.0; level 2 | 12,862,415 |
| `MC_names_below_untold.cfg` | `names_below_untold_test` (default) | any write may fail with dcfs not told; level 3 | 1,621,206 |
| `MC_names_below_hears.cfg` | `names_below_hears_test` (default) | a write of data may fail with only a native program told, but a sync point also asks the whole filesystem (`syncfs`), which dcfs does not do; level 2 | 3,131,015 |

The steps keep nothing that is not read again. A value that is not known is 0;
and in the last run that `MaxStarts` allows (`LastRun`), after which no power
loss and no start comes, what only these read is one fixed value: what they
would leave of the backing and of the database, writes that failed, and the
marks. That run has no end either. Before (2027-01-02) these went on
multiplying the states, to 37.8 million. What the properties ask of is the same:
the earlier model's states, with these values put in their place and but for
the ends of the last run, are as many as the states there are now. (Counted in
each configuration, without `SYMMETRY`.)

**Limitation** (`limitations/names_below_untold_data`): with level 2 and no
such question, `ServedIsTrue` is violated. A native program's write below a
name fails after the program closed or synced the file, and only that program is
told; the link below goes; dcfs reads the file by its link outside, and a sync
point clears the mark; after a power loss the file has its old size, and the
cache the new one.

| Variant | Bug | Expected | The counterexample |
|---|---|---|---|
| `known_bugs/names_below_records_below` | rule A left out (`BugRecordsBelow`) | `ServedIsTrue` | an object below a name is read by handle and recorded; a native change of it |
| `known_bugs/names_below_count_ignored` | rule A does not ask for the number of links (`BugCountIgnored`) | `ServedIsTrue` | f is known by its name outside; the name is set; a native change by the link below |
| `known_bugs/names_below_forgets_by_name` | rule B only for what the known names lead to, as until F3078 (`BugForgetsByName`) | `ServedIsTrue` | an object is recorded by handle, with no name; the name is set; a native change |
| `known_bugs/names_below_not_at_recovery` | rule B not at a recovering start (`BugNotAtRecovery`) | `ServedIsTrue` | f is recorded in a directory; the directory is moved away through dcfs and its old name set; a power loss undoes the move; a native change of f |
| `known_bugs/names_below_move_kept` | a `LINK` or `RENAME` that goes below leaves the kernel the file's attributes (`BugMoveKept`) | `OnlyOutsideRecorded` | the kernel has f's attributes with no timeout; a client renames f below |
| `known_bugs/names_below_move_first` | the row and the kernel lose what they have only after the call (`BugMoveFirst`) | `OnlyOutsideRecorded` | a client renames f below, and dcfs has not recorded it yet |
| `known_bugs/names_below_name_lasts` | the kernel gets the name of a file outside with no timeout (`BugNameLasts`) | `KeptNamesTrue` | a client looks f up outside and renames it below, where f is replaced natively |
| `known_bugs/names_below_names_recorded` | a name below is recorded, though not served (`BugNamesRecorded`) | `ServedNamesTrue` | f is looked up below and removed natively; its directory comes out by a race |
| `known_bugs/names_below_files_alone` | rule C, while names are set, for files alone (`BugFilesAlone`) | `ServedIsTrue` | a directory comes out by a race and is recorded there; a power loss puts it back below, where it changes natively |
| `known_bugs/names_below_moved_by_id` | a `RENAME` from below records f at its new name, whatever it moved (`BugMovedById`) | `ServedNamesTrue` | f's name below is given to another file just before the call |
| `known_bugs/names_below_names_served` | rule A for facts but not for names (`BugNamesServed`) | `ServedNamesTrue` | f is looked up below; its name there is removed natively |
| `known_bugs/names_below_file_unmarked` | rule C left out (`BugFileUnmarked`) | `ServedIsTrue` | f's link below is removed natively; a look-up records f; a power loss undoes the removal |
| `known_bugs/names_below_release_ignored` | rule C only while names are set (`BugReleaseIgnored`) | `ServedIsTrue` | the name is taken out; f is first recorded, with a native change; a power loss undoes the change |
| `known_bugs/names_below_release_forgotten` | rule C only until the next start (`BugReleaseForgotten`) | `ServedIsTrue` | the same with another start before the look-up |
| `known_bugs/names_below_update_unsynced` | an update over a read-only source is taken for one that synced it (`BugUpdateUnsynced`) | `ServedIsTrue` | a change below a name of v0.3.0's is in memory alone; the update reads it again with no mark; a power loss undoes it |
| `known_bugs/names_below_level_changed` | level 1 | `ServedIsTrue` | a sync point's commit leaves f's data unwritten; a power loss |

## The handle walks model

`handle_walks.tla` (`dcfs/handle_walks.h`) covers one name M of
`mountpoints` and what is in it. Clients open some of that by handles they
got before the name was set. The kernel then connects the object to the root: it
asks it for `..`, opens M, reads its names until the object's comes, closes it,
and looks that name up in M (`fs/exportfs/expfs.c:reconnect_one`). To every
program M is empty. So dcfs tells the walk's listing by its open, which has no
flags, and gives it the names of what the kernel holds: the object is among
them, as the kernel asked for it first. The lookup that follows tells nothing of
who sends it, so each name that such a listing gave is noted, and is found by
whoever asks for it, until the kernel's last `FORGET` of the object. Whom M's
own mode lets search it, the kernel checks for each lookup, as on the backing.

All the while native programs change what is in M through the mount over it,
with no request.

| Property | Claim |
|---|---|
| `HandlesOpen` | every walk finds its object, whatever others do meanwhile, unless a native program takes the object from that very name under it (as natively) |
| `TrueNames` | what a program finds in M is at that name |
| `OnlyHeld` | it is held by the kernel, so it was opened by its handle |

`MC_handle_walks.cfg` has two walkers, two names (of one object, or of two), two
objects with a handle and one without: 786,028 states, a few seconds.

| Variant | Bug | Expected | The counterexample |
|---|---|---|---|
| `known_bugs/handle_walks_until_release` | the listing's close ends what it noted | `HandlesOpen` | the close comes before the lookup |
| `known_bugs/handle_walks_until_found` | the first lookup ends it | `HandlesOpen` | the kernel has a dentry of the name, asks for it again, and then looks it up |
| `known_bugs/handle_walks_not_forgotten` | the last `FORGET` does not end it | `OnlyHeld` | an object is closed and forgotten; a program looks its name up |
| `known_bugs/handle_walks_by_name` | a noted name finds whatever is there | `OnlyHeld` | an object is opened by handle, and another natively put at its name; a program finds that one |
| `known_bugs/handle_walks_by_note` | a noted name finds what the listing had there | `TrueNames` | an object is opened by handle and natively renamed; a program finds it by its old name |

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

**What it says.** Seven client behaviours need dcfs to act for the kernel's
cached attributes; without it each is stale until the timeout, with an
infinite one until the inode is evicted. For five dcfs drops them
(kcache-drops: `DirCacheFS::DropKernelAttrs`). For the sixth, 26.40b's
mapping that outlives its open, no drop can come at the right time (dcfs
sees no store), so dcfs keeps the file's attributes unknown and every reply
of them at a zero timeout until the kernel's last FORGET of it. For the
seventh, a LOOKUP of a directory whose attributes cannot be read, the reply
itself has a zero timeout. The real configurations check the first six,
`kcache_unread_test` the seventh among them; each is red without its fix
(`known_bugs/`).

```sh
tools/bazel test //formal:kcache_test //formal:kcache_expiring_test
tools/bazel test //formal:known_bug_kcache_getattr_race_test  # and the others
tools/bazel test //formal:known_bug_kcache_map_store_after_close_test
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
| `pin`, `lnk`, `rl` | with `Relinks`: the client's `O_PATH` descriptor of an object; whether it is an `O_TMPFILE` file no link has named yet (`I_LINKABLE`); `"unrec"` while a removed record answers for a named object (a relink whose record failed), and ghosts of the reach witnesses | the client; the kernel's `I_LINKABLE`; `removed_`'s `named` |

What moves `attr_version`, so that a GETATTR in flight is not installed:
an install (`fuse_change_attributes_common`), `fuse_entry_unlinked`,
`fuse_write_update_attr` and dcfs's `notify_inval_inode`
(`fuse_reverse_inval_inode`, which also marks every basic field). What marks
fields without moving it: `fuse_dir_changed`, `fuse_update_ctime`,
`fuse_invalidate_atime`.

| Action | What it does | Kernel (fs/fuse) | dcfs |
|---|---|---|---|
| `Lookup(n)` | LOOKUP when the kernel has no unexpired dentry: the entry (a negative one for its timeout) and the attributes installed | `dir.c`: `fuse_lookup`, `fuse_dentry_revalidate` | `Lookup`, `EntryFor`, `AttrTimeoutFor` |
| with `unread_lookup`, `LookupUnread(n)` | LOOKUP of a name the kernel may still hold (a `mkdir` of it), its object's attributes unknown to dcfs and unreadable: the entry, with old attributes | `dir.c:fuse_dentry_revalidate` | `Lookup`'s `EntryOfKnownDirectory` |
| `Getattr(i)`; with `getattr_race`, `GetattrSend(i)` and `GetattrInstall` | GETATTR of an inode whose stat needs dcfs: in one step, or dcfs's reply and, later, the install, skipped if `attr_version` moved | `dir.c:fuse_do_getattr`, `inode.c:fuse_change_attributes` | `Getattr` |
| `ExpireEntry`, `ExpireAttrs` | a timeout ends, only with `Expires` | `fuse_dentry_time`, `i_time` | none: `kKernelCacheTimeout` is infinite |
| `Evict(n)` | the kernel drops an unused dentry | the dcache's shrinker | `Forget` |
| `Create(n, o)` | the kernel instantiates the reply and marks D's modify fields | `dir.c`: `create_new_entry`, `fuse_dir_changed` | `CreateChild` |
| `CreateFails(n, o)` | with `create_error` or `create_eexist`: the backing made the object, the reply is an error; the kernel drops its negative dentry on EEXIST only, and marks nothing of D's | `dir.c`: `create_new_entry`, `fuse_atomic_open` | `RecordNewChild`, `CreatedButNotCompleted` |
| `Unlink(n, o)` | the kernel marks D's modify fields and o's ctime (moving `attr_version`), and leaves an expired negative dentry | `dir.c`: `fuse_unlink`, `fuse_entry_unlinked` | `RemoveChild` |
| `Rename(n, m, o)`, `Exchange(n, m, o, p)` | the kernel marks the ctimes and D's, moves the dentries | `dir.c:fuse_rename_common` | `Rename` |
| `Setattr(o)`; with `setattr_error`, `SetattrFails(o)` | the kernel installs the reply; on an error (the object changed, by an earlier step or by the one that failed) it keeps what it had | `dir.c:fuse_do_setattr` | `Setattr`, `backing.cc:SetAttr` |
| `Setxattr(o)` | the kernel marks the ctime | `xattr.c:fuse_setxattr` | `Setxattr`, `Removexattr` |
| `SetFlags(o)` | the ctime, maybe the mode (xfs); the kernel does nothing, dcfs drops its attributes before it replies | `ioctl.c:fuse_fileattr_set` | `Ioctl`, `KernelCache::DropAttributes` |
| `OpenW(n, o)`, `ReleaseW(o)` | a writable open (the kernel keeps its attributes) and its release (dcfs records the fields it reads, unknown with `unknown_until_forget`) | `file.c:fuse_open` | `Open`, `BeginWriting`; `Release`, `ReadAttrsFromFd` |
| `Write(o)` | a passthrough write: the kernel marks the modify fields with a move of `attr_version`. Setuid and setgid are not the write's: the kernel removes them first, as the caller, with a SETATTR (`fs/backing-file.c:backing_file_write_iter`'s `file_remove_privs` on the FUSE file; `fuse_setattr` sends it for `ATTR_FORCE`), a `Setattr` step here; the backing write runs with dcfs's credentials (`backing.c`'s `fb->cred`, `CAP_FSETID`) and clears nothing. Suspected, not modelled: the kernel decides from the FUSE inode's cached mode, with no refresh, and skips an `S_NOSEC` inode (`fs/inode.c:file_remove_privs_flags`), so with a stale cached mode (a `setattr_error` that set setuid and then failed on the times) a non-owner's write sends no SETATTR and the backing keeps setuid where a native write clears it; `error_paths`' drop marks the mode stale, but `file_remove_privs` does not read the marks | `file.c:fuse_write_update_attr` | none (passthrough); the SETATTR: `Setattr` |
| `Mmap(o)`, `MapStore(o)`, `Munmap(o)` | the kernel marks the access time alone when the mapping is made; with `map_store` a store changes the modify fields, no request (through an outlived mapping only with `map_store_after_close`) | `passthrough.c:fuse_passthrough_mmap`, `fs/backing-file.c:backing_file_mmap` | none |
| `Tmpfile(o)`, `Pin(o)`, `Unpin(o)` | with `Relinks`: an `O_TMPFILE` file, open for writing (its reply with the zero timeout of an object with no name); an `O_PATH` descriptor of it through `/proc/self/fd`, which holds it, and its close | `dir.c:fuse_tmpfile` | `Tmpfile`, `BeginWriting` |
| `ReleaseW(o)` of an object with no name | its retirement: `written_` lets go of it | | `Release`'s `delete_row`, `RetireRemoved`, `RetiredInMemory` |
| `OpenWRemoved(o)` | with `Relinks`: a writable open of the removed object through `/proc/self/fd` of the `O_PATH` descriptor: `open_for_write_`, not `written_` | `file.c:fuse_open` | `OpenInode`, `BeginWriting` |
| `RelinkRecordFails(n, o)`, `LookupReinstates(n)` | with `Relinks`: the link of a removed object whose record fails after the linkat (the removed record notes the name, no row; the reply with no timeout, or EEXIST), and the later LOOKUP of the name that gives the row back under the relink's rule (`ReinstateWritten`, `ReinstateKeepsUnknown`); the last FORGET gives it back current (nothing can store after it) | `dir.c:fuse_link` | `LinkRemoved` (`Removed::named`); `UpsertInode`'s holder, `ReinstateInode`; `RecordNamedRemoved` |
| `Relink(n, o)` | with `Relinks`: `linkat(AT_EMPTY_PATH)` of an `I_LINKABLE` object to a name looked up negative: its ctime, D's modify fields; dcfs gives it its row back, in `written_` (`RelinkWritten`: always), its record unknown while a store may come unseen (`RelinkKeepsUnknown`), the reply's timeout zero under the same condition; the kernel installs the reply and marks D's fields | `dir.c`: `fuse_link`, `create_new_nondir`; `fs/namei.c:vfs_link` | `Link`, `LinkRemoved`, `RecordRelinked` |

| Property | Kind | Says |
|---|---|---|
| `KernelServesCurrent` | invariant | an unexpired dentry, positive or negative, is the backing's; and every field of `T` and `P` the kernel would serve with no request (not marked, timeout not ended) is the backing's now |
| `DcfsRecordsCurrent` | invariant | dcfs's record of a named object's fields is unknown or current |
| `MappedTracked` | invariant | with `unknown_until_forget`: a named object with a writable mapping (a relinked one included) is open for writing or in `written_`: the bookkeeping the two above rest on |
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
| | `AskedAgain`, a create or a link that the backing failed with the name made (ext4, a soft NFS mount): ESTALE, and the backing's error to the LOOKUP of the kernel's repeat, which drops the negative entry. Not for a kernel thread's create or a socket's, which nothing repeats (row F3207) | the parent (`MutationReturned`) |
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
   (c) `setattr_error`: `SetAttr` changed the size and a later step failed,
   or a filesystem put the change into the inode and failed after it (ext4's
   chmod on a full disk), and `fuse_do_setattr` marks nothing on an error
   but EINTR. Fix:
   `error_paths`: a create that made the object replies EEXIST (the
   kernel then drops the dentry itself: no entry invalidation, which would
   take D's lock the kernel holds) and drops D's attributes; a change whose
   backing call failed drops those of every object it names, since the error
   does not say whether something changed (`DirCacheFS::MutationReturned`).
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
5. **A removed object that regains a name** (`Relinks`; row F3004, a
   defect of the code on main). A LINK of an inode with no name left
   succeeds only for an `O_TMPFILE` file no link has named yet
   (`fs/namei.c:vfs_link`'s `I_LINKABLE`, Linux v7.3-rc7 and v6.12; the
   FUSE inode is the one checked, so a file unlinked through dcfs is never
   linked again; `test/qemu/guest/removed_test.cc` pins both through dcfs).
   Such a file was opened for writing at its creation (`O_TMPFILE` always
   asks for write access), so it was in `written_`; closed unnamed while the
   client holds it (an `O_PATH` descriptor, a mapping), it is retired,
   which takes that entry, and a removed record answers for it. On main,
   a writable open of it then skips `written_` (`BeginWriting`), and
   `LinkRemoved` gives it its row back with no `written_` entry and its
   attributes current (`RecordRelinked`'s `kSqlReinstateInode`,
   `attrs_valid = 1`), whatever is open: a writer open at the link writes
   past the record a GETATTR then serves, and a mapping that outlived the
   writable open stores unseen under the full timeout. Fix (the rule;
   `RelinkWritten`, `RelinkKeepsUnknown`): a relinked object is a written
   file, always: the relink puts it back in `written_` and records its row
   unknown, until the last FORGET reconciles it. No flag on the removed
   record is needed: `Tmpfile` is the only step that makes an object
   linkable, and it opens it for writing in the same step. An earlier form
   of the rule (a flag set at the retirement and at a writable open of the
   removed object, read at the relink with "or a writer is open") passed
   too (2,915,478 distinct states), and with the open's flag and the
   writer disjunct taken out it passed with the same 2,841,076 states as
   the rule without a flag: those parts were unreachable, and the flag
   was set at every retirement of a relinkable object.
   Tracking only a writer open at the link is not enough:
   `known_bugs/kcache_relink_mapping_untracked`. "Always written" is never
   wrong, only conservative: an unknown record and a zero timeout are
   always safe; the cost is a stat per GETATTR of a relinked file until
   its last FORGET. The relink has a second road: its record fails after
   the linkat (`RelinkRecordFails`: the removed record notes the name),
   and the next resolve of the name gives the row back
   (`LookupReinstates`; `UpsertInode`'s holder, `ReinstateInode`), the
   last FORGET too (current: nothing can store after it). The rule is the
   same there; on main the resolve records the row current with no
   `written_` entry (`known_bugs/kcache_relink_reinstated_current`, red
   with no mapping at all). Every resolve the code makes of the name
   reaches that holder (`LookupOrPopulate` misses the name, which the
   failed link's phase 1 left unknown): a LOOKUP, an unlink's or
   rename's own resolve, a populate of D (a READDIRPLUS's included, while
   the kernel's dentry is still valid): `ResolveReinstates`, one known bug
   per road. A LINK that replies EEXIST after its linkat
   (`LinkNotCompleted`) leaves the name on the backing and the kernel's
   inode `I_LINKABLE` (`vfs_link` clears it only on success), so a
   retried LINK makes a second name (`RetriedName`;
   `MC_kcache_relink_retry.cfg`): the rule holds there; the EEXIST itself
   is a code finding (row F3004).

6. **A LOOKUP of a directory whose attributes cannot be read** (gap
   `unread_lookup`; row F3103). The kernel asks for a name it holds, valid
   entry or not (a `mkdir` of it), and dcfs answers the entry from its row,
   with attributes of any time before, since an error would have the kernel
   drop the name and detach what is mounted on it. Fix
   (`unread_zero_timeout`): a zero attribute timeout, so that the next stat or
   permission check asks. Red without it
   (`known_bugs/kcache_unread_lookup_timeout`). Only for an object that never
   had a writable open or a mapping, as a directory never has.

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
| `MC_kcache_unread.cfg` | `kcache_unread_test` (small, 56 s) | gap 6 with every other gap and fix but the relink's: 1 name, 2 objects, 4 changes; every invariant | 231,309 | |
| `MC_kcache_relink.cfg` | `kcache_relink_test` (default class, large, eternal timeout: 10 min 34 s with the executors shared, 2026-12-20) | the code with the relink's rule (gap 5), the failed-record road and every resolve that ends it included: `Relinks`, 1 name, 2 objects, 4 changes; every invariant and `MappedTracked`. With 2 names (and an earlier form of the rule) it took 13 min 31 s | 5,513,189 | 30 |
| `MC_kcache_relink_retry.cfg` | `kcache_relink_retry_test` (medium, long timeout: 2 min 45 s) | the same with 2 names, 1 object and 5 changes: a relink retried after EEXIST gives the object a second name, and a write or a store can follow the unlink of one of them (`known_bugs/kcache_relink_unlink_drops_written`, which drops `written_` there, is red: 12 states, the last a store after a GETATTR's current record) | 2,676,225 | 27 |
| `MC_kcache_relink_reach_*.cfg` | `kcache_relink_reach_{mapped,reinstated,twonames}_test` (small) | each its witness: a relinked object with a mapping that outlived its open (7 states), a row given back by a resolve after a failed record (7), an object with two names after a retried relink (8) | | |

`Relinks` is FALSE in the two configurations above and in every known
bug before gap 5's, so their variables `pin` and `lnk` stay constant and
their state spaces are what they were.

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

Each test passes only if TLC reports `KernelServesCurrent` violated
(`DcfsRecordsCurrent` for `kcache_relink_writer_untracked`; small class, a
second each). Lengths in states, the initial one included.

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
| `known_bugs/kcache_unread_lookup_timeout` | gap 6, every fix but `unread_zero_timeout` (never in the code) | 5: lookup, create, a setattr that fails after changing the object, the lookup |
| `known_bugs/kcache_relink_writer_untracked` | gap 5: the code on main, with no mapping at all (`Gaps = {}`); expected `DcfsRecordsCurrent` | 8: lookup (negative), tmpfile, its `O_PATH` descriptor, the release (retired), a writable open of the removed object, the link (its row recorded current with the writer open), a passthrough write |
| `known_bugs/kcache_relink_reinstated_current` | gap 5 on the other road: the relink's record fails, and the resolve that gives the row back records it current with no `written_` entry (main's `ReinstateInode`), with no mapping at all; expected `DcfsRecordsCurrent` | 9: lookup, tmpfile, `O_PATH`, release (retired), writable open of the removed object, the link whose record fails (EEXIST), the lookup (row back current), a passthrough write |
| `known_bugs/kcache_relink_reinstated_by_resolve`, `_by_readdirplus` | the same on the other roads: an unlink's or rename's own resolve, and a READDIRPLUS's populate (which installs the entry's attributes), each main's `ReinstateInode`; expected `DcfsRecordsCurrent` | 9: as above, the reinstatement by `ResolveReinstates` |
| `known_bugs/kcache_relink_mapping_untracked` | gap 5 tracking the relinked object only if a writer is open at the link (a half fix) | 8: lookup, tmpfile, mmap, its `O_PATH` descriptor, the release (retired; the mapping outlives it), the link (recorded current, full timeout), a store |

## The kept listing model

`kept_listing.tla` (row F3259) covers one directory D whose listing the kernel
keeps: dcfs answers an `OPENDIR` with `FOPEN_CACHE_DIR` and `FOPEN_KEEP_CACHE`,
and a later reading of D sends no `READDIR`. **dcfs does not do so yet.** The
model says what it has to do besides.

The kernel (Linux v6.18, `fs/fuse/readdir.c`) puts the entries of the replies
into pages, one reading after another, and once a reply says that nothing
follows, the listing is whole and is served. A reading at offset 0 throws a
whole listing away if D's `i_version` or mtime is not what it was when the
listing was begun. A reading that finds a page missing does so too, and asks
dcfs. That leaves dcfs three rules, by which it drops D's pages before a reply
(`FUSE_NOTIFY_INVAL_INODE` with offset 0; with a negative one, as dcfs sends it
for attributes, the pages stay):

1. **A change that happened and is answered with an error drops them.** The
   kernel counts `i_version` up for a change that succeeds
   (`fuse_dir_changed`). The mtime does not tell of one in the same tick of the
   clock as the change before.
2. **A move of D to another parent drops them**: the listing's `..` has the
   parent's inode number, and neither D's mtime nor its `i_version` changes.
3. **If D changed since a listing was begun, the answer that nothing follows
   drops them**, just before it goes out. The kernel compares versions at offset
   0 alone. A reading that began while the listing was not whole is past that
   when another one ends it, and would go on from it: it would be given what was
   removed before it began. With the pages gone, the listing becomes whole all
   the same, and the next reading finds a page missing and throws it away.

For rule 3 dcfs keeps two things for each directory whose listing the kernel may
have. `builder` is the open directory whose `READDIR` at offset 0 it answered
last. If that one is told that nothing follows, and nobody else has D open, the
listing is whole, and stays so or goes until the next `READDIR` at offset 0.
`changed` is set by a change while the listing is not known to be whole, and
cleared when it comes to be known so. Both outlive the last close of D, as a
partial listing stays in the kernel. If dcfs has forgotten them, it has to take
D for changed.

While another program has D open, dcfs cannot tell whether the listing is whole,
as an old reply may have begun a new one. So once D changes, its listing is not
kept again until a reading ends with no other open. Until then each reading asks
dcfs, as today. A program that keeps a directory open for long costs that gain.

Rule 3 does not drop the pages at the change itself. That is as safe, but it
**strands** the listing: the kernel adds no entry to a last page that is
missing, and goes on counting from the entry it had, so that the listing is in
most cases never whole, and D is not kept again until its inode goes. Rules 1
and 2 still strand one that is under way, as a listing that may be whole has to
go at once. So can rule 3, if a second reading is there when the first one ends,
and the kernel by itself: when the last kept name is removed after its reading
was given up, or when it gives up that page. None of it makes an answer wrong.

D's `i_rwsem` lets no change or move that comes through dcfs run beside a
`getdents64(2)`, so that no reply is then on its way.

| Action | The code |
|---|---|
| `Open`, `Rewind`, `Close` | `opendir(3)`, `rewinddir(3)`, `closedir(3)` |
| `Getdents` | `fuse_readdir_cached`: the attributes read at offset 0, the listing served or thrown away; dcfs's answer to a `READDIR` |
| `TakeIn` | `fuse_add_dirent_to_cache`, `fuse_readdir_cache_end` |
| `Change`, `FailedChange` | a create, a removal or a rename, and one that is answered with an error |
| `Move` | a rename of D into another directory |
| `ChangeBehind` | another program's change, with replies on their way |
| `Evict` | the kernel gives up a page |

| Property | Says |
|---|---|
| `KeptListingCurrent` | what a reading that begins now would be given with no request is D's listing |
| `ReadingWhole` | a reading gives each name that was there all the time, none that was there at no time since it began, and none twice |
| `NotStranded` | with one reader and one change: a change that succeeds strands no listing, unless it removes the last name kept |

| Configuration | Test (tier) | Checks | States |
|---|---|---|---|
| `MC_kept_listing.cfg` | `kept_listing_test` (default) | two readers, two names and `..`, two changes, and the kernel gives up any page at any time; every invariant | 5,748,051 |
| `MC_kept_listing_three.cfg` | `kept_listing_three_test` (default) | the same with three readers and one change | 4,984,646 |
| `MC_kept_listing_alone.cfg` | `kept_listing_alone_test` (default) | one reader, one change; `NotStranded` | 6,591 |
| `MC_kept_listing_reach_kept.cfg` | `kept_listing_reach_kept_test` (default) | a reading is served with no request (`KeptUnserved` is violated) | |
| `MC_kept_listing_reach_dropped.cfg` | `kept_listing_reach_dropped_test` (default) | a reading is amid a listing whose pages were dropped (`DroppedUnreached` is violated) | |

| Variant | Bug | Expected | The counterexample |
|---|---|---|---|
| `known_bugs/kept_listing_error_keeps` | rule 1 left out | `KeptListingCurrent` | a listing is kept; a name is made in the same tick as the change before, and the request fails; the listing is served without it |
| `known_bugs/kept_listing_move_keeps` | rule 2 left out | `KeptListingCurrent` | a listing is kept; D moves; the old `..` is served |
| `known_bugs/kept_listing_change_keeps_part` | rule 3 left out | `ReadingWhole` | one reading has a name kept; the name is removed; a second reading begins and asks dcfs; the first one ends the listing; the second is given the name |
| `known_bugs/kept_listing_ends_for_all` | the listing is taken for whole though others have D open | `ReadingWhole` | the kernel throws a listing away, and an old reply begins the next; the reading that dcfs takes for its beginner ends; a name is removed, which dcfs does not note; then as above |
| `known_bugs/kept_listing_forgets_at_close` | dcfs forgets `builder` and `changed` at the last close | `ReadingWhole` | a reading has a name kept; the name is removed; the reader closes D; two others open it, and one ends the listing |
| `known_bugs/kept_listing_change_drops_at_once` | the change itself drops the pages | `NotStranded` | a reading has `..` kept; a name is made, and the page goes; the listing is never whole |

**Limitation** (`limitations/kept_listing_behind_in_flight`): another program
changes D behind dcfs, which notices and drops the pages while its reply to a
`READDIR` is on its way. The kernel adds the reply to the listing that it begins
next, and that one can lack a name until D changes again or the kernel gives the
pages up. No lock of the kernel's holds such a change off. With no reply on its
way it is a `FailedChange`, which the rules cover.

Until dcfs notices such a change, the kernel serves the old listing: the model
has it notice at once.

Not modelled: the access time that a kept listing does not stamp. dcfs is not to
let the kernel keep one while such a time is due.

## The cached answer model

`cached_answer.tla` (row F4160) covers a request that answers from the cache
while a write changes rows and the sets in memory. **dcfs does not check such
an answer yet.** A read shows the database as it was at its start. A look at
the sets after the read is not enough: a hold can go between the two, and an
old row would count as known. The guards' own clock cannot serve, or a change
would refuse its own record.

The model has two files, one request of both, two in, out or doubt writes at
most, one plain change and one fill. An in/out writer marks its files, commits
(only a successful commit changes `known`; the commit may fail), then changes
the sets, ends the mark and moves the clock in one step. An "out" whose row is
already unknown has no commit, only that memory step. A doubt goes into the set
inside the transaction of a caller: its mark ends with that, before the commit,
which then records anything of the row, or fails and leaves the set as it is.
That is sound because the set hides the row whatever the commit makes of it.
The opposite, a removal whose mark ends before its commit, is a known bug
below. A plain change marks the row unknown, writes the disk, then records if
nothing else of the file began; it sets no mark of the second clock. A request
takes a Version, reads the rows, and in one step looks at the sets and asks
whether any file is marked or has moved. If so, it builds the answer again
under the write lock. `seen` keeps only moments of this request: TakeVersion
records the current answer, or none while a commit waits for its memory. A fill
takes the guards' clock, reads the disk, and records what has not changed
since. The default check has no fill. Two fill checks keep a fill beside in,
out and plain, in seconds: one file with two writes, and two files with one
write.

| Property | Says |
|---|---|
| `AnswerIsAMoment` | an answer equals the rows and the sets as of one moment of the request; a commit whose memory has not followed is not such a moment |
| `NothingStale` | once memory has followed, a known row that the set does not hide is the disk, also while the file is marked |
| `AtMostTwoBuilds` | the request builds at most twice |
| `ChangeRecords` | a change records what it wrote |
| `RequestAnswers` | (liveness) with fairness the request answers |

| Configuration | Test (tier) | Checks | States |
|---|---|---|---|
| `MC_cached_answer.cfg` | `cached_answer_test` (default) | every invariant | 519,765 |
| `MC_cached_answer_live.cfg` | `cached_answer_live_test` (default) | every invariant and `RequestAnswers` | 519,765 |
| `MC_cached_answer_reach_fast.cfg` | `cached_answer_reach_fast_test` (default) | the fast path happens (`FastUnreached` is violated) | 151 |
| `MC_cached_answer_reach_slow.cfg` | `cached_answer_reach_slow_test` (default) | the second build happens (`SlowUnreached` is violated) | 553 |
| `MC_cached_answer_fill.cfg` | `cached_answer_fill_test` (default) | one file, two writes, one plain, one fill; every invariant | 647,175 |
| `MC_cached_answer_fill_two.cfg` | `cached_answer_fill_two_test` (default) | two files, one write, one plain, one fill; every invariant | 568,581 |

| Variant | Bug | Expected | The counterexample |
|---|---|---|---|
| `known_bugs/cached_answer_no_check` | the check left out | `AnswerIsAMoment` | the writer commits a new row; the request reads it and, with no check, gives the new row as known while memory has not followed |
| `known_bugs/cached_answer_version_after_read` | the Version taken after the Read | `AnswerIsAMoment` | the request reads the rows before it takes the Version of its start; a whole write falls between; the check finds nothing moved |
| `known_bugs/cached_answer_sets_apart` | the sets looked at apart from the check | `AnswerIsAMoment` | the check passes; a hold goes; the look at the sets counts the old row as known |
| `known_bugs/cached_answer_mark_after_commit` | the mark set after the commit | `AnswerIsAMoment` | the commit is visible; a request reads the new rows and the old sets; nothing is marked yet |
| `known_bugs/cached_answer_mark_ended_early` | the mark ended before the memory changed | `AnswerIsAMoment` | the mark is gone; a request takes a Version, reads the new rows and the old sets; the check finds nothing marked or moved |
| `known_bugs/cached_answer_clock_not_moved` | the clock not moved at the end of the mark | `AnswerIsAMoment` | the request reads a held row; the hold goes; the check finds the same clock |
| `known_bugs/cached_answer_fail_after_unmark` | the failed commit's change made after its mark ended | `AnswerIsAMoment` | the mark is gone while memory has not followed; a request takes a Version, reads the still-known row, and answers in that gap |
| `known_bugs/cached_answer_out_unmarked_before_commit` | an "out" that leaves the set inside the transaction, its mark ended before the commit | `AnswerIsAMoment` | a failed "in" left the row known; "out" takes the file out of the set and ends the mark; a request begins, reads the row, which is still known, and finds nothing marked, moved or in the set |
| `known_bugs/cached_answer_doubt_not_marked` | a doubt put in the set with no mark | `AnswerIsAMoment` | the request reads the rows; a plain change of one file begins; the other gets a doubt; the answer has the old row of the one beside the doubt of the other |
| `known_bugs/cached_answer_doubt_taken_back` | a failed commit that takes its doubt out of the set again | `NothingStale` | the disk changes while the file is in doubt; the commit fails; the old row counts as known again |
| `known_bugs/cached_answer_out_keeps_known` | an "out" that leaves the set without marking the row unknown | `NothingStale` | a failed "in" left the row known; the disk changed while the file was held; "out" took the file out of the set and left the old row known |
| `known_bugs/cached_answer_set_out_no_guard` | a set's removal that does not move the guards' clock | `NothingStale` | a fill reads the disk while the file is held; the disk changes; the hold ends; the fill records what it read as known |
| `known_bugs/cached_answer_guards_clock` | the guards' own clock used for marks | `ChangeRecords` | a plain change writes the disk, marks the file and moves the guards' clock; the record finds the file moved and refuses |

## The overflow ids model

`overflow_ids.tla` (`DirCacheFS::FollowOverflowIds`, `ChangeOverflowIds`) covers
an idmapped SOURCE. A stat shows an owner that its mount does not map as
`kernel.overflowuid`, which anybody with the right may change, with no request
to dcfs. So a request first looks at the ids, and where they are others than
those that the cache goes by, it forgets every owner. Some begin with no look (a
FORGET, for one). Requests overlap in any way, the ids may come back, the
forgetting may fail, and dcfs may be killed.

The rule has three parts, and the code has none yet (row F4281):

1. A look that finds other ids leaves the cache with none to go by, until every
   owner was forgotten.
2. What was read is recorded, and may be kept by the kernel, only if no owners
   were forgotten since the read began, and a look after it finds the ids that
   the cache goes by.
3. A request that found other ids and could not forget the owners records
   nothing. Another may have followed other ids since its look.

| Property | Claim |
|---|---|
| `AnswersAreCurrent` | an answer shows an owner as the source did at some moment of its request |
| `NoneIsKept` | the kernel keeps no owner that may come to be shown otherwise |

| Variant | Bug | Expected | The counterexample |
|---|---|---|---|
| `known_bugs/overflow_ids_no_look` | nobody looks at the ids after the read | `AnswersAreCurrent` | the ids change after the request's look, it records the owner that it reads, and they come back before the next request |
| `known_bugs/overflow_ids_look_forgotten` | a look that finds other ids leaves the cache with those that it has | `AnswersAreCurrent` | a request reads the other owner, a look sees the ids but cannot forget the owners, they come back, and the first records what it read |
| `known_bugs/overflow_ids_by_value` | a record asks whether the cache goes by the ids that it went by as the read began | `AnswersAreCurrent` | another request looks at the other ids and then follows the first again, while one holds the owner that it read in between |
| `known_bugs/overflow_ids_kept_by_value` | the kernel keeps an owner that was read if it is none of the ids now | `NoneIsKept` | the ids change after the read, so the owner that it read is none of the ids now |
| `known_bugs/overflow_ids_kept_from_row` | the kernel keeps an owner from the row in any case | `NoneIsKept` | another request finds other ids between the row and the reply |
| `known_bugs/overflow_ids_recorded_though_failed` | a request that could not forget records what it reads as any other | `AnswersAreCurrent` | it finds the first ids, another makes the cache go by the second, and it reads an owner by the first and records it as the second come back |
| `known_bugs/overflow_ids_though_failed` | the cache goes by the new ids also where it could not forget | `AnswersAreCurrent` | the transaction fails, and the next request finds nothing changed |

The code does `no_look`, `kept_by_value`, `look_forgotten` and
`recorded_though_failed` today. The last two together need no second request: a
RELEASE that cannot forget the owners is served all the same, and may record the
owner that it reads by other ids. So the look after the read alone would not
mend the code. `by_value` and `kept_from_row` do harm only with two requests at
once, which dcfs does not serve yet.

Left out are ids that change before a read and come back before the look after
it, where no look of any request fell in between: the kernel gives nothing to
tell that by. A request that could not forget the owners is not left out, as its
own look told it, though before the read. A ghost says which of these happened,
so that what the rule makes of it is not taken for granted.

## The kept read model

`kept_read.tla` (row F4162) is about readers that each have a connection of
their own to the cache's database, beside one that writes. **dcfs does not have
them yet.** To begin a read transaction takes two locks of SQLite that all
readers share. So a reader keeps its transaction between requests, until a
number says that the cache changes. `cached_answer.tla` takes a read as one
look at the database at one moment; this model is why it may.

The writer makes the number odd before its commit can be seen, and even as soon
as it can. A reader takes its own mutex, reads the number, and goes on with its
transaction only if that has the same number. What began under an odd number is
ended with the answer. A commit that fails makes the number even again.

A kept transaction holds back SQLite's log. The log is copied into the database
only up to the oldest mark that a reader holds, and starts over only when nobody
reads from it. A writer finds that out as it begins, before it has said
anything. So a commit that leaves the log long visits every reader twice before
the copy and once after it. A visit takes the reader's mutex and ends its
transaction. It waits for an answer in progress, never for a time. One visit
before the copy is too few: SQLite has four marks, and a reader that was visited
already may begin at an old one that another still holds. After the first round
the old marks are held only by who shares the highest, so a slot is free, and
who begins then begins at the newest state.

A read's body may not wait for the writer, neither by a commit nor for a lock
that the writer holds: the writer waits for the reader at its next copy, and
both would wait for ever. The wait is what bounds the log. Without it, readers
that never pause let the log grow for as long as they read, with SQLite's own
transactions too.

What is left out stands at the head of the module. A reader that fails answers
with the error, or asks once more after the writer.

| Property | Says |
|---|---|
| `NotBeforeAnswered` | no answer is from before a change that was answered when it was asked for |
| `NotBeforeTold` | no answer is from before one that any reader had given: nobody shows a change and then its absence |
| `OneState` | the two statements of a request see one state |
| `SyncedBeforeShown` | a commit with `synchronous=FULL` (bedrock's `kSync`) is on the disk when it can be seen. A plain one is not, today as well |
| `NumberRests` | no commit, also none that fails, leaves the number odd |
| `LogBounded` | the log is never longer than what a copy follows, also where the readers never pause |
| `LogStartsOver` | after a copy the next write starts the log over |
| `ReaderUsable` | an error leaves nothing behind in its reader |
| `WriterEnds`, `RequestEnds` | (liveness) with fairness each write and each request ends |

| Configuration | Test (tier) | Checks | States |
|---|---|---|---|
| `MC_kept_read.cfg` | `kept_read_test` (default) | two readers, a copy after every commit; every invariant | 1,041,462 |
| `MC_kept_read_longer.cfg` | `kept_read_longer_test` (default) | two readers, a copy after every second commit; every invariant | 885,754 |
| `MC_kept_read_old_marks.cfg` | `kept_read_old_marks_test` (default) | three readers for two marks; the invariants of the number and the log | 803,401 |
| `MC_kept_read_live.cfg` | `kept_read_live_test` (default) | `WriterEnds` and `RequestEnds` | 157,964 |
| `MC_kept_read_reach_keep.cfg` | `kept_read_reach_keep_test` (default) | a transaction is kept (`KeepUnreached` is violated) | 465 |
| `MC_kept_read_reach_start_over.cfg` | `kept_read_reach_start_over_test` (default) | the log starts over (`StartOverUnreached` is violated) | 27,472 |
| `MC_kept_read_reach_old_mark.cfg` | `kept_read_reach_old_mark_test` (default) | a reader shares a mark older than what it sees (`SharedOldMarkUnreached` is violated) | 247,792 |

| Variant | Bug | Expected | The counterexample |
|---|---|---|---|
| `known_bugs/kept_read_number_after_begin` | the number read after the transaction began | `NotBeforeAnswered` | a commit falls between the two; the old state has the new number and is kept |
| `known_bugs/kept_read_number_goes_back` | the number put back to what it was | `NotBeforeAnswered` | a transaction from before the commit has the number of after it |
| `known_bugs/kept_read_raise_after_show` | the number odd only after the commit can be seen | `NotBeforeTold` | one reader answers the new state; the other keeps its old transaction |
| `known_bugs/kept_read_keeps_while_changing` | a transaction kept that began under an odd number | `NotBeforeTold` | it began before the commit could be seen; another reader answers the new state; the kept one answers the old |
| `known_bugs/kept_read_number_left_odd` | a failed commit that leaves the number odd | `NumberRests` | the writer is idle, and no reader keeps anything any more |
| `known_bugs/kept_read_show_before_sync` | a `kSync` commit seen before its fsync | `SyncedBeforeShown` | the commit can be seen, its frames are not on the disk |
| `known_bugs/kept_read_visit_without_mutex` | a visit without the reader's mutex | `OneState` | the transaction ends between two statements; the second sees more than the first |
| `known_bugs/kept_read_visit_skips_busy` | a visit that does not wait for an answer in progress | `LogBounded` | the answer reads from the log all through the copy; the next write makes the log longer |
| `known_bugs/kept_read_no_visit` | no visits | `LogBounded` | a transaction stays on the log; the next write makes the log longer |
| `known_bugs/kept_read_visited_once` | one visit before the copy | `LogStartsOver` | a reader visited already begins at an old mark that another holds; the copy stops there |
| `known_bugs/kept_read_no_visit_after_copy` | no visit after the copy | `LogBounded` | an answer that began before the end of the copy still reads from the log as the next write begins |
| `known_bugs/kept_read_fault_keeps_transaction` | an error that leaves the transaction open | `ReaderUsable` | the reader goes back with a transaction that failed |
| `known_bugs/kept_read_fault_waits_holding` | a reader that waits for the writer with its mutex held | `WriterEnds` | each waits for the other |
