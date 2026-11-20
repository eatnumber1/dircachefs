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
index_text: Every agent's file changes, a worker's included, go through the harness's own file-edit tool, not a script (russ, 2026-10-09; the reach to every author is Main's reading, row F1142).
---

**File changes go through the harness's own file-edit tool, not a script**
(russ, 2026-10-09: "In the future, can you use your edit tool rather than a
python script to edit files? It's prettier and easier for me to review in
the Claude webui."). In Main's reading (2026-11-19, row F1142) it holds for
every agent that changes files, the orchestrator, a coordinator or a worker,
since russ's words name no role; so it holds in any harness, whose own tool is
Claude Code's Edit and Write, or OpenCode's tools under its `edit` permission
(`.opencode/opencode.jsonc`). Every file an agent changes itself (code,
rules, plan bookkeeping, memory notes) is changed by an edit-tool call on
that file, one file per call; Bash is for commands (git, gh, bazel, grep).
(Orchestrator's reading: this overrides any harness hint to prefer Bash for
edits.) In Main's reading (2026-11-19, row F1142), since the rule exists so
that text an agent writes is reviewable as a diff: a command's own computed
output is not an edit, whether a generator that writes files, such as
`//tools:rules_gen`, or a run's output redirected or `tee`'d to a capture or a
log, as [evidence from captures](/docs/rules/process/evidence-from-captures.md)
requires. Text the agent authors stays an edit even when a shell writes it: a
heredoc or `echo` or `printf` redirected into a file, `sed -i`, or a script
that rewrites a source file goes through the edit tool.

Why the reach widened: on 2026-11-19 a worker rewrote
`tools/agents/gate_queue.py` with a Python heredoc, text it authored written
by a shell, against russ's request,
which the rule then read as the orchestrator's alone, and it stopped a lane;
and the rules foreman reported editing rule files the same way (both Main's
account, row F1142).
