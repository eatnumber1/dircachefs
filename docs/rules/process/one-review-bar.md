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
index_text: One review bar for every path: a model decides a step alone only if it holds status deciding for every review slice in docs/plan/slice-screen.tsv on main, or russ grants it the seat in docs/plan/deciding-grants.tsv until its screen reports; Opus holds the unscored seat, which neither table is read for (russ, 2026-11-07; grants 2026-11-14). A change an open emergency row covers may land before its reviews and is reviewed after, to this same bar (russ, 2026-11-20, relayed by Main, choosing "Standing, reviewed after"; scheduling principle 11); the gate refuses it until row F1199 lands.
---

**One review bar for every path** (russ, 2026-11-07: "Why are you holding
dcfs/ and formal/ to a different review bar than the rest of our code? I want
a high quality bar everywhere."): every step needs a `dcfs-reviewer` round,
and its deciding round stands only when a MERGE of Opus (recorded as
`claude-opus-5` or later, with the route `max-`, `agy-` or `api-` and an
effort suffix at most, e.g. `max-claude-opus-5-5-high`; the bar is per
model, and a route is how the same model is billed: Main's reading,
2026-12-05, `docs/plan/followups/F1373.tsv`, not russ's words) or of a
model that holds
status `deciding` for every slice of `docs/plan/slice-screen.tsv` on main
(tests, errors, facts, evidence) stands for the tree, or of a model that
`docs/plan/deciding-grants.tsv` on main seats by russ's grant (russ,
2026-11-14: "I want to give Gemini Carbon a deciding seat. Can we do that
~now as an exceptional case?", then "Carbon's exception ends when its screen
reports."; F942). Recording grants in a table is Main's reading (F942), not
russ's words. A grant names its model in the records' form, route included
(`agy-gemini-4-carbon-high`, as the slice scorer names the chain entry
`agy/gemini-4-carbon-high`), the day, russ's words, which start
`russ, YYYY-MM-DD`, and its end. The one end, `slice-screen`, comes when
`docs/plan/slice-screen.tsv` on main holds any row for the model, whatever
its status: Main's reading of "when its screen reports" (F942), so the first
row ends the grant, failing closed. The gate checks it, so no commit ends a
grant. `review_verdict.py` (`bar_problem`) refuses otherwise. Only the
MERGEs after the role's last FIX or BLOCK on the tree count (a BLOCK resets
like a FIX). A FIXES-APPLIED ([every finding
blocks](/docs/rules/process/every-finding-blocks.md); recorded as NITS-FIXED
until row F902 renames it) counts as the MERGE it reviewed, never as its own
model's review, since applying a round's fixes is not a review. Each
FIXES-APPLIED of the tree, at every level, passes the FIXES-APPLIED check,
except one carried by a rebase (`rebased_from`), which is not checked (F821).
A table it cannot read, one that names a model and slice twice, a grants
table with other columns, a row of another width, a model twice, an unknown
end or words that do not start `russ, YYYY-MM-DD`, or a failing git is no
answer.
Opus keeps the seat that no screen has measured, except a model russ has
granted the seat in `docs/plan/deciding-grants.tsv` until its screen
reports; neither table is read for an Opus id, and a rule change, not a
table row, would replace that seat. The rule replaces
`deepseek-deciding-role`, `kimi-deciding-role` and `SENSITIVE_PATHS` (Main
relaying russ, 2026-11-07). A branch with a DeepSeek or kimi MERGE as its
deciding round is refused now.

An emergency change is to be reviewed after it lands, to this same bar
(russ, 2026-11-20, relayed by Main in a message with no number, choosing
"Standing, reviewed after"; [scheduling
principles](/docs/rules/process/scheduling-principles.md), principle 11):
while an open emergency row covers it (principle 11 defines it), it may
land before its reviews.
That every finding is then fixed forward is Main's reading.
The land path carries that exception only once row F1199 builds it into
`review_verdict.py`'s `judge`, whose `verdicts_problem` refuses a missing
review and then runs `bar_problem`, which also refuses a branch whose
deciding seat has no review that meets the bar: both the missing-review
checks and `bar_problem` are skipped while an open emergency row covers
the change, and a recorded FIX or BLOCK, or a NITS-FIXED that does not
hold, is still refused. Until then the gate refuses an emergency change
without its reviews, as it refuses any other.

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
missing slice means a review by Opus, except a model russ has granted the
seat in `docs/plan/deciding-grants.tsv` until its screen reports, and
relaxing the bar is a table edit, not a code change. The step's files do
not choose the slices yet; every slice is required, and an empty set of
slices decides nothing. Accepted: a model that holds `deciding` could, with
its own MERGE, land an edit of the table that keeps it deciding; the table
is a file like any other, and the model-quality foreman owns it (no path is
held tighter than another). Likewise a granted model could, with its own
MERGE, land a grants row; the gate checks only that a grant's words start
`russ, YYYY-MM-DD`; whether they are russ's rests on the deciding review of
the change, as for the slice table.
