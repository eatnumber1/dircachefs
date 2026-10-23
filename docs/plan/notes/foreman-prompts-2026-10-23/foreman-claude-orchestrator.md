# foreman: a claude worker in orchestrator mode (proposal)

2026-10-22 (yubaba, queue job). A follow-up step to queue after the
Max-reset jobs: let foreman run a claude worker in orchestrator mode (a
whole step: worker plus review/fix rounds), with the review rounds on agy.

The gap: foreman refuses the combination today. `tools/agents/foreman.py`
line 1301 (`if backend == "claude" and not args.single:`) errors
"--backend claude requires --single (or a Claude model with --single)", and
`tools/agents/README.md` (line 396) says "Single and read-only runs only
(`--backend claude` without `--single` is refused): there are no review or
fix rounds." So a whole step on a Claude model (the Max-reset write jobs)
is a `--single` worker that runs its own review rounds by hand (through
`agy -p` or `claude -p`, both in plan mode), which works but is not
foreman's loop: no `review*.out` under `--out`, no fix rounds
in `tokens.json`, no "last review" section in `summary.md`, and the
worker's quota and the reviews' quotas are not metered by one run.

Proposal: allow `--backend claude` in orchestrator mode. The worker is
`run_claude_session` (already shared with `--single`); the review rounds
stay on agy (`run_review` is already agy's one-shot review, `agy -p` in
plan mode with JSON output, so reviews never spend the subscription); the
fix rounds run the claude session with the findings (a `run_session`
dispatch on the backend). The JOB-COMPLETE protocol, the quota guard (the
claude meter for the worker and fix rounds, the Gemini meter for the
reviews) and the ledger row already exist for both backends. Tests:
`foreman_test.py`'s `FAKE_CLAUDE_SCRIPT` plus the round-loop tests
(`test_worker_and_clean_review_success`,
`test_review_defects_and_fix_round`).
