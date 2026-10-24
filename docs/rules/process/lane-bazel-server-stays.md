---
id: rule-lane-bazel-server-stays
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
section: lane-bazel-server-stays
order: 10
layout: bullet
title: Lane bazel server stays
index: process
index_order: 170
index_with: two-failures-stop
---

Leave the lane's Bazel server running at the end of a step; the next step
reuses it (servers started in temporary worktrees are shut down: see
`docs/style.md` 3, "Everything goes through Bazel").
