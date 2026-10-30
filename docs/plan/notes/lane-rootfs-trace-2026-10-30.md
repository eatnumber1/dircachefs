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
([design from intent](/docs/rules/process/design-from-intent.md))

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
`a` (the actor: `p<pid>`; a pid is not reused inside a test), and the fields
below. Identities are the file's own: `tree`/`c` is `<st_ino>.<btime_ns>` of
the directory (btime so a reused inode number is a new identity), `lock` the
`st_ino` of the lock file (never unlinked, so stable), `p` the trash path
relative to the cache root, `k` the key (`<sha256>-v<N>`, shortened to its
first 8 hex digits plus the version in the trace by the emitter), `e` a
basename (`k` or `k.tmp.<pid>`).

| `ev` | Emitted | Fields | Model action |
|---|---|---|---|
| `lock_sh_attempt` | before the blocking `flock(SH)` | `k` | none (the spec records that `a` may hold `k`'s lock from here) |
| `lock_sh` | after it returned | `k`, `lock` | `LockSH` |
| `ensure_probe` | after the `stat` of the key, inside the trace mutex | `k`, `tree` (`0`: absent) | `Probe` |
| `extract_mkdir` | after `mkdir` of the tmp | `tree` | `TmpMkdir` |
| `extract` | after the first member (`partial`), the last (`whole`), the freeze (`frozen`) | `value`, `tree` | `Build` |
| `rename_publish` | after `renameat2`, inside the trace mutex | `res` (`success`, `EEXIST`), `tree` (success: the tree; EEXIST: the winner's) | `Publish` |
| `loser_extract`, `loser_remove_final` | the loser's `RemoveTree` of its tmp: contents partly removed, all removed, tmp unlinked | `value` (`partial`, `empty`), `tree` | `Build`, `LoserFinal` |
| `use` | the tree path is returned to the caller | `tree` | `Use` |
| `lock_ex_try` | after `flock(EX|NB)`, inside the trace mutex | `scope` (`sweep`, `key`), `k`, `lock`, `got` | `TryGlobal`, `TryKey` |
| `old_trash_done`, `mkdtemp`, `pass_done`, `own_trash_done` | as named | `p`, `c`, `res` | as named |
| `retire`, `retire_done` | after each `renameat2` of an entry into the trash, inside the trace mutex; after the last | `e`, `c`, `tree`, `res` (`success`, `ENOENT`, `ENOTEMPTY`) | `Retire`, `RetireDone` |
| `remove_trash_open`, `remove_trash_child`, `remove_trash_rmdir` | as `RemoveContents`/`RemoveTree` open the trash, take a child through its phases, and `rmdir` it | `p`, `c`, `e`, `tree`, `value`, `res` | `OpenTrash`, `RemovePart`, `RmdirTrash` |
| `release_ex` | BEFORE the unlock | `scope`, `k` | `UnlockKey`, `UnlockGlobal` |
| `release_sh` | BEFORE the unlock | | `Release` |
| `crash` | by the dying process itself, at a test-selected point, then `_exit` | | `CrashOwner` |

The names are the model's `last` tuples (`formal/lane_rootfs_mkdtemp.tla`,
`lane_rootfs_sweep_lock.tla`); a mismatch between this table and the model is
settled in favour of the model, and the table is corrected.

## Order of events

The log order must be a linearization of the real effects, with no mutex taken
after the syscalls (formal/README-lane-rootfs-sweep-lock.md, "Future real-trace
emit contract"). Therefore:

- A release is logged BEFORE the unlock, so whoever the unlock admits logs
  after it.
- A syscall whose result depends on other actors (`ensure_probe`,
  `rename_publish`, `retire`, and the non-blocking `flock`) runs and logs
  inside one short exclusive `flock` of `<cache_root>/.trace.lock` (taken
  only when tracing, blocking, never held across another blocking call).
- The blocking `flock(SH)` cannot be inside that mutex (a sweeper holding the
  key's EX would need it to log). `lock_sh_attempt` is logged before it and
  `lock_sh` after. In the spec a `lock_ex_try` that reports busy is valid if
  the lock is held in the model or some actor has an attempt pending for it;
  a `lock_sh` is valid only if no model actor holds that key's EX. No loop,
  no retry, no sleep.
- Crash is injected, not observed: the process logs `crash` at an
  environment-selected point (`DCFS_LANE_ROOTFS_CRASH_AT=<point>[:<n>]`,
  tracing builds only) and calls `_exit`. The OFDs close at that exit, after
  the line. A rename's crash point is before or after the syscall, never in it.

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
  retire into an occupied destination, a busy try while no lock is held).
- F289-C's guest test `//third_party/debian:lane_rootfs_race_test` is a
  `tla_trace_test` over a `qemu_cc_test`'s unit guest: several extractors and
  lanes of one key race (winner, loser, EEXIST), sweepers race for the global
  lock (busy global), a busy key is skipped, crashes at selected points leave
  tmp and trash that a later sweep collects. The test fails if the trace shows
  no winner, no loser, no busy-key, no busy-global or no crash/old-trash
  event, so a run that raced nothing is no answer
  ([fail-no-answer](/docs/rules/process/fail-no-answer.md)). The mutants of
  `LaneRootfsTrace` (the model with a bug as in `known_bugs/`) must reject the
  traces of the matching code fault.
- `third_party/debian/lane_rootfs_extract.cc` gains the lock file, the lease,
  the sweep and the events; the CLI keeps printing the directory. Holding the
  lease across the lane's lifetime (exec of the lane command with the lock fd
  inherited) is the launcher wrap, foreman-5's step.
