---
id: rule-syscall-helpers-not-in-syscalls
kind: local
mechanized: style_matcher:syscalls_helper
audience: [author, style-review]
strength: rule
section: 1.5
order: 40
layout: block
title: Helpers do not live in syscalls
index: code
index_order: 370
index_text: Syscall wrappers, crashes, branches and retries, split out of larger rules:
index_note: (orchestrator ruling, 2026-10-18)
---

A helper that composes wrappers is CamelCase and lives in `dcfs/testonly/`
when only tests use it, never in `dcfs::syscalls`.

<!-- background -->

A helper that composes wrappers (a command runner, for example) is CamelCase
and lives in `dcfs/testonly/` when only tests use it, never in `dcfs::syscalls`
(orchestrator ruling, 2026-10-18).
