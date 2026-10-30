---
id: rule-bound-unverified-merges
kind: local
mechanized: [//tools/agents:merge_lane_test]
audience: [orchestrator]
strength: rule
section: bound-unverified-merges
order: 31
layout: block
title: Bound on unverified merges
index: process
index_order: 97
index_text: At most 16 code merges land after main's last full large-tier pass; merge_lane refuses the next, and the merging foreman unblocks it by running the large tier locally at main's tip and recording a pass (russ, 2026-10-27: "Adopt it with a modification. I won't always be around to push, so if we hit the block, run the large tests locally to unblock."). Doc-only merges are never counted.
---

Code merges land faster than the large tier verifies them, and a red
large-tier result that arrives after many merges is expensive to bisect
(F221). `tools/agents/merge_lane.py` therefore counts the code merges since
main's last full large-tier pass and refuses the next code merge once the count
has reached `MAX_UNVERIFIED` (16, one place: the constant in `merge_lane.py`).
A large-tier pass at a main commit verifies every merge up to and including it.
A merge whose files are all under `docs/` or Markdown is a doc merge: never
counted, never refused. A pass is a successful push run of workflow CI in the
dashboard's `ci.json` whose `full` jobs succeeded (a skipped job is no pass),
or a manual run recorded in `large_tier_manual.txt` there. The refusal exits 1
like the others and names the count, the limit and the procedure below.

russ, 2026-10-27: "Adopt it with a modification. I won't always be around to
push, so if we hit the block, run the large tests locally to unblock. Also set
the cap to 16 instead of 8 (so bisection requires 4 steps instead of 3, but it
blocks less often)."

To unblock, the merging foreman runs the large tier locally at main's tip:
in a worktree of main (a lane checked out at `main`, not the main checkout,
whose Bazel server is russ's), one guest at a time and uncached, with access
to `/dev/kvm`:
`.github/ci/test.sh --sizes=large,enormous --shard=0/1 --local_test_jobs=1 --cache_test_results=no`
(the sizes of CI's `full` job; not `--config=fast`, which keeps only small
tests, and with `--shard`, without which test.sh ignores `--sizes`). Only if it passes, the foreman records the
commit the run was at with merge_lane's manual record,
`git -C WORKTREE rev-parse HEAD >> "$DCFS_DASHBOARD_DIR/large_tier_manual.txt"`,
which clears the count of every merge up to that commit. If it is red, the
foreman records nothing: each red target is marked with an owner and a step
(`merge_lane --mark-red TARGET --owner OWNER --step STEP`,
[`rule-broken-main-blocks-merges`](/docs/rules/process/broken-main-blocks-merges.md)),
and the bisection over the unverified merges is at most 4 large runs
(`ceil(log2 16)`, the first red not counted). The count starts from zero when
this lands: merge_lane records the merges it makes, and none is recorded yet.

The model is `formal/mergebound.tla` (`formal/README-mergebound.md`: the value
of N, the known bugs); `merge_lane` is trace-validated against it
(`//formal:trace_mergebound_real_test`).
Why: it bounds how many merges a red result can be blamed on, so that
bisecting costs at most four large runs, without a per-merge large run; the
local run keeps merges moving when nobody is there to push.
