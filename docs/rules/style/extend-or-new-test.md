---
id: rule-extend-or-new-test
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 2
order: 70
layout: bullet
title: Extend an existing test or write a new one
index: tests
index_order: 190
index_with: googletest
---

When a behaviour is new, an author must write a new test. When a setup is
new, an author must write a new test. When an existing scenario lacks a
check, an author must extend the existing test.

<!-- background -->

**Extend an existing test or write a new one.** The cost model: a guest
boot plus setup is the expensive unit, an assertion is free, a harness
test without a fresh mount is cheap. So write a *new* test when the
behavior is new (an operation, a failure mode, an invariant) or the setup
differs (fixture state, fault injection, mount options, a guest image);
its name states the behavior. *Extend* an existing test when the gap is an
unasserted consequence of a scenario it already runs (most mutation
survivors are this): `ReleaseReportsWhetherTheOpenCouldWrite` checks the
`kReleased` argument of three releases in one scenario, and a fourth
consequence of those releases is another expectation there, not another
test. In a guest script that is another `TEST <name>` check of the same
scenario (`check_cold` in `write.sh` adds a `-mnt` check to a scenario
that is already mounted), never another boot. What limits extending is
debuggability: a failure must say what broke from the test's name plus the
expectation's message, so an added expectation carries a matcher or a
message that names the property, and unrelated scenarios never share a
test.
