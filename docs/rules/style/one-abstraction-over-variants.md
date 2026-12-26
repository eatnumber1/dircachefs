---
id: rule-one-abstraction-over-variants
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.10
order: 10
layout: bullet
title: One abstraction over variants
index: code
index_order: 290
index_text: One abstraction over variants; branching is discouraged, not forbidden (russ, 2026-10-08).
---

Code must choose a variant once. The use of a value must not check the
variant of the value.

<!-- background -->

**One abstraction over variants, not an `if` at every use.** When a value
can come from two sources or a behavior has two forms (a filesystem's UUID
or the mount-point-plus-fsid fallback; relatime or noatime; a kernel
capability present or absent), build one object once from whichever
applies and give the rest of the code a single interface; never branch on
the variant at each use site. In the tree: `Context::atime` is an
`AtimePolicy` chosen once from the mount options (`context.h`), and the
read path asks the policy, it does not re-read the options; the Phase 14
source identity will be one object built at start-up from the UUID or the
fallback.
