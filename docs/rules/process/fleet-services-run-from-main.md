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
index_text: A fleet service, one that reads or writes state shared across lanes or enforces rules on other agents, runs from main only; a change under work runs from its lane only; each service refuses to start from the wrong place (russ, 2026-11-07, on Main's proposal: "I agree with your suggestion").
---

**A fleet service runs from main only, and a change under work runs from its
lane only** (russ, 2026-11-07, ratifying Main's proposal: "I agree with your
suggestion"; rows F713 and F727). (Main's proposal, 2026-11-07:) each entry
point is classed by what it acts on. A fleet service reads or writes state
shared across lanes, or enforces rules on other agents: the message handler and
inbox, `bazel_gate`, admission, the liveness scan, land, the dashboard refresh,
cron jobs, guards and hooks, and `foreman.py`. A change under work is the lane's
own build and tests, including a lane copy of a fleet tool under test ([lane
clones](/docs/rules/process/lane-clones.md), [cd into the
lane](/docs/rules/agents/cd-into-lane.md)). The test: if two versions running at
once could corrupt shared state, or apply different rules to different agents,
the entry point is a fleet service. Each service refuses to start from the wrong
place. (A reading, not Main's or russ's words:) main is main's code: the main
checkout, or a checkout of main's tip such as land's gate worktree ([merge
through merge_lane](/docs/rules/process/merge-through-merge-lane.md)). A lane
copy of a fleet tool runs only under its test, on state the test creates, never
on shared state or on other agents, so it is never a second live version; the
service's refusal lets that test run from the lane.

Why (Main, 2026-11-07): drainers ran lane copies of `foreman_session.py`
(2026-11-07), `bazel_gate` ran per lane, hooks ran through
`$CLAUDE_PROJECT_DIR`, and a Bazel command run from the main checkout built the
wrong tree ([cd into the lane](/docs/rules/agents/cd-into-lane.md), 2026-10-06).
Hopper and Corbato build the refusals (row F728). Until a service's refusal
lands, the command other files give for it still names the copy in the working
checkout: `python3 -I tools/agents/bazel_gate.py` in [every Bazel client goes
through the gate](/docs/rules/process/every-bazel-client-through-the-gate.md),
`tools/agents/foreman.py` in the `dcfs-foreman` skill, and the hooks'
`$CLAUDE_PROJECT_DIR` in `.claude/settings.json`. The change that adds a refusal
changes that command with it. The check that every fleet entry point refuses is
row F729; `mechanized:` names it once it lands.
