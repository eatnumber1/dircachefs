# Where foreman would check and compact context (mapping)

2026-10-22 (yubaba, queue job F). Maps the survey at
`docs/plan/notes/compaction-survey-2026-10-22.md` (branch
`yubaba-queue-2026-10-22` in lane-7, commit `e52c8241`; sections at
its lines 9-42 "Claude", 44-74 "agy", 76-99 "What foreman does
today", 101-112 "Proposal") onto `tools/agents/foreman.py` and
`tools/agents/foreman_test.py` at the base of this branch. No code in
this note.

## The shape of a run

`run_foreman` (`tools/agents/foreman.py:1023-1207`) runs one worker
session and, on the agy backend, up to two review/fix rounds. Every
session is its own process and its own fresh conversation: the worker
is `run_session` (`foreman.py:1139-1174`), each review is a one-shot
`run_review` (`foreman.py:852-926`), and each fix round is another
`run_session` (`foreman.py:1201-1203`). So the context that grows is
inside one live session, and compaction can only act while that
session's stdin is still open.

- Claude backend: one session only. `main` refuses `--backend claude`
  without `--single` (`foreman.py:1300-1303`), so a Claude run never
  reaches the round loop; it exits at `foreman.py:1180-1181`. The
  session is `run_claude_session` (`foreman.py:600-727`).
- agy backend: the worker is `run_stream_session`
  (`foreman.py:730-849`), then the round loop `foreman.py:1183-1205`.

## The pause points between rounds (agy only)

All in `run_foreman`:

- P1, after the worker, before the first review: the worker call is
  `foreman.py:1176-1177`; the run leaves there when it is not
  orchestrator mode or failed (`foreman.py:1180-1181`). By then the
  worker's stdin is closed (agy: `foreman.py:821-825`; claude:
  `foreman.py:690-694`), so nothing in the worker can be compacted.
- P2, between a review and its fix round: after the `is_clean` break
  (`foreman.py:1198-1199`), before the fix `run_session`
  (`foreman.py:1201-1203`).
- P3, at the top of the round loop: `foreman.py:1183`.

At P1-P3 only the finished sessions' usage is visible, already
recorded in `sessions` by `add_session` (`foreman.py:1154`,
`foreman.py:1170-1173`, `foreman.py:1194`). A check there can log or
decide (for example, what the fix prompt carries), but it cannot
compact: the next session is fresh. The existing pattern for a
separate meter read at these points is `read_meter`
(`foreman.py:1079-1088`), run before the worker at
`foreman.py:1090` and again in `finish` at `foreman.py:1117`.

## The claude backend

The session is `run_claude_session` (`foreman.py:600-727`). The prompt
is one user message written once (`foreman.py:626-635`, written at
`foreman.py:652-653`); stdin stays open until JOB-COMPLETE
(`foreman.py:690-694`) or a result event ends the turn without it
(`foreman.py:704-711`).

- Check: the result event is the per-turn boundary
  (`foreman.py:704-711`), and its usage is what
  `parse_claude_stream_usage` (`foreman.py:143-235`) already sums
  over every result. A threshold check goes in the loop after each
  result, comparing the accumulated input plus cache tokens against
  the model's context window. The alternative is to send a `/context`
  user message on the open stdin, with the same write pattern as
  `foreman.py:652-653`; whether it answers in `-p` stream-json mode
  is UNVERIFIED (survey lines 30-35: the headless page has no `-p`
  note for `/context` or `/compact`).
- Compact: send a `/compact` user message on the open stdin at the
  same point, after a result ends the turn without JOB-COMPLETE
  (`foreman.py:704-711`); UNVERIFIED (survey lines 105-107). The
  verified fallback is the result's usage numbers.
- Consequence to design around: a compact message starts a new turn,
  so the loop keeps reading until the next result, and the
  JOB-COMPLETE detection (`foreman.py:690-694`) must not fire on the
  compact summary's text.

## The agy backend

The worker or fix session is `run_stream_session`
(`foreman.py:730-849`). The prompt is one input line written once
(`foreman.py:767-773`, written at `foreman.py:786-787`); stdin closes
on JOB-COMPLETE in a `step_update`/`agent_response` event
(`foreman.py:821-825`).

- Check: agy reports per-step usage in the `step_update` events
  (`foreman.py:813-820`); `parse_stream_usage`
  (`foreman.py:93-123`) sums those `usage` fields when there is no
  result event, over the `COUNT_KEYS` at `foreman.py:61-67`. A
  threshold check goes in the `step_update` branch
  (`foreman.py:813-820`), accumulating those fields per step.
- Compact: write a second user line on the open stdin, in the shape
  of `foreman.py:767-773`. Whether `/compact` answers in a
  stream-json print-mode session is UNVERIFIED: `agy -p /help` lists
  exactly the twelve commands `/agents`, `/changelog`, `/config`,
  `/credits`, `/effort`, `/help`, `/hooks`, `/model`, `/permissions`,
  `/plugin`, `/skills`, `/usage` (survey lines 68-69), neither
  `/compact` nor `/context`, and changelog line 627 says
  interactive-only commands in print mode now fail with the flag or
  subcommand that replaces them (survey lines 63-66).
- Review: `run_review` (`foreman.py:852-926`) is a one-shot
  `agy -p` (`foreman.py:876-886`); there is no open session to
  compact, and its usage comes from the JSON output
  (`foreman.py:920-922`).
- Between rounds: the pause points P1-P3 above. A check there can
  read the finished sessions' recorded usage, or run a separate
  read-only command in the style of `read_usage`
  (`foreman.py:438-456`); `/context` is not in agy's read-only
  print-mode list (survey lines 57-62, changelog lines 626 and 596),
  so that route is UNVERIFIED too.

## Tests to extend in tools/agents/foreman_test.py

The harnesses: `FAKE_AGY_SCRIPT` (`foreman_test.py:22-259`) and
`FAKE_CLAUDE_SCRIPT` (`foreman_test.py:1019-1146`), plus
`FAKE_CLAUDE_USAGE_SCRIPT` (`foreman_test.py:1148-1166`).

- `FAKE_AGY_SCRIPT`: the `/usage` branch (`foreman_test.py:45-54`) is
  the model for a separate read-only meter; the stream-json branch
  (`foreman_test.py:101-255`) needs a mode that emits `step_update`
  events with growing `usage` fields and a mode that reads a second
  user line from stdin and answers a `/compact`.
- `ForemanTest`:
  - `test_worker_and_clean_review_success`
    (`foreman_test.py:309`): the full flow; extend it to assert the
    between-round check ran (a file in the out dir or a ledger note).
  - `test_review_defects_and_fix_round`
    (`foreman_test.py:356`): the fix round; extend it for the check
    at P2.
  - `test_parse_stream_usage_recorded_session`
    (`foreman_test.py:667`),
    `test_parse_stream_usage_without_result_sums_steps`
    (`foreman_test.py:679`) and
    `test_parse_stream_usage_counts_subagent_calls`
    (`foreman_test.py:692`): the usage parsing a threshold check
    builds on.
  - The quota tests (`foreman_test.py:772-845`) are the pattern for a
    separate meter read plus refusal; a context meter would follow
    the same shape.
- `ClaudeBackendTest`:
  - `FAKE_CLAUDE_SCRIPT`'s `turn_ends` mode
    (`foreman_test.py:1105-1111`) is exactly the pause point where a
    `/compact` would be sent: a turn ends without JOB-COMPLETE and
    stdin stays open. Extend it with a mode that reads the second
    user line.
  - `test_stream_events_become_usage`
    (`foreman_test.py:1317`) and
    `test_usage_is_summed_over_results_and_cost_is_the_last`
    (`foreman_test.py:1546`): the per-turn usage a check would read.
  - `test_a_turn_that_ends_without_job_complete_closes_stdin`
    (`foreman_test.py:1636`): today's behavior at that pause point
    (close stdin, fail the run); a compaction change alters what
    happens here.
  - `test_worker_session_runs_the_cli_in_the_lane`
    (`foreman_test.py:1304`): the command shape, which a check or
    compact must not change.

Where the numbers would land: `build_tokens`
(`foreman.py:271-290`) writes `tokens.json`, and `generate_summary`
(`foreman.py:945-1012`) renders the "## tokens" section
(`foreman.py:998-999`); a per-pause context reading would join them
there.
