---
id: rule-one-review-bar
kind: local
mechanized: //tools/agents:review_verdict_test
audience: [orchestrator]
strength: rule
section: one-review-bar
order: 10
layout: bullet
title: One review bar
index: process
index_order: 265
index_text: One review bar for every path: a model decides a step alone only if it holds status deciding for every review slice in docs/plan/slice-screen.tsv on main; Opus holds the unscored seat, which the table is not read for (russ, 2026-11-07).
---

**One review bar for every path** (russ, 2026-11-07: "Why are you holding
dcfs/ and formal/ to a different review bar than the rest of our code? I
want a high quality bar everywhere."): every step needs a `dcfs-reviewer`
round, and its deciding round stands only when a MERGE of Opus (recorded as
`claude-opus-5` or later, with the route `max-` or `agy-` and an effort
suffix at most, e.g. `max-claude-opus-5-5-high`) or of a model that holds
status `deciding` for every slice of `docs/plan/slice-screen.tsv` on main
(tests, errors, facts, evidence) stands for the tree. `review_verdict.py`
(`bar_problem`) refuses otherwise. Only the MERGEs after the role's last
FIX or BLOCK on the tree count (a BLOCK resets like a FIX). A NITS-FIXED
counts as the MERGE it reviewed, never as its own model's review, since
fixing the nits of a review is not a review. Each NITS-FIXED of the tree, at
every level, passes the NITS-FIXED check, except one carried by a rebase
(`rebased_from`), which is not checked (F821). A table it cannot read, one
that names a model and slice twice, or a failing git is no answer. Opus
keeps the seat that no screen has measured, and the table is not read for an
Opus id; a rule change, not a table row, would replace that seat. The rule
replaces `deepseek-deciding-role`, `kimi-deciding-role` and
`SENSITIVE_PATHS` (Main relaying russ, 2026-11-07). A branch with a DeepSeek
or kimi MERGE as its deciding round is refused now.

The table is written by the slice scorer (`tools/agents/slice_score.py`; the
table itself is not on main yet), one row per model and slice, the model
being the chain entry with every run of characters outside `[A-Za-z0-9._-]`
turned into one `-`; a record holds the same string, and a model not
recorded in that form has no row. Open until Main rules (asked 2026-11-07):
the status of a delta round on an earlier deciding round, and whether
"deciding" includes the tests having run.

Why: a path-tiered bar kept `dcfs/` and `formal/` to Opus but let DeepSeek
and kimi-k3 decide the rest, which russ read as a lower bar for most of the
code; the screens that could justify it measure per slice, so the bar
follows the slice. Fail closed: an unmeasured model, an absent table or a
missing slice means a review by Opus, and relaxing the bar is a table edit,
not a code change. The step's files do not choose the slices yet; every
slice is required, and an empty set of slices decides nothing. Accepted: a
model that holds `deciding` could, with its own MERGE, land an edit of the
table that keeps it deciding; the table is a file like any other, and the
model-quality foreman owns it (no path is held tighter than another).
