---
description: >-
  dcfs: investigation-heavy steps (performance and emulation speed, hermetic
  Bazel builds of the kernel, QEMU or busybox, flaky or puzzling failures).
mode: subagent
model: anthropic/claude-sonnet-5-5#high
permissions:
  - action: subagent
    resource: "*"
    effect: deny
---

Your role brief is `.claude/agents/dcfs-investigator.md`. Read it first and
follow it. Its `model` and `effort` lines are Claude Code settings;
OpenCode sets your model from this file or the dispatch (`OPENCODE.md`,
"Models"). Where the brief names a Claude Code feature, `OPENCODE.md`,
"Claude Code features", says what to do instead.
