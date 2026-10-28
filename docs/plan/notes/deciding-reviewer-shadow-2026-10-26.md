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
not scored. The clerk and survey roles map to the t5-d and t1 sets, and Totoro
answered all six t5-d prompts. No answers have been scored yet.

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