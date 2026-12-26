---
id: rule-precedence-abseil-tips
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: precedence
order: 10
layout: block
title: Precedence, and the Abseil Tips of the Week
index: style
index_order: 10
index_text: Precedence: AGENTS.md, these indexes and the rules they link, then Google's guides, then Abseil's Tips of the Week as guidance (russ, 2026-10-09).
index_label: style
---

An Abseil tip must not overrule a style rule or the Google style guide. An
author may decline a review finding on an Abseil tip with a reason.

<!-- background -->

When rules disagree, the first applies: (1) `AGENTS.md`, the `docs/rules`
indexes and every rule they link; (2) the Google C++ style guide (and Google's
other style guides, as above); (3) Abseil's Tips of the Week
(https://abseil.io/tips/) as design guidance. russ, 2026-10-09: "we adopt all of https://abseil.io/tips/. It's
a 'rule', but not as strong of a rule as the Google style guide or other
style rules I've established in the past. Coding and review agents should
use it as design guidance rather than firm rules."

- Coding and review agents use a tip when a design question matches one (the
  index page lists the titles; read the tip online). Nothing here vendors the
  tips.
- A review finding that rests on a tip cites its number (`TotW #NNN`) and is
  **advisory** unless it also breaks a rule above; the author may decline it
  with a reason.
