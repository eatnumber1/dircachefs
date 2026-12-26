---
id: rule-one-way-to-do-each-thing
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.10
order: 40
layout: bullet
title: One way to do each thing
index: code
index_order: 280
index_text: One way to do each thing (an agent's rule; russ, 2026-12-22: "I agree with the rule").
---

When a new mechanism subsumes an old mechanism, the commit must delete the
old mechanism.

<!-- background -->

**One way to do each thing** (an agent's rule; russ, 2026-12-22: "you came up
with it, but I agree with the rule"; written on 2026-10-10, after russ asked
about a duplicate mechanism in backing.cc's xattr writes, which kept a `/proc`
reopen beside the path form that already served every file type). When a
change adds a mechanism (a second way to reach an object, a second code path
for a case), ask whether it subsumes an existing one. If it does, remove the
old one in the same change; if you leave both, say why in your report. A
reviewer asks of every diff: after it, is there still one way to do each thing
it touches? A new mechanism that subsumes an older one, left in place, is a
finding.
