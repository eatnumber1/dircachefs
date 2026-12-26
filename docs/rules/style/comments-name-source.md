---
id: rule-comments-name-source
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.9
order: 60
layout: bullet
title: Code added for a reason names its source
index: style
index_order: 490
index_with: comments-self-explanatory
---

When code exists for a reason, a comment must name the source of the reason.

<!-- background -->

The source is the code that needs it, by path and symbol
([cite by symbol](/docs/rules/style/cite-by-symbol.md)); the audit finding
(`audit-tristate F1`); the conformance case ("found via pjdfstest's
chmod/02.t: a name one byte past NAME_MAX got ENOENT ... instead of
ENAMETOOLONG"); the model step (`// Model: UnlinkPhase1's ENOENT branch`); the
follow-up row whose decision it carries out (a bare id such as `F207`, whose
row stays in `docs/plan/followups/`; Church, the rules foreman, 2026-11-06); or
the commit ("Regression test for 0795d12").
