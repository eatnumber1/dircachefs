---
id: rule-guards-for-every-cli
kind: local
mechanized: none
audience: [author, correctness, orchestrator]
strength: rule
section: guards-for-every-cli
order: 30
layout: block
title: Guards and gates hold for every agent CLI
index: process
index_order: 795
index_text: A guard or a gate holds for every agent CLI (Claude Code, OpenCode, agy) (russ, 2026-11-01, "parity across model providers"; the layering and red test per CLI are the design's reading, not yet ratified).
---

**A guard or a gate holds for every agent CLI** (russ, 2026-11-01: "We need
feature parity across model providers. So if we have guards and gates, they need
to work across everything. (opencode, claude code, agy)"). A rule an agent can
break in one CLI and not in another is not a guard.

Why: `bash_guard` and the gate requirement were Claude Code `PreToolUse` hooks
only. OpenCode runs carried F293's edit rules but no `bash_guard`, and agy runs
passed `--dangerously-skip-permissions` and had nothing. A rule that holds for
the CLI russ happens to use today fails the day the work moves.

How to apply (the rule as the design reads it; labelled as its reading, russ
has not yet ratified this wording): a new guard is enforced in the environment
first, in the lane sandbox (mounts, `PATH` launchers, namespaces), where it
holds for every CLI by construction and for one not yet written. A rule that
needs the shell command string is one rule engine, `tools/agents/bash_guard.py`,
reached by a thin adapter per CLI (a Claude hook, an OpenCode plugin, an agy
hook), never a copy of the rule. A guard has a red test for each CLI, shown
failing before the change, or an explicit russ-approved gap in
`docs/plan/followups.tsv` naming the gap (a `followups.tsv` row is a recorded
gap, never a pass: a guard has a test per CLI or an explicit russ-approved
gap). The design is `docs/plan/notes/guard-parity-design-2026-11-01.md`; the
inventory and each CLI's own documentation are in
`guard-parity-research-2026-11-01.md`. A shell ratchet that blocks the change
is a reason to rewrite the shell into C++, never to choose a design that needs
less shell (russ, 2026-11-01).
