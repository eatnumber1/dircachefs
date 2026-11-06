# The land-hold model

The model is `land_hold.tla`, F549: `tools/agents/land.py` keeps a passed gate
when main moves. It is written before the code, as the plan asks of a change
to the land protocol.

The problem (Main, 2026-11-05, message 296): Dijkstra's kvm land #2 passed its
presubmit and then failed merge_lane's fast-forward check (not land's ancestor
step: land did not fetch after step 1) because main had moved 61 commits in
the gap, and the foreman rebased by hand and ran land again. The gate takes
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
In the code the patch-id keeps context lines, so the same clean rebase carries
or not by which commits main gained near the hunks, and the verdicts are judged
again at merge time (`check_review`); three lands cover both values. The
carried records (`review_verdict record --rebased-from`) are written by land's
regate, and the pre-merge record by the gate run; `Gate` stands for the gate
on them.

Each action names its code: `Start` is `run_ancestor`, `Gate` is
`run_presubmit` and `run_check`, `Merge` is `merge_lane.fast_forward`, and
`Stale` is the refusal that `fast_forward` gives or, when the move changed a
gate source, `check_gate_source`'s "is not main's". So the code step's regate
must fetch and move `<lane>.gate` again, or it is refused as "is not main's".
In the code only `run_merge`'s fetch and ancestor test trigger the regate: a
move during step 5 itself (after that fetch, before `fast_forward`) is refused
without its pass: a window the model does not cover (it lets every
move start the regate).

## Properties

- `NoStaleMerge`: a merged branch was gated on the main it merged onto.
- `CarriedOnly`: a rebase happened only for a clean branch whose verdicts carry.
- `OnePass`: at most one rebase-and-gate pass.
- `RefusedForAReason`: a refused branch has a recorded `reason` that holds: a
  conflict, verdicts that do not carry, or main moved again after the one pass
  (`gatedOn < main`). A second move during the regate refuses, and another
  land's merge is such a move, the common case under load. Today's land
  refuses a clean carried branch as `movedAgain` with no pass behind it,
  which fails this.
- `ReachRegatedMerge` is a witness, expected violated
  (`land_hold_reach_regated_test`): a regated land merges after its one pass.
  Without it a regate that always refused would satisfy every other check.
- `Termination`: every land ends merged or refused (weak fairness per land).
  It follows from the bounds (`Move` is bounded, so the state graph is finite
  and acyclic), so it holds in every configuration, `loop` included; "never a
  loop" rests on `OnePass` alone.
- `NoStaleMerge` restates `merge_lane`'s fast-forward check, and the code has a
  second defence: `check_premerge` refuses a stale tree (`stale_tree`).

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
`gate.tla`), a gate that fails (a refusal with no pass, whatever `Clean` and
`Carries` say), a conflict that only shows when the rebase runs (the code
refuses it and puts the branch back), and the code: land.py's charter said it
never rebases; step 5's regate (docstring and README) is the one rebase. Two
races of the code are not moves of main: F546's `FETCH_HEAD` ("moved while it
was fetched") must not burn the pass, and `merge_lane`'s `reset --keep` after a
failed repo_shape sends main forward and back, so a land that rebased onto that
short-lived tip burns its pass. What refuses it is `check_review`, which
judges the carried records against the old tip M0 and refuses because
`same_patch_problem(M0, T, T')` differs (the rebased tip also holds the reset
commit); the fast-forward check does not, as M0 is an ancestor of the new
branch.

A queue is the other choice F549 named. A lock before `Start` serializes the
whole presubmit, the most expensive form; if refusals after a pass prove
frequent, a lock around only the regate and the merge is the narrower one. The
policy, confirmed 2026-11-06: rebase and regate once now, no queue.

## Trace validation

None yet: `land.py` emits no events. The registry row in
`tools/repo_shape_models.txt` says so.
