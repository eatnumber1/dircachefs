# Compaction probe: the claude CLI's /context and /compact in a stream-json
# session

Mode: single (write). Backend: claude. Model: haiku, effort medium.
Lane: `~/Sources/dircachefs/lanes/lane-3`. Branch: `probe-25.87-claude`
(throwaway).

```bash
cd ~/Sources/dircachefs && python3 -I tools/agents/foreman.py \
    25.87-probe-claude ~/Sources/dircachefs/lanes/lane-3 probe-25.87-claude \
    ~/Sources/dircachefs/docs/plan/notes/foreman-prompts-2026-10-23/compaction-probe-claude.md \
    --single --backend claude --model haiku --effort medium \
    --parent 25.87 --min-weekly-pct 5 \
    --out /tmp/opencode/foreman/25.87-probe-claude
```

## Prompt

Probe for dcfs step 25.87 (foreman runs the Claude Code CLI; the phase
entry is in `docs/plan/phases/25-style-convergence.md`, line 3709, heading
`## 25.87 foreman runs the Claude Code CLI`). The question, marked
UNVERIFIED in
`docs/plan/notes/compaction-survey-2026-10-22.md` (section "Claude"): in a
`claude -p` stream-json session, do `/context` and `/compact` answer when
sent as user messages on the open stdin? The headless docs have no `-p`
note for either command.

Do not edit any file in the repository; you may write probe scripts under
`/tmp` (Bash). Do not use subagents. Run commands in the foreground only.
Your final answer is the report, in Markdown.

Method: script a nested claude session that replicates foreman's exact
session command (`tools/agents/foreman.py`, `claude_command`, lines
557-588):

```bash
claude -p --input-format stream-json --output-format stream-json \
    --verbose --model haiku --permission-mode plan \
    --permission-prompts none
```

run in `~/Sources/dircachefs` (the directory claude trusts; a lane is a
repository root claude does not trust). The session reads one JSON user
message per line on stdin, in foreman's shape (`foreman.py` lines
626-634): `{"type":"user","message":{"role":"user","content": ...}}`.
Send, in order, and record every stdout event to a file:

1. content `Say exactly: probe-ping. Then stop and wait.` — expect an
   assistant turn and a `result` event (the turn ends, stdin stays open).
2. content `/context` — record what comes back: a new assistant turn with
   the context breakdown? a refusal? nothing?
3. content `/compact` — record what comes back: a summary turn? a
   refusal? nothing?

Then close stdin and let the session exit.

Report: the script's path and the exact command; for each of the three
messages, the events observed (event types, and the assistant text, quoted
or summarized); a verdict line for `/context` (answers / refuses /
silent) and one for `/compact`, quoting any error or refusal text
verbatim. Size: at most 150 lines.

End your report with: the commands run with results, any deviation, then
the line JOB-COMPLETE.
