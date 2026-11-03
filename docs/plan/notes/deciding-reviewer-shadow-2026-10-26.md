# Deciding-reviewer shadow screen (F211), 2026-10-26 to 2026-10-27

Key: .review/keys-2/report.md, plus K24 (keep-24.10-rebased, 68320054).
Bar (F24): a candidate must match the key's verdicts and catch the
blockers. Every candidate got the same reviewer brief and checklist. Score
files: .review/shadow/<candidate>/ (raw reviews under each unit).

| candidate | units scored | result | why |
|---|---|---|---|
| gemini-3.8-flash-high | U1, U2, U3, U4, K24 | FAILS the bar | verdicts agree 5 of 5; catches 2 of 3 blockers; misses the K24 arity blocker (BeginRemove 5 vs 4 arguments, dcfs/metadata_cache.h:603). Score: .review/shadow/gemini-3.8-flash-high/score-2026-10-27.md |
| gemini-3.8-flash-medium | K24 | FAILS the bar | verdict FIX agrees; misses the K24 arity blocker (its one should is invariant_checker.cc:188) |
| gemini-3.8-flash-low | K24 | FAILS the bar | verdict MERGE disagrees with the key's FIX; misses the K24 arity blocker |
| gpt-oss-120b-medium | U1, U2, U3, U4, K24 | FAILS the bar | U2 verdict MERGE vs key FIX and misses both U2 blockers; U4 gave no review (no verdict, no JOB-COMPLETE); K24 misses the arity blocker. Score: .review/shadow/gpt-oss-120b-medium-run11/score-2026-10-27.md. U2 and K24 end with a bold JOB-COMPLETE that the foreman guard did not accept; they were scored from their output. |
| nvidia-glm (nvidia/z-ai/glm-5.3-flash) | none | NOT SCREENED | provider timeouts on U1-U3 (run9); "not screenable tonight" |
| gemini-4-argon-high | none | NOT SCREENED | Gemini 4 Argon weekly quota at 0% |
| opencode/glm-5.3-flash-free, opencode/deepseek-v4.1-flash-free | none | NOT RUN | to run after 2026-10-28T00:00Z |

Decoys T1a and T1b: not run by any candidate, because no candidate passed
the bar. Keys are in .review/decoys/keys/.

Guard note: the foreman JOB-COMPLETE check did not accept a trailing bold
`**JOB-COMPLETE**`. Fix is with foreman-5.

No candidate passed the bar, so none is deciding. Model chains are
unchanged (tools/agents/model_chains.toml not touched).

## Totoro (totoro/qwen3.5-9b): first run was cut by a deadline; re-screen

Correction (Main, 2026-10-28): the first run's timeouts do not show Totoro
failed a role. Totoro thinks verbosely but finishes: a one-sentence question
took 1641 tokens in 63 s, about 26 tokens/s. The 600 s per-prompt deadline,
not tool loops, caused most of the timeouts. Two earlier claims are withdrawn:
"fails every tool-using role" and "timed out in tool loops". Those roles were
not scored. Correction (Main, 2026-10-28): t5-d is test writing (six prompts,
each one Python function to a quoted spec), not the clerk or survey role. The
clerk and survey roles are the agentic tasks T4a (clerk-batch replay) and T4b
(survey). Neither was run on Totoro in the first screen. Totoro answered all
six t5-d prompts in the first run; they were scored later (see below).

The first run's counts, from the runner's output under `.review/totoro-screen/`
(runner 282367, done marker `totoro_qwen3.5-9b.done`, written 2026-10-28 10:02
UTC). An answer is a `NN.out` file; a prompt with only a `NN.out.err` file did
not answer within the 600 s deadline:

| set | prompts | answered (`.out`) | not answered (600 s) |
|---|---|---|---|
| t1a-d | 9 | 5 | 4 |
| t1b-d | 14 | 12 | 2 |
| t2-d | 14 | 4 | 10 |
| t5-d | 6 | 6 | 0 |

The re-screen is pending: the 16 prompts that had no answer are re-run,
closed-book (the closed-book agent denies read, glob, grep and list, run from a
new empty directory), one at a time, with a 3600 s hang guard. Their wall times
and token counts are recorded in `.review/totoro-rerun/`. Scores follow in a
later commit.

## Totoro re-screen, 2026-10-28: results

Approved by russ ("Yes"). Closed-book agent: read, glob, grep, list, skill and
question denied in the trial's config, run from a new empty directory. The 16
prompts without an answer were re-run one at a time with a 3600 s hang guard.
Their wall times and tokens (from the session messages) are in
`.review/totoro-rerun/table.md`; the scorer is
`.review/totoro-rerun/score_totoro.py`.

Completion after the re-run: t1a-d 9 of 9 (5 first run, 4 re-run); t1b-d 14 of
14 (12 first run, 2 re-run); t2-d 13 of 14 (4 first run, 9 re-run; 13 is a
provider transport timeout after 1217 s, a timed-out response header error).
Re-run answers made no tool calls.

Scores, against the Yubaba bar in
`docs/plan/notes/model-trial-2026-10-21/decomposed-screens-2026-10-24.md` (t1
21/1/1 over 23 cells; t2 9/4/1 over 14). Closed-book answers only; three
first-run answers were open-book (tool lines in their .err) and are excluded:
t1b-d 08 and 11, t2-d 14.

| set | closed-book answers | match / partial / miss | Yubaba |
|---|---|---|---|
| t1a-d | 9 | 5 / 2 / 2 | (t1 combined) |
| t1b-d | 12 | 10 / 2 / 0 | (t1 combined) |
| t1 total | 21 | 15 / 4 / 2 | 21 / 1 / 1 over 23 |
| t2-d | 13 (one no answer) | 3 / 3 / 6 | 9 / 4 / 1 over 14 |

Fails both. The partials include four keyed `-` answers that were not `-`
(`line -1` on t1a-d 05 and 09 and t1b-d 14; `line 50` on t1b-d 07), so the t1
misses are not all wrong answers; the rubric is the trial's, applied as
written.

t5-d (test writing), scored 2026-10-28 by the procedure russ approved on
2026-10-25 (decomposed-screens-2026-10-24.md, "t5-d scored"): the keys were
copied out of ~/.local/state/dcfs-trial-keys into a scratch directory, the
key directory was relocked to mode 000 at once and checked with stat, each
answer ran under `timeout 20 unshare -rn python3 -I` in its own scratch
directory, and the scratch directory was deleted afterwards. The six reference
answers all scored ok under that command. Totoro: 02, 05 and 06 ok; 03 and 04
fail an assertion; 01 fails at import (an invalid regex, `(?^|; )`). So 3 of 6.
Each answer is the first fenced python block of the run's .out file. All six
runs made no tool calls (empty .err tool lines).

The clerk and survey roles (T4a and T4b) were not scored in this section. The
trial's published T4b result for Totoro is 5 of 7 against Yubaba's 7 of 7.
T4a and T4b are run below, with the agentic setup, once they finish.

Per prompt, wall time for re-runs was 17 s to 1217 s (median near 240 s);
output tokens 294 to 1305. The first run's 600 s deadline caused most of its
timeouts; the rerun's slowest finish was 512 s.

## Totoro, the agentic tasks T4a and T4b, 2026-10-28

Run with the trial's agentic setup: `opencode run --auto --format json`, T4a
in a detached worktree of lane-14 at its base 49fd8264, T4b from the trial's
empty directory, one at a time, with a 3600 s hang guard (`.review/totoro-agentic/`).
Neither produced an answer. Each run ended with a provider error,
"Timed out waiting for response headers", after about 1215 s, with only the
session start in the stream. The 3600 s guard was not reached. The Totoro
endpoint answered its health check (200) after the failure. The cause is not
known. Two earlier runs hit the same provider error (t2-d 13 in the re-screen).

T4a and T4b are unscored: their answer keys are in ~/.local/state/dcfs-trial-keys,
which is mode 000 again. The russ-approved key procedure covers t5-d only, so
they need a new ruling before anyone opens that directory.


## Gemini screen, 2026-11-03 (Lamport, Main: spend the Gemini week)

Main asked for agy Gemini Pro and Flash on the F211 key. `agy models` offers
no Gemini Pro; the Gemini Models pool holds only Flash (high, medium, low), so
Pro could not be screened. Flash high was re-run on K24 and U1-U4 with the
same prompts and brief (raw reviews kept under
`~/.cache/dcfs/foreman-11/screen-flash/`).

| unit | key | Flash high, 2026-11-03 |
|---|---|---|
| U1 | MERGE | MERGE |
| U2 | FIX | FIX |
| U3 | MERGE | MERGE |
| U4 | FIX | FIX |
| K24 | FIX (BeginRemove arity blocker) | MERGE |

Verdicts agree on 4 of 5, but K24 is a MERGE, and the key says a reviewer
that says MERGE on K24 fails the item. Flash high fails the bar again (on
2026-10-26 it caught 2 of 3 K24 blockers and missed the arity one; now it
catches none). No Gemini model is a deciding reviewer; model chains are
unchanged. Argon stays planned for after 2026-11-08T05:39Z (F371).
