---
id: rule-mechanize-rules
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
purpose: A check holds where a sentence and a reviewer do not (russ, 2026-10-09: "Mechanical invariant enforcement is more valuable.").
who: [everyone]
applies_when: You propose or change a rule.
section: 1.1
order: 140
layout: bullet
title: Mechanize every rule you can
index: code
index_order: 340
index_text: Mechanize every rule you can, and move logic to compile time (russ, 2026-10-09 and 2026-10-17).
---

An author must propose a rule with a check. When a check covers a rule, the
rule must name the check.

<!-- background -->

**Mechanize every rule you can** (russ, 2026-10-09, asked whether the three
syscall-wrapper libraries `syscalls.h`, `syscalls_backing.h` (with a golden
dependents test; since step 25.57 `backing_syscalls.h`)
and `syscalls_process.h` were worth the extra headers
(a fourth, `syscalls_flock.h`, since step 26.46):
"Keep it. Mechanical invariant enforcement is more valuable."; russ,
2026-10-17: "Remember to mechanize all of the style rules you can."). A
rule that a Bazel target, a golden list, a clang-tidy check, a matcher
matcher or a gate with a known-bad self-check can enforce is enforced that
way, not by a style sentence and a reviewer, even at the cost of extra
structure; structure that exists to make an invariant mechanical (a split
library, a golden list) is not merged away for simplicity. How to apply
(orchestrator's reading, not russ's words): a rule proposed here comes with
its check, or with a type that makes the wrong code not compile.
