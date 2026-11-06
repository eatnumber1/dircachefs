# The land-hold model

The model is `land_hold.tla`, F549: `tools/agents/land.py` keeps a passed gate
when main moves. It is written before the code, as the plan asks of a change
to the land protocol.

The problem (Main, 2026-11-05, message 296): Dijkstra's kvm land #2 passed its
presubmit and then failed the ancestor check because main had moved 61 commits
in the gap, and the foreman rebased by hand and ran land again. The gate takes
minutes, and half an hour when it is busy (the presubmit of F549's own docs-only
row took 1,576 s on 2026-11-05), so main moves during almost every land.

## What it models

A land is a branch `l`. `Start` takes main as its base, `Gate` is the presubmit
and the check on that base, `Merge` is the fast-forward and needs main to
still be the gated base. `Move` is another commit reaching main (at most
`MaxMoves`); every merge of a land moves main too. `Stale` is a gated branch
whose base main left. Today's land (`Policy = "refuse"`) refuses it. F549's
(`Policy = "regate"`) rebases and gates again, once, when the rebase is clean
and the verdicts carry by patch-id (`review_verdict --rebased-from`), and
refuses with a reason otherwise. No retry loop.

`Clean[l]` and `Carries[l]` are constants: whether the rebase onto the new main
has no conflict, and whether the net diff keeps its `git patch-id --verbatim`.

## Properties

- `NoStaleMerge`: a merged branch was gated on the main it merged onto.
- `CarriedOnly`: a rebase happened only for a clean branch whose verdicts carry.
- `OnePass`: at most one rebase-and-gate pass.
- `RefusedForAReason`: a refused branch had its pass, or does not rebase clean,
  or its verdicts do not carry.
- `Termination`: every land ends merged or refused (weak fairness).

## Configurations and known bugs

`MC_land_hold.cfg` is the policy, three branches (`carried`, `uncarried`,
`conflict`) and two moves. Each known bug has this configuration's constants
except one, and a test that expects its violation:

| Config | Bug | Fails |
|---|---|---|
| `land_hold_noRegate` | rebase, then merge on the old gate | `NoStaleMerge` |
| `land_hold_loop` | gate again as often as main moves | `OnePass` |
| `land_hold_uncarried` | rebase though the patch-id changed | `CarriedOnly` |
| `land_hold_refuse` | today's land | `RefusedForAReason` |

## What it does not cover

How long a gate takes, which lands run at once (the Bazel gate's fair queue,
`gate.tla`), the `FETCH_HEAD` race of F546, and a conflict that only shows when
the rebase runs. A queue that serializes lands instead of a regate pass is the
other choice F549 named; the model keeps a land's place by the rebase, and a
queue would add a lock before `Start`.

## Trace validation

None yet: `land.py` emits no events. The registry row in
`tools/repo_shape_models.txt` says so.
