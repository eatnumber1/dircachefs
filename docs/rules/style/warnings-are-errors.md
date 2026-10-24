---
id: rule-warnings-are-errors
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.1
order: 100
layout: bullet
title: Warnings are errors
---

Warnings: `-Werror`, `-Wimplicit-fallthrough`, `-Wno-sign-compare`
today (`.bazelrc`); from phase 7 `-Weverything -Werror` with every
disabled warning listed in `.bazelrc` with a reason. A suppression
carries a comment saying why.
