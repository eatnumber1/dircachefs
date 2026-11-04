# Effort: model-quality (foreman: Knuth, was foreman-13)

An index of links, not copies: each rule is homed once in `docs/rules/`.

## Slices

| Slice | What it does | State | Row |
|---|---|---|---|
| C1 key | Re-check the F211 key where strong models disagreed with it (U1, U4, K24) | done, in `notes/model-quality-calibration-2026-11-04.md`; corrections queued | F496 |
| C1 stats | What a pass on N units tells us; the N and bar each role needs | done, same note | F158 |
| C2 all-models | Every model and family blind on the balanced corpus, scored on the git-checked keys, compared pairwise (russ, 2026-11-04: no gold standard) | queued behind C3; Claude runs from 2026-11-06T08:00Z on Lamport's budget | F211 |
| C3 corpus | Grow the deciding corpus to about 30 units, half MERGE and half FIX, from merged history | running: 12 FIX steps and 16 MERGE candidates found | F158 |
| C4 mutants | Mutation screen for reviewers: seeded defects and their clean twins | queued behind C3 | F216 |
| C5 escapes | A later finding naming an earlier merged step, recorded against that step's reviewers | running: first check found 3 escapes | F5 |
| C6 canary | Monthly known-answer canary to catch provider model changes | queued | F6 |

## Scope

Knowing how good each model is at each role, and keeping that knowledge
honest (russ, 2026-11-04: "I think I want a Opus foreman dedicated to
evaluating model quality. ... A dedicated model quality foreman will be
expected to reason about the statistics on how to evaluate model quality and
continually refine our process."). It covers the screens for every role
(mechanical, implementer, survey, review and style, deciding reviewer), their
corpora, keys, scoring and bars, and the real-review record as evidence
(`docs/plan/review-findings.tsv`). Lamport (observability) keeps routing,
quota, pacing and the chains, and edits a chain on this effort's verdicts.

## Rules and rulings that bear on it

- [Model choice](/docs/rules/process/model-choice.md)
- [DeepSeek deciding role](/docs/rules/process/deepseek-deciding-role.md)
- Messages to Main and to other foremen: `docs/rules/index-foreman.md`
- [Delegate down](/docs/rules/process/delegate-down.md)

## Notes

- [Calibration, 2026-11-04](/docs/plan/notes/model-quality-calibration-2026-11-04.md)
- [Blind F211 screen](/docs/plan/notes/f211-blind-screen-2026-11-04.md)
- [MiniMax screens](/docs/plan/notes/minimax-screens-2026-11-04.md)
- [Deciding-reviewer shadow](/docs/plan/notes/deciding-reviewer-shadow-2026-10-26.md)
- [Model selection](/docs/plan/notes/model-selection-2026-11-01.md)
