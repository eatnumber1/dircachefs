---
id: rule-cite-by-symbol
kind: local
mechanized: none
audience: [author, style-review, correctness, orchestrator]
strength: rule
section: 1.9
order: 75
layout: block
title: Cite this repository by symbol, not by line
index: style
index_order: 825
index_text: Durable text that cites this repository (notes, docs, READMEs, code comments) cites a path and a symbol, never a line; an external source at an immutable pin keeps path:line and its version, but a kernel citation has no line (russ, 2026-11-16, relayed by Brooks); a review or report cites file:line (russ asked, 2026-11-01; Main decided).
---

- Durable text must cite a symbol instead of a line.
- Durable text may cite a line of a pinned external source.
- A review finding and a report must cite a line.

<!-- background -->

**Durable text that cites this repository cites a path and a symbol, never a
line number.** russ, 2026-11-01: "Is the file:line citation requirement
carrying its weight? It seems to add a lot of reviewer burden. Maybe
file:function instead? Up to you." Main decided:

1. A design note, a doc, a README or a code comment that cites this
   repository gives the path and a symbol: a function, a class, a test name,
   a rule id, or for Markdown the heading's anchor. For example
   `dcfs/backing.cc:RecordNewChild`, or `docs/x.md:the-pre-merge-record` for a
   heading. Lines in this repository move with every edit and rebase, so a
   cited line goes stale at the next merge.
2. An external source at an exact immutable pin (libfuse fuse-3.18.2, QEMU at a
   tag) keeps `path:line` and the version. The kernel is cited as
   [how to cite the kernel](/docs/rules/style/kernel-citation-form.md) says,
   and so is the version of a QEMU line citation of a path the kernel also
   has.
3. A review finding and a report describe one commit, so they keep `file:line`.

Existing line citations are converted as the files that hold them are touched,
not in a sweep.
