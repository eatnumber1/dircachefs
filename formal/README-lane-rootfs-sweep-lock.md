# Lane-rootfs sweep-lock continuation

**Implemented and checked by real traces (F289-C).** The protocol below is
the code of `third_party/debian/lane_rootfs_extract.cc` (`Lease::Take`,
`Lease::Ensure`, `Lease::Sweep`); its racing processes' traces are checked
against the model by `//third_party/debian:lane_rootfs_race_test` ("Real
traces" below). Holding the lease across a lane's life is the launcher's
(foreman-5). This ruling supersedes concurrent trash removal in
[the historical checkpoints](README-lane-rootfs.md). Their actions and raw
semantic-red evidence are retained. The model is
`lane_rootfs_sweep_lock.tla`; no runtime/cache operations are performed here.

## Protocol and action map

Persistent O_CREAT `<key>.lock` and `.sweep.lock` are never unlinked. This
leaks one zero-byte file per image version plus one global file. `SweepLockInit`
abstracts their successful creation, injective stable inode identities and
an empty tree/trash namespace; it is not a model of failed O_CREAT.

| Actions | Effect / code (`third_party/debian/lane_rootfs_extract.cc`) |
|---|---|
| `AcquireSH` | `Lease::Take`: caller lifetime SH, before Ensure, no upgrade/revalidation |
| `EnsureStep`, underlying `Probe` | `Lease::Ensure`'s probe; an existing hit has no extraction |
| `TmpMkdir`, `Build` through partial/whole/frozen | `Lease::Ensure`: mkdir, first member, last member, `Unpacker::Finish`; whole AND frozen before publication |
| `Publish`, loser `Build`, `LoserFinal` | `Lease::Ensure`, `Lease::RemoveOwnTmp`: NOREPLACE winner/EEXIST loser; own-tmp incremental cleanup |
| `Use`, `ReleaseDependency` | `Lease::Use`; `~Lease`, the last owner's SH release |
| `TryGlobal` | `Lease::Sweep`: EX\|NB on `.sweep.lock` after Ensure; busy skips whole opportunity, no retry |
| `OpenOld`, `RemoveTrashPart`, `RemoveTrashParent`, `OldDone` | `Lease::SweepHeld`, `Lease::RemoveTrash`, `RemovePhase`: remove every pre-existing trash parent before allocation; partial removal crash prefixes |
| `CreateTrash`, `CreateTrashFail` | `Lease::SweepHeld`'s mkdtemp: fresh unused pathname/fresh container, or failed opportunity |
| `TryKey`, `RetireEntry`, `FinishRetire`, `UnlockKey` | `Lease::TryKey`, `Lease::Retire`: once-per-key EX\|NB, busy skips key; atomic retirement of full source basenames, then key unlock |
| `PassDone`, `OpenOwn`, removal, `OwnDone` | `Lease::SweepHeld`: finish own trash removal while retaining global EX |
| `UnlockGlobal` | `Lease::Sweep`: global release LAST; lane's lifetime SH still held |
| `CrashOwner` | Last-close of this independent actor's SH/key/global OFDs, disk retained (the testonly crash points close them, `Lease::CrashPoint`) |

The extractor actions are reused by EXTENDS from the executed mkdtemp
diagnostic, **not its old sweep Step/Next**. `SweepLockNext` selects only
the new framed wrappers and sweep actions. The first version used a named
INSTANCE; the repository frame analyzer rejected its SubstInNode, so this
uses the existing EXTENDS convention without changing that checker.
Recursive removal is `RemoveContents` and `RemoveTree`, not an atomic
recursive-delete syscall; the phases the model's bodies count are
`RemovePhase`'s, recorded on the root's mode (the design note, "Corrections
by F289-C").

`mkdtemp(3)` ([documentation supplied by Main](
https://man7.org/linux/man-pages/man3/mkdtemp.3.html)) guarantees uniqueness
against existing pathnames, not permanent pathname history. Removed paths
may recur; neither tree nor container object identity is recycled.

Global EX orders sweepers only. It never substitutes for per-key EX or
excludes caller SH. Own-current key is visited too and its EX try is busy
because of SH, not a special skip. After retirement a later SH/Ensure may
extract a fresh generation. No release/revalidate/reensure loop exists.

## Enumeration, errors and crashes

`oldPaths` snapshots existing trash entries on successful global acquisition.
In the fixed protocol only crashed/completed sweeps can have left them.
No live valid actor can create/remove/retire into that namespace until the
holder finishes. Each selected path is fully cleaned before the next.
Afterwards a fresh container is allocated. Each key is tried once per pass;
its entries are snapshotted under key EX, so no SH builder can add one until
retirements finish. These finite snapshots abstract enumeration, not a
production allocation/memory bound. Future code must visit every entry
without silently omitting candidates; a crash may leave any visited prefix.

Every retirement is a separate atomic rename, before OR after crash, never
torn. It records absent source/parent ENOENT or occupied-destination
ENOTEMPTY without assuming success as a guard. Under correct locks a
present source has a retained fresh destination parent and an unused own
basename: EX excludes builders, global EX excludes another sweeper, and
one pass visits each key once. Absent published key can normally yield
ENOENT. Recursive removal opens an identity, removes children incrementally,
then resolves the pathname for final rmdir. Missing cleanup paths are fine.
Final rmdir is attempted only after the opened directory is empty, not as
a fictional early successful recursive deletion.

Only valid cache participants, same filesystem renames, fresh live inode
identities, valid key/tmp/trash namespaces and normal syscall behavior are
assumed. External mutation, corruption, filesystem/resource errors beyond
mkdtemp failure, reboot/power-loss/fsync durability are outside this model.
Errors are not silently converted into a completed lane Ensure.

[flock(2)](https://man7.org/linux/man-pages/man2/flock.2.html), DESCRIPTION,
says locks are associated with an open file description (OFD). Separate
opens are independent: incompatible locks can conflict even in one process.
Descriptors duplicated by `dup` or `fork` share a lock, released by explicit
`LOCK_UN` on any duplicate or "when all such file descriptors have been
closed." Closing just one shared reference need not release the lock.

Crash can occur in every actor phase, releasing only that actor's independent
OFDs. Disk persists, including orphan tmp and partial trash. There is no
restart of a crashed PID or pre-build stale-own-tmp cleanup yet. A surviving
dependent child MUST retain the same actual SH OFD: model the lifetime owner
as alive until its last dependent reference closes. A parent's death with a
surviving child is NOT this last-close `CrashOwner`. This is an explicit
lifetime abstraction, not a proved fork/dup reference graph; future code
and trace supervisor observations must establish it.

## Checks and limits

The safety config starts empty, with two a lanes/builders and two b
sweepers, four fresh tree identities, two fresh containers, and one reusable
trash pathname. Each actor has one Ensure opportunity; each sweeper one
sweep opportunity. A shared pathname deliberately allows reuse after
completed/crashed sweeps. Per-actor supplies remove arbitrary allocation
label permutations but keep competing SH extraction/publication. There is
no symmetry, state constraint, seeded orphan or one-step extraction.
The safety-only `SafetyView` drops output-only `last` and dead actors'
saved locals. Their references are already zero and no action can use those
locals again. All disk identities, live locals, bounds and collision history
remain; every invariant is insensitive to the omitted values. This is not
a path-nonreuse assumption or an invariant assumed as a transition guard.
Trace checking must not use this VIEW. A separate two-actor config records
action coverage without the four-actor run's expensive cost statistics.
Identity exhaustion disables only allocation, not crashes or retirement.
Terminal/budget-exhausted states are allowed (`CHECK_DEADLOCK FALSE`).

The invariants check frozen current use, frozen published keys, live tmp
namespace retention, every sweeper's current against ALL sweeps, stable
SH/EX exclusion, one actual global holder and retirement collisions. A
first SH on an absent key is not yet an observation. Finite bounds are not
a parametric theorem or universal cleanup guarantee.

The full-consumption trace spec is tested on SYNTHETIC traces ("Trace
validation" below) and checks the code's real traces ("Real traces"). The
conditional suffix collection check is described below; it does not
establish unconditional collection during arbitrary churn or crashes.

The four-actor run passed with 27,041,709 generated / 5,164,351 distinct
states, depth 71, zero queued, TLC status 0. TLC's fingerprint-collision
estimate is 2.9E-6 (optimistic 6.1E-6): this finite graph is complete up to
TLC fingerprint collision, not a collision-free result or universal theorem.
The initial unprojected run
timed out at 900 seconds with 3,188,741 distinct states and an unfinished
queue: it is not evidence of a complete proof. The initial projected run
took 743 seconds; the final EXTENDS-based run produced the same counts in
357 seconds with the documented largest resource class. Counts come from
the actual TLC test log, read with Read/Grep;
test-time command logs are listed in `.review/F289-sweep-lock-report.md`.

The smaller two-actor graph passed with 1,003 distinct states, depth 36.
Its coverage has no `OpenOld`: one sweeper with one opportunity cannot
clean a previous crashed sweep. This is a coverage limit, not a reason to
remove crash or cleanup actions from the four-actor model.
An old-trash reachable path is `CreateTrash -> CrashOwner`, then another
sweeper's `TryGlobal -> OpenOld`; this is not a measured coverage census.

`LaneRootfsSweepLockScenario.tla` supplies two selected schedules, not more
exhaustive graphs. The positive completes 62 transitions (63 states), with
legitimate reuse after completed cleanup, competing publication/EEXIST,
re-extraction and busy global admission. `Completes` under weak fairness
of the selected next action rejects a prematurely stopped prefix. This
is schedule-completion fairness, NOT garbage-collection liveness.

The negative changes only global admission in the protocol model. A paused
s1 allocates trash.P/container 1; s2 cleans that old-looking parent and
reuses trash.P as fresh container 2. Competing SH builders publish/lose;
s2 retires a, and a later SH Ensure rebuilds it. s1's stale destination
now reaches container 2's occupied a basename. TLC reports the specific
`RetirementDestinationAvailable` violation, status 12, 56 distinct states,
depth 56. Both callers retain correct current SH and all key EX checks.
The positive schedule differs where fixed global exclusion requires it;
neither schedule is sold as a same-schedule unrestricted proof. Bounds
allow two Ensures/two sweeps, five fresh trees, two containers/one path;
there is no VIEW, identity recycling, seeded state or invariant flag check.

### In-place removal and live-tmp sensitivity

`known_bugs/LaneRootfsRetirementMutants.tla` leaves the approved baseline
module, guards and nine invariants unchanged. `Mutation = "none"` selects
exactly `SweepLockNext`; `"inplace"` and `"tmp"` replace only the indicated
retirement/selection actions. These are diagnostic model variants, not
runtime fixes. `LaneRootfsRetirementScenario.tla` selects executable
witnesses by conjoining dispatch with that protocol's Next. No safety
VIEW or state constraint is used. `Completes` with selected-action weak
fairness rejects truncated positive prefixes, not general GC starvation.

All four configs start empty with actors l1/s1, keys a/b, fresh trees 1/3,
one container/one pathname, one Ensure each and one sweep. The paired
positive uses the same bounds and scenario, not an unrestricted graph.

- `remove_inplace`: l1 builds, freezes and publishes a, then releases SH.
  s1 ensures b, holds global EX and acquires a's key EX. `InPlaceEntry`
  changes tree 1 from frozen to partial while root a still names it.
  TLC reports `PublishedKeyWholeFrozen`, status 12 at state 23 (22 steps).
  No actor holds SH on a. The intended wrong operation is `RemoveTree(key)`
  instead of rename-to-trash: `RemoveContents:113-133` makes directories
  writable/removes members before `RemoveTree:375` unlinks the parent.
  Partial, empty and final-unlink phases are separate and permit crash
  prefixes in the variant's Next. The first partial phase already fails;
  this witness does not claim execution of its later phases or a crash.
  `inplace_control` uses the identical call schedule, atomically retires a
  while frozen, and finishes incremental trash cleanup: 33 transitions.
- `skip_tmp_ex`: l1 retains a's SH in build pc `whole`, with tree 1 partial
  at a.tmp.l1. s1 ensures b and holds global EX. The variant's busy-key
  selection explicitly enumerates only tmp basenames and enters retirement
  without EX; it does not silently keep the baseline busy skip. Unchanged
  `RetireEntry` really renames a.tmp.l1 into container 1, losing the live
  builder's namespace. TLC reports `HeldDependencyTreeNeverRemoved`, status
  12 at state 18 (17 steps). No general key EX bypass or early SH release
  exists. `tmp_control` instead skips that entire busy key and completes
  the SAME builder's whole/freeze/publish/use: 26 transitions. Its schedule
  necessarily omits the forbidden tmp rename; the pre-try prefix is shared.

The proposed contract requires per-key EX before enumerating/retiring ANY
key or associated tmp, including a live extraction's `Ensure:442-457`
namespace. Global EX excludes sweepers, not builders. Published keys must
stay whole AND frozen until atomic namespace retirement, even with no
current readers. Only trash may be recursively changed afterwards. Current
source is `third_party/debian/lane_rootfs_extract.cc`, which implements the
sweep and locks (F289-C). The controls do not model restart's stale-own-tmp
cleanup; the extractor still removes a tmp of its own pid before its mkdir,
and emits `stale_tmp` for it, an event the trace spec has no action for, so
a trace with one is rejected.

Unmasked test-time output for both exact invariant failures was retained
before `expect_violation` registration; final tests still emit raw TLC
counterexamples. Both positives report TLC 0 and completion, 34/27 distinct
states respectively, with optimistic fingerprint estimate 0.0 as printed
by TLC (not a collision-free theorem). Logs are indexed in
`.review/F289-two-mutants-report.md`. No new full baseline graph is claimed;
unlink-lock, inherited-OFD refinement and trace work remain pending.

The historical five witnesses now expect their exact semantic violations,
after the fixed four-actor result, retaining the original first-red logs
and history. The synthetic fixtures ("Trace validation") are NOT real
trace evidence; the real traces are F289-C's ("Real traces"). No
self-review or acceptance is implied by this document.

## Conditional collection in a stabilized suffix

`LaneRootfsLiveness.tla` reuses the baseline filesystem and lock actions.
Its explicit admissible start contains frozen old generation a/1, frozen
current b/2, crashed builder o's partial a.tmp.o/3 and partly removed
crash-trash generation 4 in container 1. Holder h initially retains a's
independent SH; fairness releases it. This is a suffix snapshot, NOT an
empty-start reachability theorem or a full inherited-child OFD graph.
The module describes a construction of these disk effects under SH/EX.
The cleanup reachability test must actually remove generation 4; the
positive checks each fixed garbage generation, not merely an empty start.

`GenerationCollected` says each particular collectible generation leads
to body gone and absence from every root/trash entry. Collectibility is
stable here: no future caller requests a; no new garbage is added.
`CrashParentCollected` also requires actual removal of the initial parent.
`RecurringEnsures` independently checks infinitely recurring future probes,
including after collection. There is no impossible finite-budget premise.

Each collector slot denotes successive SEPARATE external invocations:
SH, existing-key Ensure hit, use, one nonblocking sweep try, release SH.
Busy global skips the WHOLE opportunity; busy key skips that key. There
is no retry inside an invocation and no fairness that a particular actor
wins global. Stable current b is held through its collector's whole sweep.
No crashes interrupt this suffix; finitely many preceding crashes can
leave the explicitly modeled partial tmp/trash. Infinite crashes, churn,
forever-current generations and permanent holds have no guarantee.
Successful allocation/syscalls and complete finite enumeration are suffix
environment assumptions, not new runtime error handling or protocol fixes.

`EnvironmentFairness` is weak fairness of h's dependency release, each
slot's future SH/Ensure admission, and unreachable-identity bookkeeping.
`FairSuffix` adds weak fairness of each caller's LOCAL work. Each admitted
pass has finitely many paths/keys/entries and decreasing removal phases;
local fairness therefore entails enumeration/cleanup progress, rather than
assuming deletion or the desired temporal property as fairness. Different
actors may win each time; shared collection, not personal victory, follows.
`StarvingSuffix` drops ONLY s2 local fairness, keeping s1 and admission fair.
The unfair-suffix and selective-starvation tests require TLC's exact temporal
violation, never deadlock or parse failure.

Only unreachable EMPTY container labels are recycled: no pathname, child,
or saved actor reference may name one. `ForgetContainer` removes only its
used-identity bit; it cannot remove garbage. For each reuse, choose a fresh
concrete container and extend the identity renaming: all reachable equality
tests and baseline guards/effects agree. Conversely any fresh allocation
can use a free slot. Two slots cover the removed-old open reference plus
fresh allocation; fair completed callers erase stale locals. Invocation
counters/OFD acquisition labels reset only after last release. These are
alpha abstractions of dead history, not baseline safety-model changes;
tree generations are NEVER recycled. `LiveView` and fairness subscripts
exclude output-only `last`: observation-only steps cannot count as progress.
Future code/emission must establish these environment/lifetime contracts;
this bounded conditional check is not evidence that it already does.

## Trace validation

`LaneRootfsTrace.tla` and `LaneRootfsTrace.cfg` check a trace against
`lane_rootfs_sweep_lock.tla` (F289-T; the design and the event table are
in `docs/plan/notes/lane-rootfs-trace-2026-10-30.md`). Each line selects
one action of `SweepLockStep`, by its `ev` and the `last'` observation the
model writes for it; the spec adds no action. The constants come from the
trace: actors, keys, paths, trees, containers and lock files, with
unbounded Ensure and sweep budgets. There is no `VIEW`; every invariant of
the four-actor configuration is checked in every state.
`formal/trace_validate.sh` reads `DCFS-ROOTFS <trace> <json>` lines, one
trace per `<trace>` with no begin line, and accepts a trace only if TLC's
depth is its number of lines plus one: every record consumed.

```sh
bazel test $(bazel query 'filter("^//formal:trace_rootfs_", //formal:all)')
```

The one relaxation of the line order: a blocking `flock(SH)` cannot run
inside the trace mutex, so its effect lies anywhere between the actor's
`lock_sh_attempt` line and its `lock_sh` line. A key try that reports busy
where the model's key is free may take a pending actor's `lock_sh` first
(`T_EarlySH`), if that line is the actor's next one. Then the depth of a
rejected trace counts that early line, so the first line the validator
names may be one later than the real first unexplained line when an early
`lock_sh` lies beyond it.

`formal/trace_tests/testdata/rootfs_*.log` are SYNTHETIC, hand-written
traces. They sit in a `testdata/` directory, unlike the older
`trace_tests/*.log`, so that the commit that adds them holds only test
files: the test-first check (`IsTestFile` in `tools/test_first.cc`) counts
a file under `testdata/` as test data and one directly in `trace_tests/` as
code.

| Test | Shows |
|---|---|
| `trace_rootfs_cold_test` | valid: one lane, cold cache |
| `trace_rootfs_race_test` | valid: winner and EEXIST loser, the loser's cleanup |
| `trace_rootfs_sweep_test` | valid: a sweep, a key busy for a lane, its own busy, one retired, own trash removed |
| `trace_rootfs_busy_global_test` | valid: a second sweeper's global try is busy |
| `trace_rootfs_crash_trash_test` | valid: crashed sweep's trash and crashed extraction's tmp, collected later |
| `trace_rootfs_attempt_busy_test` | valid: a busy key try between an attempt and its `lock_sh` (`T_EarlySH`) |
| `trace_rootfs_mkdtemp_fail_test` | valid: a failed mkdtemp ends the sweep |
| `trace_rootfs_use_partial_test` | rejected at a `use` of a partial tree |
| `trace_rootfs_retire_held_test` | rejected at a `retire` after a busy try (a lane holds the key) |
| `trace_rootfs_two_sweeps_test` | rejected at a second global `got` |
| `trace_rootfs_collision_test` | rejected at a `retire` with `ENOTEMPTY` into an empty trash |
| `trace_rootfs_busy_unheld_test` | rejected at a busy key try, no holder, no pending attempt |
| `trace_rootfs_sh_under_ex_test` | rejected at a `lock_sh` while a sweeper holds the key's EX |
| `trace_rootfs_unknown_event_test` | rejected at an unknown event |
| `trace_rootfs_leftover_test` | rejected at a record of a crashed actor |
| `trace_rootfs_malformed_test` | rejected at a record without its actor |
| `trace_rootfs_unparsable_test` | a line that is not JSON fails the validator (TLC error) |
| `trace_rootfs_busy_global_no_global_test` | the busy-global trace against `BugNoGlobal` (`trace_tests/rootfs_no_global.cfg`): rejected at the busy try |
| `trace_rootfs_two_sweeps_no_global_test` | the two-sweeps trace against `BugNoGlobal`: valid, since that model's sweep always gets and the invariant is vacuous |

No trace test shows `GlobalSweepExclusive` rejecting a trace (the
no-global two-sweeps test is valid): no
configuration of the model lets it fail. In the real model `TryGlobal`
sets a sweeper's `global` only when no other sweeper holds it, so the
two-sweeps trace is rejected at the second try (`trace_rootfs_two_sweeps_test`),
before the invariant is checked; under `BugNoGlobal` it sets `global`
for nobody (`lane_rootfs_sweep_lock.tla`, `TryGlobal`), so the invariant
holds in every state and the two-sweeps trace is valid there. A variant in
which the invariant could fail needs a new bug constant in
`lane_rootfs_sweep_lock.tla` (a try that gets the lock while another
sweeper holds it), a change to the model this step does not make.

What the model asks of the emitter, beyond the design note's table (the
note lists them under "Order of events"):

- A release (`release_sh`, `release_ex`) is logged and its `LOCK_UN` made
  inside the trace mutex, and a crash is logged and its lock descriptors
  closed inside it before `_exit`. Logged before an unlock made outside the
  mutex, a key try in between sees the lock still held while the model's is
  free; the trace is then rejected though the code is right.
- A trace's keys are the model's `Keys`, all present from the start
  (`SweepLockInit`). A sweep tries every key of the trace, so every key's
  lock file exists before the first sweep.
- Under a key's EX the sweep renames the key itself even when absent
  (`ENOENT`), and each tmp of that key present.
- The EX try of a sweeper's own key uses another open of the lock file, so
  its own SH makes it busy (flock(2), DESCRIPTION: separate opens "are
  treated independently").
- No crash point lies between `flock(SH)`'s return and the `lock_sh` line.

A synthetic trace is not evidence about the code; the real traces are
below.
`known_bugs/LaneRootfsRetirementMutants.tla` (in-place removal, live-tmp
retirement) has no trace-spec variant: it replaces the model's retirement
actions, and a variant would need its own trace spec over them. Only
`BugNoGlobal` is a constant of the model.
`RmdirTrash`'s `ENOENT` and `ENOTEMPTY` results, which correct locking does
not reach, are in the spec but in no valid trace.

## Real traces

`third_party/debian/lane_rootfs_extract.cc` emits the events through
`lane_rootfs_events.h` (a no-op in production; the testonly program's
recorder, `testonly/lane_rootfs_recorder.cc`, writes them when
`DCFS_ROOTFS_TRACE` names an output, and only it has the crash points,
`DCFS_LANE_ROOTFS_CRASH_AT`, the pause points, `DCFS_LANE_ROOTFS_PAUSE_AT`,
and the code faults, `DCFS_LANE_ROOTFS_FAULT`).
`third_party/debian/lane_rootfs_race_test.cc` runs, in a unit guest, rounds
of extractors, lanes and sweepers of two keys as separate processes on one
cache root (the design note, "The race test"), and fails unless the
rounds' traces show a winner, an EEXIST loser, a busy key another holds, a
busy global, crashes whose leftovers a later sweep collects and a retire
ENOENT.

| Test (size, measured alone) | Shows |
|---|---|
| `//third_party/debian:lane_rootfs_race_test` (enormous, 1300 s) | every round's real trace is valid (two rounds, two vCPUs) |
| `//third_party/debian:lane_rootfs_race_small_test` (medium, 60 s) | the small race's one round of 107 events is valid |
| `//third_party/debian:lane_rootfs_race_fault_no_global_test` (small, 18 s) | the code without the sweep lock: rejected at the overlapping sweep's `got` |
| `//third_party/debian:lane_rootfs_race_fault_no_key_lock_test` (small, 17 s) | the code without the key lock: rejected at a key `got` while an actor holds the key shared, or at a lane's `lock_sh` while a sweep's try got the key (either) |
| `//third_party/debian:lane_rootfs_race_model_no_global_test` (small, 13 s) | the correct code's busy global try against `BugNoGlobal`: rejected there |

Presubmit (small and medium) runs the small race and the three witnesses;
the full race is CI's. The witnesses run the least that shows their bug (a
sweeper of one key held at the sweep lock while a sweeper of the other tries
it, or a lane held after its use while a sweeper runs; 37 to 46 events, TLC
rejects at the 20th or 22nd) and reject at the events their regexes name.
The small race has real processes, every phase held or run one at a time,
and fails (`EXPECT_GT` on each) unless its trace shows a winner, an EEXIST
loser, a busy key of another, a busy global, a crash, a leftover collected and
a retire ENOENT: the features of the full race, bar phase 1's free race and
the chance interleavings it gives. Its latest run: 107 events, TLC 51 s, 2
winners, 1 loser, 1 busy key of another and 3 of the sweeper's own, 1 busy
global try, 1 crash with its leftover collected, 1 retire ENOENT and no
ENOTEMPTY.

In the latest run of the full race: 2 of 2 rounds valid, 296 and 293 events,
TLC 10 min 43 s and 10 min 44 s each (1300 s the test), no `T_EarlySH` step.
Three rounds took 2885 s in an earlier run, too near the 3600 s limit to
guard, so the race has two. The guest's features over those two rounds (a
separate run of the same guest): 10 winners, 8 losers, 5 busy keys of another
and 16 of the sweeper's own, 6 busy global tries, 7 crashes with 7 leftovers
collected, 3 retire ENOENT and no ENOTEMPTY (the code cannot produce one).
Phase 3 of each round (a testonly pause point, `DCFS_LANE_ROOTFS_PAUSE_AT`)
makes a busy key of another and a busy global certain; phase 1's free race
adds its own. The model's retirement mutants
(`known_bugs/LaneRootfsRetirementMutants.tla`) still have no trace spec.

## Real-trace emit contract

The trace spec above follows `GateTrace.tla`/`MergeTrace.tla`; its runner
is `formal/trace_validate.sh`, not `tools/gate_trace_validate*`, whose
action-map parser is gate-shaped. It verifies full depth, not merely a
TLC-valid prefix.

Every versioned event needs non-reused actor/incarnation and operation IDs,
key, tree generation, permanent lock inode, actual OFD/reference ownership,
container identity AND pathname, phase, actual outcome, and invocation/
completion interval or an equally justified effect-order mechanism.

| Event | Actual observation / future emit point |
|---|---|
| `lock_sh` | Proposed successful caller SH, before probe; failed/error acquisition is not a holder |
| `lock_ex_try` | Proposed scope key/sweep, actual success/busy/error; busy global skips whole opportunity |
| `ensure_hit` / missing | Actual Ensure:413-420 under caller SH; missing is not use |
| `extract` | Ensure:444 mkdir, 455 bounded member placement, 457 completion/freeze; distinguish partial/whole/frozen and errors |
| `rename_publish` | Ensure:469-478 actual success/EEXIST/error, same tree identity; loser cleanup must be observed |
| `mkdtemp` | Proposed successful unused-path/fresh-container creation or actual failure |
| `retire` | Proposed per-basename rename under key EX; success versus absent source/parent or collision |
| `remove_trash` | Proposed open/chmod/child/final-rmdir phases; actual partial/final/ENOENT/error, not intent as completion |
| `use`, `unlock`, dependency/reference events | Proposed actual first use and last dependent reference; key/global OFD identity and scope |
| `crash` | Supervisor-observed death/last-close and surviving child references, never just SIGKILL intent |

Do not derive effect order from a logging mutex taken only AFTER concurrent
syscalls: that order can reverse filesystem effects. Retain invocation and
completion intervals, actor order, observations and crash/OFD evidence; the
future checker must find a legal linearization consistent with real-time
precedence. Overlapping calls may be ordered either way only when their
observations allow it. A crash during a rename has before/after outcomes,
not a torn rename. Unobserved calls/effects or ambiguous incomplete capture
must reject or be explicitly resolved by supervisor evidence, never skipped.
Do not serialize whole Ensure/acquire/sweep operations to fake race coverage.

Reject unknown/malformed/dropped records, wrong identities/results, accepted
prefixes and unexplained state changes. Require every capture record consumed
and schema/version/end-of-capture completeness checks. Label all invented
positive/negative fixtures SYNTHETIC. The eventual real integration test must
race several extractors/lanes/sweepers and consume actual winner, loser,
busy-key, busy-global and crash/old-trash-cleanup observations through TLC.
It landed with the runtime implementation (F289-C, "Real traces" above);
fixtures alone could not justify a cross-check claim.
