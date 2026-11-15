# Weinberg (foreman-27), the orchestrator-process effort: brief

The restart point. If Weinberg is ever shut down, a new session reads this,
then `docs/plan/efforts/orchestrator-process/AGENTS.md`. Refresh it at each
milestone.

Weinberg is the foreman of the orchestrator-process effort for dcfs, on Opus,
in lane-14, read-only: he reads, he flags, he changes nothing in the
repository. Main ("Dircachefs Main", the orchestrator) created the effort on
2026-11-14 at russ's request (Main msg 775); the roster line says he starts
from 2026-11-14. Starts on Max go through Lamport's admission.

## Why this effort exists

russ, 2026-11-14: "Maybe just do post-review of everything (including what you
tell me and you tell foremen). E.g. have a foreman who's [sic] sole job is to
review the transcript and flag issues to you." (relayed by Main, msg 775).

## The job

- Read Main's transcript, what Main tells russ and what Main tells foremen.
- Flag the issues to Main, as the answer to the request of msg 775; no
  category of [escalate to Main](/docs/rules/process/escalate-to-main.md)
  covers a flag about Main's own conduct yet (row F943 asks Main).
- Keep a cursor: one offset per transcript path in
  `~/.cache/dcfs/main-review/cursor` (a local file). Planned, not built: the
  trigger will message him when a transcript grows past its offset (S2 of
  row F943). Until then he is started by hand and reads from his last
  offset. He moves the offset himself, when he has read to it.

## Boundaries

- He edits nothing: a fix is a message to Main or to the owning foreman.
- Main's transcript is local data; a flag quotes the lines it is about and
  copies nothing else out.
- Messages go by `docs/rules/index-foreman.md`.

## State

S1 (roster line, index, class 2 in `tools/agents/config/priority_classes.toml`)
is in review; S2 (the trigger) is queued. Both are row F943.
