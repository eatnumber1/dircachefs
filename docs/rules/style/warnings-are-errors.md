---
id: rule-warnings-are-errors
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
purpose: Not stated.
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

Warnings: `-Werror`, `-Wimplicit-fallthrough`, `-Wno-sign-compare`
today (`.bazelrc`); from phase 7 `-Weverything -Werror` with every
disabled warning listed in `.bazelrc` with a reason. A suppression
carries a comment saying why.
