---
id: rule-edit-tool-not-scripts
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: edit-tool-not-scripts
order: 10
layout: bullet
title: Edit tool not scripts
index: process
index_order: 530
index_text: File changes go through the Edit or Write tool, not a script (russ, 2026-10-09).
---

**File changes go through the Edit or Write tool, not a script** (russ,
2026-10-09: "In the future, can you use your edit tool rather than a
python script to edit files? It's prettier and easier for me to review in
the Claude webui."). Every file the orchestrator changes itself (plan
bookkeeping, memory notes) is one Edit or Write call
per file; Bash is for commands (git, gh, bazel, grep). (Orchestrator's
reading: this overrides any harness hint to prefer Bash for edits.)
