# orchestrator-process effort (current foreman: Weinberg, foreman-27): index

An index of links, not copies: rules are homed once. Weinberg is read-only:
he reads, he flags, he changes nothing in the repository.

## Slices

| Slice | What it does | State | Row |
|---|---|---|---|
| S1 | Roster line, this index and Weinberg's class | in review | F943 |
| S2 | The trigger: a review message to Weinberg when Main's transcript grew past his cursor, through the existing sweep | queued | F943 |

## Scope (russ, 2026-11-14)

"Maybe just do post-review of everything (including what you tell me and you
tell foremen). E.g. have a foreman who's sole job is to review the transcript
and flag issues to you." (relayed by Main, msg 775). Weinberg reviews Main's
transcript, what Main tells russ and what Main tells foremen, and flags the
issues to Main.

## Where the work is

- His cursor: `~/.cache/dcfs/main-review/cursor` (a local file, not in the
  repository).
- The trigger: `tools/agents/sweeps.py` (row F943).
- Messages and escalation: `docs/rules/index-foreman.md`.
