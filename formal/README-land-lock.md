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
  one claim file per land, named by its ticket, and the files `seq`, `seq.lock`
  and `seq.tmp` (the look skips every name that is not a number, as
  `foreman_session`'s `listing` does). `seq` holds the NEXT ticket.
- **The ticket.** A land takes a ticket in the section that
  `tools/agents/foreman_session.py` implements in `queue()` and
  `formal/foreman_inbox.tla` models. One way to do each thing: the section is
  extracted from `queue()` into a shared function that takes an open, already
  locked descriptor and leaves it open, and land calls it (`queue()` as it
  stands closes the `O_TMPFILE` descriptor in its `finally`, which drops the
  claim's flock at the link: the bug `lockAfterLink` in effect; it also keeps
  the last name given in its counter, where here `seq` is the next ticket,
  and the extraction states that meaning once). Under a flock of `seq.lock`
  ([flock(2)]) it opens an unnamed file (`O_TMPFILE`, [open(2)]) and locks it,
  reads `seq`, writes `seq + 1` to a temporary file and renames it over `seq`
  ([rename(2)]; never an in-place truncate and write, which a kill between
  leaves empty so that the numbers start again: the bug `inPlaceSeq`, caught
  by `NeverReused`), links the file in as `<ticket>` ([linkat(2)]) and only
  then releases `seq.lock`: lock before link (a linked claim not yet locked
  looks dead: `lockAfterLink`), link before unlock (else a later ticket can
  link and enter first: `linkAfterUnlock`), `seq` written before the link
  (else a kill between leaves a dead claim k with `seq` = k and every later
  land refuses on `EEXIST` for ever in the design, where a refused land reaps
  nothing; the model reaps the dead claim and reuses the number, so it shows
  the refusal and not the for ever: `linkBeforeWrite`, caught by `NoRefusal`,
  which `Termination` cannot see because a refusal ends a land). A missing
  `seq` means 1; an empty or unparsable one, or `EEXIST` from the link,
  refuses (`read_counter`'s reading of a missing file as 0): the land fails
  and does not retry (`refused`). Fsync of the temporary file before the
  rename and of the directory after the rename and after the link keeps a
  power loss from leaving `seq` empty or short, which would refuse every land;
  if that happens anyway the operator removes the dead claims and `seq` by
  hand, only with no land running (every claim's flock can be taken): removing
  `seq` beside a live claim lets the next land reuse its number and breaks
  `MutualExclusion`. The next land then starts at 1. The number comes from
  `seq`, never from the files present, so a number is never reused (the bug
  `reuse`, the pick-then-create race). The claim appears whole, already
  locked, with no empty moment, so no reader sees a claim without a holder. A
  land killed inside the section holds no lock after it (the kernel drops it);
  it leaves no claim if it died before the link, a gap in the numbers if it
  died after the `seq` write, and a whole dead claim, reaped as any, if it
  died after the link and before it closed `seq.lock`. Claim names are
  compared as numbers, not as strings (`10` after `9`).
- **Liveness.** A claim is live while a process holds its flock: the land, and
  during step 5 the `merge_lane` child, which inherits the descriptor
  (`pass_fds`). The kernel drops the lock when the last holder dies. There is
  no pid, no pid file, no start time: those fail in another pid namespace, on
  a recycled pid and for a child that outlives its parent (the bug
  `pidLiveness`). The lock is taken after `land.py`'s `hand_over` returns
  (`land.py` runs step 1 and then `hand_over` in every process, and
  its `execvp` would close a lock taken earlier or leave a first claim dead),
  so the ticket is taken after `hand_over` and before step 3. What the
  flock needs of the code, each an error that makes a claim wrongly live
  (blocks for ever) or wrongly dead (breaks mutual exclusion):
  - `flock(2)`, never `lockf` or `fcntl` record locks: a record lock drops
    when the process closes any descriptor of the file and a forked child does
    not inherit it;
  - a woken waiter closes the descriptor it was woken on before it looks
    again: flock conflicts between two descriptions of one process, so a
    re-look that opens the claim again would wait on itself; a prober or
    reaper unlinks and then closes at once;
  - an owner unlinks its claim and then closes it, never the reverse: a waiter
    woken by the close would take the lock, judge the claim dead and reap it,
    and the owner's own unlink would meet `ENOENT`, which must not fail a land
    that merged (the unlink of a missing file is harmless in any case);
  - the descriptor is non-inheritable except across the `merge_lane` command:
    `run_step_command` also runs Bazel, so `pass_fds` is
    passed per call; a copy in the Bazel server or in a detached `git gc`
    keeps a dead claim live; `merge_lane`'s `run` keeps the default
    `close_fds`;
  - the claim directory is on a local filesystem (flock(2) NOTES: on NFS it
    is emulated with byte-range locks).
- **The wait.** A land proceeds when no live claim has a lower ticket. It waits
  with a blocking flock on the next lower live claim, which the kernel wakes on
  release or death; it then looks again. There is no polling, and no event to
  lose: an inotify wait would lose a release between the look and the sleep,
  and a dead holder makes no event at all (the bug `edgeWake`).
- **Removal.** A claim is unlinked once `merge_lane` has exited, including its
  reset path (`Release`; the bug `releaseEarly`), by the land. When the land was
  killed, `merge_lane` knows no claims: the exit of the child drops the lock,
  the claim is dead and a waiter reaps it (`Reap`). A land that fails (red
  presubmit, conflict, verdicts that do not carry) unlinks its own claim
  (`Fail`). A waiter that can take the flock of a claim exclusively knows
  the owner is dead and unlinks it (`Reap`); two reapers are harmless (unlink
  of a missing file), and none can remove a live claim, since it would not
  get the flock.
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

The actions: `Lock`, `WriteSeq` and `Link` are the ticket section, `Enter` the
wait that ends when the claim is the lowest live one, `Gate` is
`run_presubmit` and `run_check`,
`BeginMerge` starts `merge_lane` (when main is the gated base), `FinishMerge` is
its `git merge --ff-only` and exit, `MergeRefused` its refusal when main moved
since it started (today `run_merge_lane` fails on a refusal; the
model regates a live land, a choice the code must make, and a killed land's
claim is dead), `Release` the unlink, `Stale` the refusal of step 4 or 5 that
F549/F584 turn into a regate, `Fail` a failure of the land's own, `Die` a
killed land and `Reap` the unlink of a dead claim. A land killed while
`merge_lane` runs keeps its claim live: the child goes on, and moves main.

## What it checks

- `MutualExclusion`: at most one process group holds the queue.
- `NeverReused`: no number is linked twice (a history set).
- `NoRefusal`: no land is refused by `EEXIST` or an unreadable `seq`.
- `Fifo`: the holder has the lowest live ticket.
- `NoStaleMerge`: what merged was gated on the main it merged onto. This is
  `merge_lane`'s fast-forward check at work, not the lock's (the bug
  `noFFCheck`).
- `NoRaceLoss`: no gate went stale because another land merged.
- `Termination`: every land ends merged and released, failed, refused or dead.
  `Fail` is outside the fairness set, so a stuck land is not made to fail. It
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
| `in_place_seq` | `seq` truncated, then written in place | `NeverReused` |
| `link_after_unlock` | `seq.lock` released before the link | `MutualExclusion` |
| `lock_after_link` | the claim linked before it is locked | `MutualExclusion` |
| `link_before_write` | the claim linked before `seq` is written | `NoRefusal` |

With three lands only `NeverReused` can fail for `in_place_seq`; the harm (a
reset ticket enters beside the holder, since `Reap` deletes by name and
`Lowest` orders by number) needs a fourth land, and `NeverReused` stands in.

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

## What land.py does today (F722), and why it is not this model

`land.py` took the smaller design first (Main, messages 588 and 589): one
`flock(2)` on `lanes/.land.lock`, taken at step 4 and held to the merge, with
the presubmit outside it. That is the scope `"45"` of this model, which the
known bug `scope45` calls a loss: a land that enters behind another's merge
finds its gate stale. The code answers that stale gate where the model says it
cannot be avoided, with the regate under the lock (review and presubmit again,
cached by Bazel, about 100 s against 650 s cold): a stale gate costs a cached
presubmit and no failure, and `NoStaleMerge` holds because `merge_lane`
merges with `--ff-only` (`merge_lane.py`), which refuses a main that moved;
the fetch and ancestor test under the lock only turn that refusal into the
regate. The FIFO tickets and claim files of scope `"345"` were set
aside because they cost a claim protocol (publish before waiting, reap dead
claims, keep the lock in the merge child) for a saving of that cached
presubmit; the lock a land waits on is the kernel's, so the claim files'
failure modes (`EEXIST`, a stale claim, `Reap`) do not exist.

What the model has not been given, and the code differs on:

- No order among waiters: `flock` wakes any one, so a land can wait behind
  later ones. `Termination` holds while every land ends; fairness is open
  (F587).
- The merge child (`merge_lane`) does not hold the lock. A land killed while
  `merge_lane` runs drops the lock with its process (SIGKILL included) and the
  child goes on to move main, so the next land's fetch sees the move and
  regates. `test_a_process_a_step_leaves_behind_does_not_keep_the_lock`
  shows the lock does not follow a child. `pid_liveness` is the F587 piece
  for it.
- The step-1 regate before any gating (a rebase only) is not modelled; it
  changes the branch, not main.

A model of this hybrid (scope `"45"` with `Stale` keeping the lock, a no-loss
property that allows one regate, and `Termination`) is F587's remaining part.

[flock(2)]: https://man7.org/linux/man-pages/man2/flock.2.html
[open(2)]: https://man7.org/linux/man-pages/man2/open.2.html
[rename(2)]: https://man7.org/linux/man-pages/man2/rename.2.html
[linkat(2)]: https://man7.org/linux/man-pages/man2/link.2.html
