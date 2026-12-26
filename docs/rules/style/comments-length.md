---
id: rule-comments-length
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.9
order: 80
layout: bullet
title: Comment length
index: style
index_order: 500
index_text: Comment length (orchestrator ruling, 2026-10-18).
---

A comment must not exceed ten lines. A comment that lists kernel citations
may have 20 lines.

<!-- background -->

**Length**: one to three lines for a block, up to about ten for a non-local
invariant; longer reasoning goes in `docs/design.md` and the comment points
to it. No restating the code, no changelog ("fixed in step N" is the
commit's). The length limits apply to TLA+ comments too: a model's long
argument lives in `formal/README.md`, and the module comment points to it.
Ruling from the 22.5 style review, made by the orchestrator. A comment whose
content is a list of kernel citations (a kernel-facts pin) may run to about
20 lines, and a file whose citations all share one kernel version may state
that version once in its header (orchestrator ruling, 2026-10-18, from the
17.6 style review).
`tools/repo_shape.py` refuses a comment block of more than ten lines
directly above code (more than 20 when most of its lines hold a
`path:line` citation or a kernel `path:symbol` one; a line-1 `#!` line and
an `SPDX-License-Identifier` line do not count), except the blocks counted in
`tools/repo_shape_comment_blocks.txt`, a list that only shrinks. It reads
the comments of `.c`, `.cc`, `.h`, `.py`, `.sh` and `.bzl` files and BUILD
files; a `.tla` comment is not scanned.
