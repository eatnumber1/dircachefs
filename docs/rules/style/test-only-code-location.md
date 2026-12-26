---
id: rule-test-only-code-location
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.2
order: 160
layout: bullet
title: Where test-only code goes
index: style
index_order: 890
index_with: adl-hooks-hidden-friends
---

A production file must not contain test-only code. Production code must not
contain a test hook.

<!-- background -->

**Test-only code** goes in `*_test.cc` or `dcfs/testonly/` (BUILD
`default_testonly = 1`), never in a production file; production code has
no test hooks.
