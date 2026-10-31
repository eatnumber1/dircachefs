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
index_text: Parallelism and budget: at most two building agents plus two non-building ones; pause if a step needs more than about three runs; push points.
---

At most two building agents (Bazel builds or QEMU tests) plus two
non-building agents (reviews, docs, drafting) at a time: the dev
machine (4 CPUs, 11 GB of RAM) is the limit, not tokens (Claude Max
since 2026-10-05). Amended 2026-10-09 after six lanes ran for a day:
russ's weekly all-models limit was 65% used with the reset a week out,
so tokens bind again. From then: about three lanes once the running fix
rounds land; Opus reviews only for protocol, identity and oracle steps
(mechanical and docs steps merge on the orchestrator's read plus CI);
rules front-loaded into dispatch prompts so a review is a check, not a
second design pass; low effort for mechanical work; the protocol-heavy
queue sequenced rather than parallel. Amended 2026-10-10 (russ: "You
don't need to avoid the quota limit at all costs. In fact, if you
_don't_ use it all it's basically wasted money for credits. Just pace
yourself."): the weekly budget is spent, not hoarded, at a pace that
lands near 100% at the reset: divide what is left by the days left and
run as many lanes as that rate buys (at 16% with six days left, about one
busy Sonnet lane); near the end of the week, an unused remainder goes to
queued work rather than being left. A red push still gets fixed whatever
the pace. 2026-10-11: the pace was broken (91% to 98% in one day) by
running three Sonnet-class agents beside a long interactive trial; from
here the count of concurrently running Sonnet or Opus agents is the thing
the orchestrator limits, not the lane count, and an interactive session
with russ (a trial, a review conversation) counts as one. Each lane's `user.bazelrc` caps its tests (since 2026-10-10:
`--jobs=4`, `--local_test_jobs=2` (since 2026-10-17; it was 4), 20 GB; the machine has 8 cores and
62 GB). Every lane's `user.bazelrc` now also has `build --local_resources=cpu=4` (orchestrator, 2026-10-18)
(time analysis 2026-10-18: lane 8 had no `user.bazelrc` and ran uncapped;
with the cap a lane cannot start more than one 4-worker TLC beside a guest;
agents spent 40 % of their active hours in Bazel on the oversubscribed host,
`docs/plan/notes/time-analysis-2026-10-18.md` section 7). Prefer `SendMessage` follow-ups to
new agents. Shut down agents, background loops and Bazel servers that
are no longer needed.

**Proposed, for russ to decide (not yet a rule): every Bazel client goes
through the gate** (the orchestrator's proposal, 2026-10-31, on the findings
of the gate model, `formal/README.md`, "The gate model"; no words of
russ's are on record for it, so it is out of the process index until he
rules; the check `repo_shape:bazel_through_the_gate` runs meanwhile): a
script or tool that runs Bazel runs it as
`python3 -I tools/agents/bazel_gate.py bazel ...`, so that its CPUs are
admitted like any other client's. A `bazel run` lets go of its units before
its program does (F237d), so a program that runs Bazel plain is a client
nothing covers: `test_first_tool`'s `bazel test` and CI's `test.sh` were (the
model's cells `limitation_gate_test_first_nested_ungated_test` and
`known_bug_gate_unmetered_heavy_test`). The gate is off unless
`DCFS_BAZEL_GATE=1`, and then it execs Bazel, so a CI runner runs the same
commands. `repo_shape:bazel_through_the_gate` refuses a script or tool of
`tools/`, `.github/`, `test/` or `bench/` that runs Bazel any other way, with
its file and line; `tools/repo_shape_bazel_clients.txt` lists the files that
do, each with its reason, a list that only shrinks and that now holds the gate
and the Bash hook (which runs nothing) alone. The check reads the command
position of a shell or workflow line and the first element of a Python or C++
argv; a test file, a program held in a variable whose name has no `bazel` in
it and a command built from a string it does not see, so a client of that
shape is routed by hand.
