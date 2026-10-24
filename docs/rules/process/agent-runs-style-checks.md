---
id: rule-agent-runs-style-checks
kind: local
mechanized: none
audience: [author, orchestrator]
strength: rule
section: agent-runs-style-checks
order: 10
layout: bullet
title: Agent runs style checks
index: process
index_order: 250
index_text: Run the style checks on your own diff before you report (russ, 2026-10-10: "Make sure coders run clang-tidy before being shut down. Don't want to lose their context!").
---

**The agent that wrote the code runs the style checks on it** (russ,
2026-10-10: "Make sure coders run clang-tidy before being shut down.
Don't want to lose their context!"). Every coding agent's last act
before its report is `bazel test --config=fast //tools/...` (which holds
repo_shape, banned symbols, raw syscalls and, from 25.21, clang-tidy and
the clang-query matchers) and fixing what it finds in its own diff;
allowlist entries are for pre-existing code only. The orchestrator
sends review and CI findings back to the same agent with
`SendMessage`, not to a fresh one, for the same reason.
