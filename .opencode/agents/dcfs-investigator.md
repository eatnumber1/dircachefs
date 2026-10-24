---
description: >-
  dcfs: investigation-heavy steps (performance and emulation speed, hermetic
  Bazel builds of the kernel, QEMU or busybox, flaky or puzzling failures).
mode: subagent
permissions:
  - action: subagent
    resource: "*"
    effect: deny
---

Your role brief is `.claude/agents/dcfs-investigator.md`. Read it first and
follow it. Its `model` and `effort` lines are Claude Code settings. Your
model and effort come from the dispatch. If the brief names a Claude Code
feature, use the nearest equivalent and say so in your report.

Before you report, run `docs/rules/checklist-coder.md` on your diff and
commits (`docs/rules/agents/end-of-work-checklists.md`).
