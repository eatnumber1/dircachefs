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
index_text: Parallelism and budget: no limit on the number of lanes or foremen running (the Bazel gate holds the load); quota pacing and per-lane command caps stay (russ, 2026-10-31); the per-foreman cap has ended, since its reason, machine overload, is gone (russ, 2026-11-06).
---

**There is no limit on the number of lanes, foremen or agents running at
once** (russ, 2026-10-31: "I think this means we can remove the limit on
number of lanes running at a time?", after the lane launcher landed).
The Bazel gate holds the machine's load: every Bazel client goes through
it (`tools/agents/bazel_gate.py`), so more lanes wait for admission
instead of overloading the machine. The old limit (at most two building
agents plus two non-building ones, then about three lanes) is deleted.

What stays:

- **Quota pacing** of Sonnet and Opus agents. The weekly budget is
  spent, not hoarded, at a pace that lands near 100% at the reset (russ,
  2026-10-10: "You don't need to avoid the quota limit at all costs. In
  fact, if you _don't_ use it all it's basically wasted money for
  credits. Just pace yourself."): divide what is left by the days left
  and run as many Sonnet or Opus agents as that rate buys (at 16% with
  six days left, about one busy Sonnet lane); near the end of the week
  an unused remainder goes to queued work. The count of concurrently
  running Sonnet or Opus agents is what the orchestrator limits
  (2026-10-11, after the pace broke: 91% to 98% in one day), and an
  interactive session with russ counts as one. Opus reviews follow [one
  quality bar](/docs/rules/process/one-quality-bar.md), not the path;
  rules are front-loaded into
  dispatch prompts so a review is a check, not a second design pass; low
  effort for mechanical work. A red push still gets fixed whatever the
  pace.
- **The per-lane `user.bazelrc` caps**: `--jobs=4`,
  `--local_test_jobs=2`, 20 GB of build memory and
  `--local_resources=cpu=4` for the build. They limit the width of one
  command (a capped lane cannot start more than one 4-worker TLC beside
  a guest), which the gate does not (time analysis 2026-10-18,
  `docs/plan/notes/time-analysis-2026-10-18.md` section 7: a lane
  without the cap ran uncapped and agents spent 40% of their active
  hours in Bazel on an oversubscribed host).
- Prefer `SendMessage` follow-ups to new agents. Shut down agents,
  background loops and Bazel servers that are no longer needed.

What has ended: **the per-foreman cap**, at most three warm checkouts per
foreman plus their gate checkouts (russ, 2026-10-31). russ ended it on
2026-11-06: "The intent of the lane limit was to prevent machine overload.
That reason is now gone entirely." The Bazel gate's slots bound the machine's
load, not a count of lanes; the lanes are the trusted set of
`numbered-trusted-lanes.md`, and their disk is Hopper's budget (Main,
2026-11-06; in Main's words "F541's free-space floor and the per-lane
output-base budget", neither yet in the repository).
