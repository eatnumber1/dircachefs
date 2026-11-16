---
name: dcfs-review-briefs
description: >-
  Write the brief for a dcfs review pass (correctness reviewer, style
  reviewer, document fact-checker, rules reviewer) and read its report. Use
  when you dispatch a review of a slice, a step, a document or a rule change.
---

# Review and fact-check briefs

A step is reviewed slice by slice in passes
([`rule-reviewed-slices`](/docs/rules/process/reviewed-slices.md),
[`rule-step-review`](/docs/rules/process/step-review.md)); one reviewer
keeps the step
([`rule-review-continuity`](/docs/rules/process/review-continuity.md)).
Every brief names: the lane and the commit range, the step text, the
indexes below, and "read-only: change nothing". Name the effort
([`rule-effort-per-dispatch`](/docs/rules/process/effort-per-dispatch.md)).

| Pass | Agent | Reads | Checks |
|---|---|---|---|
| Correctness | `dcfs-reviewer` | [correctness](/docs/rules/reviewer-correctness.md), [protocol review](/docs/rules/reviewer-protocol.md), and the topic indexes [code](/docs/rules/index-code.md), [tests](/docs/rules/index-tests.md), [protocol](/docs/rules/index-protocol.md) and [process](/docs/rules/index-process.md) | invariants, races, crash safety, test quality, drift from the plan: the checklist in [`rule-step-review`](/docs/rules/process/step-review.md) |
| Style | `dcfs-style-reviewer` | [style review](/docs/rules/reviewer-style-review.md), and the topic indexes [code](/docs/rules/index-code.md) and [tests](/docs/rules/index-tests.md) | `docs/style.md`; findings against the written rule, questions where the guide is silent |
| Fact check | a cheaper model, an extra pass beside the correctness pass ([`rule-reviewed-slices`](/docs/rules/process/reviewed-slices.md) 5a.2) | [fact check](/docs/rules/reviewer-fact-check.md), and the indexes its brief names | citations, doc claims, comments, naming ([`rule-reviewed-slices`](/docs/rules/process/reviewed-slices.md)) |
| Rules | the model [`rule-rules-review`](/docs/rules/process/rules-review.md) names | [rules review](/docs/rules/reviewer-rules.md), the [checklist](/docs/rules/checklist-rules-reviewer.md) and the [process](/docs/rules/index-process.md) index | a rule change: overly restrictive, mechanizable, adjusted text; the brief quotes russ's words and their context |

The reviewer indexes are generated from the rule files' `audience:` tags
(`bazel run //tools:rules_gen -- --write`) and list only the rules no check
enforces. A reviewer who needs a pinned Google section runs
`bazel run //tools:google_stubs -- <guide>#<anchor>`. A kind of review with no
`audience` tag has no generated index: name the topic indexes it needs in
the brief and ask for the tag instead of inventing one.

The role files `.claude/agents/dcfs-reviewer.md` and
`.claude/agents/dcfs-style-reviewer.md` say the rest; a brief does not
repeat them. The table is the one in `AGENTS.md`, "Read before you start".

**Every report ends with**
1. A verified-correct list: what the reviewer checked and found clean,
   apart from what it only suspects.
2. The findings block of
   [`rule-every-finding-blocks`](/docs/rules/process/every-finding-blocks.md):
   one finding or remark per line, or the single line `none`; no grades and
   no verdict.
3. The verdict line of the transition in `rule-every-finding-blocks`, alone
   on the report's last line, for a deciding run only. For a deciding run
   the launcher runs `review_verdict.py note-run` before the review and
   `record-run` after it; which other lines make it record nothing is in
   `tools/agents/README.md` ("record-run").

**Whom to send.** Run `review_verdict.py next --commit TIP` before a round and
send it to the `SEND` seats only
([`rule-review-seat-scheduling`](/docs/rules/process/review-seat-scheduling.md)).
A review of a diff of rows only cites
[`rule-review-scope-of-a-row`](/docs/rules/process/review-scope-of-a-row.md).

**Reading the report.** Treat a finding as a lead until you have read the
cited line. Send each fix back with its file:line and the concrete fix
(`rule-review-continuity`), then record the block with the
`dcfs-record-review-findings` skill.
