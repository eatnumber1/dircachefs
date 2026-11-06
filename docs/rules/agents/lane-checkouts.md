---
id: rule-lane-checkouts
kind: local
mechanized: none
audience: [author]
strength: rule
section: lane-checkouts
order: 10
layout: bullet
title: Lane checkouts
index: process
index_order: 50
index_with: lane-clones
---

Lane checkouts for agents: `~/Sources/dircachefs/lanes/lane-N`
(N is a lane russ has trusted, `docs/rules/process/numbered-trusted-lanes.md`;
gitignored; `docs/plan/process.md`). Do not use the
agent tool's worktree isolation; use the lanes.
