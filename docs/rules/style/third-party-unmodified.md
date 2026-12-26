---
id: rule-third-party-unmodified
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: third-party-unmodified
order: 110
layout: bullet
title: Third-party dependencies stay unmodified
index: style
index_order: 576
index_with: one-copy-of-each-library
index_label: style 3
---

An author should not change a third-party dependency.

<!-- background -->

In general, leave third-party dependencies unmodified (russ, 2026-10-24:
"In general I'd prefer leaving our third-party dependencies unmodified.").
There are no carried patches against the LLVM overlay: 25.160's tablegen
and AllTargetsCodeGens levers are dropped, and flags such as `--force_pic`
are not patches. The from-source scope ruling and the open hermetic-llvm
question are in [the 25.160 survey note](/docs/plan/notes/llvm-from-source-2026-10-24.md).
