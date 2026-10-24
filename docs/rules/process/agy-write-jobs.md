---
id: rule-agy-write-jobs
kind: local
mechanized: none
audience: [orchestrator]
strength: rule
section: agy-write-jobs
order: 10
layout: block
title: Agy write jobs
index: process
index_order: 610
index_with: route-before-dispatch
---

4. Safety: agy is a weaker model with shell access. Write work is allowed
   (russ, 2026-10-17: "Gemini isn't so bad it must be only read-only.
   Feel free to use it. But check its work and keep an eye on it."), under
   the same rules as a Claude subagent: its own lane checkout and step
   branch, `--sandbox`, the brief's AGENTS.md and AGENTS.local.md rules
   spelled out
   in the prompt (never push, Docker is production, no timers or retry
   loops, test first), and the orchestrator reviews every diff before a
   merge, as it would a Claude subagent's (russ, the same day: "you can
   even be a little looser than that"): it spot-checks the claimed test
   runs (the quoted output, a rerun of what looks doubtful) rather than
   rerunning everything, and the style review is the usual one. agy's
   print mode cannot ask for approval and `--mode auto` is not on this
   account, so write jobs run with `--dangerously-skip-permissions` in their
   own lane checkout, without `--sandbox` (russ, 2026-10-17: "Maybe run it
   without a sandbox, like the opus models"; the sandbox kept Bazel from
   fetching, and a job hung on its first test run). agy ends a session after
   30 minutes of waiting on its background commands, so a write prompt
   says: no baseline Bazel run before the change, commands in the
   foreground, and the lane is one whose Bazel cache is warm (a fresh
   clone's first build outlasts the limit). Read-only jobs still use
   `--mode plan` and write to the orchestrator's scratchpad. No protocol,
   crash-safety or identity work (rule 6's table).
