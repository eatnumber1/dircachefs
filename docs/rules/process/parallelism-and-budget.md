---
id: rule-parallelism-and-budget
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: parallelism-and-budget
order: 10
layout: bullet
title: Parallelism and budget
index: process
index_order: 430
index_text: Parallelism and budget: no limit on the number of lanes or agents running (Bazel's own limits and the remote executors hold the load; nothing queues); per-lane command caps stay (russ, 2026-10-31).
---

A rule must not limit the number of the live lanes. The `user.bazelrc` of a
lane must limit the jobs, the CPU and the memory of the lane. After the work,
an agent must stop the Bazel server of the agent.

<!-- background -->

**There is no limit on the number of lanes or agents running at
once** (russ, 2026-10-31: "I think this means we can remove the limit on
number of lanes running at a time?", after the lane launcher landed).
What holds the load now is Bazel's own limits (`--jobs`, `--local_test_jobs`
and `--local_resources` in each lane's `user.bazelrc` and `.bazelrc`) and
the remote executors, which run every build and test but three light tests
that read the checkout. Nothing queues a build (russ, 2026-12-19: "Delete
the queue.") or looks at the free disk space (russ, 2026-12-27: "you can
delete the free disk space check entirely"). The old limit (at most two building
agents plus two non-building ones, then about three lanes) is deleted.

What stays:

- **The per-lane `user.bazelrc` caps**: `--jobs=4`,
  `--local_test_jobs=2`, 20 GB of build memory and
  `--local_resources=cpu=4` for the build. They limit the width of one
  command (a capped lane cannot start more than one 4-worker TLC beside
  a guest), which nothing else does (time analysis 2026-10-18,
  `docs/plan/notes/time-analysis-2026-10-18.md` section 7: a lane
  without the cap ran uncapped and agents spent 40% of their active
  hours in Bazel on an oversubscribed host).
- Shut down agents, background loops and Bazel servers that are no longer
  needed.
