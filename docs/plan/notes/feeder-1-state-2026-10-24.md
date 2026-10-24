# Feeder 1: state at the pause, 2026-10-24

Paused at the orchestrator's request (Claude Max at about 49% of the week).
Nothing new is started. Scripts, ledgers and logs are in
`~/.cache/dcfs/feeder/` (`screens/`, `yubaba2/`, `nvidia3/`); the screens' scores
are in `model-trial-2026-10-21/decomposed-screens-2026-10-24.md`.

## Still running or timed, started by the feeder

- Totoro baseline (`totoro/qwen3.5-9b`), decomposed prompts then T4b:
  `screens/metrics_run.py` with `DCFS_TAG=totoro_qwen3.5-9b_run2`, ledger
  `screens/metrics-free.tsv`; answers under
  `~/.cache/dcfs-trial/dec/*/totoro_qwen3.5-9b_run2/`, T4b in
  `screens/t4b/m-totoro-qwen3.5-9b.out`. Score with
  `python3 -I screens/score_screen.py totoro_qwen3.5-9b_run2` and
  `python3 -I screens/score_t4b.py screens/t4b/m-totoro-qwen3.5-9b.out`.
  About 5 hours from 13:00 PDT: ten-minute timeouts.
- Gemma 4 26B on Cloudflare: a sleep-then-run started at about 05:30 PDT runs
  `screens/nvidia_screen.sh cloudflare-workers-ai/@cf/google/gemma-4-26b-a4b-it`
  at 17:01 PDT, resuming the 20 of 43 prompts the allowance allowed. Score
  with `score_screen.py cloudflare-workers-ai_@cf_google_gemma-4-26b-a4b-it`
  and add the row to the screens note (its t1 so far is 17/1/1 of 20).

## Not done

- Surveys of 25.103 and 25.105 (Yubaba; `yubaba2/surveys2.sh` after removing
  `survey-NN.out`); the 25.79 survey landed (1442c9d0).
- Clerk items 4-7 of the orchestrator's batch: the orchestrator runs them on
  Go Haiku.
- Paid OpenRouter candidates (`nemotron-3-nano-30b-a3b`, `granite-4.2-8b`,
  paid `gemma-4-26b-a4b-it`): on hold until follow-up 25.129 reads
  OpenRouter's balance (opencode's cost undercounts by about a third).
- `t5-d` stays unscored: its check scripts are in
  `~/.local/state/dcfs-trial-keys/`, mode 000, left locked.
- DeepSeek shadow reviews: recorded for 25.70, 25.74, 25.82, 25.97b,
  25.98, 25.100, 25.101, 25.102, 25.110, 25.117, 25.119 and 25.123. Every
  other merge since 25.68b has none (among them 25.97, whose run died,
  25.99, 25.72a-e, 25.61, 25.118 and 25.124). Run
  `nvidia3/shadow.py LIST` (lines of `LABEL COMMIT[,COMMIT]`); then check
  each finding against the commit's files before recording it.
- F6 (a monthly canary of known-answer prompts) and F26 are untouched.

## Facts worth keeping

- A model run by `opencode run --agent closed-book` still tries tools; the
  coder models resend their context on each attempt (74-81K input tokens per
  prompt).
- `main` can move between a lane's repo_shape run and its fast-forward:
  `~/.cache/dcfs/feeder/land.sh CLONE BRANCH` re-rebases and retries.
- The main checkout's `dispatch-ledger.tsv` is often dirty with the
  orchestrator's uncommitted rows, so a commit touching it cannot be
  fast-forwarded there: hand it to the orchestrator to cherry-pick.
