---
id: rule-one-copy-of-each-library
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: one-copy-of-each-library
order: 100
layout: bullet
title: One copy of each library
index: style
index_order: 575
index_text: One copy of each library, at most (russ, 2026-10-24: "Our repository should have at most one copy of any library, to avoid diamond dependency problems like this"); it covers what the repository links or loads.
index_label: style 3
---

The repository has at most one copy of any library, to avoid diamond
dependency problems (russ, 2026-10-24: "Our repository should have at most
one copy of any library, to avoid diamond dependency problems like this").
The rule covers libraries the repository links or loads; guest userlands
and host tools are outside it until the repository links against them
(russ, 2026-10-24: "Linked/loaded only, however if we start linking against
something that we already use without linking (LLVM is today's example),
then the rule starts applying to the dependency.").
