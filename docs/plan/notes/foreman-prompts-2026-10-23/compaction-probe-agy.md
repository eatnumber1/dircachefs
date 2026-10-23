# Compaction probe: agy's /context and /compact in a stream-json
# print-mode session

Mode: single (write). Backend: agy. Model: gemini-3.8-flash-medium.
Lane: `~/Sources/dircachefs/lanes/lane-5`. Branch: `probe-25.87-agy`
(throwaway).
Note: the Gemini weekly pool was at 1% on 2026-10-22 20:23 PDT and resets
Fri 2026-10-23 20:07 PDT; with `--min-weekly-pct 5` foreman refuses to
start until the reset, so this job runs after it, not at the Max reset.

```bash
cd ~/Sources/dircachefs && python3 -I tools/agents/foreman.py \
    25.87-probe-agy ~/Sources/dircachefs/lanes/lane-5 probe-25.87-agy \
    ~/Sources/dircachefs/docs/plan/notes/foreman-prompts-2026-10-23/compaction-probe-agy.md \
    --single --backend agy --model gemini-3.8-flash-medium \
    --parent 25.87 --min-weekly-pct 5 \
    --out /tmp/opencode/foreman/25.87-probe-agy
```

## Prompt

Probe for dcfs step 25.87 (foreman runs the Claude Code CLI; this probe
covers the agy side; the phase entry is in
`docs/plan/phases/25-style-convergence.md`, line 3709, heading
`## 25.87 foreman runs the Claude Code CLI`). The question, marked
NOT SETTLED in
`docs/plan/notes/compaction-survey-2026-10-22.md` (section "agy"): in agy's
stream-json print-mode session (the one foreman holds open), do `/context`
and `/compact` answer when sent as user messages on the open stdin?
Background: agy 1.4.5's changelog line 627 says interactive-only slash
commands in print mode now fail with the flag or subcommand that replaces
them, and `agy -p /help` lists twelve read-only commands, neither
`/context` nor `/compact`; but the stream-json `-p=` path is not the same
as `-p "<command>"`.

Do not edit any file in the repository; you may write probe scripts under
`/tmp` (Bash). Do not use subagents. Run commands in the foreground only.
Your final answer is the report, in Markdown.

Method: script a nested agy session that replicates foreman's exact
session command (`tools/agents/foreman.py`, `run_stream_session`, lines
752-762):

```bash
agy --model gemini-3.8-flash-low --dangerously-skip-permissions \
    --input-format stream-json --output-format stream-json -p= --mode plan
```

run in your working directory (the lane). The session reads one JSON user
message per line on stdin, in foreman's shape (`foreman.py` lines
767-773): `{"event":"user","message":{"content": ...}}`. Send, in order,
and record every stdout event to a file:

1. content `Say exactly: probe-ping. Then stop and wait.` — expect a turn
   and a `result` event (stdin stays open).
2. content `/context` — record what comes back: an answer? a refusal?
   nothing?
3. content `/compact` — record what comes back: a summary? a refusal?
   nothing?

Then close stdin and let the session exit.

Report: the script's path and the exact command; for each of the three
messages, the events observed (event types, and the text, quoted or
summarized); a verdict line for `/context` (answers / refuses / silent)
and one for `/compact`, quoting any refusal text verbatim (the changelog
says a refusal names the flag or subcommand that replaces it). Size: at
most 150 lines.

End your report with: the commands run with results, any deviation, then
the line JOB-COMPLETE.
