# Lane-rootfs: historical counterexamples

**F289 is not complete.** The original checkpoint demonstrates races in the
naive proposed locking/sweeping protocol. It is neither a model of all the
current extractor nor a proof of a fixed protocol. No runtime/cache code
changes. **The remainder of this document records superseded checkpoints.**
The current global sweep-lock ruling and its bounded safety result are in
[the continuation](README-lane-rootfs-sweep-lock.md). The five historical
semantic reds now expect their exact violations, after that fixed result;
their original raw-red evidence is unchanged.

The preceding ruling replaced flat `trash.K.pid` with a per-sweep mkdtemp
container and preserves complete source basenames. The executed schedule in
`//formal:lane_rootfs_mkdtemp_reuse_test` still fails the required naming
obligation for **pathname-based retirement**, with TLC status **12**. Another
sweeper deletes an active parent; mkdtemp later reuses its pathname for a
different directory. The stale sweeper then reaches an occupied destination.
That checkpoint stopped at the counterexample. Main subsequently approved
persistent global sweep exclusion, cleanup-before-allocation, and own cleanup
before global unlock. The continuation models that explicit ruling, not an
unapproved naming or directory-fd repair.

## Counterexamples first

`known_bugs/lane_rootfs_naive.tla` has two lanes, two independent sweep
operations and two initially whole, frozen keys in the checked configurations.
Tree identities are separate from key names; a third identity permits a
completed replacement publication at a reused name. No fairness, `VIEW`,
symmetry reduction or state constraint hides a prefix race.

The raw run of `//formal:lane_rootfs_unlinked_test` produces
`LaneNeverObservesPartial`, TLC status **12**, with this ten-state behavior:

1. Initially `a -> 1`, `b -> 2`, both trees frozen.
2. Lane l1 resolves/opens a, retaining tree identity 1, without a lock.
3. Sweeper s1 selects a; **its own current key is b**.
4. s1 successfully takes EX on inode 1; no SH holder exists yet.
5. s1 makes the tree writable.
6. s1 removes a child: the tree is partial, but a still names it.
7. s1 removes the root name: a is absent, tree 1 is gone.
8. s1 releases EX.
9. l1 successfully takes SH **on the old opened inode 1**.
10. l1 begins using it. SH success did not restore a or its contents.

There is **no crash** in this witness. Path recreation is unnecessary to
break safety; the model permits a new, distinct identity to be published
after unlink and never transfers a lock from the old inode to the new one.

`//formal:lane_rootfs_gap_test` also allows process crashes. Its shorter
eight-state witness crashes s1 after chmod, releases EX, and lets l1 lock and
use the still-writable tree. The invariant requires a frozen, current tree,
not merely a directory with all its children.

`//formal:lane_rootfs_named_partial_test` fails `ExistingKeyWhole` at the
first child removal, in five states. Even with correct EX/SH exclusion,
**global "every published key is whole" is incompatible with recursive
deletion in place**. Making recursive deletion one atomic action would hide
this counterexample, including the crash that leaves the named tree partial.

The final-path raw log is `.review/F289-model-red-checkpoint.log`. At test
time Bazel exited 3; all three tests failed semantically with TLC status 12,
not parsing/build errors. The respective distinct-state counts were 3,536
(unlinked), 6,245 (crashes), and 928 (named partial). These are searches that
stop at counterexamples, not exhaustive green state counts.

## Actual source versus proposal

Source inspected at `395ac88f46d853a7f4286212996b8711999674da`:

| Fact | Local source |
|---|---|
| Existing directory returns immediately; tar is not read or re-extracted | `third_party/debian/lane_rootfs_extract.cc:411-420` |
| Temporary name is key plus `.tmp.<pid>`; stale own tmp is removed, then mkdir | `lane_rootfs_extract.cc:441-444` |
| Each member is placed, then `Unpacker::Finish` runs | `lane_rootfs_extract.cc:450-458` |
| File modes lose write bits during placement; remaining directory modes are finalized by Finish | `lane_rootfs_extract.cc:319`, `205-221` |
| **Whole and read-only before publication**, then atomic `RENAME_NOREPLACE` | `lane_rootfs_extract.cc:464-471` |
| Losing rename cleans its own tmp, then returns success for EEXIST | `lane_rootfs_extract.cc:472-478` |
| Removal is incremental: directory chmod, child unlinks/recursion, final rmdir; errors best-effort | `lane_rootfs_extract.cc:113-133`, `370-375` |
| No flock in Ensure or elsewhere in this extractor file | inspected `lane_rootfs_extract.cc:1-482`; no lock acquisition exists |
| Launcher rootfs resolution is realpath/stat, then path strings for binds, not a held rootfs lock | `tools/agents/lane_sandbox.cc:103-127`, `369-392` |
| Foreman's existing flock claims a **lane**, not the rootfs key | `tools/agents/foreman_claim.cc:33-46` |

Local searches for `rootfs`/`flock` in `tools/agents/foreman*.{cc,h,py}`
found no rootfs ensure/acquire/release protocol. Searches for
`lane_rootfs::Ensure` under `tools/agents/` found the acceptance executable
and guest tests, not the foreman launch path. This is evidence of the
searched scope, not a claim about some future branch. The launcher builds
rootfs bindings in `AppendRootfs:252-292`; `lane_sandbox_main.cc:107` calls
`Exec`. No rootfs lock lifetime is established there.

The older wiring note, `docs/plan/notes/lane-rootfs-wiring-2026-10-28.md:41-47`,
describes rename before dropping write permissions; the actual source above
does the reverse. That note's lines 277-280 leave eviction and crashed tmp
cleanup open. Both rootfs locking and sweeping here are **F289 proposals**,
not source facts. The naive lane's early open is an explicit proposed variant;
the actual launcher currently retains a resolved pathname instead.

## Action map and deliberate limits

| Action | Meaning and source/proposal boundary |
|---|---|
| `Resolve` | Proposed lane opens/retains tree identity before SH; current path-only `Resolve` is weaker, not this action |
| `SharedLock`, `Use`, `LaneUnlock` | Proposed naive lane protocol; no post-lock validation; not source instrumentation |
| `Select` | Proposed sweep chooses another key and remembers its own current key |
| `ExclusiveTry`, `ExclusiveSkip` | Proposed EX\|NB success or skip on a conflicting flock, not a check folded into removal |
| `Chmod`, `RemoveChild`, `UnlinkRoot` | Separate removal phases motivated by `RemoveContents`/`RemoveTree` above |
| `SweepUnlock` | Proposed release only after root removal |
| `Republish` | **Only** a whole/frozen successful publication, corresponding to the effect of `Ensure:469-471`; not an entire ensure/extraction action |
| `Crash` | Process death at every nonfinal modeled actor phase; all that actor's modeled locks release, disk state remains |

Parameters accept arbitrary disjoint lane/sweeper sets and an injective initial
key-to-tree map (nonempty keys, distinct nonzero tree identities). The configs'
two lanes/two sweepers/two keys/three tree identities are witness bounds,
not a production limit and **not a universal proof**. Each actor operates once;
there is no restart, repeated ensure, infinitely running sweep or extraction
actor in this checkpoint. A sweep is not yet constrained to follow an ensure.

`RemoveChild` abstracts the transition from whole to partial, not a whole
recursive traversal. `UnlinkRoot` abstracts successful final removal of the
selected tree. Its name update is conditional on the name still referring to
that tree; it does **not** model all errors or a path-based final rmdir against
a replacement. Two stale sweepers, chmod on already-unlinked directories,
empty replacement directories and arbitrary filesystem error prefixes need
their own successful/failed syscall actions in the full model. Those omissions
cannot explain away the exhibited witnesses: neither shortest deletion
witness has a competing stale sweeper or a replacement. They do prohibit any
claim that this initial model proves pathname revalidation or full sweep safety.

`Crash` covers every phase of the modeled lane/sweeper, including pre-start,
but not the still-unmodeled extractor phases. It assumes no surviving process
shares an actor's open file description. Fork/dup/exec ownership must be made
explicit in the lifetime contract; killing one process does not release a
flock still referenced by another process. No power-loss, fsync, filesystem
torn-write or durability claim is made.

## Main's approved no-retry contract: not yet proved

This replaces the prior candidate in full. That candidate's EX ensure,
SH/EX conversion, revalidation and retry policy are **rejected**, not an
alternative implementation contract. The ignored historical report
`.review/F289-model-report.md` describes that superseded checkpoint only.

1. Open persistent `<root>/<key>.lock` with O_CREAT. No actor ever unlinks
   any lockfile, including orphan lockfiles. The inode is the key's stable
   lock identity. This permanently leaks one zero-byte file per image
   version ever built; lockfiles are not sweep candidates.
2. Lane takes SH first, then calls Ensure, then uses the tree. It holds SH
   for the entire dependency lifetime, including dependent children. There
   is no revalidation, retry, upgrade or SH-to-EX-to-SH transition. A lane
   holding its first SH may have no tree yet; it is not yet viewing one.
3. Ensure runs under caller SH. Existing key: success without extraction.
   Otherwise build own `<key>.tmp.<pid>`, finish the whole tree, drop write
   bits, then atomically publish with NOREPLACE. Concurrent SH extractors
   may both build: winner and EEXIST loser both succeed; loser removes only
   its own tmp. Whole AND frozen precede the published name.
4. Sweep follows ensure. Each sweep first calls mkdtemp on
   `<root>/trash.XXXXXX`: choose an unused name and create the directory
   atomically; fail rather than reuse an existing directory. No protocol
   retry. For each other key K, try EX|NB on K's persistent lockfile;
   conflict means skip. On success atomically rename each K and K.tmp.*
   entry to `<sweep-trash-directory>/<complete-source-basename>`, on the
   same filesystem. An active extractor's caller SH excludes this EX.
   Release EX before recursive trash removal. Remove own trash AND found
   trash.*, including another sweeper's active parent. Racing removal
   ENOENT is acceptable. Lanes/extractors never resolve trash, and trash.*
   cannot be a valid sha256-vN key. Lockfiles are not trash. Current keys
   are protected by lifetime SH against every sweeper, not a special skip.
5. Later use of retired K takes SH and ensures a new extraction. No retry.

Process crashes retain filesystem entries and release only the crashed
actor's OFD references. Surviving fork/dup references retain their flock.
An atomic rename's crash outcomes are before or after, not torn. Recursive
removal can leave partial trash, never a partially removed published key.
Power loss, torn writes, fsync durability and host reboot are excluded.

## Historical flat-name obligation (superseded rule)

The prior ruling required every retired tree's trash name to be unique and
never reused. Taken with K meaning the content key, `trash.K.pid` has
only one destination for the published key and all of its orphan tmp trees
in the same sweep. No PID reuse is needed to exercise that collision.

`lane_rootfs_trash_names.tla` is a small **prefix witness**, not the full
fixed protocol. The config seeds two sweepers with distinct PIDs, two keys,
permanent distinct lock inodes and four distinct tree generations. Both
sweepers have ensured b and hold SH on b. Key a and two a.tmp.* orphans are
nonempty; a and b are whole/frozen. Orphans may also be fully built/frozen
trees, from extractors that crashed before publication.

The seed is reachable under the approved protocol: two SH extractors for
absent a build distinct tmp trees and crash before rename; a later lane
ensures/publishes a and exits. The two sweepers then ensure b under SH.
No crash removes those orphans. This prefix model starts after that history;
it does **not** execute or verify extraction or competing publication.

Each successful retirement preserves tree identity and atomically changes
the namespace. `RetireTmp` actually attempts the rename even if its computed
destination is occupied: the collision monitor records ENOTEMPTY, without
changing either tree. Ordinary directory rename cannot replace a nonempty
directory (`~/Sources/linux/fs/ext4/namei.c:3902-3904`, `ext4_rename`). With
NOREPLACE the error would instead be EEXIST, still a collision. The prefix
ends before EX release and removal; no removal interleaving or assumed
retry makes the destination fresh. Crashes release only the chosen actor's
modeled SH and EX, preserving filesystem state and other actors' locks.

`RetirementDestinationAvailable` checks this required naming obligation,
not the four requested lane/tree safety invariants. A violation establishes
an ambiguity in the literal name contract, **not** a proof that a lane sees
a partial tree or that every possible interpretation fails. If K instead
means the entire source basename, tmp/key distinction changes, but repeated
generations and PID reuse still need an explicit non-reuse contract from
Main. Neither interpretation is silently strengthened in this model.

The raw run in `.review/F289-approved-trash-names-semantic-red.log` gives
TLC **12**, `RetirementDestinationAvailable`, after 18 generated / 15 distinct
states (eight queued), with this four-state witness:

1. Initially a names frozen generation 1; b names frozen generation 2;
   orphan generations 3 and 4 remain. Both sweepers hold SH on lock inode 12
   for current b. No one holds a's lock inode 11.
2. s1 (PID 101) successfully takes EX on inode 11.
3. s1 atomically renames a to `trash.a.101`; generation 1 remains nonempty.
4. s1 attempts to retire an orphan to `trash.a.101`. Rename returns
   ENOTEMPTY. Neither source nor destination changes; EX is still held.

**That checkpoint stopped for Main's naming ruling, now supplied above.**
This does not establish a liveness
violation under all error policies; those policies and the alternative
source-basename interpretation are unspecified. Do not add counters,
generation suffixes, cleanup between these retirements, or a retry as an
unapproved fix. No full approved safety/liveness/mutation/trace proof was
started after this counterexample.

## New mkdtemp obligation: executed pathname-reuse witness

The documentation supplied by the coordinator this turn is
[mkdtemp(3)](https://man7.org/linux/man-pages/man3/mkdtemp.3.html): the last
six XXXXXX are replaced with a unique name, a directory is created with
mode 0700, and failure returns NULL with errno. This guarantees uniqueness
against **existing names**, not permanent uniqueness across pathname
history. The model permits a deleted path to name a fresh directory later.
Fresh directory identity and globally never-reused pathname are different.

`lane_rootfs_mkdtemp.tla` separates permanent lock inodes, tree generations,
trash pathnames, and trash container identities. Its test-only scenario
executes every call from empty **tree and trash namespaces**; permanent
lock identities are abstracted eagerly as 11/12, not extracted-tree inodes.
It is a selected legal call schedule, not exhaustive interleaving coverage
or a completed full model. `ScenarioNext` conjoins each call with the model's
`Next`; no seeded orphan or abstract instantaneous republish is used.

The literal checked bounds are two lanes/builders (l1/l2), two sweepers
(s1/s2), keys a/b, four tree generations, two trash pathnames, and three
fresh container identities. These are a checking budget, not production
limits. No identity wraps, VIEW, symmetry or TLC state constraint occurs.
The call schedule restricts which behavior is checked, explicitly; it
cannot support a general safety or liveness proof.

The raw log `.review/F289-mkdtemp-reuse-red.log` reports 63 generated and
63 distinct states, depth 63, and **RetirementDestinationAvailable**, TLC
**12**, Bazel **3**. Its 62 transitions include:

1. s1 takes SH on b, builds generation 1 completely, freezes, publishes,
   and uses it. s1 creates trash.P as container 1, then pauses before EX.
2. s2 takes SH on b, hits generation 1, and begins a sweep with trash.Q,
   container 2. Its EX attempt on a succeeds; absent a gives source ENOENT.
   s2 releases EX, then removes empty trash.P and its own empty trash.Q.
   This is an ordinary completed sweep with no crash or leaked own trash.
3. s2 starts its next sweep. mkdtemp legitimately selects now-unused
   trash.P, creating **container 3**, not reviving container 1.
4. l1/l2 both take SH on a and observe it absent. Both build whole, frozen
   private trees (generations 2/3). l1 publishes; l2 gets EEXIST, removes
   only its own tmp in partial/empty/final steps, then uses the winner.
   Both lanes finish their dependencies and release SH.
5. s2 takes EX on a, retires generation 2 to trash.P/a in container 3,
   and releases EX before cleanup. It pauses there.
6. l1 again takes SH on a, ensures fresh generation 4 through all build,
   freeze and publish steps, uses it, finishes, and releases SH.
7. s1 now takes EX on a. Its saved destination pathname is still trash.P,
   although its saved allocation identity is container 1. Path resolution
   reaches container 3, whose a entry still contains nonempty generation 2.
   Rename of generation 4 fails ENOTEMPTY. Both trees remain unchanged.

The final source basename is preserved exactly. The conflict is between
**different generations of the same basename**, not a key/tmp collision.
No mkdtemp reused an existing directory. No crash, PID reuse, retry, SH/EX
overlap or partial published tree is necessary. The naming invariant records
an actual attempted occupied destination; no guard prevents that attempt.
A merely missing destination parent produces ENOENT and leaves the source
unchanged, without setting the collision monitor.
The diagnostic skips an attempted entry after a rename error, without
retrying it. Main has not specified that per-entry error policy; the first
sweep uses source-absent ENOENT, not parent-absent ENOENT. The collision is
recorded at the failing call, before its subsequent error handling matters.
No counterexample against every alternative error policy is claimed.

This is a counterexample to the required **destination-availability
obligation for pathname-based rename**, not to LaneNeverObservesPartial,
and not a proved liveness failure under every possible error policy.
Main must rule on destination identity and retirement-error policy before
the model continues. A retained directory-fd interpretation is not modeled
as an equivalent pathname: it would instead refer to the removed old
directory and needs its own failure/progress contract. Neither that change,
parent protection, permanent path-history uniqueness, nor a retry is added
as an unauthorized repair.

### Diagnostic action map and limits

| Actions | Source / proposal boundary |
|---|---|
| `LockSH`, `Use`, `Release` | Proposed lifetime acquisition; first SH may precede a missing key; not current instrumentation |
| `Probe`, `TmpMkdir` | Ensure:413-420 and 442-444; temp starts absent in this schedule |
| `Build` partial/whole/frozen | Ensure:455/457; representative member/completion/final-mode boundaries, not all unpacker syscalls |
| `Publish`, loser `Build`, `LoserFinal` | Ensure:469-478; actual winner/EEXIST and own-tmp cleanup |
| `BeginSweep`, `Mkdtemp`, `MkdtempFail` | Proposed per-sweep allocation, with fresh identity but reusable absent pathname |
| `TryEX`, `Retire`, `RetireDone`, `UnlockEX` | Proposed one target-key pass, one entry per rename, release before removal |
| `OpenTrash`, `RemovePart`, `RmdirTrash` | Proposed cleanup using RemoveContents:113-133 / RemoveTree:370-375 as incremental-removal prior art |
| `EndSweep` | Repeated sweep possible while caller retains current SH; scenario finishes both first-sweep removals |
| `Crash` | Available at every model phase; only crashed actor's independent OFDs release; disk unchanged |

The scenario checks TypeOK, LocksExclude, PublishedWholeFrozen and
LaneNeverObservesPartial before the failed naming invariant, but only on
this selected schedule. Crash, failed EX, absent-parent rename, mkdtemp
failure and retired-child removal actions are **not exercised by this
witness**. Partial/final loser removal is exercised. The diagnostic has no
general inherited-OFD reference graph, syscall-error completeness, complete
multi-key sweep traversal, cleanup-enumeration obligation, or fairness.
It cannot prove every held tree/current key safe or every garbage
generation eventually collected. Full mutations and trace development are
stopped, not declared complete. No reboot/fsync/power-loss/torn-write proof.

## Invariants and pending proof obligations

The red model declares `LaneNeverObservesPartial` (using implies current name
and frozen tree), `ExistingKeyWhole` (published implies frozen or whole but
writable), `TreeWithHolderNeverRemoved`, `SweeperCurrentNotRemoved` (remover
versus **its own** current), and `LocksExclude`, plus `TypeOK`. The holder
invariant also rejects late SH acquisition on a deleted inode. It is stronger
than a historical "removal happened while already held" monitor. No successful
full safety run is claimed just because some invariants preceded the first
failing invariant in a configuration.

Still pending, in order:

1. Full parameterized extractor/lane/sweeper model: tmp begin, bounded member
   placement, whole, freeze, NOREPLACE win/lose, loser cleanup, existing-key
   fast path; crash at each actor phase; stable lockfile and tree identities;
   caller-SH ensure with no revalidation or retries; incremental retirement.
2. Fixed safety runs with competing extractors/lanes/sweepers and two keys;
   preserve these naive witnesses in `known_bugs/`. Only after a real fixed
   result should expected-counterexample masks replace these unmasked reds.
3. Targeted mutations, each with its **specific invariant** failure: unlink
   and recreate the lockfile (distinct stale/new OFDs); SH after ensure;
   removal in place; skip EX on TMP; publish before whole; release lane SH
   early; and drop general EX exclusion. None was run at this naming stop.
   Parser/build errors are not acceptable mutation results. No historical
   red is masked before the same fixed property has passed.
4. Conditional liveness: each **particular** old generation that eventually
   stays non-current, unheld and unowned is eventually removed, and each
   orphan tmp is eventually removed. Require fair background enumeration,
   fair enabled acquisition/progress, eventual syscall success, and only
   finitely many interrupting crashes (or a suffix with a live progressing
   cleaner). Infinite crashes, continuous current status, infinite churn and
   repeated transient eligibility do not imply collection under weak fairness.
   A key name recreated forever is not a single garbage generation. No
   liveness property or fairness implementation is present in this checkpoint.
5. Actual emitter/trace refinement and independent review, below. Full formal
   suite and official history gate remain integration work, not inferred from
   the mechanical spec checks.

## Historical trace draft: superseded, PENDING REAL TRACE

The table below belongs to the rejected candidate, **not** the approved
handoff. In particular extractor EX and revalidation events are not approved.
The replacement must use `lock_sh`, `lock_ex_try`, `ensure_hit`, `extract`,
`rename_publish`, `retire`, `remove_trash` and `crash`, with subphases and
outcomes, and distinguish permanent lock inode/OFD from tree generation.
`LaneRootfsTrace.tla` and its adapter tests remain unimplemented; no claim
of real trace validation or completed F289 acceptance is made.

Prior art read before this design: `GateTrace.tla`, `MergeTrace.tla`, their
configs and `formal/README.md` ("Trace validation", "Changing the model",
"Trace validation of the gate", "Trace validation of the merge gate"). Use
the existing `formal/trace.bzl` / `//tools:gate_trace_validate_tool` machinery
where its runner fits; do not introduce a new framework. The gate's documented
restriction on concurrently runnable emitters (`README.md:3346-3353`) is **not**
adequate for this raced-cache test.

Proposed versioned JSONL event shape (illustrative, **not an emitted trace**):

```json
{"v":1,"seq":17,"actor":"lane:812:2","op":"acquire:3","ev":"sharedlock","phase":"post","ok":true,"key":"sha-v1","tree":"dev:ino:birth:incarnation","lock":"dev:ino:birth:incarnation","ofd":"812:fd-generation:4"}
```

Each record needs an operation ID, non-reused actor ID, key, stable **tree**
identity, stable **lock** identity, and OFD ownership when applicable. Path
strings or PID alone are not identities; a key or fd number can be reused.
Initial records must describe pre-existing published trees and persistent
lock identities, or the model cannot explain the initial state. Schema and
initial-state validation must fail closed.

| Event | Emit point / model obligation in forthcoming F289 code |
|---|---|
| `ensure` existing/missing | After the actual existence probe under proposed EX; current probe `Ensure:413-420` has no EX |
| `tmpbegin` | Successful mkdir (`Ensure:444`), include owner and fresh tmp identity |
| `buildwhole` | After last successful Place (`455-456`), never on intent or a failed extraction |
| `freeze` | After successful Finish (`457`); files already frozen during Place, directory freeze may need per-syscall subevents for crash prefixes |
| `renamewin` / `renamelose` | Actual renameat2 result (`469-478`); win changes namespace, EEXIST loser does not; distinguish other errors |
| `resolve` / `revalidate` | Proposed lane acquire helper, actual open/stat observations before/after SH; record both identities and result |
| `sharedlock` | Proposed SH acquisition success, before first validated use; failed acquisition is not a holder |
| `exclusivetry` | Proposed sweep EX\|NB, explicit success versus EWOULDBLOCK versus other errors; proposed blocking extractor EX is a different mode |
| `sweep` | Proposed operation start/selection, include **that operation's** current key and target identity; not an atomic removal |
| `retire` | Proposed atomic rename out of key namespace while EX held; record old/new namespace and same tree identity |
| `chmod` | Each successful directory chmod (`RemoveContents:116`), including retired/tmp identity, separate from removal |
| `remove` | Each child unlink (`120`, `131`) or final rmdir (`375`), success/error and remaining abstraction state; not one fictitious recursive action |
| `unlock` | Proposed explicit release/last close, actor/OFD/identity and mode |
| `crash` / `crashrelease` | Supervisor observes death and actual remaining OFD ownership/release; SIGKILL intent is not proof that locks already released |

Every linearization success needs a post-event, with no unrecorded conflicting
operation allowed to reorder the trace. A mutex used only **after** syscalls
does not order their effects. An observer/collector must either bracket each
bounded modeled syscall and its post-event with test-only cross-process
ordering (not across blocking flock waits), or retain invocation/completion
intervals and validate a legal linearization consistent with real-time and
actor order. The former must preserve the gaps between resolve, lock,
validation, retirement, chmod and each unlink. Blocking acquisitions and
crash releases require explicit interval/ownership treatment; a timestamp or
O_APPEND alone is not a proof of order. Do not serialize the whole sweep or
the whole acquire helper to make the test green. Choosing and verifying that
ordering scheme is an open integration obligation, not completed design.

`LaneRootfsTrace.tla`, its cfg/action map, schema/adapter fixture tests and
the real-trace Bazel target are **not implemented yet**. A synthetic fixture
may test refinement/parser behavior, but must not count as a real trace or
close this step. Reject missing events, impossible lock identity changes,
wrong failed-try results, unexplained namespace effects and truncated checks;
require every real event consumed (the existing validators check search
depth), not merely TLC accepting a prefix.

**Acceptance stays PENDINGREALTRACE** until foreman5's future F289 code and
tests emit actual ensure/publication/lock/sweep/retire/remove events from
several racing actors, those real traces pass TLC refinement against the
fixed model, the initial red schedule is exercised with real synchronization,
and crash/loser/skipped-try/current-key scenarios have observed action coverage.
No production instrumentation is added by this formal-only checkpoint. Main
must hand this finding and contract to foreman5 before that code is written.
