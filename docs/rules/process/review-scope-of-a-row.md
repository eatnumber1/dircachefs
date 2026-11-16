---
id: rule-review-scope-of-a-row
kind: local
mechanized: none
audience: [correctness, style-review, fact-check, rules, orchestrator]
strength: guidance
section: review-scope-of-a-row
order: 10
layout: bullet
title: Review scope of a row
index: process
index_order: 266
index_text: A pointer row is reviewed against what it holds (the decision, its source words and date, its home and the tool it names); a finding that asks it for detail its home carries is declined with the home's file:line, and the bar stays one quality bar (Main, 2026-11-16: "The bar stays the same (one-quality-bar); only the scope is stated.").
---

**The scope of a pointer row's review** (Main, 2026-11-16, Main's own call
after ten Opus rounds on one pointer row; russ gave no words on it, and
these are Main's: "The bar stays the same (one-quality-bar); only the scope is
stated."): a followups row
that records a ruling (a pointer row) holds the decision, its source words and
date, its home (the rule file or tool that carries it) and the tool it names.
It leaves definitions, cases and semantics to the rule file and to the tool's
tests. A review of a diff that only adds or changes rows judges a pointer row
against that scope. A finding that asks the row for detail its home carries is
answered as declined, with the home's file:line; one that finds the home
lacks the detail is about a file outside the diff and is filed as a followups
row against the home. The quality bar is
[one quality bar](/docs/rules/process/one-quality-bar.md), unchanged: every
finding against the diff blocks
([every finding blocks](/docs/rules/process/every-finding-blocks.md)), and a
pointer row that omits its source words, its date or its home is a finding. A
brief for a row-only review cites this rule and restates none of it.
