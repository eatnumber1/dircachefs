---
name: dcfs-record-review-findings
description: >-
  Record a dcfs review's findings block in docs/plan/review-findings.tsv with
  review_findings.py, and fill the outcomes at merge. Use after any review
  reports (Claude reviewer, style reviewer, Gemini, Argon, a foreman review),
  or when the clerk batch has a review-findings item.
---

# Record review findings

Why and when: [`rule-track-review-findings`](/docs/plan/process.md#rule-track-review-findings).
Tool and field lists: the `review_findings` section of
`tools/agents/README.md`. The ledger is `docs/plan/review-findings.tsv`.

1. **Take the block.** Copy the review's findings block verbatim, one
   finding per line, seven fields, each pipe set off by spaces:
   ```text
   severity | category | rule | file:line | summary | mechanizable | outcome
   ```
   A review with no findings is the single line `none`; record it as
   `none | | | | clean review | no | open` so the review still has a row.
2. **Label it.** `--step` is the plan step with the slice letter when the
   review covered one slice (`25.47b`), `--round` the review round for that
   step and reviewer (`1`, `2`, ...), `--reviewer` the agent type, model and
   effort (`dcfs-style-reviewer/claude-sonnet-5-5/high`), `--date` the day
   the review reported. A fix re-review is the next round of the same
   reviewer.
3. **Add it** from the main checkout, which holds the ledger:
   ```bash
   cd ~/Sources/dircachefs
   python3 -I tools/agents/review_findings.py add \
       --step S --round R --reviewer X --date D < block
   ```
   The tool refuses a bad severity, category or mechanizable value and a
   tab in a line, and writes nothing then; fix the line and run it again.
   Record the outcome `open` unless the review already settled it.
4. **At merge**, edit each of the step's `open` rows in the ledger to
   `fixed <commit>`, `declined` or `question`. Commit the ledger with the
   [merge record](/docs/plan/process.md#rule-merge-procedure).
5. `review_findings.py summary` prints the counts by category, rule,
   severity and mechanizable; the patterns decide which rules to check
   mechanically.
