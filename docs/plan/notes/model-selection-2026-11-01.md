# Model selection and chain construction, first review (2026-11-01)

By foreman-11, the owner of model selection. Surveys by Yubaba (history) and
Gemini 3.8 flash (data); the claims below were spot-checked against the files.

Paths: `t1-scores.md` and `decomposed-screens-2026-10-24.md` are in
`docs/plan/notes/model-trial-2026-10-21/`; the `.tsv` files are in
`docs/plan/`; the other notes are in `docs/plan/notes/`. A bare `:LINES`
belongs to the file cited just before it.

## Yubaba and Totoro

- Yubaba (`yubaba/qwen3.8-27b`): T1a/T1b whole-diff review about 1 of 5 and
  1 of 6 ("not a reviewer", `model-trial-2026-10-21/t1-scores.md:224-232`);
  T4a clerk replay 8 of 8, T4b survey 7 of 7 (`t1-scores.md:233-243`);
  decomposed screens t1 21/1/1, t2 9/4/1, T4b 7 of 7, "It passes all three
  screens" (`decomposed-screens-2026-10-24.md:188-192`); t5-d 6 of 6
  (`:218-220`).
- It was not idle: the live ledger
  (`~/.cache/dcfs-dashboard/dispatch_ledger.tsv`, read 2026-11-01) has 53
  Yubaba rows through 2026-10-31 (surveys, clerk batches, doc fixes), 5
  failures in the 27 rows of 10-29..10-31, and a 9013 s failed job. Its
  limits are throughput and long-job reliability.
- Gap closed 2026-11-01: it passed the mechanical screen but sat in no
  mechanical chain since 2026-10-23. Added to `dcfs-mechanical` tier 0 behind
  the three free entries; a 3-chunk check on real chunks follows (bar: at
  most 1 failed in 3, diffs equal to the normal chain's).
- Totoro (`totoro/qwen3.5-9b`): failed the t1/t2 re-screens of 2026-10-28
  (`deciding-reviewer-shadow-2026-10-26.md:67-97`), 9 of 16 decomposed prompts
  timed out (`decomposed-screens-2026-10-24.md:194-197`), no driver for its
  one designed job (F154). Retired; in no chain.

## Data

- review-findings.tsv has no author-model column; of 101 steps with findings,
  81 are in the ledger and 50 have one unambiguous worker model. The ledger
  records model, tokens and cost well; verdict is 96% blank, escapes 7 rows.
- One-off tally (findings per step authored by the model, from the
  review-findings and ledger files above, joined by step
  on 2026-11-01; its script was scratch and is not kept): Sonnet 260 steps with
  0.90 blocker-or-should findings per step, Haiku 0.41, Sol 0.29, Yubaba 0.15,
  GLM 0.0, Opus 2.11 (9 steps). Only two escapes tie to a step with a known
  author: 25.119 (Sonnet; `followups.tsv:65`) and F194 (Sol; its escape is F209,
  `followups.tsv:192`). Task difficulty, not model, explains the spread, and
  N = 2 ranks nothing, so no new field is justified; revisit when escapes are
  recorded systematically (F215).
