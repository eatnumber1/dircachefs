---
name: dcfs-review-briefs
description: >-
  Write the brief for a dcfs review pass (correctness reviewer, style
  reviewer, document fact-checker) and read its report. Use when you
  dispatch a review of a slice, a step or a document.
---

# Review and fact-check briefs

A step is reviewed slice by slice in passes
([`rule-reviewed-slices`](/docs/plan/process.md#rule-reviewed-slices),
[`rule-step-review`](/docs/plan/process.md#rule-step-review)); one reviewer
keeps the step
([`rule-review-continuity`](/docs/plan/process.md#rule-review-continuity)).
Every brief names: the lane and the commit range, the step text, the
indexes below, and "read-only: change nothing". Name the effort
([`rule-effort-per-dispatch`](/docs/plan/process.md#rule-effort-per-dispatch)).

| Pass | Agent | Reads | Checks |
|---|---|---|---|
| Correctness | `dcfs-reviewer` | all five indexes in `docs/rules/` | invariants, races, crash safety, test quality, drift from the plan: the checklist in [`rule-step-review`](/docs/plan/process.md#rule-step-review) |
| Style | `dcfs-style-reviewer` | [style](/docs/rules/index-style.md), [code](/docs/rules/index-code.md), [tests](/docs/rules/index-tests.md) | `docs/style.md`; findings against the written rule, questions where the guide is silent |
| Fact check | a cheaper model | the indexes its brief names | citations, doc claims, comments, naming ([`rule-reviewed-slices`](/docs/plan/process.md#rule-reviewed-slices)) |

The role files `.claude/agents/dcfs-reviewer.md` and
`.claude/agents/dcfs-style-reviewer.md` say the rest; a brief does not
repeat them. The table is the one in `AGENTS.md`, "Read before you start".

**Every report ends with**
1. A verified-correct list: what the reviewer checked and found clean,
   apart from what it only suspects.
2. The findings block of
   [`rule-track-review-findings`](/docs/plan/process.md#rule-track-review-findings):
   one finding per line, or the single line `none`.

**Reading the report.** Treat a finding as a lead until you have read the
cited line. Send each fix back with its file:line and the concrete fix
(`rule-review-continuity`), then record the block with the
`dcfs-record-review-findings` skill.
