---
id: rule-merge-through-merge-lane
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: merge-through-merge-lane
order: 20
layout: block
title: Merge through merge_lane
index: process
index_order: 95
index_with: dispatch-prompt
---

Each foreman merges its own branch through `tools/agents/merge_lane.py`
(`tools/agents/README.md`); a refusal belongs to whoever owns the branch,
not to Main. It fast-forwards `main` to the lane's branch, runs the
commit subject gate and `tools/repo_shape.py` over the new commits, and
clears the lane's dashboard state. It never runs the tests --
`test_first` stays with the orchestrator, in the lane -- but a merge
needs the pre-merge record of the tip's tree, the full presubmit
(`bazel test --config=presubmit //...`) run in the lane through
`tools/agents/bazel_gate.py`, no hand-picked targets (F277, [broken
main](/docs/rules/process/broken-main-blocks-merges.md)). F139 in
`docs/plan/followups.tsv` is the step that makes it the only way to merge
and the single act that merges and tests: the affected targets, computed
from the changed files, run on the lane tip. A conflict with `main` (a
branch that is not a fast-forward of it) goes back to
its owner, who rebases its commits onto a fresh branch. The gate is main's,
never the branch's own (F218, russ, 2026-10-26: "OK", to Main's proposal
that gating checks run from
main): `merge_lane --check` and a merge refuse unless `merge_lane.py` and
`premerge.py`, as the process loaded them, have the content of main's
`tools/agents/` files, and a source they cannot compare is no answer
([fail-no-answer](/docs/rules/process/fail-no-answer.md)); `land` runs the
check and the merge from the lane's gate checkout `<lane>.gate` (a detached
worktree moved to origin/main in which land runs no Bazel: Bazel builds
`//tools/agents:merge_lane` in the branch's lane, and land hands merge_lane the
test graph, the test list and the pinned guide from that binary's runfiles
tree), never from the branch and never
by switching a working lane, since the first `--check` of
a step that deleted a bound ran the branch's own gate and did not show the
bound; a refusal of the gate has no way past that land names (russ,
2026-11-02: "Why does land give instructions on how to bypass land?").
`repo_shape.py` reads the pinned Google
guides, which merge_lane gets as data (`--pinned-file`, from the runfiles of
the built `//tools/agents:merge_lane`, the way `bazel run` gives it) and hands
on as `--pinned-guides=DIR`: the main checkout has no `bazel-*` symlink to
find them by, and a path that is missing or holds no guide is no answer and
refuses.
The check covers those two files only: it
does not cover `dashboard_lanes.py`, `commit_subjects.sh` (read from main's
tree, which is main's before the merge) or `repo_shape.py` (the branch's
tree in a check, main's after the fast-forward in a merge), and it is in
`main()`, so a caller that imports `merge_lane()` or `check_lane()` skips it
(`tools/agents/README.md`, "merge_lane"). The `union.py` conflict helper is
retired from the orchestrator's practice (russ, 2026-10-24: "Those tests
should be getting run before the merge, and if there's merge conflicts it
goes back to the lane and you don't handle it."; "let's make the act of
merging and the act of testing be the same thing -- like a wrapper script or
something").
