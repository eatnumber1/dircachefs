---
id: rule-test-first
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
purpose: russ, 2026-12-22: "This is general test-driven development. Furthermore, a test provides guidance for an AI that's embarking on a potentially complicated feature to stay on track."
who: [everyone]
applies_when: You are about to change behaviour or add a feature.
section: 2
order: 10
layout: bullet
title: Test first
index: tests
index_order: 10
index_text: Test first: write the test, show it failing on the current code, then fix; never weaken a test to make it pass.
---

Test first: write the test, run it on the unchanged code, quote the failure in
the commit message, then fix. Never weaken a test to make it faster or pass.
The one review checks that each behaviour change has a test that fails without
it; the gate does not.

<!-- background -->

**Test first.** Write the test, run it on the unchanged code, quote the
failure in the commit message, then fix. Never weaken a test to make it
faster or pass (`AGENTS.md`).

**Test-first is checked by the one review, not by the gate** (russ,
2026-12-14, asked "What should happen to the test-first proof?", chose
"Delete it now": "Remove the test-first proof outright (thousands of lines
and its tests). Test-first becomes a review question: one reader checks that
each behaviour change has a test that fails without it. Running every test on
the tip and the weakening check stay."). The history gate
(`//tools:history_gate`) judges a range BASE..TIP once (russ, 2026-12-12: "I
want to change how the gate works. A full stack should be tests-first, not
each commit"; and "Also, cached passes count"). It runs the range checks
(commit trailers, the coverage baseline, the weakens check, row F1520), then
AFTER: at TIP, the whole tree's tests run through Bazel with `//...`, which
builds every target too (a library no test depends on cannot break the build
unseen), and all pass, a result Bazel serves from its
cache counting as a pass. The commits may come
in any order and none need build or pass alone. `Weakens:` counts wherever in
the range it appears. AFTER keeps going past a failure (`--keep_going`), so
one attempt caches every pass and names every failure; the gate is then only
as green as main (russ, 2026-12-12, asked to accept that: "I'll take your
recommendation."), and a test that fails intermittently on main is a red test
on main and is fixed first.
