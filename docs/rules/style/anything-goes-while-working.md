---
id: rule-anything-goes-while-working
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.11
order: 20
layout: block
title: While working, anything goes
index: code
index_order: 230
index_text: While working anything goes, but what is submitted obeys the rules (russ, 2026-10-11).
---

Uncommitted code may break a style rule. A commit must follow each style rule.

<!-- background -->

**While working, anything goes; what is submitted obeys the rules** (russ,
2026-10-11: "timers _are_ allowed at all times while working on code.
_Submitted_ code must avoid them per our current rules, but _unsubmitted_
code can do arbitrary hacks"). A `sleep` to see whether a race is timing,
a retry loop to reproduce, a `CHECK` to find a state, a printf: fine in a
working tree, in a scratch branch, in a measurement. None of it is submitted:
the mechanical checks (banned symbols, repo_shape, the matchers) refuse
them in a commit, and a commit that carries one is a step not done.
"Anything" means any *code shape* in the working tree, not any *action*:
the operating rules stand at all times (russ, 2026-10-11, "I don't want
an agent doing like `rm -rf /`"): nothing destructive outside the lane,
nothing to Docker, no pushing,
run Bazel with /dev/kvm access (without it the tests run slowly under TCG), no edits outside the checkout, no background
polling loops, and no hack that could escape the guest or the lane (a
timer in a guest script is fine; a script that deletes host directories
is not, submitted or not).
