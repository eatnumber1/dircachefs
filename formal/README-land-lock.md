# The land-lock model

The model is `land_lock.tla`, F587: lands queue for main. It is written
before the code, as the plan asks of a change to the land protocol.

The problem (Lamport and Main, 2026-11-06): several lands run at once. The
presubmit takes ten minutes and more, and the land that merges first moves main
under every other gated land. F549 regates a land that finds main moved, which
shortens the loss and does not prevent it. Backus's F579 lost three races and
Lamport queued lands by hand.

## The design

- **Where.** A directory inside main's `.git/` (not in the working tree:
  `merge_lane.with_untracked_of` lists and copies untracked files, and a claim
  that vanished between the two would refuse the holder's own merge). It holds
  one claim file per land, named by its ticket, and a file `seq`.
- **The ticket.** A land takes a ticket in one critical section under a flock
  of `seq.lock`: it creates a claim file (a temporary name) and locks it,
  reads `seq`, writes `seq + 1`, links the claim in as `<ticket>` and releases
  `seq.lock`. The number comes from `seq`, never from the files present, so a
  number is never reused: a land that read an empty directory and stalled
  cannot create a ticket that an earlier land already released (the bug
  `reuse`, the pick-then-create race). The claim appears whole, already
  locked, with no empty moment (publishing is `link(2)` of a finished file, or
  `renameat2` with `RENAME_NOREPLACE`), so no reader sees a claim without a
  holder. A land killed inside the section leaves no claim and holds no lock.
  Claim names are compared as numbers, not as strings (`10` after `9`).
- **Liveness.** A claim is live while a process holds its flock: the land, and
  during step 5 the `merge_lane` child, which inherits the descriptor
  (`pass_fds`). The kernel drops the lock when the last holder dies. There is
  no pid, no pid file, no start time: those fail in another pid namespace, on
  a recycled pid and for a child that outlives its parent (the bug
  `pidLiveness`). The lock is taken after `land.py`'s `hand_over` (its
  `execvp` closes close-on-exec descriptors), so the ticket is taken at the
  start of the handed-over process, before step 1 runs.
- **The wait.** A land proceeds when no live claim has a lower ticket. It waits
  with a blocking flock on the next lower live claim, which the kernel wakes on
  release or death; it then looks again. There is no polling, and no event to
  lose: an inotify wait would lose a release between the look and the sleep,
  and a dead holder makes no event at all (the bug `edgeWake`).
- **Removal.** A claim is unlinked once `merge_lane` has exited, including its
  reset path (`Release`; the bug `releaseEarly`), by the land or, when the land
  was killed, by the exit of the child. A land that fails (red presubmit,
  conflict, verdicts that do not carry) unlinks its own claim (`Fail`). A
  waiter that can take the flock of a claim exclusively knows the owner is dead
  and unlinks it (`Reap`); two reapers are harmless (unlink of a missing
  file), and none can remove a live claim, since it would not get the flock.
- **Scope.** `"345"` (the design): the claim covers the presubmit (step 3),
  the check (4) and the merge (5), and the land rebases onto main when it
  enters, so it gates on the main it merges onto. `"45"` covers the check and
  the merge only; the presubmit then runs unqueued and a land that enters
  behind another's merge finds its gate stale, which is the loss the lock was
  to end (the bug `scope45`, proof that Main's first wording does not end the
  races). Where step 2 (review) sits relative to the entry rebase is for the
  code: the verdicts carry by `review_verdict --rebased-from` as the regate
  does.

## What it models

A land is a branch `l`. `Move` is a commit that reaches main outside the
lands: russ's own commits, a direct `merge_lane` run or a land still running
the `land.py` of before the queue. A land that finds main moved gates again
whatever the scope (F549, F584), which is not counted as a loss to a race.

The actions: `Start` is the ticket section, `Enter` the wait that ends when the
claim is the lowest live one, `Gate` is `run_presubmit` and `run_check`,
`BeginMerge` starts `merge_lane` (when main is the gated base), `FinishMerge` is
its `git merge --ff-only` and exit, `MergeRefused` its refusal when main moved
since it started, `Release` the unlink, `Stale` the refusal of step 4 or 5 that
F549/F584 turn into a regate, `Fail` a failure of the land's own, `Die` a
killed land and `Reap` the unlink of a dead claim. A land killed while
`merge_lane` runs keeps its claim live: the child goes on, and moves main.

## What it checks

- `MutualExclusion`: at most one process group holds the queue.
- `Fifo`: the holder has the lowest live ticket.
- `NoStaleMerge`: what merged was gated on the main it merged onto. This is
  `merge_lane`'s fast-forward check at work, not the lock's (the bug
  `noFFCheck`).
- `NoRaceLoss`: no gate went stale because another land merged.
- `Termination`: every land ends merged and released, failed or dead. It
  assumes that no live holder hangs (`land.py` has no timeout: the way out is
  that someone kills the land, `Die`, and the claim list says who holds the
  queue) and that main moves outside the lands at most `MaxMoves` times, which
  bounds the regates; more moves make the real land refuse with "main moved
  again after the regate" (`land.py`), which the model does not reach.

## Known bugs, each with its control (`MC_land_lock.cfg`)

| Cfg | The code that is not there | Fails |
|---|---|---|
| `scope45` | the queue covers steps 4-5 only | `NoRaceLoss` |
| `no_lock` | a land enters whatever the queue holds | `MutualExclusion` |
| `lifo` | the newest claim enters | `Fifo` |
| `never_dead` | a dead land's claim blocks the queue | `Termination` |
| `reuse` | the ticket is the highest file plus one, picked then created | `MutualExclusion` |
| `pid_liveness` | liveness by the land's pid: its merge child is unprotected | `NoRaceLoss` |
| `release_early` | the claim goes when `merge_lane` starts | `NoRaceLoss` |
| `edge_wake` | a waiter sleeps on a release event | `Termination` |
| `no_ff_check` | `merge_lane` merges without the fast-forward check | `NoStaleMerge` |

Two witnesses (`MC_land_lock_reach_*.cfg`) are expected violated: a land merges
after it waited behind another (`waited` is a history variable), and a land
holds the queue while a dead land's claim of a lower ticket stands. Without
them a queue in which nobody waited would pass every invariant.

## The scope of the check

Three lands, one move of main outside them, one killed land and one failure.
The model has no clean/carries cases (`land_hold.tla` has them) and bounds the
regates by `MaxMoves` alone. A claim is an exact oracle of liveness in the
model (the flock); what the flock needs of the code is above: take it before
publishing, keep it in the child, take it after `hand_over`.
