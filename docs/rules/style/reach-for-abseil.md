---
id: rule-reach-for-abseil
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.2
order: 110
layout: bullet
title: Reach for Abseil before writing a helper
index: style
index_order: 20
index_with: precedence-abseil-tips
---

When Abseil has a utility, an author must not write a duplicate helper. A
reviewer must run the Abseil checklist on each code change.

<!-- background -->

**Reach for Abseil before writing a helper**: `docs/abseil-utilities.md`
(25.19) catalogues the pinned Abseil (20260817.0) with a swaps table
(hand-written pattern -> utility, each marked with the rule that demands
it), a section per directory, the sites in our tree that still hand-roll
one, and a ten-question reviewer checklist. Coders read the swaps table
before writing string, container, function-object or status code;
reviewers run the checklist on every diff.
