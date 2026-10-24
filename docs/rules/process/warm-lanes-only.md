---
id: rule-warm-lanes-only
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: warm-lanes-only
order: 10
layout: block
title: Warm lanes only
index: process
index_order: 35
index_text: Dispatch into the eight lanes through setup_lane.py, or into a kept warm clone; never a fresh clone per job.
---

Dispatch every job into one of the eight lanes
(`~/Sources/dircachefs/lanes/lane-1` to `lane-8`, set up with
`tools/agents/setup_lane.py`) or into a clone kept warm for the purpose;
never a fresh clone per job (the orchestrator's ruling, 2026-10-24, from
the perf spike russ asked for, `docs/plan/notes/perf-spike-2026-10-24.md`;
AGENTS.md already sends each agent to a lane — this rule sends each
dispatch to one too). A fresh clone has a new Bazel output base and pays
twice: it re-extracts the 2.1 GB LLVM toolchain (15 copies, 31.5 GB,
across the spike's 12-hour window) and re-analyzes with an empty Skyframe
cache, up to 104 minutes on lane-25.97 — 7.5 hours of analysis across the
window's clones — on a host already at 84% CPU pressure from 15
concurrent Bazel servers on 8 cores, with 1,859 test runs flagged
`[load-starved]`. The spike's other causes are queued, not ruled here:
orchestrator idle latency (its cause 2) is F44, rate limits (its cause 3)
are 25.117 and the meters.
