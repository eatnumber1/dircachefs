# Style reviewer at medium versus high effort: trial method (2026-10-23)

Plan step 25.47 item 12 (from clerk batch 28, 2026-10-18). This note is the
method only. The trial has not been run, and nothing here changes a model
chain or an agent file. It needs the token and percent-of-week figures that
item 10 added to the dashboard's cost panel.

## Question

Does `dcfs-style-reviewer` at `medium` effort find what it finds at `high`,
on routine steps, for less of the Claude week? Every step's diff goes through
this reviewer (`docs/plan/process.md`, `rule-effort-per-dispatch`: one notch
lower than seems needed, raised when the answer comes back shallow), and its
ledger rows average about 2.5 million tokens each, cache reads included
(52 rows with tokens on 2026-10-23). A cheaper pass is worth having only if
it misses nothing the maintainer would have fixed.

## Design: paired reviews of the same diff

Each trial step gets two style reviews of the same commit range, with the
same brief (`dcfs-review-briefs`), the same model and the same reviewer
instructions. Only the effort differs.

- The `high` review is the deciding one, as today. Its findings are triaged
  and fixed as usual.
- The `medium` review is non-deciding while the trial runs
  (`docs/plan/orchestrator.md`, `rule-chain-non-deciding`): its findings are
  recorded and compared, and decide nothing. It runs on the same commit as
  the high review, before any fix is made, so neither arm sees the other's
  fixes.
- The model is whatever the role's chain (`model_chain.py`) gives on the day;
  the trial's rows say which. Both arms use the same one, so effort is the
  only difference. If the chain falls back to another model in the middle of
  a pair, the pair is dropped and rerun.

## Which steps, and how many

Routine steps only: a step whose owner is `dcfs-implementer` or
`dcfs-mechanical`, whose diff stays under `tools/`, `docs/`, tests or Bazel
files, and which touches none of the write-through protocol, identity,
recovery or `formal/` (those keep `high`, whatever the trial finds). The
trial takes the next 8 such steps to reach review, in the order they arrive,
with no choosing among them.

Eight is a spend limit, not a power calculation: eight extra reviews are
about 20 million logged tokens, which the dashboard converts to a share of
the week at that week's percent per million tokens. The trial reports counts
and the differences in them, and claims no significance. Nothing here is
estimated that a run can read off directly.

## What is compared

For each pair, from the findings blocks of the two reviews (recorded with
`review_findings.py add`; the reviewer column carries the effort, for example
`dcfs-style-reviewer/claude-sonnet-5-5/medium`):

1. **Findings both found**, found by `high` only, and found by `medium` only,
   matched by file and rule, then by summary where one file has several. The
   judge is the orchestrator, who writes the matching into the trial table
   before the outcomes are known.
2. **Misses that matter**: findings of severity `blocker` or `should` that
   `high` raised and were fixed, which `medium` did not raise. Nits are
   counted but do not decide.
3. **Noise**: findings with outcome `declined` or `rejected`, per arm.
4. **Escapes**: style-scope findings that a later pass raised (the
   correctness reviewer, the last whole-branch check, or a post-merge look)
   which neither arm raised, per arm's pair. They show whether anything is
   missed by both and so cannot tell the arms apart.
5. **Cost**: tokens, split into input, output and cache columns, duration and
   percent of the Claude week, per arm.

## Which ledger columns answer it

Each review is one `dispatch-ledger.tsv` row with `agent` =
`dcfs-style-reviewer`, the trial's step in `step`, `effort` = `medium` or
`high`, and `trial=style-effort` in `notes`, so the rows are found by
`step`, `agent` and `notes` and told apart by `effort`.

| Question | Source |
|---|---|
| Cost in tokens | `tokens`, `input_tokens`, `output_tokens`, `cache_read_tokens`, `cache_creation_tokens` |
| Cost in time | `duration_s` |
| Cost in the week | the cost panel's "% of week" for the step, or the percent per million tokens of the week the rows fall in, times `tokens` |
| What each arm found | `blockers`, `shoulds`, `nits` on the row, and the arm's rows in `review-findings.tsv` (reviewer column) |
| Noise | `outcome` of the arm's rows in `review-findings.tsv` |
| Escapes | `escapes` on the implementer's row, and style-scope rows in `review-findings.tsv` from later passes |
| Pairing | same `step`, same commit range in `notes` |

The panel's "% of week" for a step sums every Claude-week row of the step, so
it cannot split the two arms. For the arm comparison use the week's percent
per million tokens (the panel's per-week line) times each row's `tokens`.
That figure includes a share of sessions the ledger does not record, as the
panel's notes say; it is the same for both arms, so it does not bias the
comparison.

## Decision rule, fixed before the first pair

- If `medium` misses even one `blocker` or `should` that `high` raised and
  that was fixed, in any pair, `high` stays and the trial stops there: that
  one miss is already the answer for that kind of finding. The report names
  the missed finding and its rule.
- If after all 8 pairs `medium` missed none, medium becomes the style
  reviewer's effort for routine steps, and `high` stays for the steps listed
  above as excluded. The change is one edit of the agent file's `effort:` and
  a rule line, made by the orchestrator with the maintainer's word.
- If `medium` missed only nits, that is reported with the tokens saved, and
  the maintainer decides.

The maintainer decides whether to run the trial and when; it spends part of
the Claude week and should start after a weekly reset, with the pairs run in
the same week so that one percent-per-million figure serves them all.
