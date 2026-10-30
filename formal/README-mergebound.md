# The bound on unverified merges

`mergebound.tla` models F221: code merges to `main` land faster than the large
tier verifies them, so a red large-tier result can arrive after many merges and
bisecting it costs a lot. `tools/agents/merge_lane.py` counts the code merges
since the last main commit the large tier passed at and refuses a code merge
once the count has reached **N**; a large-tier pass clears it. The bound adds no
compute: the count reads the record CI already writes.

## The model

`h` is main's history, one entry per merge: `"code"` or `"doc"` (a merge whose
files are all documents). `ver` is the number of merges the last pass covers:
a large-tier pass at the main commit of merge `i` verifies merges 1 to `i`.
`Unverified` is the number of code merges after `ver`. Actions:

| Action | Meaning |
|---|---|
| `MergeCode` | a code merge, only while `Unverified < N` |
| `MergeDoc` | a doc merge: never counted, never refused |
| `Refuse` | merge_lane refuses a code merge at the bound; main is unchanged |
| `Pass(i)` | the large tier passed at merge `i`'s commit (CI's `full` job, or F186's runner) |
| `ManualPass` | the foreman ran the tier by hand at main's head and recorded it |

Checked (`MC_mergebound.cfg`, `//formal:mergebound_test`): `Bounded`
(`Unverified <= N` in every state), the action properties
`CodeMergeBelowBound`, `VerifiedMonotone` and `DocUncounted`, and under
`FairSpec` the liveness property `EveryCodeMergeLands`. Fairness assumes that
a pass eventually happens while merges are unverified and the tier is not
skipped; that is the premise the known bug below removes.

## Known bugs

| Configuration in `known_bugs/` | Bug | Result |
|---|---|---|
| `mergebound_nobound.cfg` | merge_lane does not refuse at the bound | `Bounded` is violated |
| `mergebound_skip.cfg` | CI silently skips the large tier, so no pass is ever recorded | `EveryCodeMergeLands` is violated: after N code merges, `Refuse` is the only way on and the bound blocks code merges forever |

The second one is a real liveness finding, not a defect of the model to hide:
the bound trades a stuck main for a bounded bisect. A skipped job is not a
pass (GitHub reports a skipped job's result as `skipped`, and a workflow run
whose `full` job was skipped can still conclude `success`), which is why the
tool must not read a run as a pass unless the large-tier job ran; see
`tools/agents/README.md`, "merge_lane".

### What the foreman does at the block

russ will not always be around to push, so CI may have no large-tier result for
main when the bound is reached (or it skips the tier). russ, 2026-10-27: "if we
hit the block, run the large tests locally to unblock". The merging foreman runs
the large tier at main's tip in a worktree of main (a lane checked out at main,
rule 7 of `docs/plan/process.md`), one guest at a time and uncached; the
command is in the rule, `--sizes` being the `full` job's.

Only if the run passes, the foreman records the commit it was at, with
`python3 -I tools/agents/merge_lane.py --record-large-tier LOG --worktree WORKTREE`
(it writes `large_tier_manual.jsonl`, after checking the run's log).
That is `ManualPass`; it clears the count. If it is red, nothing is recorded:
each red target is marked with an owner and a step
(`merge_lane --mark-red TARGET --owner OWNER --step STEP`) and the bisection
over the unverified merges takes at most 4 large runs.

`MC_mergebound_manual.cfg` (`//formal:mergebound_manual_test`) checks that with
that action every code merge lands even though CI never passes. The rule is
`docs/rules/process/bound-unverified-merges.md`.

## The value of N

N is `MAX_UNVERIFIED` in `tools/agents/merge_lane.py`, one place; the trace
check reads it from the trace. It is **16**, russ's decision (2026-10-27: "set
the cap to 16 instead of 8 (so bisection requires 4 steps instead of 3, but it
blocks less often)"), which had these inputs:

- The large tier takes about two hours from a push: the `full` job's
  `timeout-minutes` is 180 (`.github/workflows/ci.yml`) and its comment gives
  45 minutes cold plus 31 to 37 minutes of tests per shard.
- Merges land at about 40 distinct plan steps a day at the busiest
  (2026-10-23: 38, 2026-10-24: 43; `git log --format=%s` first words), about
  3 in a two-hour cycle on average and perhaps twice that in a busy hour. N
  above that rate means a normal cycle never refuses a merge.
- A red large-tier result is bisected over the unverified merges: 16 of them
  take at most 4 bisection steps (`ceil(log2 16)`), 5 large runs counting the
  first red; 8 would take 3 and 4, 32 would take 5 and 6. The cap trades one
  more step for blocking less often.

The mechanical checks of the model hold for any N; the configurations use the
shipped 16, with 18 code merges to want, so that the bound is reached.

## Trace validation

`MergeBoundTrace.tla` checks that a run of `tools/agents/merge_lane.py` is a
behavior of the model, one event for one action and no hidden step between (the
method of `GateTrace.tla`; there is no C++ runner, as TLC runs on the genrule's
output). With `DCFS_MERGEBOUND_TRACE` set, merge_lane writes a JSON line at the
point each event takes effect: `merge_code` and `merge_doc` (the count it
computed before the merge), `refuse` (the count it saw) and `pass` (the record
shows a pass covering the first `at` merges; written on every run that sees one,
so a pass already known is a repeat and no model action). Each line has the
code's bound, which is the model's N. `//formal:merge_lane_trace` runs
`TraceScenarioTest` of `merge_lane_test` with the variable set (three code
merges, a doc merge, a refusal, a CI pass, a merge, a refusal, a manual pass, a
merge) and writes the lines as the module `MCmergeboundReal`;
`trace_mergebound_real_test` checks it. The synthetic traces show what the model
rejects: a code merge past the bound, a wrong count, a refusal below the bound
and a pass past the last merge
(`trace_mergebound_{over_bound,wrong_count,needless_refuse,pass_ahead}`,
expecting TLC's deadlock). An empty trace fails `NonEmptyTrace`.
