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
the range it appears; `Local-tests-deferred:` applies to the range only if
every commit of it carries it (russ, 2026-12-12: "Every commit in the stack
needs the trailer"). AFTER keeps going past a failure (`--keep_going`), so
one attempt caches every pass and names every failure; the gate is then only
as green as main (russ, 2026-12-12, asked to accept that: "I'll take your
recommendation."), and a test that fails intermittently on main is a red test
on main and is fixed first.

**A gate exemption for moving tests off this machine** (russ, 2026-12-11:
"Yes. The trailer does not need my approval per commit, but only covers
this work to move tests off of local." And: "Yes though, I am granting a
gate exemption to work that moves tests off of local. The gate is *WAY* too
slow, and we need to fix that ASAP."). The trailer is
`Local-tests-deferred: <reason>`. It covers only work that moves tests off
local, and needs no approval of russ's per commit. The history gate
(`//tools:history_gate`) refuses it on a commit that changes anything
under `dcfs/`, whose reason names neither `no-remote-exec` nor a need, or
that changes nothing under `test/qemu/` or `third_party/linux/`; it leaves
the tests tagged `no-remote-exec` out of the range's BEFORE and AFTER
runs and prints them, if every commit of the range carries it; the named
tree checks are not left out. Each commit that carries it meets the
refusals above as stated, except that, for a commit that changes neither
code nor tests (docs or rows only), the change under `test/qemu/` or
`third_party/linux/` is not asked for: it needs the trailer with a
reason naming a need. (That is Mechanization's reading of "every
commit"; russ may correct it.) The tests left out are run on main after
the landing, and a red one is fixed first.
