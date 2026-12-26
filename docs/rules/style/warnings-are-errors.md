---
id: rule-warnings-are-errors
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
purpose: Tolerated warnings pile up until nobody notices the real bug among them; a tool often warns where it may be wrong, so fixing every warning is what gets the true ones fixed (russ, 2026-12-22).
who: [everyone]
applies_when: You see a compiler or clang-tidy warning, or want to suppress one.
section: 1.1
order: 100
layout: bullet
title: Warnings are errors
index: style
index_order: 120
index_text: Warnings are errors: `-Werror` today, `-Weverything -Werror` from phase 7.
---

A build must treat each warning as an error. A suppression must carry a
comment.

<!-- background -->

Warnings: `-Werror`, `-Wimplicit-fallthrough`, `-Wno-sign-compare`
today (`.bazelrc`); from phase 7 `-Weverything -Werror` with every
disabled warning listed in `.bazelrc` with a reason. A suppression
carries a comment saying why.

Why (russ, 2026-12-22): tolerated warnings pile up until nobody notices the
one that is a real bug (an agent's inference, which he confirmed), "and
because warnings are sometimes used when the tool has false positives. If we
can fix all warnings the true positives are avoided".
