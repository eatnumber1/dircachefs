---
id: rule-warm-lanes-only
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
purpose: A fresh clone extracts the toolchain and analyses the build again, which took up to 104 minutes.
who: [everyone]
applies_when: You give a job or a worker a place to run.
section: warm-lanes-only
order: 10
layout: block
title: Warm lanes only
index: process
index_order: 35
index_text: Dispatch into the lanes through setup_lane.py; never a fresh clone per job.
---

When an agent starts a worker, the agent must name the lane of the worker.

<!-- background -->

Dispatch every job into one of the lanes
(`~/Sources/dircachefs/lanes/lane-N`; which lanes,
`numbered-trusted-lanes.md`), never a fresh clone per job (the orchestrator's
ruling, 2026-10-24, narrowed to the trusted lanes 2026-11-06 by
`numbered-trusted-lanes.md`; from the perf spike russ asked for,
`docs/plan/notes/perf-spike-2026-10-24.md`; AGENTS.md already sends each agent
to a lane — this rule sends each dispatch to one too). A fresh clone has a new
Bazel output base and pays twice: it re-extracts the 2.1 GB LLVM toolchain (15
copies, 31.5 GB, across the spike's 12-hour window) and re-analyzes with an
empty Skyframe cache, up to 104 minutes on lane-25.97 — 7.5 hours of analysis
across the window's clones — on a host already at 84% CPU pressure from 15
concurrent Bazel servers on 8 cores, with 1,859 test runs flagged
`[load-starved]`. The spike's other causes are queued, not ruled here:
orchestrator idle latency (its cause 2) is F44, rate limits (its cause 3) are
25.117 and the meters.
