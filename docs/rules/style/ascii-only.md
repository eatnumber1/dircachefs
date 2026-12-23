---
id: rule-ascii-only
kind: local
mechanized: repo_shape:ascii_only
audience: [author, style-review]
strength: rule
section: 1.2
order: 180
layout: bullet
title: ASCII only
index: style
index_order: 260
index_with: std-optional-string-view
---

ASCII only in code and prose, in every tracked file but vendored
`third_party/` code, with no exception; a comment's dash is ` -- `.

<!-- background -->

**ASCII only** in code and prose; a comment's dash is ` -- ` (219 uses). The
rule covers every tracked file but vendored code under `third_party/`,
displayed strings and `docs/plan/` included, and it has no exception
(Church, the rules foreman, 2026-11-06, answering Backus's question; the two
micro signs in the design sources became "microseconds"). The tracked files
that still hold non-ASCII text (em dashes, section signs, a set-union sign)
are listed in `tools/repo_shape_non_ascii.txt`; F554's `ascii_only` check in
`tools/repo_shape.py` refuses new non-ASCII text and lists the old, a list that
only shrinks.
