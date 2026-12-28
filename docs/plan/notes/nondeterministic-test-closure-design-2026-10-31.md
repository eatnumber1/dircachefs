# Removing a nondeterministic test soundly: closure by model (design note)

> Written 2026-10-31 on a branch that never landed, and added here on
> 2026-12-28 for F361, less its line numbers. The lanes, branches and drafts
> it names are gone.
> So is the rule tcg-surgical.md it cites, which was never merged and is
> dropped (F364).

Author: foreman-8 (claude-sonnet-5-5), 2026-10-31, for Main's review before any
code. This is the fourth form of item 2 and supersedes the mutation design, the
pairwise-subsumption design (`test-subsumption-design-2026-10-31.md`, deleted
in this commit) and nothing else. No mutants anywhere. The mutation work is
kept as `keep-matrix-mode-891c00f7` in the main repository.

russ, 2026-10-31: "Formal proof of the actors in the nondeterministic test,
then use the proof to find what tests form a partial overlap, then set subtract
those states, then we look at what states remain and decide if we want to write
new tests for those or live with the controlled nondeterminism of qemu's
non-kvm deterministic clock mode and controlled sampling of the runs of it."

## Intent, costs, requirements

**Intent.** Remove our nondeterministic tests, soundly: a nondeterministic test
goes only when what it can observe is exhaustively known and every part of it is
witnessed by deterministic tests, with the part that is not witnessed named,
and a deterministic replacement or a bounded, controlled sampling chosen for it.

**Costs named** (`docs/philosophy.md`): closure, not sampling; knowable beats
statistical; soundness and proofs, not guesses; every simplification stated
with what it hides; the model is code (`design-from-intent`).

**Requirements.**

1. The closure of the test is computed, by TLC, over a stated model and
   workload: not sampled.
2. The deterministic tests' coverage is measured by the existing trace
   validation, not by line coverage or mutants.
3. The remainder is a set difference of explicit sets, computed by a tool that
   is itself tested (a red test first).
4. Every bound is stated: the model's abstraction, the code-to-model link, each
   projection and what it hides. A test is not stopped by this work; russ
   decides.
5. A step that ran on nothing, or could not map, gives no answer
   (`fail-no-answer`).

## The method, for one test at a time

### 0. The first test: `stress_short_test_ext4`

Why this one: the F189 note (`stress-test-coverage-2026-10-25.md`) already
catalogues its checks and its residuals R1-R12, and the survey lists it as N1
(`fsstress -p 4` on two vCPUs: nondeterministic by interleaving). The other
candidates named, `fault_power_kill_test_xfs` and the xfstests shards, follow
the same method. ext4 first because the traced guests run on ext4 only
(`formal/README.md`, "The traces").

Its workload (`test/qemu/guest/stress.sh`, F189 note section 1): fsx
alone first (2,500 operations on one 128 KiB file), then fsstress with 4
processes and 250 operations (default mix less four XFS ioctls, no AIO or
io_uring), seed 1, one directory tree under the mount, then three digest
comparisons (after the run, after `drop_caches`, after a restart).

### 1. The actors and the model

**Actors** (table, cited to code, in the report): the fsstress processes (4)
and fsx (1), each issuing the operations of its mix; the kernel (VFS, the FUSE
layer with its dentry and attribute caches and their timeouts, FORGET, page
cache and writeback, reclaim); dcfs (its event loop, the cache database, the
fill guards, the dirty set); the backing ext4; and the guest harness (the
restart: SIGTERM, unmount, remount, recovery).

**Model.** `formal/dcfs.tla` already models dcfs, the cache database and the
backing for one directory D (`formal/README.md`, "What is modelled, and what is
not"): requests lookup, readdir, readdirplus, getattr, create, linkcreate,
unlink, rename within D, attrchange and sync points, with crashes, startup
(`StartRun`, `RecoverDirty`) and clean shutdown (`FinishRun`), request slots
interleaving at every backing syscall, `KernelDirLock` for the kernel's
serialization. The test's closure is that model under a configuration that
fits its workload:

- **Operation alphabet**: exactly the model's request kinds the workload can
  produce in a directory, found by mapping the fsstress/fsx operations onto
  requests (the projection list in "The projection, and why it is sound",
  `formal/README.md`); an operation with no model request is *unmodelled*, and
  the report lists each with what it hides (all of R1-R3, R6, R12).
- **Concurrency**: slots for the workload's concurrent requests in one
  directory (up to 4 processes; the main configurations use fewer, so the slot
  count is a measured bound: the largest TLC can exhaust).
- **Names**: the constant `Names`, as many as TLC exhausts (a name-symmetry
  argument is stated if used).
- **Faults**: none (no crash, no power cut) except the clean stop and start of
  the restart check. Crashes are not in this test; the fault tests have their
  own.
- **Kernel lock**: `KernelDirLock` TRUE (true today, `formal/README.md`).

**Closure.** TLC, exhaustively, on that configuration: the set of reachable
states of the model's `VIEW`, and the set of edges `(state, action, state')`.
Edges, not only states, are the unit: a bug is an action taken in a state, and
a test that reaches a state by one path has not exercised the actions that can
be taken from it by another. States alone are reported for comparison with
russ's wording.

The state and edge counts, and TLC's wall time at this configuration, are
measured and reported; if the largest configuration TLC exhausts is smaller
than the workload (fewer slots or names), the report says which, and the
closure is of the smaller configuration, with the gap named.

### 2. Map the deterministic tests into the same states

Trace validation (`formal/README.md`, "Trace validation") already does this
for the runs it checks: the code records its protocol steps
(`dcfs/protocol_events.h`; the traced daemon `//dcfs:main_static_traced`;
`formal/Trace.tla`), projects them onto each directory, and TLC checks that the
trace is a behavior of the model, comparing the cached state after every event
with the model's.

For the subtraction we need, from each valid trace, the states and edges it
visits. `Trace.tla` takes one model step per event, so the behavior TLC finds
*is* the sequence of model edges the run took. The work:

- **Extract** the visited states and edges from a validation run (a TLC option
  or a small change to `Trace.tla` that writes each step's `VIEW` and action
  name: test first, on a hand trace whose edges are known).
- **Soundness of the witness.** A trace can match more than one behavior of the
  model when the event leaves model state undetermined. An edge is *witnessed*
  only if it is in every matching behavior (the intersection). The report counts
  the ambiguous traces. Because each event carries the whole cached state of the
  directory (`db`), I expect ambiguity to be rare, and the count says so.
- **Which deterministic tests.** Every test that runs the traced daemon: the
  harness trace test (`dir_cache_fs_trace_test`), the four guest trace tests
  (`trace_crash_test`, `trace_power_test`, `trace_rename_test`,
  `trace_create_test`), and every deterministic guest test that can run on the
  traced build and produce a valid trace (the `e2e` trace names a whole guest
  boot). Which guests produce traces, and which cut at an unmapped operation, is
  measured and listed; a deterministic test that cannot be mapped covers nothing
  here, and that is a stated bound, not a pass.
- **A trace the model cannot explain is a finding**, not coverage: it fails its
  test today and names its first unexplained event.

The union of the witnessed edges over the deterministic tests, restricted to the
test's closure, is the covered set.

### 3. Subtract

`remainder = closure_edges - covered_edges` (and the same for states). A small
host tool, `tools/closure_subtract.py`, reads the closure (TLC's edge list) and
the witnessed edges and prints, for the test, the counts and the remainder
grouped by action and by the model-state features that distinguish it
(in-flight kinds, `complete`, `valid`, dirty, the interleaving shape).

How the tool is checked: red tests first, on small hand-made graphs where the
answer is known: an edge only the nondeterministic side reaches is in the
remainder; an edge covered is not; a covered edge outside the closure is
reported (it means the closure configuration is smaller than a deterministic
test's run, which is a finding); empty closure, empty coverage, a coverage that
names a state not in the model's `VIEW` and a duplicate edge are each handled
with a stated outcome, an empty closure being *no answer*. A second test runs
the subtraction on the real model with the deterministic side equal to the whole
closure (remainder empty) and with one action removed (remainder exactly that
action's edges).

### 4. What the remainder is for

Per remaining edge (or class), the report offers russ two replacements, with
what each costs:

- **A deterministic test aimed at it.** TLC's counterexample to a deliberately
  violated "this edge is never taken" property is a behavior reaching the edge,
  and its sequence of model actions is the script of the test (the
  forged-request
  harness in `dcfs/dir_cache_fs_test.cc`, which holds a syscall in flight at
  chosen points, is the executor). The new test's trace is validated like any
  other and the edge moves from the remainder to the covered set. It is
  deterministic, so it removes nothing from the cost of nondeterminism the
  nondeterministic test had.
- **Controlled nondeterminism under QEMU's TCG.** The test (or only its
  remainder-reaching part) runs without KVM under QEMU's deterministic
  instruction counting (`-icount`) and record/replay, with the interleaving
  chosen by a seed. Each seed's run is replayable and its trace validated as
  above, so the *measured* statement is: after N seeds, X of the remainder's
  edges are witnessed and Y are not. The bound is stated as those numbers; it is
  a sample of the remainder, no more, and says so. Nothing about `-icount`,
  record/replay or the guest's timekeeping is claimed from memory: the QEMU
  documentation for those options is read and cited where they are used
  (`AGENTS.md`, "Read the docs before using a new thing"), and whether the guest
  kernel under TCG without KVM keeps the timing assumptions of the tests is
  measured, not assumed.
  This option is per remaining state (or class) and per run, never a test's
  default (`docs/rules/style/tcg-surgical.md`, russ, 2026-10-31: "Make sure TCG
  and -icount are used surgically for determinism when needed. It's a big
  performance penalty."): each run names the state it is for. The report states
  its cost next to the alternative for the same state: the measured TCG with
  `-icount` slowdown of the run (wall time of the run under TCG and `-icount`
  against the same run under KVM, both measured, not assumed), and, for the
  deterministic test under KVM, the time of writing it and its run time. Where
  the new test is cheap, the test is the better answer; TCG is for the states
  whose interleaving no test can aim at.

If the remainder is empty, the closure is entirely witnessed by deterministic
tests *within the model*, and the report says the test is redundant relative to
that model and bound. If it is not, the test stays until russ decides which
replacement to take for what remains.

## The stated bounds (what the result is sound relative to)

1. **The model's abstraction.** A state is the model's `VIEW`; two code states
   with the same `VIEW` are one state. A bug that only distinguishes them is
   outside the claim. The model is one directory, the attributes are abstracted
   to a stamp, and file contents and file attributes are outside it
   (`formal/README.md`, "What is modelled"). So the closure of
   `stress_short_test_ext4` covers its part (a) of the F189 decomposition (the
   directory-local cache protocol) and **none** of R1, R2, R3, R6, R9, R10, R12.
   Those properties stay with the stress test whatever the subtraction says; the
   report says so per residual, and they are what extending the model would
   have to take on first (a multi-object model for R2, a data model for R6).
2. **The code-to-model link is per-run trace validation, not a refinement
   proof.** A valid trace shows that *that run* is a behavior of the model;
   nothing shows that every run of the code is. The covered set is as complete
   as the traced runs are, not as the code is. Code-level analysis of the daemon
   (the lane-14 closure survey, `codebmc-survey/report.md`) is the route to a
   stronger link and is not part of this.
3. **Projections.** The per-directory projection (a run touches many
   directories;
   each directory's trace is checked alone) hides interactions between
   directories (a cross-directory rename is a `link`/`unlink` cut in the
   traces). The tractability bounds (slots, names, no faults) hide interleavings
   with more concurrent requests than the configuration allows. Each is listed
   in
   the report with the count of the closure it removes, where TLC can say.
4. **Kernel and backing.** The kernel's behavior (FUSE caching, reclaim,
   writeback) and the backing file system's are in the model only as the
   abstractions the model makes (`KernelDirLock`, the crash-consistency
   regime). Behavior outside them is unwitnessed by construction.
5. **Determinism of the covering tests** is the survey's argument, not a proof
   (the by-construction list), but a deterministic test's trace is the thing
   measured, so a test that is not deterministic merely contributes a trace.
   A trace is a fact about a run, valid whether or not the test is
   deterministic;
   only the claim "this test always does this" needs determinism, and the
   covered
   set claims nothing of the kind.
6. **Edges versus states.** Covered edges are a necessary condition for covered
   behavior, not a sufficient one: an action's *code* may depend on more than
   the model state (inputs the abstraction drops). Stated; no stronger claim.

## Deferred: pairwise subsumption of deterministic tests (background)

Main, 2026-10-31: deferred; no checker, recorder or toy model is built. Kept
as background so the result is not lost. A test A is redundant given B when,
for every version of dcfs, A failing implies B failing. That holds when (1) the
environments are identical, (2) A's operations and checks up to its last check
are a prefix of B's with no operation inserted (a subsequence is not enough:
an extra operation can change the state a later one sees), (3) every check of A
is the same predicate on the same observation in B, (4) both are deterministic,
and (5) A's closing checks are cumulative (a log scan for an oops, a BUG, an
invariant violation) or are made by B at the same state. By determinism the
two runs are the same until A's last check, so A's failing check fails in B.
The condition (5) is strict, so few pairs beyond exact duplicates are expected.
Main: the strict condition is the sound one.

## Prior inputs, and what I take from each

- `stress-test-coverage-2026-10-25.md` (F189): the catalogue and R1-R12: the
  actors, the checks, and the properties outside the model (bound 1).
- `lane-14/.review/stress-verify/` (the blind second catalogue and its diff) and
  `xfstests-verify/`: used to check the actor table and the operation alphabet
  against an independent reading; disagreements are settled from the cited
  sources before the table is used.
- `lane-14/.review/codebmc-survey/`: the route to bound 2 (code-level checking);
  not used here beyond naming it.
- `nondeterministic-tests-survey-2026-10-30.md`, a draft: which
  tests are nondeterministic and why, and the MODEL / SYSTEMATIC-TCG /
  IRREDUCIBLE classes (step 4 above is the second class).

## Slices (each names the step of the method it builds)

1. **Actor table and alphabet** (step 1): read-only. The report section, cited.
2. **The closure** (step 1): the TLC configuration for the workload, the largest
   exhaustible bounds, closure states and edges dumped. Measured cost.
3. **Witness extraction** (step 2): `Trace.tla` change or TLC option, red test
   first on a hand trace; the traced guests' coverage listed.
4. **The subtract tool** (step 3): `tools/closure_subtract.py` and its red
   tests.
5. **The report for `stress_short_test_ext4`**: closure, covered, remainder, the
   per-residual outside-the-model list, the two replacements offered per class.
6. **TCG sampling** (step 4, second option), only if russ chooses it: the
   QEMU documentation read and cited, the seeds' runs, the measured numbers.
7. The same for the next test (`fault_power_kill_test_xfs`, the xfstests
   shards).

Each slice: Haiku review, then a DeepSeek deciding review, at most two Haiku
rounds. The TLC work is the heavy job.

## What I need from Main

(a) Is `stress_short_test_ext4` the right first test, or do you prefer
`fault_power_kill_test_xfs` (a smaller alphabet, with crashes, closer to what
the model checks best)? (b) Is edges, not states alone, the unit of the
subtraction? (c) Is it acceptable that, by bound 1, the first report may show
the stress test keeps most of its residual properties, so the method's first
result is a precise list of what must be modelled before it can go?
