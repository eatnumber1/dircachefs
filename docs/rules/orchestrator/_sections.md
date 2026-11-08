# Orchestrator notes

The orchestrator (the session the maintainer talks to, which dispatches
steps) reads `docs/plan/orchestrator.md` and the root
`*.local.md` files at the start of every session. Workers and subagents
read neither, except `AGENTS.local.md` (and `CLAUDE.local.md`, which only
imports it): those hold the maintainer's machine rules and load for every
agent.

## Orchestration

Plan execution follows `docs/plan/process.md` (one step's life cycle) and
`docs/plan/execution.md` (waves, lanes, sync points). The orchestrator
session dispatches each step to a subagent of one of the types below and
does not pass a `model` override, so the type's model and effort apply.

| Agent type | Model | Effort | Use for |
|---|---|---|---|
| `dcfs-mechanical` | Haiku | low | precise, pattern-following batches (warning and clang-tidy fixes, simple tests) |
| `dcfs-implementer` | Sonnet | medium | the default for plan steps |
| `dcfs-investigator` | Sonnet | high | measurement and investigation (emulation speed, hermetic kernel/QEMU/busybox builds, puzzling failures) |
| `dcfs-protocol` | Opus | high | the write-through protocol, dirty set and recovery, identity, crash and failure handling, mount namespaces, the TLA+ model |
| `dcfs-reviewer` | Opus | high | read-only correctness review of every step's diff and of the plan ([one quality bar](/docs/rules/process/one-quality-bar.md)) |
| `dcfs-style-reviewer` | Sonnet (Opus for judgement-heavy reshaping steps) | high | read-only style review of every step's diff before merge, against `docs/style.md` incl. 1.9's comment rules (russ, 2026-10-12/16) |

Before a dispatch, again before a merge and before you end a turn, run
`docs/rules/checklist-orchestrator.md`
([rule](/docs/rules/agents/end-of-work-checklists.md)).

<!-- rules: orchestrator-delegates -->

Definitions are in `.claude/agents/`. A step that fails review twice moves
up one row (implementer to protocol, mechanical to implementer).

## OpenCode

What changes when the orchestrator runs under OpenCode instead of Claude
Code. `.opencode/opencode.jsonc` loads `OPENCODE.md` and `AGENTS.local.md`.
OpenCode reads `AGENTS.md` itself. `CLAUDE.md` and the other `*.local.md`
files are not loaded. Claude Code reads none of `OPENCODE.md` or
`.opencode/`, so moving back to Claude Code needs no edits. Everything in
`AGENTS.md` and `CLAUDE.md` still applies, except where this file replaces
a Claude Code mechanism.

Nothing here depends on one person's accounts or machine. Personal
settings go in two places, both outside version control:

- Files named `*.local.md` at the repository root (gitignored), such as
  `OPENCODE.local.md`: your providers, budget, preferred model per role,
  and anything else the agents should know about your setup. A symlink to
  notes kept elsewhere works too.
- Your global OpenCode config, `~/.config/opencode/opencode.json`: for
  example an `agents` entry per `dcfs-*` role that sets its model (see
  "Models").

### Agents

`.opencode/agents/dcfs-*.md` define the six roles as OpenCode subagents.
Each one points at its brief in `.claude/agents/`, so the role text has one
home. Reviewers cannot edit, and no role can start subagents of its own
(they delegate down through foreman, as before). Dispatch with the
`subagent` tool. To continue a reviewer across rounds, pass the session ID
it returned, which replaces Claude Code's SendMessage.

### Models

Under Claude Code the agent type fixes the model (above). The agent files
here set none, so a subagent runs on the model of the session that
launched it (OpenCode's agent docs: "inherits the parent session's model
when none is configured"). Two things can change that:

1. an `agents` entry in your OpenCode config giving a role a model, as
   `"model": "provider/model#variant"`;
2. the dispatch, which may name `model: provider/model#variant` for one
   call.

The variant takes the place of Claude Code's effort (`#low` to `#max`; the
variants differ per model, see `/models`). Record the full
`provider/model#variant` of each dispatch in the ledger's `model` column,
so the dispatch ledger (`~/.cache/dcfs-dashboard/dispatch_ledger.tsv`) keeps
evidence of what each model is good at. Prices change; read the provider's
own price list rather than a copy here.

#### Which tier for which role

Tiers, not products: pick whatever your providers offer in each.

| Role | Tier | Reasoning effort | Use a higher tier or effort when |
|---|---|---|---|
| `dcfs-mechanical` | cheap and fast | low | the batch needs judgement |
| `dcfs-implementer` | mid | medium | the step has several interacting parts |
| `dcfs-investigator` | mid | high | a failure already beat one mid-tier investigation: go frontier |
| `dcfs-protocol` | frontier | high | crash safety across several paths: highest effort |
| `dcfs-reviewer` | frontier | high | |
| `dcfs-style-reviewer` | mid | high | the step reshapes code with much judgement: frontier |
| clerk batches | cheap and fast | low | |
| read-only surveys, greps, doc passes | foreman (Gemini Flash) or a free or small model | | |

The evidence behind it is the repository's own history (the dispatch
ledger) and a trial of many models on known-answer tasks:
`docs/plan/notes/model-trial-2026-10-21/` (`README.md` for the method and
cost per run, `t1-scores.md` for the review scores). In short: the cheap
tier has done well on mechanical batches, the mid tier on implementation,
frontier models caught the most real findings in reviews, small and
"flash" models often answered "merge" with no findings, and effort moved
scores about as much as tier did.

#### A second reviewer

A reviewer from a different model family tends to catch different
mistakes than the family that wrote the code. On every step, add a second
`dcfs-reviewer` dispatch on a model from a family other than the author's and
the first reviewer's, after the first review and without showing it the
first findings (Main, 2026-11-07: "The other-family second reviewer applies
to every step."; [one quality bar](/docs/rules/process/one-quality-bar.md)).
Record both in `docs/plan/review-findings.tsv`; the reviewer column names the
model. The step merges on the deciding review's verdict once the second
review's findings are triaged; a finding triaged as a fix gets a fix round
like any other review's. The pairs are input to slice scoring
(`tools/agents/slice_score.py`): the second reviewer is dropped or lightened
for a kind of job only where that scoring has measured that the lighter
setup meets the same bar.

#### Small, free and rate-limited models

Before a model gets real work, run it on a task whose answer is already
known: a past review whose findings are in `docs/plan/review-findings.tsv`,
or a merged mechanical batch replayed on its parent commit. Score it
against the known result and write the score to `docs/plan/notes/`. Until
a model passes, use it only for read-only work whose output a stronger
model or the orchestrator checks.

Two lessons from the trial:

- Small models do better with decomposed prompts: one narrow question per
  prompt, from an empty directory, instead of a whole review brief.
- Free tiers and rate limits cap usage, so no step may depend on them, and
  a scripted loop over such runs stops at the first usage-limit error
  instead of trying the next prompt.

### Model chains

A model chain is, for one role, an ordered list of `provider/model#variant`,
first choice first. The roles are the six `dcfs-*` roles plus `clerk` and
`survey`. A dispatch uses the first entry that is available. The concept is
in the repository; each person's own chain is a file outside it, so nothing
here names an account (russ, 2026-10-21: "I'd like in-repo to have the
concept of model chains, and we'll have an out-of-repo config file that
defines my particular chain.").

Rules for every chain:

<!-- rules: chain-free-local-fit -->
<!-- rules: chain-never-down -->
<!-- rules: chain-exhausted-stops -->
<!-- rules: chain-non-deciding -->

Files, read over the checked-in seeds in `tools/agents/config/` (the local
file may be missing only at its default path):

- The chain file, TOML, default `~/.config/dcfs/model_chains.toml`, or the
  path in `$DCFS_MODEL_CHAINS`, or `--chains PATH`. A `[providers]` table may
  mark a provider `free` (a daily cap), `local` (always available, queues) or
  `subscription` (a weekly quota); then a table per role with `models` and
  optionally `non_deciding`. The example is
  `tools/agents/testdata/model_chains.example.toml`.
- The availability state, JSON, default
  `~/.cache/dcfs/model_availability.json`, or `$DCFS_MODEL_AVAILABILITY`, or
  `--state PATH`. A provider or one model is marked exhausted until a time,
  with a reason.

<!-- rules: chain-edits -->

The orchestrator runs `python3 -I tools/agents/model_chain.py pick ROLE`
before each dispatch: line 1 is the model to pass as `model:`, and each
`non-deciding MODEL` line is an extra, separate dispatch to triage but not
decide on. A role's `agents` entry in the OpenCode config is only the default
for a dispatch that names no model, so `pick` decides and the dispatch names
what it printed. Exit 3 means the chain is exhausted: stop and report. Exit 2
with no chain file (or no chain for that role) is a setup fault: report it
instead of choosing a model yourself, and the maintainer writes the file from
the example.

After a failed dispatch, `from-error --model MODEL "ERROR TEXT"` marks the
model or provider when the message is an availability error (free cap until
the next UTC midnight, rate limit or an invalid key for an hour, credit
balance too low until cleared). Exit 0 means the text is an availability
error: marked with `--model`, only reported without it (a dry run). Exit 4
means it is not one, or it is not markable (a local provider), so nothing was
marked. Marking by hand is `exhausted TARGET --until WHEN --reason TEXT` (WHEN:
an ISO time, `next-utc-midnight`, `+2h` or `cleared`); `clear TARGET`
unmarks; `show` prints every chain with its availability.
`tools/agents/README.md` has the details.

Two provider names are foreman's own routes, not OpenCode providers:
`agy/MODEL` runs on the agy CLI (Gemini; the level is in the model name, so no
`#variant`) and `max/MODEL[#EFFORT]` on the claude CLI (the Claude
subscription; `EFFORT` is `low`, `medium`, `high`, `xhigh` or `max`; without
`#EFFORT` claude's default applies and foreman passes no `--effort`). Every
other provider is an OpenCode provider. The chain file refuses an OpenCode
provider of either name, and lists `max` and `agy` in `[providers]` only as
`subscription`, so a mark on `max` or `agy` is that route's weekly pool and
nothing else. When foreman's meter reading says a route's week is used up, mark
it by hand: `exhausted max --until WHEN --reason TEXT`.

To dispatch through foreman, pass the output of
`python3 -I tools/agents/model_chain.py foreman-args ENTRY` (one flag and
its value per line) instead of translating the entry by hand:

- `max/M#E` gives `--backend claude`, `--model M` and `--effort E`;
- `agy/M` gives `--backend agy` and `--model M`;
- any other `provider/model#variant` gives `--backend opencode` and
  `--model provider/model#variant`.

Add `--review ROLE` (usually `dcfs-reviewer`) to print also
`--review-backend` and `--review-model` of the reviewer that `pick ROLE`
chooses: foreman refuses an agy review of a claude or opencode worker with no
`--review-model`. Exit 2 means the entry is not valid (with `--review`, also an
unknown role, a role with no chain or an unreadable chain file); with
`--review`, exit 3 means the reviewer chain is exhausted.

### Claude Code features

These are the repository's own mechanisms; each row says what to do
instead.

| Claude Code | Under OpenCode |
|---|---|
| Stop hook (`tools/agents/dashboard_lanes.py stop`) | Run it by hand at the end of a turn. When it reports clerk-queue items, drain them (`python3 -I tools/agents/dashboard_lanes.py clerk-queue drain`) and hand the batch to `dcfs-mechanical`. |
| PreToolUse hook on Bash (`tools/agents/bash_guard.py`, registered in `.claude/settings.json`) | None is configured. Obey by hand the seven rules it enforces: [`rule-no-pkill-self`](/docs/rules/agents/no-pkill-self.md), [`rule-cd-into-lane`](/docs/rules/agents/cd-into-lane.md), [`rule-no-bazel-run-fast`](/docs/rules/process/no-bazel-run-fast.md), [`rule-no-reset-hard-dirty`](/docs/rules/process/no-reset-hard-dirty.md), [`rule-no-pipe-bazel`](/docs/rules/process/no-pipe-bazel.md), [`rule-parallelism-and-budget`](/docs/rules/process/parallelism-and-budget.md) and [`rule-no-bash-bazel-cache`](/docs/rules/process/no-bash-bazel-cache.md). |
| Claude quota (`tools/agents/claude_usage.py`) | Reads Claude Code's own usage; it does not measure spend through OpenCode. Use your provider's usage page. |
| Scheduled wakeups | None. Prompt the session yourself at the time. |
| Skills in `.claude/skills/` | OpenCode loads them; use the `skill` tool. |
| Agent `effort` | The model variant, as above. |

## Follow-ups

<!-- rules: followups-file -->
