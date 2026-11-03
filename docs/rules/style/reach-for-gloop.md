---
id: rule-reach-for-gloop
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.2
order: 115
layout: bullet
title: Where gloop has a helper, use it
index: style
index_order: 21
index_text: gloop is the project's standard helper library: where it has a helper, use it rather than writing a helper (russ, 2026-11-03).
---

**Where gloop has a helper, use it** rather than writing a helper: gloop
(https://github.com/abseil/gloop) is the project's standard helper library
(russ, 2026-11-03: "I'd like to adopt https://github.com/abseil/gloop into
our project ... as a Google developer myself, these tools are already
familiar to me"). It sits beside Abseil ([reach for
Abseil](/docs/rules/style/reach-for-abseil.md)): look in Abseil, then in
gloop, before writing a helper. The migration to gloop may touch dcfs code
under the product moratorium (F297; russ, 2026-11-03: "as long as the work
to lift the moratorium continues as top priority"); Milner runs it.

Why: one familiar set of helpers keeps the code in the idiom its reviewers
already know, and a helper written in the tree that gloop already has is a
second copy to keep correct.
