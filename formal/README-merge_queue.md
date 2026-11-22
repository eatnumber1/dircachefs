# The merge-queue model

The model is `merge_queue.tla`, F1080 (an outage, opened 2026-11-18): a merge
queue that tests queued branches together. It is written before the code, as
the plan asks of a change to the land protocol, and it stands for the queue
runner to be built in `tools/agents/land.py`.

The problem: today each land runs its own presubmit outside the land lock
(`lanes/.land.lock`, taken at step 4 and held to the merge), and a land whose
gate went stale while main moved is regated under the lock
(`formal/README-land-lock.md`, "What land.py does today"). Main moving forces
a rerun for that branch ("no passing pre-merge record for its tree",
2026-11-18). On 2026-11-18, 81 `bazel_gate` processes were waiting and lands
waited behind ordinary test runs.

## The design

- **The queue.** Branches whose review passed (land's steps 1 and 2) wait in
  order. They are not tested one at a time.
- **A batch.** The queue tests the head `k` branches (`k` at most the batch
  size) merged onto the current main as one tree, with one presubmit.
- **A pass lands the whole batch** by fast-forwarding main to exactly the
  tested tree. Nothing is rebased after the test: what lands is what ran.
- **A failure is split.** A failing batch of more than one is halved and the
  head half is tested next, on the same main; a failing batch of one is the
  failing branch, which goes back to its author (ejected). After a pass or an
  ejection the next batch is again of full size, so the branches behind a
  half that passed are tested on the new main, after the half landed.
- **A move of main invalidates the test in flight.** Anyone else moving main
  (russ's own commits, a direct `merge_lane` run) leaves the test on a main
  that is gone: its tree is no longer main's child. The batch goes back to
  the head of the queue and is tested again on the new main, never landed.
  The old run is not killed (a `bazel test` goes on); its result is
  dropped when it arrives.

## What it models

The constants: `Branches`, `Bad` (the branches that fail every test they are
part of; nothing else fails), `BatchSize`, `MaxMoves` (how often main moves
outside the queue) and `Bug`.

The variables: `main` (main's history: the landed branches in order and the
outside commits), `queue` (the waiting and testing branches, in order; the
batch is its head), `st` (each branch: `new`, `waiting`, `testing`, `landed`,
`ejected`), `limit` (the size of the next batch, halved by a split),
`restarts` (how often the runner was killed, at most one), `cur` (the test in
flight: its batch and the main it was based on) and `runs` (the runs not yet
applied, each with its batch, its base and its state). The ghosts `passed`,
`untested` and `stale` are the history the safety properties read;
`batchLand`, `retestLand`, `splitLand` and `dropped` feed the witnesses.

A run is named by its batch and its base. After a `Restart` of the runner,
the old run and the new test of the same batch on the same main share that
name: the old result answers the new test, which is safe, since it is the same
tree. Runs overlap in time: a dropped run goes on beside a new test, so the
runner must not assume one `bazel` process at a time.

## From the model to land.py

| Action | The implementation in `tools/agents/land.py` |
|---|---|
| `Enqueue(b)` | `land.py` runs steps 1 (ancestor) and 2 (review) as today and then adds the branch to the queue instead of running the presubmit |
| `StartTest` | the runner (one at a time) fetches, makes the batch tree on main's tip in a scratch checkout (each branch rebased onto the one before, so the history stays linear and the fast-forward keeps every hash `merge_lane` needs), and starts `bazel test --config=presubmit //...` on it through `bazel_gate.py`, which writes the pre-merge record for that tree |
| `Finish(r)` | the presubmit's exit status |
| `Apply(r)`, a pass | the runner fetches; main still the base: `merge_lane` fast-forwards main to the tested commit (`git merge --ff-only`, which refuses a main that moved) |
| `Apply(r)`, a failure | a split: the head half goes next; or, for a batch of one, the branch goes back to its author with the failure's log |
| `Apply(r)`, main moved | as `Invalidate` |
| `Invalidate` | the runner's fetch after completion sees main is no longer the base: it discards the result and starts the batch again on the new main, never rebasing a pass |
| `Move` | a commit that reaches main outside the queue |
| `Restart` | the runner is killed and starts again: it forgets the test in flight and the split level (the next batch is of full size) and reads the queue; a run it left goes on |

The review verdicts are recorded per tree, so a branch rebased into a batch
carries its verdicts as the regate does today
(`review_verdict --rebased-from`); the model takes review as done
before `Enqueue`. `Enqueue` records the reviewed commit hash of the branch and
`StartTest` builds from that hash: a real step branch can gain commits after
review, which the model, fixing a branch at `Enqueue`, does not have.

The lock. The test runs outside the land lock; the
lock (`formal/land_lock.tla`) covers only the runner's fetch and the
fast-forward. `Move` (russ's own commits, a direct `merge_lane` run) can
therefore happen during a test, and the fast-forward refuses a moved main.
`tools/agents/land.py:drain_queue` also holds a separate runner flock across
batch processing; admission takes only the dashboard lock. A singleton
already on the exact tested base needs no rebase and uses its warm checkout.
The crash-before/after-ff journal and commit-keyed receipts are described in
`docs/plan/notes/merge-queue-design-2026-11-21.md` and checked by
`tools/agents/land_test.py:LandTest`.

## What it checks

Each property is a definition in `formal/merge_queue.tla`, checked by
`//formal:merge_queue_test` and `//formal:merge_queue_two_bad_test`.

- `LandsTested`: the queue only moves main to a tree that passed a test, by
  fast-forward from exactly the main it was tested on (a `Move` is not the
  queue's).
- `BadNeverLands`: no bad branch is on main.
- `NoStaleApply`: no test result is applied to a main other than the one it
  was tested on.
- `NoRepeat`: no branch is on main twice.
- `LandsTested` and `NoStaleApply` hold by construction of `Apply`'s guards;
  their force comes from the controls that remove those guards.
- `GoodLands`, `BadEjected` (under `FairSpec`: weak fairness of every queue
  step; `Move` is bounded by `MaxMoves` and not fair): every good branch
  lands, even with bad branches queued and main moving, and every bad branch
  is ejected. Liveness assumes main stops moving for the length of one
  presubmit and that the runner is not killed during every test: with
  `MaxMoves` and the one restart finite every test eventually runs
  undisturbed, but if main moved once per presubmit every test would be
  dropped and nothing would land (no row yet).

## Configurations

| Cfg | Scope |
|---|---|
| `MC_merge_queue.cfg` | three branches, one bad, batches of up to three, one move; the control of every known bug |
| `MC_merge_queue_two_bad.cfg` | four branches, two bad, batches of up to four, one move: a split meets a second bad branch in the other half |

## Known bugs, each with its control (`MC_merge_queue.cfg`)

| Cfg | The code that is not there | Fails |
|---|---|---|
| `no_retest` | the queue does not notice main moved, and a pass on the old main lands by rebasing the batch onto the new one (a rebase after the test with no regate, which `land.py` does not do today) | `LandsTested` |
| `stale_pass` | a result is matched to the test in flight by its batch alone, so the pass of a run on the main before a move lands the retest of that batch | `NoStaleApply` |
| `eject_batch` | a failing batch goes back to its authors whole, with no split | `GoodLands` |
| `no_split` | a failing batch is tested again whole | `BadEjected` |
| `half_lands_whole` | after a split, the pass of the head half lands the head `BatchSize` of the queue, the bad branch among them | `BadNeverLands` |

Three witnesses (`MC_merge_queue_reach_*.cfg`) are expected violated: a batch
of two or more lands, a batch lands after a move of main dropped a test, and a
batch lands after a split. Without them a queue that only ever tested one
branch would pass every property.

## What it leaves out

- **Flaky tests.** A test result is exact: a bad branch fails every test it
  is in, and nothing else fails. A flake would eject a good branch; that
  incident history is left out as a temporary assumption (no row yet).
- **Interactions.** A branch's badness is its own. Two branches that pass
  alone and fail together are not modelled; bisection would eject the later
  one (the head half passes and lands), which is the author to ask.
- **Conflicts.** A batch that does not rebase cleanly is not modelled. The
  implementation names and returns the conflicting member with a refusal
  receipt, retaining unrelated admissions. This construction refusal is not
  a presubmit Reject of an untested batch; no failing target is invented.
  Infrastructure rebase errors without unresolved index stages do not eject
  a member. A corrected reviewed source can be admitted again; an obsolete
  refusal cannot evict a replacement identity admitted during construction.
- **Kills and crashes** of the runner are `Restart`; a crash in the middle of
  the fast-forward is not (`git merge --ff-only` is one ref update). One
  runner is assumed (the runner flock); the land lock covers only apply.
- **Speculation.** One test is current at a time (a dropped run may still go
  on). Testing the next batch on the prediction "main plus the batch in
  flight" before that one passes is a later step, and would need its own
  property.
- **Leaving the queue.** An author cannot withdraw a branch, and a branch
  ejected does not come back on its own: a new review and `Enqueue` is a new
  branch.
- **Batch size.** The model fixes it; choosing it (and the time a batch waits
  to fill) is for measurement (F1080, "measure first").
