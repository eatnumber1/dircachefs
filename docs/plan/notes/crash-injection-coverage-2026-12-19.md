# Crash injection and model coverage: what exists, the gaps, a plan

Asked by the Product session on 2026-12-19 for rows F185, F184, F182 and
F183 (October rows: crash at every `ProtocolEvents` hook, tests that reach
the untraced model actions, a coverage ratchet on trace validation, a
machine-checked map from events to hooks). Stage 1 of the brief: a survey
and a plan, no code. The tree read was main at ce5ebe0f4. "READ" means read
in the source; "LOG" means read in the test logs of lane-106's output base
(written 2026-12-19 14:09 PST, from a tree within an hour of ce5ebe0f4);
"INFER" means reasoned from what was read; "NOT CHECKED" means not looked
at.

## 1. What exists today

### Trace validation (READ)

- The recorder: `dcfs/testonly/trace_recorder.cc:TraceRecorder`, a
  `ProtocolEvents` that writes one line per event with `write(2)`
  (`TraceRecorder::WriteLine`), so a killed process keeps every line it
  wrote. The daemon's recording build is `//dcfs:main_static_traced`; the
  harness installs a recorder in `StartTrace()`
  (`dcfs/dir_cache_fs_test.cc:DirCacheFSTest`).
- The specs: `formal/Trace.tla` (one directory, `dcfs.tla`, 58 `T_`
  actions), `formal/RevalTrace.tla` (files, `reval.tla`, 7),
  `formal/LifetimeTrace.tla` (nodeids, `lifetime.tla`, 14 `T_Life*`),
  `formal/IdentTrace.tla` (identities, `ident.tla`, 6 `T_Id*`): 85 in all.
- The validator: `tools/trace_validate.cc:TraceTally` (C++ now;
  `formal/trace_validate.sh`, which F182 cites, is gone) and
  `formal/trace.bzl:tla_trace_test`. It prints per-target action coverage
  and asserts nothing about it.
- The targets: `//dcfs:dir_cache_fs_trace_{a,b,c}_test` (the harness, every
  test that calls `StartTrace()`); `//dcfs:trace_fault_<fault>_test` (nine
  link-time faults that validation must reject,
  `dcfs/BUILD.bazel:DIR_CACHE_FS_FAULTS`);
  `//dcfs:trace_crash_during_recovery_test`; the guest scripts
  `//test/qemu:trace_{crash,power,rename,create}_test`
  (`test/qemu/BUILD.bazel:TRACED_GUEST_SCRIPTS`, with the cuts each may end
  at: `cross-directory-rename`, `link`, `dir-itself`, `failed`,
  `out-of-band`); and `//formal:trace_*_test` over the 66 hand logs of
  `formal/trace_tests/`.

### Crash tests (READ)

Each test: how it crashes; where; what it checks recovery against.

- `DirCacheFSTest.CrashBetweenUnlinkAndPhase3LeavesNoRow`: by hand (phase
  1, the syscall made by the test, `Restart`); an unlink and an rmdir after
  the syscall, before phase 3; the rows, and a validated trace.
- `DirCacheFSTest.CrashDuringRecoveryRecoversAgain`: `--wrap` of
  `RecoverDirty` and `BackingNlink`; in recovery before its write, and
  before a probe; the rows, and a validated trace.
- `DirCacheFSTest.TmpfileRowGoesAtTheStartAfterACrash`: `Restart`; a
  tmpfile, between requests; the rows, and a validated nodeid trace.
- `DirCacheFSTest.ARowAFillInsertsAfterACrashBeforePhase3IsBornDirty`: by
  hand; a create after the syscall, before phase 3; the rows, no trace.
- 16 more harness tests (`StartupAfterACrash...`, `Recovery...`,
  `AtimeTest.PowerLoss...` and others): `SetCleanShutdown(false)` and a
  start; between requests; rows and logs, no trace.
- `FaultSitesTest.EveryBackingCallSiteFailedOnce`: no crash; a backing
  call fails, then an unclean start once the workload is over; the
  invariant checker, no trace.
- `crash.sh` (`trace_crash_test`): SIGKILL; between requests, writable
  opens held; the backing, and a validated trace.
- `power.sh` (`trace_power_test`): SIGKILL, then the test undoes mutations
  on the backing; between requests; the backing, and a validated trace.
- `fault_power.sh`: both disks cut (dm drop-writes, or a killed QEMU); a
  create held in phase 1, 2 or 3 (fsfreeze), cache ahead, a sync point
  clearing, atime, born dirty, the durable lag; the backing, no trace.
- `rename_crash_test.cc`: a power cut at a `hold_hooks.cc` hold; a
  cross-directory rename before and after the backing rename; the backing,
  no trace.
- `fault_cache.sh`: a cache I/O error; phase 1's commit, a sync point's
  clear; the backing, no trace.
- `fault_shutdown.sh`: the backing's FS_IOC_SHUTDOWN; a create held in
  phase 1 or 2, unsynced mutations; the backing, no trace.
- `fault_backing.sh`, `fault_recover.sh`: backing I/O errors, then a
  restart; a create's phase 2, reads; the backing, no trace.

There is no mechanism that crashes the daemon at a chosen hook. Every crash
point above was placed by hand, and the traced ones are all between
requests except the two hand-built ones in the first two rows (INFER from
the list; the guest kills are of an idle daemon). The fault sweep's
"recovery" is an unclean start after the workload has finished, not a crash
at the fault.

Two pieces exist to build one from: the harness already forks a child that
serves and dies, then plays the next start in the parent
(`dcfs/dir_cache_fs_test.cc:FailedRestoreTest`,
`RunUntilItExitsThenRestart`); and the fault sweep's record-then-inject loop
over hook locations (`dcfs/dir_cache_fs_test.cc:SweepWorkload`, `FaultSweep`)
is the shape of a crash sweep. The guest has a hold mechanism at every cache
`pwrite` and backing rename (`dcfs/testonly/hold_hooks.cc`), used by
`rename_crash_test.cc` only.

### Model coverage records (READ, LOG)

- `formal/coverage/MC_*.txt` and `tlc_test(coverage = ...)`: a ratchet on
  the model checker's action coverage (an action above 0 that drops to 0
  fails), for seven configurations. Its header lists the actions no
  configuration there takes, with reasons.
- `formal/README.md`, "Action coverage": a hand-kept table "from the run of
  2026-10-06". It is stale: it says `RenameFailed` and `RenameFailed2` are
  never taken (the harness takes them now, 10 and 13 states), and that
  `CacheDurable` is taken by the harness and `rename` (both 0 now).
- `tools/repo_shape_models.txt`: which component has which model and trace
  spec; durability, instance, subvol_pins, spinup and flight_recorder are
  gap lines. `kcache.tla`, `cachefs_wal.tla` and `atime_matrix.tla` are not
  rows (the last says why in a comment; the first two NOT CHECKED).
- No untraced list exists, and nothing checks `protocol_events.h` against
  the trace specs. Of the 67 hooks of `ProtocolEvents` in
  `dcfs/protocol_events.h`, 42 have a `Model:` comment; the 25 without are
  the `End` halves of pairs, the checker's `Check*` hooks,
  `BackingCall`, `SqliteStep`, `SqliteTransaction`, and
  `ParentLookupStarted`, `MutationSyscallStarting`, `MutationEnding`,
  `WritesEnded`, `AdoptedEnded`, `SyncfsStarting`, `OutOfBandChange`,
  `InodeForgetting`, `InodeForgotten`.
- F182's "fix first" is still open: `TraceTally::Add` adds a trace's
  coverage lines before it decides whether the trace is valid, under a
  summary that says "over the valid traces".
- F185's mutation attribution is done in part: `tools/mutation/mutate.py`
  records the first failing target as each mutant's `killer` (`judge`);
  nothing maps survivors to hook sites (that needs F183's map).

## 2. Each hook: crashed at, and recovery checked (READ, INFER)

"Daemon" is a crash that loses memory only; "power" also loses what was not
durable. "Backing" means served state compared with the backing; "model"
means a validated trace through the crash. Each item: hook; crash-tested
where; recovery checked how; the gap.

- `MutationBegun` (phase 1 committed). Power: `fault_power` phase1 and
  `fault_shutdown`, both a create. Backing. Gap: a daemon crash, for every
  kind; no trace through any.
- `MutationSyscallStarting`, `MutationSyscall` (after the syscall, before
  phase 3). Daemon: unlink and rmdir (traced), create (untraced). Power:
  create (`fault_power` phase2 and born), cross-directory rename
  (`rename_crash_test`). Model for unlink and rmdir, backing for the rest.
  Gap: same-directory rename, `RENAME_EXCHANGE`, link, setattr, setxattr,
  removexattr, ioctl flags, symlink, mknod, tmpfile link, the relink of a
  removed object.
- `NewChildProbed`, `MutationEnding`, `MutationEnded` (phase 3). Power: a
  create held in phase 3. Backing. Gap: a daemon crash in phase 3's
  transaction; every other kind.
- `NameResolved`, `Reresolve`. None. Gap: low risk (reads).
- `SyncSnapshotTaken`, `SyncfsStarting`, `SyncfsDone`. None. Gap: a crash
  between the snapshot and the clear, with a phase 1 in that window.
- `SyncCleared`. Power: `fault_power` syncpoint (the clear held); a cache
  I/O error: `fault_cache`. Backing. Gap: a daemon crash after the clear,
  before the durable point; no trace.
- `CacheMadeDurable`. Power: `fault_power` lag and lagclean; the hand logs
  `durable_point_*`. Backing; the hand logs against `Trace.tla`. Gap: a
  crash on either side of it in a recorded run of the code.
- `RunStarting`, `Recovered`, `RunStarted`, `RecoveryDone`. Daemon: before
  `RecoverDirty` writes, before one probe (traced). Model. Gap: after
  `Recovered` commits; during the unnamed-row sweep; during an owed sync.
- `ShutdownBegin`, `Checkpointed`, `CleanShutdownRecorded`. None (the
  model's `CrashStopping`). Gap: a crash at each step of `FinishRun`.
- `PopulateStarted`, `PopulateRead`, `PopulateCommitted`, `ResolveProbed`,
  `ResolveCommitted`, `ChildRowRecorded`, `AttrsStatted`, `AttrsFilled`,
  `AttrsWritten`, `ParentRecorded`, `RootRecorded`. Daemon: between
  requests only. Backing. Gap: inside a fill's transaction (low risk: it
  rolls back); a fill born dirty after a crash (one untraced hand test).
- `FileOpened`, `FileReleased`, `WritesEnded`, `AdoptedEnded`. Daemon:
  `crash.sh`, writable opens held. Backing (the file side has no trace:
  section 3). Gap: a crash in `ReconcileWritten` at a written file's last
  FORGET; in an adoption.
- `LifetimeChanged`, `Destroyed`, `InodeForgetting`, `InodeForgotten`.
  Daemon: the tmpfile row (traced). Model (`LifetimeTrace.tla`). Gap: the
  removed-record reinstatement (`ReinstateInode`, `SettleReinstated`);
  `formal/limitations/ident_relink_crash` is the model's, with no test.
- `IdentityResolved`. None. Gap: no traced run of `IdentTrace.tla` has a
  crash or a power loss.
- `GetattrBegin`, `LookupBegin`, `RefreshBegin`, `LookupDecided`,
  `LookupAnswered`, `ListChecked`, `Interrupted`, `OutOfBandChange`. None.
  Gap: reads, memory only: low risk.
- `BackingCall`. None as a crash point (the fault sweep fails the call
  after it). It is the effect boundary a crash sweep should use (section
  5).

Summary: of the hooks where a crash can change what recovery sees (phase 1,
the syscall, phase 3, the sync point's steps, the durable point, recovery's
steps, shutdown's steps), only unlink and rmdir between the syscall and
phase 3 and two points inside recovery are crash-tested with the recovery
checked against the model. Create, cross-directory rename and the sync
point's clear are crash-tested against the backing on real disks. Every
other mutation kind, the sync point's window, shutdown and this week's
reinstatement have no crash test at any hook.

## 3. Each action of the models' `Next`: reached by a validated trace?

From the eight trace targets' logs (LOG; the counts are states that matched
an event, summed):

- All 85 `T_` actions but one are taken. `T_UnlinkFailed` is 0: dead in
  the model too (`formal/README.md`, "Changing the model").
- Thin ones: `T_LifeProbe` 1 (b), `T_LifeCreate` 2, `T_LifeLink` 2,
  `T_LifeLookupDot` 2, `T_LifeRestart` 2, `T_CreateFailed` 3,
  `T_InterruptArrives` 4, `T_CacheDurable` 5 (`trace_power_test` only).
- Lost since the README's table: `T_CacheDurable` in the harness and in
  `trace_rename_test`, `T_ArriveSync` and `T_SyncClearDirty` in
  `trace_rename_test` (all 0 now; INFER: the sync points that follow the
  kernel's writeback settings, F1062, no longer fire in that script).
  Nothing failed: that is F182's ratchet missing.

`dcfs.tla`'s `Next` (`formal/dcfs_steps.tla:Next`, `RequestStep`) actions
that no `T_` action takes (READ: no reference in `Trace.tla`):

- The file F's side, 32 actions: `FRead`, `FPWrite`, `AtimeExpiry`,
  `KernelWriteback`, `WriteSyscall`, `WriteReply`, `FsyncReply`, the 21
  `File*` actions (`FileReleaseStat` ... `FileCreatePhase3Failed`), and
  `Prune`, `DeadWrite`, `DeadClose`, `Adopt` (the dead mount's opens and
  their adoption).
- `EAttrChangeSyscall`, `EAttrChangeStat`, `EAttrChangePhase3`,
  `RenameDirStatE`: the second directory E, which `Trace.tla` does not
  follow (a cross-directory rename is a cut).
- `RenameWait`, `UnlinkWait`: no code (the registry's note in
  `tools/repo_shape_models.txt`).
- `*Phase3Owned`, `*Phase3NotOwned`, `*Phase3Failed` are reached through
  `T_*Phase3` (which calls `CreatePhase3` etc.); whether the `NotOwned` and
  `Failed` arms are ever the arm taken: NOT CHECKED (TLC's coverage counts
  the `T_` action only).
- `CrashServing`, `CrashRecovering`, `CrashStopping` are all `T_Crash`; a
  crash in `StopModes` (during shutdown): none found in any run (INFER).

`reval.tla`: `Getattr`, `Expire`, `EvictF`, `DirStep`, `EvictD`, `ListD`,
`DirChange` untraced (the kernel's side). `lifetime.tla` and `ident.tla`:
per `formal/README.md`'s sections on their traces, the stubs, `Refuse`,
`SyncPoint`, and in `ident.tla` about 30 of 37 actions (the out-of-band
changes, NFS, mounts, power loss, wipes, relinks) are untraced; per-action
NOT CHECKED. `durability.tla`, `instance.tla`, `subvol_pins.tla`,
`spinup.tla`, `flight_recorder.tla` have no trace spec (the registry's gap
lines).

## 4. The gaps, ranked by risk

Risk here is: a bug there would lose data or serve a wrong answer after a
crash, and nothing today would see it.

1. **The window between a mutation's syscall and its phase 3, for every
   kind but unlink, rmdir and create.** A phase 1 that does not durably
   mark what the syscall changes leaves a record current that the backing
   contradicts, served after the restart. Same-directory rename,
   `RENAME_EXCHANGE`, link, setattr (size, mode, times), xattrs, ioctl
   flags, symlink, mknod, tmpfile link and this week's relink of a removed
   object (F1632) have no crash test at all; the fault sweep fails calls
   there but recovers only after the workload.
2. **The sync point's window under the new clock** (e78282623: a dirty
   row's `seq`, `ClearDirty` deleting rows stamped at or before the
   snapshot, the clock restarted from the table's largest `seq` in
   `RecoverDirty`). A mutation's phase 1 that finds its row during the
   syncfs keeps the old stamp; only the guards keep it. A crash after the
   clear and a power loss would lose that row and serve the cache ahead of
   the backing. The no-crash case is trace-validated
   (`MkdirDuringASyncPointKeepsItsDirtyRows`); no crash is.
3. **Recovery itself, past its first write.** A crash after `Recovered`
   commits and before `RunStarted`, during the unnamed-row sweep, or during
   an owed sync (`AnOwedSyncThatFailsFailsTheStartAndStaysOwed` is
   untraced and does not crash). `RecoveryIdempotent` is the model's; the
   code is tested at two points.
4. **Written files.** 39437dea4 (a writable flush and an fsync record no
   attributes) and 3d1d22a35 (a written file's attributes unknown until its
   last FORGET) changed the file side, which has no trace at all (32
   untraced actions); a crash in `ReconcileWritten` (a mutation outside any
   request) is untested. A bug serves a stale size or mtime after a crash.
5. **The WAL durable point.** `T_CacheDurable` is down to one target; a
   power loss on either side of it is checked by hand logs and
   `fault_power` lag, not in a recorded run of the code.
6. **Shutdown's steps.** A crash between `StopClear`, `Checkpointed` and
   `CleanShutdownRecorded`: the flag is written last, so the risk is low,
   but no test crashes there.
7. **Removed-record reinstatement.** A crash between `ReinstateInode`'s
   commit and `SettleReinstated`, or after a failed relink: a known
   limitation (two nodeids for one file), not data loss.
8. **Fills.** A crash inside a population's or resolve's transaction rolls
   it back (low risk); a fill born dirty after a crash is tested by hand,
   untraced.

## 5. A plan in slices

Each slice lands on its own. Sizes are lines of code and test, estimated
from the fault sweep they copy.

### (a) A crash sweep in the harness (F185, step 4)

`CrashSitesTest` beside `FaultSitesTest` in `dcfs/dir_cache_fs_test.cc`,
its own `wrapped_qemu_cc_test` target.

- **Crash points are effect boundaries, not every hook.** After a daemon
  crash the next start sees only the cache's commits and the backing's
  changes; memory is gone. So two hooks with no commit and no backing call
  between them give the same recovered state. The sweep records, per
  workload, each `SqliteTransaction` commit and each `BackingCall` (both
  `ProtocolEvents` hooks already), with the name of the last protocol hook
  before it, and crashes once after each. Every protocol hook of the table
  in section 2 is then covered by the boundary that follows it, and the
  report names it.
- **The crash is a real process death.** The test forks before `Start()`
  (the harness is one thread then); the child runs the workload with an
  observer that calls `_exit` at the chosen point (SQLite's open
  transaction is rolled back by the next opener, as after SIGKILL); the
  parent waits, opens the cache on a new connection and runs `Startup`, as
  `FailedRestoreTest` does.
- **Recovery is checked three ways.** The invariant checker's `CheckAll`;
  a new comparison of every record the cache holds as current (present and
  absent names, valid attributes, complete listings) with the backing
  (none exists in the harness today; about 80 lines); and, for one point
  per mutation kind, a trace through the crash validated by a
  `tla_trace_test` (the recorder writes with `write(2)`, and a restarted
  process appends to the same trace, as in the guest scripts).
- **Workloads:** `kWorkloads` plus same-directory rename, `RENAME_EXCHANGE`,
  link, symlink, mknod, tmpfile link, relink of a removed object, a sync
  point with a mkdir in its syncfs window, a written file's last FORGET,
  and a start that is itself crashed (recovery's own boundaries).
- **Size:** about 400 lines of test and 40 of BUILD. The fault sweep runs
  118 iterations in 36 s (LOG, `FAULT-SWEEP total`); at about 25
  boundaries per workload and 20 workloads, about 500 iterations, 2 to 3
  minutes: a medium target, sharded if it is slower.
- **What it catches:** gap 1 whole, gap 3, gap 6, the daemon-crash half of
  gaps 2, 4 and 7.
- **Test first:** a self-check like `SweepReportsABrokenInvariant`: a
  link-time fault that makes `RecoverDirty` forget nothing must be reported,
  naming the crash point. The sweep itself is new coverage: if it is red
  on main, that is a bug to report and fix next.

### (a2) Power loss at the same points

A daemon crash keeps the page cache; a power loss does not. In the harness
the cache's half can be had by recording the WAL's size at each fsync of
it (a `--wrap` of `fsync`, as `hold_hooks.cc` does) and truncating the WAL
to the last one before the restart. The backing's half (losing what was not
synced) needs the guest: `fault_power.sh`'s dm cut at `hold_hooks.cc`'s
holds, extended to a hold at each boundary. About 200 lines for the cache
half; the guest half is a design question (which boundaries, one boot each
or one per point) for later. Catches gap 2 and gap 5.

### (b) Scenarios for the untraced actions (F184)

- **(b1) `T_CacheDurable` back in the harness**: one traced scenario with a
  periodic sync point that makes the cache durable. Small (30 lines).
- **(b2) The file side of `dcfs.tla`**: `Trace.tla` follows D only. F's
  actions need F's own lines from the recorder (a file's open, write,
  release, fsync, getattr fill, create) and `T_` actions for them, in
  `Trace.tla` or a new `FileTrace.tla`. Large (a model-side mapping first,
  then the recorder, then scenarios): 600 lines or more, in three slices
  (writes and releases; fsync and the durable point; creates). The write
  and fsync family first, as F184 says.
- **(b3) E, the second directory**: cross-directory rename and link end in
  cuts today. Extending `Trace.tla` to follow two directories is the
  largest item; the guest crash cases cover it against the backing
  meanwhile.
- **(b4) The kernel's actions of `reval.tla`** (`Getattr`, `Expire`,
  `Evict*`, `DirStep`, `ListD`, `DirChange`) have no code side: they go on
  the untraced list as environment, not tests.

### (c) The ratchet and the map (F182, F183)

- **(c1) Count valid traces only**: `TraceTally::Add` adds coverage after
  the validity decision. Test first in `tools/trace_validate_test.cc`: an
  invalid trace's actions are not counted. About 30 lines.
- **(c2) A per-target golden**: `tla_trace_test(coverage = ...)`, as
  `tlc_test` has; the target fails when an action above 0 in its golden is
  0. Per target, because a Bazel test cannot read another test's output.
  About 120 lines of C++ and Starlark, and eight goldens. It would have
  failed when `T_CacheDurable` left the harness.
- **(c3) The union**: a host test that every `T_` action of the four trace
  specs is above 0 in some golden or on the untraced list. About 80 lines.
- **(c4) The map**: one TSV (`formal/trace_map.tsv`: hook, event, `T_`
  action, model action) and the untraced list (model action, environment or
  deferred, reason), checked both ways by a C++ host test against
  `dcfs/protocol_events.h`'s hooks and `Model:` comments, the four trace
  specs' `T_` actions and their models' `Next`; it generates
  `formal/README.md`'s event table. C++ because no new Python tool may be
  written. About 400 lines. F183's russ-gated untraced list needs a gate
  mechanism: `tools/gated_files.txt`, which F183 cites, does not exist, so
  how an addition is gated is russ's to choose.
- **(c5) Crash coverage as a ratchet**: (a)'s sweep prints the protocol
  hooks its crash points follow; a golden of them fails when a hook loses
  its crash point. Small, after (a).

### Order

(c1), then (a) (the most risk for its size), then (c2) and (c3), then (b1),
(c5), (a2), (c4), and (b2) in its slices. (b3) waits for a design.
