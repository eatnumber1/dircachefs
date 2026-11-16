---
id: rule-review-scope-of-a-row
kind: local
mechanized: none
audience: [correctness, rules, orchestrator]
strength: rule
section: review-scope-of-a-row
order: 10
layout: bullet
title: Review scope of a row
index: process
index_order: 266
index_text: A row-only change is reviewed against what a row holds (the decision, its source words and date, its home and the tool it names); detail a row leaves to its rule file or its tool's tests is out of that diff's scope, and the bar stays the one review bar (Main, 2026-11-16: "The bar stays the same (one-quality-bar); only the scope is stated.").
---

**The scope of a row's review** (Main, 2026-11-16, Main's own call after ten
Opus rounds on one pointer row; russ gave no words on it: "The bar stays the
same (one-quality-bar); only the scope is stated."): a followups row holds
the decision, its source words and date, its home (the rule file or tool that
carries it) and the tool it names. It leaves definitions, cases and semantics
to the rule file and to the tool's tests. A review of a diff that only adds
or changes rows judges the row against that scope, so a finding that asks the
row for detail its home carries is out of the diff's scope. The quality bar is
the [one review bar](/docs/rules/process/one-review-bar.md), unchanged: every
other finding still blocks
([every finding blocks](/docs/rules/process/every-finding-blocks.md)), and a
row that omits its source words, its date or its home is a finding. A brief
for a row-only review cites this rule and restates none of it.
