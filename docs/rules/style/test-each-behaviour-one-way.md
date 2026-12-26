---
id: rule-test-each-behaviour-one-way
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
purpose: A duplicate costs time and upkeep but adds no protection (russ, 2026-12-22: "Yes to your guess.").
who: [everyone]
applies_when: You add a test, or find two that cover the same behaviour.
section: 2
order: 220
layout: bullet
title: Test each behaviour one way
index: tests
index_order: 310
index_text: A behaviour is tested one way: two tests that cover the same behaviour are deduplicated, and a suite that fully subsumes another is not run beside it (russ, 2026-12-11).
---

An author must not write a duplicate test. When an upstream test duplicates a
dcfs test, the author must delete the dcfs test. When a dcfs test subsumes an
upstream test, an author must not run the upstream test.

<!-- background -->

**A behaviour is tested one way; two tests that cover the same behaviour
are deduplicated.** russ, 2026-12-11: "You should set a goal (rule?) that
we only want to test behaviors one way. Two tests which cover the same
behavior should be deduplicated." And: "We keep our tests. If our tests
fully subsume the xfstests, then don't run the xfstests." Earlier the same
day, on xfstests' fault tests: "if it overlaps our fault tests completely,
then delete our tests. Prefer to use theirs."

(Reading agreed with the Product session, 2026-12-11, not russ's words:)
two tests duplicate each other when every assertion one makes about dcfs
is also made by the other. The mechanism used (which device-mapper target,
which harness) does not decide it. Partial overlap is not duplication, and
neither is the same property checked over different operation sequences.
When the overlap is complete, keep the upstream suite's test and delete
ours; when ours asserts more, keep ours and do not run the subsumed
upstream test.

**Mechanically:** none yet.
