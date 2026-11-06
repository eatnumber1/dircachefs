# The land-lock model

The model is `land_lock.tla`, F587: lands queue for main. It is written
before the code, as the plan asks of a change to the land protocol.

The problem (Lamport and Main, 2026-11-06): several lands run at once. The
presubmit takes ten minutes and more, and the land that merges first moves main
under every other gated land. F549 regates a land that finds main moved,
which shortens the loss; it does not prevent it. Backus's F579 lost three races
and Lamport queued lands by hand.

## What it models

A land is a branch `l`. Each land takes a ticket from a counter (a claim file
created exclusively under the next number in a directory of the main
repository); it may proceed when no live claim has a lower ticket. A claim of a
dead process is ignored by the others and removed.

`Scope` says what the claim covers. `"345"` is the presubmit (step 3), the check
(step 4) and the merge (step 5): the land takes its ticket at the start,
rebases onto main when it enters, and gates on the main it merges onto.
`"45"` is the check and the merge only: the presubmit runs without the queue,
so a land that enters behind another's merge finds its gate stale, which is the
loss the lock was to end. `Move` is a commit that reaches main outside the
lands; a land that finds main moved gates again whatever the scope (F549,
F584), and that is not counted as a loss to a race.

The actions: `Start` is `run_ancestor` (and the ticket in `"345"`), `Enter` is
the wait that ends when the claim is the lowest live one, `Gate` is
`run_presubmit` and `run_check`, `Merge` is `merge_lane.fast_forward`, `Stale`
is the refusal of the fast-forward that F549/F584 turn into a regate, `Die` is
a killed land whose claim stays.

## What it checks

- `MutualExclusion`: at most one live land holds the queue.
- `Fifo`: the holder has the lowest live ticket.
- `NoStaleMerge`: what merged was gated on the main it merged onto.
- `NoRaceLoss`: no gate went stale because another land merged.
- `Termination`: every land ends merged or dead; a dead holder does not block.

## Known bugs, each with its control (`MC_land_lock.cfg`)

| Cfg | The code that is not there | Fails |
|---|---|---|
| `scope45` | the queue covers steps 4-5 only | `NoRaceLoss` |
| `no_lock` | a land enters whatever the queue holds | `MutualExclusion` |
| `lifo` | the newest claim enters | `Fifo` |
| `never_dead` | a dead land's claim blocks the queue | `Termination` |

Two witnesses (`MC_land_lock_reach_*.cfg`) are expected violated: two lands
merge, one behind the other, and a land holds the queue while a dead land's
claim stands. Without them a queue that never let anyone in would satisfy every
check.

## The scope of the check

Three lands, one move of main outside them and one killed land. The model has
no clean/carries cases (`land_hold.tla` has them) and no retry loop: a stale
gate is one regate in the model as in F549. It does not model a claim removed
by a land that was wrongly judged dead (a recycled pid): the code compares the
process start time, and the model's `Die` is exact.
