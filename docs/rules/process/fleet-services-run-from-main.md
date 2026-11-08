---
id: rule-fleet-services-run-from-main
kind: local
mechanized: none
audience: [author, orchestrator, correctness]
strength: rule
section: lane-clones
order: 20
layout: block
title: Fleet services run from main, changes from their lane
index: process
index_order: 42
index_text: A fleet service, one that reads or writes state shared across lanes or enforces rules on other agents, runs from the main checkout only; a change under work runs from its lane only; each service refuses to start from the wrong place (russ, 2026-11-07, on Main's proposal: "I agree with your suggestion").
---

**A fleet service runs from the main checkout only, and a change under work runs
from its lane only** (russ, 2026-11-07, ratifying Main's proposal: "I agree with
your suggestion"; rows F713 and F727). (Main's proposal, 2026-11-07:) each entry
point is classed by what it acts on. A fleet service reads or writes state
shared across lanes, or enforces rules on other agents: the message handler and
inbox, `bazel_gate`, admission, the liveness scan, land, the dashboard refresh,
cron jobs, guards and hooks, and `foreman.py`. A change under work is the lane's
own build and tests, including a lane copy of a fleet tool under test. The test:
if two versions running at once could corrupt shared state, or apply different
rules to different agents, the entry point is a fleet service. Each service
refuses to start from the wrong place.

Why (Main, 2026-11-07): drainers ran lane copies of `foreman_session.py`
(2026-11-07), `bazel_gate` ran per lane, hooks ran through
`$CLAUDE_PROJECT_DIR`, and a Bazel command run from the main checkout built the
wrong tree ([cd into the lane](/docs/rules/agents/cd-into-lane.md), 2026-10-06).
Hopper and Corbato build the refusals; until they land, the rule is applied from
this file, and a fleet tool is run by its main-checkout path
(`~/Sources/dircachefs/tools/agents/...`).
