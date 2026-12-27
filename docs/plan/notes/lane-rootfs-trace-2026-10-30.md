# Lane-rootfs trace spec and emitting code (F289 design note)

Slices: **F289-T** (the trace spec and its checker) then **F289-C** (the code
that emits the events, and the racing tests). Production path (rule
[design note path](/docs/rules/process/design-note-path.md)): the tar
(`@debian_lane//:flat`) and its `.sha256` -> `foreman launch` calls
`lane_rootfs_extract` (a lane takes its shared key lock, ensures the tree,
uses it, tries one sweep) -> the launcher binds the tree read-only -> the lane
ends and drops its lock. F289-T builds the check of that path's lock, ensure
and sweep steps against the model; F289-C builds the code of those steps. The
launcher bind and `foreman launch` stay with foreman-5.

## Intent, requirements, property, check
([design from intent](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/process/design-from-intent.md))

- **Intent.** A lane runs from a pinned rootfs that is extracted once per
  image version, shared, read-only, never seen half-built, never removed under
  a running lane, and old versions are collected (P2: "built from pinned
  inputs"). russ named no further cost; the standing ones apply (no timers,
  no retry loops, tests in guests).
- **Requirements.** (1) A lane never observes a partial tree; (2) a tree a lane
  holds is never retired; (3) a live extraction's tmp is never retired;
  (4) two sweeps never overlap; (5) old versions and crashed leftovers are
  eventually collected under fair churn; (6) no wait loop, no retry; a busy
  lock skips.
- **Property.** `formal/lane_rootfs_sweep_lock.tla` (safety, mutants) and
  `LaneRootfsLiveness.tla` (conditional collection). Merged.
- **Check.** The code is checked against the model by trace validation, per
  [formal model everything](/docs/rules/process/formal-model-everything.md):
  `LaneRootfsTrace.tla` adds no actions to `lane_rootfs_sweep_lock.tla`; each
  trace event selects one model action and its `last'` observation.

## Events

One line per event on the guest's console (single `write`, under 500 bytes),
`DCFS-ROOTFS <trace> <json>`; `<trace>` names the test. A line carries `ev`,
`a` (the actor: its pid as a decimal string, so that the model's
`Tmp(a, k)`, `k \o ".tmp." \o a`, is the real basename; a pid is not reused
inside a test), and the fields below; every value is a JSON string but `got`
(a boolean). Identities are the file's own: `tree`/`c` is
`<st_ino>.<btime_ns>` of the directory (btime so a reused inode number is a
new identity; `"0"`: none), `lock` the `st_ino` of the lock file (never
unlinked, so stable), `p` the trash path relative to the cache root, `k` the
key (`<sha256>-v<N>`, shortened to its first 8 hex digits plus the version in
the trace by the emitter), `e` a basename (`k` or `k.tmp.<pid>`, with `k`
shortened likewise). The spec numbers trees, containers and lock files by the
first line that names them (the model's identities are integers, with `None`
0), so they need not fit TLC's integers.

| `ev` | Emitted | Fields | Model action |
|---|---|---|---|
| `lock_sh_attempt` | before the blocking `flock(SH)` | `k` | none (the spec records that `a` may hold `k`'s lock from here) |
| `lock_sh` | after it returned | `k`, `lock` | `LockSH` (`AcquireSH`) |
| `ensure_probe` | after the `stat` of the key, inside the trace mutex | `k`, `tree` (`0`: absent) | `Probe` |
| `stale_tmp` | before the tmp's removal and `mkdir`, when a tmp of the run's own pid is there (added by F289-C) | `e`, `tree` | none: the trace is rejected there |
| `extract_mkdir` | after `mkdir` of the tmp | `tree` | `TmpMkdir` |
| `extract` | after the first member (`partial`), the last (`whole`), the freeze (`frozen`) | `value`, `tree` | `Build` |
| `rename_publish` | after `renameat2`, inside the trace mutex | `res` (`success`, `EEXIST`), `tree` (success: the tree; EEXIST: the winner's) | `Publish` |
| `loser_extract`, `loser_remove_final` | the loser's `RemoveTree` of its tmp: contents partly removed, all removed, tmp unlinked | `loser_extract`: `value` (`partial`, `empty`), `tree`; `loser_remove_final`: `tree` (the tmp's) | `Build`, `LoserFinal` |
| `use` | the tree path is returned to the caller | `tree` | `Use` |
| `lock_ex_try` | after `flock(EX|NB)`, inside the trace mutex | `scope` (`sweep`, `key`), `k` (`key` only), `lock`, `got` | `TryGlobal`, `TryKey` |
| `old_trash_done`, `pass_done`, `own_trash_done` | as named | none | `OldDone`, `PassDone`, `OwnDone` |
| `mkdtemp` | after `mkdtemp` | `res` (`success` with `p`, `c`; `error_return`) | `CreateTrash`, `CreateTrashFail` |
| `retire`, `retire_done` | after each `renameat2` of an entry into the trash, inside the trace mutex; after the last | `e`, `res`; `c` unless `ENOENT`; `tree` if `success` | `Retire`, `RetireDone` |
| `remove_trash_open` | as `RemoveContents`/`RemoveTree` open the trash | `p`, `c` | `OpenTrash` (`OpenOld`, `OpenOwn`) |
| `remove_trash_child` | after each phase of a child: frozen to `partial`, to `empty`, to `gone` (a partial tmp starts at `empty`) | `c`, `e`, `tree`, `value` | `RemovePart` |
| `remove_trash_rmdir` | after the `rmdir` of the trash | `p`, `res`; `c` unless `ENOENT` | `RmdirTrash` |
| `release_ex` | inside the trace mutex, then the unlock | `scope`; `k` for `key` | `UnlockKey`, `UnlockGlobal` |
| `release_sh` | inside the trace mutex, then the unlock | | `Release` |
| `crash` | by the dying process itself, at a test-selected point, inside the trace mutex; it closes its lock descriptors there, then `_exit` | | `CrashOwner` |

The names are the model's `last` tuples (`formal/lane_rootfs_mkdtemp.tla`,
`lane_rootfs_sweep_lock.tla`); a mismatch between this table and the model is
settled in favour of the model, and the table is corrected.

## Order of events

The log order must be a linearization of the real effects, with no mutex taken
after the syscalls (formal/README-lane-rootfs-sweep-lock.md, "Future real-trace
emit contract"). Therefore:

- A syscall whose result depends on other actors (`ensure_probe`,
  `rename_publish`, `retire`, and the non-blocking `flock`) runs and logs
  inside one short exclusive `flock` of `<cache_root>/.trace.lock` (taken
  only when tracing, blocking, never held across another blocking call).
- A release is logged and its `LOCK_UN` made inside that mutex (`LOCK_UN`
  does not wait). Logged before an unlock made outside it, a key try between
  the line and the unlock is busy while the model's lock is free, and a
  correct run is rejected; inside it, whoever the unlock admits logs after it.
- The blocking `flock(SH)` cannot be inside that mutex (a sweeper holding the
  key's EX would need it to log). `lock_sh_attempt` is logged before it and
  `lock_sh` after. In the spec a `lock_ex_try` that reports busy where the
  model's key is free takes the `lock_sh` line of an actor whose attempt on
  that key is pending before the try, if that line is the actor's next
  (`T_EarlySH`): the effect of `flock(SH)` lies anywhere between the two
  lines. A `lock_sh` is valid only if no model actor holds that key's EX. No
  loop, no retry, no sleep.
- Crash is injected, not observed: the process logs `crash` at an
  environment-selected point (`DCFS_LANE_ROOTFS_CRASH_AT=<point>[:<n>]`,
  tracing builds only), inside the trace mutex, closes its lock descriptors
  there (each the last reference, so its lock goes, flock(2)), and calls
  `_exit`. Left to `_exit`, the locks would go after the line, in an order
  the kernel does not document, and a try in between would be busy where the
  model says free. A rename's crash point is before or after the syscall,
  never in it; no crash point lies between `flock(SH)`'s return and the
  `lock_sh` line.
- The model's keys are all there from the start (`SweepLockInit`), and a
  sweep tries every one, so every key of a trace has its lock file before
  the first sweep (a test's first lane of each key starts before any
  sweeper). Under a key's EX the sweep renames the key itself even when
  absent (`ENOENT`), and each tmp of that key present. A sweeper's EX try of
  its own key uses another open of the lock file, which its own SH makes
  busy (flock(2): separate opens "are treated independently").

## Checker and tests

- `formal/LaneRootfsTrace.tla` and `.cfg`: the trace-validation spec, no
  `VIEW`, constants from the trace as `MergeTrace.tla` does. Every record is
  consumed; an unknown event, a wrong identity or result, or a trace that
  stops with records left is rejected.
- `formal/trace_validate.sh`: a new line kind `DCFS-ROOTFS`, one trace per
  `<trace>`, as `DCFS-IDENT` is. `formal/trace_tests/testdata/rootfs_*.log`
  hand-written traces (labelled SYNTHETIC in their comments) test the spec
  itself: valid ones and one rejected per property (a lane that sees a
  partial tree, a sweep that retires a held key, two overlapping sweeps, a
  retire into an occupied destination, a busy try while no lock is held, a
  `lock_sh` under EX, an unknown event, a record after the actor's crash, a
  malformed record); README-lane-rootfs-sweep-lock.md, "Trace validation",
  lists them.
- F289-C's guest test `//third_party/debian:lane_rootfs_race_test` is a
  `tla_trace_test` over a `qemu_cc_test`'s unit guest: several extractors and
  lanes of one key race (winner, loser, EEXIST), sweepers race for the global
  lock (busy global), a busy key is skipped, crashes at selected points leave
  tmp and trash that a later sweep collects. The test fails if the trace shows
  no winner, no loser, no busy-key, no busy-global or no crash/old-trash
  event, so a run that raced nothing is no answer
  ([fail-no-answer](https://github.com/eatnumber1/groundrules/blob/main/docs/rules/process/fail-no-answer.md)). The mutants of
  `LaneRootfsTrace` (the model with a bug as in `known_bugs/`) must reject the
  traces of the matching code fault. Only `BugNoGlobal` is a constant of the
  model (`trace_tests/rootfs_no_global.cfg`); the retirement mutants of
  `known_bugs/LaneRootfsRetirementMutants.tla` replace actions, so each would
  need a trace spec of its own.
- `third_party/debian/lane_rootfs_extract.cc` gains the lock file, the lease,
  the sweep and the events; the CLI keeps printing the directory. Holding the
  lease across the lane's lifetime (exec of the lane command with the lock fd
  inherited) is the launcher wrap, foreman-5's step.

## Corrections by F289-T (2026-10-30)

Where the model or the order of events disagreed with the note as
dispatched, the text above was corrected: `a` is the bare pid (the model's
`Tmp`); every identity is a string the spec numbers; the field sets follow
the model's `last` tuples (`mkdtemp` `error_return`, `retire` and `rmdir`
fields by result, `release_ex` `k` only for a key); releases and the
crash's lock closes are made inside the trace mutex rather than logged
before an unlock outside it; the busy-try relaxation is `T_EarlySH`; the
trace's keys must all have lock files before the first sweep.

## The race test (F289-C)

`third_party/debian/lane_rootfs_race_test.cc` runs rounds on a fresh cache
root each, with two keys a and b (two tars of 20 directories of 20 files,
so that an extraction or a removal spans several scheduler ticks):

0. a's lock file is made (the test opens it with O_CREAT; the model's keys
   all have their lock from the start, "Order of events") and one lane of
   b runs, so b is an old version;
1. four lanes of a, two sweepers of a and three of b start together after a
   lock barrier (each child takes a shared flock of a file the test holds
   exclusive, then execs) and race: one publish wins and the others lose;
   sweepers race for the global lock and find a busy; one lane and one
   sweeper of a stop at a crash point that cycles with the round;
2. one at a time: a sweeper of b collects what phase 1 left; a lane of a
   crashes after its first member; a sweeper of b collects that tmp and
   retires the absent a (ENOENT); a sweeper of a crashes after its mkdtemp;
   a sweeper of b collects that trash as old trash;
3. a lane of a is held at its pause point `use` while a sweeper of b runs
   (a's key busy for another), then a sweeper of a is held at `global`
   while a sweeper of b tries the sweep lock (busy global).

Phases 2 and 3 make the crashes, the busy key of another and the busy global
certain in every round; phase 1's race adds its own and is where the
winner and the losers come from. Before phase 3, in 17 checked rounds, the
busy key of another and the busy global were each absent in about three,
two of them in a row once. Every round runs (a fixed experiment, not a
retry): two for the full race (three took 2885 s, too near the 3600 s limit),
one for the small race, and one, cut to the least that shows the bug, for the
witnesses that copy a round to the console (the faults and the busy global
against `BugNoGlobal`). The small race keeps real processes and every
feature (a held loser and a short phase 2 stand for phase 1's free race and
the full cleanup), so presubmit's checker still fails without one.

## Corrections by F289-C (2026-10-30)

Where the code needed what the text above did not say:

- **Output.** The race test's processes write their lines to one file per
  round (`DCFS_ROOTFS_TRACE` names it, opened O_APPEND, one write a line);
  the test reads it for the features and then copies it to `/dev/console`
  line by line, in the file's order, which is the order of the writes. The
  console cannot be read back by the guest test. `DCFS_ROOTFS_TRACE_NAME`
  names the trace (`t` without it).
- **Bodies on disk.** A remover must know how far a crashed tree got, to
  write the model's `value`s (a partial tmp starts at `empty`). The
  extractor records it on the tmp's root mode: `01700` after mkdir
  (`empty`), `01710` after the first member (`partial`), `0700` after the
  last (`whole`), the tar's final mode (`frozen`, never sticky). The
  removal phases (`RemovePhase`) mark `01710` and remove one entry
  (`partial`), remove the rest under that mark and only then mark `01700`
  (`empty`), then rmdir (`gone`); the loser's own tmp takes the same
  three. A removal cut short (a real crash, an error) leaves the mark of
  the model's state: the partial phase never makes the root `0700` first.
- **A stale tmp of the run's own pid**, left by a crashed run that had the
  pid, is removed before the mkdir, as before. The model has no step for
  it (`lane_rootfs_sweep_lock.tla`, Crash: "Restart/own-PID stale-tmp
  cleanup is not modeled"), so the extractor emits `stale_tmp` (`e`, its
  short name; `tree`), an event the trace spec has no action for: a trace
  that has it is rejected rather than passed. No test round recycles a
  pid.
- **Retire as a user.** rename(2) moves a directory to another parent only
  with write permission on it (EACCES, "needed to update the .. entry"),
  and a published tree has none. Inside the retire's trace-mutex section,
  under the key's EX, the sweep adds the owner's write bit to a directory
  without it before the rename. A real crash between the two (not an
  injected one) leaves a published tree with its owner's write bit, which
  the model does not have; no injected crash point lies there.
- **Retire's rename** is plain (flags 0), as the model's `Retire`, which
  has no collision guard. The code never meets an occupied destination (the
  trash is one this sweep just made, and the names of a sweep are distinct),
  so an `ENOTEMPTY` is returned as an error; the model keeps the action, as
  the witness of the retirement mutants.
- **Crash.** The extractor passes the closes of its own lock descriptors
  (the lease's SH, the sweep lock, a key's EX) to the crash hook, which runs
  them inside the trace mutex after the `crash` line, then `_exit(3)`. The
  points are `lock_sh`, `probe`, `extract_mkdir`, `extract_partial`,
  `extract_whole`, `extract_frozen` (also the one before the publish),
  `publish`, `loser_partial`, `loser_empty`, `loser_final`, `use`,
  `global`, `old_trash_done`, `mkdtemp`, `key_try`, `retire`,
  `retire_done`, `release_key`, `pass_done`, `trash_open`, `trash_child`,
  `trash_rmdir`, `own_trash_done`, each after the line of its step.
- **Pause points.** `DCFS_LANE_ROOTFS_PAUSE_AT=<point>:<fifo>` (testonly,
  tracing only) holds the process at the first time it reaches crash point
  `<point>`, outside the trace mutex. The test holds the FIFO's read end
  (nonblocking, `testonly/pause_gate.h`) before it starts the process; at
  the point the process opens the FIFO for writing, writes one byte and
  polls for `POLLERR`, which the test's close of the read end gives. The
  test polls the FIFO and the process's pidfd together, so a process
  that ends before its point fails the test at once. No timer.
- **A failed mkdtemp** ends the sweep (`CreateTrashFail`, then the global
  release) and is returned: the program exits 1.
- **Faults.** `DCFS_LANE_ROOTFS_FAULT` (`no_global`, `no_key_lock`), read
  only by the testonly recorder, makes the sweep's global or key try
  "get" without a flock; the checker rejects their traces at that `got`,
  or, without the key lock, at a lane's `lock_sh` that the missing EX did
  not stop.
- **tla_trace_test** takes `rootfs_cfg` (as `tla_trace_log_test` does),
  for the guest test against `BugNoGlobal`.
