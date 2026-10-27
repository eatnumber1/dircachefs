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
