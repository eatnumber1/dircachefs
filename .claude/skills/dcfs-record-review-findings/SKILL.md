---
name: dcfs-record-review-findings
description: >-
  Record a dcfs review's findings block in docs/plan/review-findings.tsv with
  review_findings.py, and fill the outcomes at merge. Use after any review
  reports (Claude reviewer, style reviewer, Gemini, Argon, a foreman review),
  or when the clerk batch has a review-findings item.
---

# Record review findings

Why and when: [`rule-track-review-findings`](/docs/rules/process/track-review-findings.md).
Tool and field lists: the `review_findings` section of
`tools/agents/README.md`. The ledger is `docs/plan/review-findings.tsv`,
recorded in the checkout of the step's branch (its lane) and committed on
that branch; never in the main checkout, which no tool writes into (a dirty
main makes `merge_lane` refuse).

1. **Take the block.** Take each finding of the review's block, and each
   remark too, and map it to the ledger's seven fields as
   `docs/rules/process/track-review-findings.md` gives (the rule and
   file:line from the finding; category and mechanizable chosen when it is
   recorded), one per line, each pipe set off by spaces. A finding is
   recorded with severity `blocker` and a remark with `remark`; a remark's
   row leaves the rule field empty
   (`docs/rules/process/track-review-findings.md`); `should` and `nit`
   appear only on rows recorded before F875:
   ```text
   severity | category | rule | file:line | summary | mechanizable | outcome
   ```
   A review with neither findings nor remarks is the single line `none`;
   record it as
   `none | | | | clean review | no | open` so the review still has a row.
2. **Label it.** `--step` is the plan step with the slice letter when the
   review covered one slice (`25.47b`), `--round` the review round for that
   step and reviewer (`1`, `2`, ...), `--reviewer` the agent type, model and
   effort (`dcfs-style-reviewer/claude-sonnet-5-5/high`), `--date` the day
   the review reported. A fix re-review is the next round of the same
   reviewer.
3. **Add it** from the lane of the step's branch, then commit the ledger on
   that branch:
   ```bash
   cd ~/Sources/dircachefs/lanes/lane-N
   python3 -I tools/agents/review_findings.py add \
       --step S --round R --reviewer X --date D < block
   git add docs/plan/review-findings.tsv
   git commit -m "plan: review findings for S"
   ```
   The tool writes in the checkout it runs in and refuses the main checkout.
   It refuses a bad severity (`should` and `nit` included), category or
   mechanizable value, a remark that names a rule or has an outcome other
   than `noted`, a finding recorded as `noted`, and a tab in a line, and
   writes nothing then; fix the line and run it again. Record a remark's
   outcome as `noted`, and a finding's as `open` unless the review already
   settled it.
4. **At merge**, edit each of the step's `open` rows in the ledger, on the
   step's branch, to `fixed <commit>`, `declined` or `question`. Commit the
   ledger with the [merge record](/docs/rules/process/merge-procedure.md).
5. `review_findings.py summary` prints the counts by category, rule,
   severity and mechanizable; the patterns decide which rules to check
   mechanically.
