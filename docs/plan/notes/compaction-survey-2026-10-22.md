# Context size and compaction in foreman sessions (survey)

2026-10-22 (yubaba, queue job A). Foreman sessions run long: an agy job is a
worker plus up to two review/fix rounds (README.md 314-318, 487-494), and a
fix round re-reads the diff and the review findings in a fresh session. The
question is what the two CLIs offer for checking context size and
compacting, and what foreman can do with it.

## Claude (code.claude.com docs)

The commands page (https://code.claude.com/docs/en/commands) lists:

- `/context [all]`: a live breakdown of what is using the context window.
- `/compact [instructions]`: replaces the conversation with a structured
  summary, optionally with extra instructions for the summary.
- `/autocompact [auto|<tokens>]`: switches auto-compaction on or sets a
  token threshold for it.
- `/clear`: clears the conversation.
- `/usage`: shows usage.

The context-window page
(https://code.claude.com/docs/en/context-window.md, as of v2.1.198)
documents what survives compaction (the system prompt, tools, skills and
recent messages survive; up to the 5 most recently modified files are
re-read after compaction), that `/compact` replaces the conversation with a
structured summary, that auto-compact runs as the limit is approached, that
`/rewind` can summarize from or up to a point, and that `/context` gives
the live breakdown.

Headless mode (https://code.claude.com/docs/en/headless): in `-p` mode,
user-invoked skills and custom commands are expanded. Only `/model`,
`/effort`, `/fast`, `/color`, `/rename`, `/mcp`, `/config` and
`/output-style` have an explicit `-p` note. `/context` and `/compact` have
no note, so whether they answer when sent as a user message on a
stream-json session is UNVERIFIED.

The SDK configuration page
(https://code.claude.com/docs/en/agent-sdk/configuration) documents the
`maxTurns` and `maxBudgetUsd` caps and the mid-session `setModel`,
`setPermissionMode`, `applyFlagSettings` and `updateSettings` options. It
references `/clear` as restarting the budget. It exposes no
`compactConversation` option there.

## agy (1.4.5)

Line numbers of the `agy changelog` output:

- 97 (1.3.5): `/compact` added — on demand, it summarizes the
  conversation; `/compact <message>` summarizes and then answers the
  message.
- 22: `/compact` and automatic compaction retain tool declarations on
  summarization requests, so the model API reuses its cached prompt prefix.
- 265, 273, 274: context-compaction fixes and budget sizing (the summary
  and truncation budgets come from the model's full context window).
- 558: the `/context` panel is scrollable and sized to the terminal.
- 737: an indicator at each context-compaction boundary.
- 626 (1.1.12): read-only slash commands answer in print mode —
  `-p "/usage"`, `/quota`, `/credits`, `/model`, `/effort`, `/skills` —
  without starting an agent turn, spending quota or leaving a conversation
  behind.
- 596: more read-only commands answer in print mode — `/permissions`,
  `/hooks`, `/help`, `/changelog`, `/config`.
- 627: the remaining interactive-only slash commands in print mode now
  fail with the flag or subcommand that replaces them; before, they fell
  through as literal prompt text (e.g. `-p "/clear"` reported the context
  cleared while nothing was cleared).

`agy -p /help` lists exactly:
```text
/agents /changelog /config /credits /effort /help /hooks /model /permissions /plugin /skills /usage
```
Neither `/compact` nor `/context` is in the print-mode list. So whether
they answer in foreman's `agy -p= --input-format stream-json` session is
NOT SETTLED: line 627 says interactive-only commands in print mode fail,
but the print-mode stream-json path is not the same as `-p "<command>"`
(UNVERIFIED).

## What foreman does today

- Claude backend: single and read-only runs only; `--backend claude`
  without `--single` is refused (README.md 396-397). The command is
  (foreman.py 557-589):
  ```sh
  claude -p --input-format stream-json --output-format stream-json --verbose --model M [--effort E] --permission-mode plan|acceptEdits --permission-prompts none
  ```
  The prompt is one user message (626-635); stdin
  closes on a JOB-COMPLETE line (690-694) or on a result event without one
  (704-711).
- agy backend: a worker session plus up to two review/fix rounds
  (README.md 314-318, 487-494). The worker command is
  (foreman.py 752-762):
  ```sh
  agy --model M --dangerously-skip-permissions --input-format stream-json --output-format stream-json -p= [--mode plan]
  ```
  The prompt is one input line (767-773); stdin
  closes on JOB-COMPLETE in a `step_update`/`agent_response` event
  (821-825). Each review is a fresh one-shot
  `agy -p <prompt> --model M --mode plan --output-format json` (852-926).
  The round loop is 1183-1205.
- Usage is read after each session, from the result events:
  `parse_stream_usage` (foreman.py 93-123) and
  `parse_claude_stream_usage` (143-202). `read_usage` already runs a
  separate `agy -p /usage` for the quota meter (438-456).
- Nothing is compacted between rounds, and each round is a fresh
  conversation: the context that grows within a session is the worker's (or
  a fix round's), which re-reads the diff, the review findings and the
  task.

## Proposal

(3) Check the context at foreman's pause points: between the worker and
the first review round, between a review and its fix round, and before
each new round. On the Claude side, send a `/context` user message on the
open stream-json session (UNVERIFIED that it answers in `-p` mode; the
result event's usage numbers, which foreman already parses, are the
verified alternative). On the agy side, read the context through a
separate `agy -p` read-only command in the style of `agy -p /usage`
(foreman.py 438-456), or learn the behavior of a refused `/compact`
(changelog line 627) before relying on it. No code in this note; this is
the survey the step will implement against.
