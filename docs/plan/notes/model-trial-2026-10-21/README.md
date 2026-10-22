# Model trial, 2026-10-21 (in progress)

russ asked for a trial of every model OpenCode offers before any of them
gets real dcfs work (`OPENCODE.md`, "Small, free and rate-limited models"),
with tiers so that simpler models can take simpler work, decomposed prompts
for weaker models, and fallbacks for when a paid provider's credit runs out
(russ, 2026-10-21). This note is the record; `runs/` holds each run's final
answer and cost, and `runs/runs.tsv` the index.

## Method

- T1 and T3 candidates ran as OpenCode subagents, one session per
  candidate and task, each given the task prompt and a worktree at the
  reviewed commits. The prompt said not to edit anything, but nothing
  enforced it: Nemotron 3 Ultra wrote its review into a file.
- Decomposed prompts (narrow one-question prompts with decoys) ran as one
  `opencode run --model provider/model "<prompt>"` per prompt, from an empty
  directory so that no repository instructions load, with a 600-second
  timeout. A scripted loop over the free models stopped at the first
  usage-limit error.
- T2 and T4 ran with the full brief through `opencode run`, each candidate in
  its own git worktree at the task's base commit, so candidates could not see
  each other's changes.
- The prompts and the answer keys lived outside the repository while
  candidates ran, out of their reach. The answer keys for T1 are summarised
  in `t1-scores.md`.
- Runs were exported from OpenCode's session API:
  `GET /api/session/<id>/message` (via `opencode api get`, written to a file
  because piped output is cut at 256 KiB) gives each message's text and cost.
  The final assistant answer, the summed cost and step and token counts went
  into `runs/` and `runs/runs.tsv`.

## Kit

Built by a Sonnet 5.5 subagent.

| Task | What | Scoring |
|---|---|---|
| T3 | Tool-use smoke test: five facts from git at `1e78c266` | exact match |
| T1a | Review of 12.24's NAME_MAX change, `96f9e63f..6473b8ef` (lane-6 branch `x`): daemon lookup path and the TLA+ model | recall of 5 key findings, precision |
| T1b | Review of 25.52 slice 2, `5b15ca10..d6f899e2`: the test-first tool | recall of 6 key findings, precision |
| T2 | Mechanical: 25.23's `abseil-string-find-str-contains` batch from `e3cf7fa1` | diff against `ec6d8c29` |
| T4, T5, decomposed | Being added: bookkeeping (clerk-batch replay, a survey with a recorded answer), implementation (a merged step's tests), and narrow one-question prompts with decoys | |

Known kit defects: the T1 prompts name `docs/rules/index-*.md`, which did
not exist at the reviewed commits; T1b's prompt quotes 25.48's step text
instead of 25.52's (Haiku noticed). Both apply equally to every model.

## Results so far

T3 (tool use): every model that ran passed (GLM-5.3-Flash, DeepSeek V4.1
Flash, MiniMax M3.1 Flash, MiMo-V2.6-Flash, the three Nemotrons, Flint 40B,
Beam, Big Pickle, Haiku, Argon, Gemini 3.8 Flash, Flash-Lite). Out:
LongCat (endpoint unavailable), Gemma 4 31B (the Google key allows 16,000
input tokens a minute, less than one agent turn). T3 is too easy to rank
models; it only filters broken ones.

T1, first reading (the scorer's grading replaces this):
- Opus 5.5 high: all five T1a findings plus real ones the original review
  missed; T1b all six.
- Sonnet 5.5 high: T1a four of five (the backing.h contract only
  partly); T1b all six.
- Haiku 5.5 high: T1a strong (branch, model, stale comments, comment
  length, checked kernel citations); T1b about four of six.
- Beam: T1a about two of five.
- Nemotron 3 Ultra: weak (T1a two, as nits; T1b one key finding).
- Nemotron 3.5 Lightning: T1b "merge" with no findings; T1a no review.
- Nemotron 3.5 Super: T1b one key finding (ReadAll) plus real extras.
- Flash-Lite: "verdict: merge" with no findings on both.

Cost per T1 review (`runs/runs.tsv`): Opus about $1.10, Argon about
$1.20-1.60, Gemini 3.8 Flash $0.40-0.70, Sonnet about $0.45, Haiku about
$0.07, Flash-Lite under $0.10, free models $0.

## Survey

`runs/survey.txt` (raw report): how practitioners categorise models, from a
Sonnet web survey (session `ses_e9e59593effeHUHovnPKCwkDiP`). Points that
change the guidance: a fresh same-family reviewer caught as many escaped
defects as a second family in the one direct study, the other family's
edge being precision; effort moves scores as much as tier does; fallback
practice keeps the tier or goes up, never silently down, and reports
exhausted credit instead of working around it; free tiers are
rate-limited, so T4-only.
