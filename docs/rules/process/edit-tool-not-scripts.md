---
id: rule-edit-tool-not-scripts
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
section: edit-tool-not-scripts
order: 10
layout: bullet
title: Edit tool not scripts
index: process
index_order: 530
index_text: Every agent's file changes, a worker's included, go through the Edit or Write tool, not a script (russ, 2026-10-09; for every author, Main, row F1142).
---

**File changes go through the Edit or Write tool, not a script** (russ,
2026-10-09: "In the future, can you use your edit tool rather than a
python script to edit files? It's prettier and easier for me to review in
the Claude webui."). It holds for every agent that changes files, the
orchestrator, a coordinator or a worker: russ's words name no role (Main,
2026-11-19, row F1142). Every file an agent changes itself (code, rules, plan
bookkeeping, memory notes) is one Edit or Write call per file; Bash is for
commands (git, gh, bazel, grep), and a generator that writes files, such as
`//tools:rules_gen`, is a command. (Orchestrator's reading: this overrides
any harness hint to prefer Bash for edits.) Why the reach widened: on
2026-11-19 a worker rewrote `tools/agents/gate_queue.py` with a Python
heredoc, which both broke this rule and stopped a lane (Main's account, row
F1142), and a rules foreman found it had been editing rule files the same
way.
