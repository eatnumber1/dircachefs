# OpenCode notes

What changes when the orchestrator runs under OpenCode instead of Claude
Code. `.opencode/opencode.jsonc` loads this file, `CLAUDE.md` and the
memory index into every OpenCode session. Claude Code reads none of
`OPENCODE.md` or `.opencode/`, so moving back to Claude Code needs no
edits. Everything in `AGENTS.md` and `CLAUDE.md` still applies, except
where this file replaces a Claude Code mechanism.

## Agents

`.opencode/agents/dcfs-*.md` define the six roles as OpenCode subagents.
Each one sets a default model and points at its brief in `.claude/agents/`,
so the role text has one home. Reviewers cannot edit, and no role can
start subagents of its own (they delegate down through foreman, as
before). Dispatch with the `subagent` tool. To continue a reviewer across
rounds, pass the session ID it returned, which replaces Claude Code's
SendMessage.

## Models

Under Claude Code the agent type fixes the model (`CLAUDE.md`). Here the
dispatch may override it with `model: provider/model#variant`, and the
variant takes the place of Claude Code's effort. Choose the model for each
dispatch from the table below, and record the full `provider/model#variant`
in the ledger's `model` column, so `docs/plan/dispatch-ledger.tsv` keeps
evidence of what each model is good at.

### What each provider costs

| Provider | Paid from | How to spend it |
|---|---|---|
| `anthropic/*` | russ's $200 credit grant, which expires in the week of 2026-10-26 | Spend it before it expires, at a steady pace. Unspent credit is wasted. No spend reading is available yet; russ watches it and says when to stop. |
| `google/*` | billed per token, not from the grant | Use it when Gemini is the better choice for the job, such as a reviewer from a second model family. Don't use it just to save the grant. |
| `opencode/*-free`, `opencode/big-pickle` | free | Any free model may be used (russ, 2026-10-21; the repo is public). Their quality is unproven here: see "Free models" below. |
| agy and foreman | Gemini subscription pools | Unchanged (`dcfs-foreman` skill). These pools are separate from all of the above. |

Prices per million tokens, input then output, at
https://opencode.ai/v2/docs/console/models (read 2026-10-21): Haiku 5.5
$0.10/$0.50, Sonnet 5.5 $2/$10, Opus 5.5 $4/$20, Fable 5.1 $10/$50,
Gemini 3.8 Flash $1.50/$7.50, Gemini 4 Argon $2/$10 (half price until
2026-11-30). The largest single cost is the orchestrator's own context,
which every turn sends again. Keep orchestrator turns short and hand
reading-heavy work to subagents.

### Default model per role

The defaults match the evidence in the ledger up to 2026-10-21. Haiku has
done 136 mechanical dispatches with one escape. Sonnet medium has done 47
implementations averaging 0.1 extra rounds, but ten escapes. Opus high
protocol work averages one fix round. Flash reviews have been too lenient
(memory, `route-to-gemini.md`).

| Role | Default | Use instead when |
|---|---|---|
| `dcfs-mechanical` | `anthropic/claude-haiku-5-5#low` | A free model has passed the trial below and the batch needs no judgement. |
| `dcfs-implementer` | `anthropic/claude-sonnet-5-5#medium` | `#high` for a step with several interacting parts. |
| `dcfs-investigator` | `anthropic/claude-sonnet-5-5#high` | `anthropic/claude-opus-5-5#high` for a failure that already beat one Sonnet investigation. |
| `dcfs-protocol` | `anthropic/claude-opus-5-5#high` | `#xhigh` for crash safety across several paths. Fable is for refinement mappings and the like, and the reason goes in `docs/plan/log.md` (`CLAUDE.md`). |
| `dcfs-reviewer` | `anthropic/claude-opus-5-5#high` | See "A second reviewer". |
| `dcfs-style-reviewer` | `anthropic/claude-sonnet-5-5#high` | `anthropic/claude-opus-5-5#high` for judgement-heavy reshaping steps. |
| clerk batches | `dcfs-mechanical` with `anthropic/claude-haiku-5-5#low` | |
| read-only surveys, greps, doc passes | foreman on Gemini Flash, or a free model through the `explore` agent | |

### A second reviewer

A reviewer from a different model family tends to catch different
mistakes than the family that wrote the code. On a protocol step, or any
step where an escape would be expensive, add a second `dcfs-reviewer`
dispatch on `google/gemini-4-argon#high`, after the Claude review and
without showing it the Claude findings. Record both in
`docs/plan/review-findings.tsv`. The reviewer column names the model, as
it already does for Argon. The step merges on the Claude review's verdict,
and the second review's findings are triaged like any other review's.
After about ten such pairs, compare how many findings each found that the
other missed, and keep the second reviewer only if Argon adds findings.

### Free models

None of the free models has done work on dcfs yet. Before one gets real
work, run it on a task whose answer is already known: a past review whose
findings are in `docs/plan/review-findings.tsv`, or a merged mechanical
batch replayed on its parent commit. Score it against the known result,
and write the score to `docs/plan/notes/`. Until a model passes, use free
models only for read-only work whose output a paid model or the
orchestrator checks.

The free models share one daily cap per account ("Free usage limit
reached", first hit on 2026-10-21 after a few hundred trial runs), so
no step may depend on them, and a scripted loop over free-model runs
stops at the first usage-limit error instead of trying the next prompt.

## Claude Code features

| Claude Code | Under OpenCode |
|---|---|
| Stop hook (`tools/agents/dashboard_lanes.py stop`) | Run it by hand at the end of a turn. When it reports clerk-queue items, drain them (`python3 -I tools/agents/dashboard_lanes.py clerk-queue drain`) and hand the batch to `dcfs-mechanical`. |
| Dashboard uploads (`dcfs-dashboard-upload`) | Skip them; that skill needs claude.ai's Artifact tool. The data stays current in `~/.cache/dcfs-dashboard/`. Run `mark-uploaded` only after a real upload. |
| Claude quota (`tools/agents/claude_usage.py`) | Does not measure spend through OpenCode. |
| Scheduled wakeups | None. Ask russ to prompt the session at the time. |
| Skills in `.claude/skills/` | OpenCode loads them; use the `skill` tool. |
| Agent `effort` | The model variant (`#low` to `#max`; the variants differ per model, see `/models`). |
