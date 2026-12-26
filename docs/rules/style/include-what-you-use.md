---
id: rule-include-what-you-use
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.1
order: 50
layout: bullet
title: Include what you use, enforced
index: style
index_order: 70
index_text: Include what you use, and no copies of UAPI definitions.
---

A Bazel target must not include the header of an indirect dependency. Code
must not contain an unused include.

<!-- background -->

**Include what you use, enforced**: a target includes only headers of its
direct deps (`layering_check`) and clang-tidy's `misc-include-cleaner`
finds missing and unused includes, both with phase 7's clang toolchain
(F6). Until then, state each direct dep in BUILD and add no include that
nothing uses.
