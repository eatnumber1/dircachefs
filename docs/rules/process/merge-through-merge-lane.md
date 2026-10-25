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

The merge goes through `tools/agents/merge_lane.py`, the only way to merge
(`tools/agents/README.md`): it is the single act that merges and tests, so
the orchestrator runs no tests by hand at the merge -- the tool computes the
affected targets and runs them on the lane tip. A conflict with `main` (a
branch that is not a fast-forward of it) is not resolved by the orchestrator;
the step goes back to a foreman run that rebases its commits onto a fresh
branch, and a fix the orchestrator wants on a branch goes back to the lane
the same way. The `union.py` conflict helper is retired from the
orchestrator's practice (russ, 2026-10-24: "Those tests should be getting
run before the merge, and if there's merge conflicts it goes back to the
lane and you don't handle it."; "let's make the act of merging and the act
of testing be the same thing -- like a wrapper script or something").
