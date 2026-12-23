---
id: rule-suppress-narrowly
kind: local
mechanized: repo_shape:warning_suppressions
audience: [author, style-review]
strength: rule
section: 1.1
order: 105
layout: bullet
title: A warning is suppressed at the narrowest scope that works
index: style
index_order: 125
index_with: warnings-are-errors
---

A warning is suppressed at the narrowest scope that works: no
`#pragma diagnostic`, `-w` or `-Wno-` in code of ours without an entry that
names its scope and reason.

<!-- background -->

**Suppress at the narrowest scope.** russ, 2026-12-22: "make the suppression
as narrowly targeted as possible"; "You can suppress warnings for unmodified
code that's not ours"; "You can suppress warnings that are C++-only when run
over our C code." The order: fix the warning; else a file, a target or a few
lines; a tree-wide `-Wno-` only where the warning contradicts how we write
everywhere (the older-C++ family, `-Wpadded`, `-Wnullability-extension`,
step 7.3). `repo_shape.py` (`warning_suppressions`) refuses a suppression in
our C and C++, our BUILD files, `.bzl` files and `.bazelrc` that has no entry
in `SUPPRESSION_ENTRIES`, and an entry that suppresses nothing. Code that is
not ours (the BUILD overlays of `third_party/`, a `.bazelrc` filter that names
an external repository) needs no entry.
