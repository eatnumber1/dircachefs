---
id: rule-program-output
kind: local
mechanized: style_matcher:program_output
audience: [author, style-review]
strength: rule
section: 1.6a
order: 100
layout: bullet
title: Program output is absl::PrintF
index: style
index_order: 420
index_with: function-shape
---

Program output is `absl::PrintF`, `FPrintF`, `SNPrintF` or `StrFormat`, never
iostreams or the C printf family; a log line is `LOG`.

<!-- background -->

**Program output is `absl::PrintF`/`FPrintF`/`SNPrintF`/`StrFormat`,
never iostreams and never the C printf family** (russ, 2026-10-10: "I
agree", after asking what the 19 sites do: `--version` lines,
usage, fsck.dcfs's report routed to stdout or stderr by status, bench's
messages and its `snprintf` into dm ioctl structs' fixed `char[]`
fields). The output is interface, not logging, so it keeps its bytes and
its stream; only the formatting call changes to the type-checked one
(`absl::SNPrintF` takes the same buffer and size). Log lines are `LOG`.
