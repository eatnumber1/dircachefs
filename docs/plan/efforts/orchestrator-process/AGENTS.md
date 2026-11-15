# orchestrator-process effort (current foreman: Weinberg, foreman-27): index

An index of links, not copies: rules are homed once. Weinberg is read-only:
he reads, he flags, he changes nothing in the repository.

## Slices

| Slice | What it does | State | Row |
|---|---|---|---|
| S1 | Roster line, this index, Weinberg's class and his restart brief | in review | F943 |
| S2 | The trigger: a `review` set in the existing sweep, run hourly by a `sweeps-review` row in `tools/agents/cron.tsv`, sends Weinberg a message when a Main transcript grows past its offset | queued | F943 |

Restart point: [brief.md](brief.md).

## Scope (russ, 2026-11-14)

"Maybe just do post-review of everything (including what you tell me and you
tell foremen). E.g. have a foreman who's [sic] sole job is to review the
transcript and flag issues to you." (relayed by Main, msg 775). Weinberg
reviews Main's transcript, what Main tells russ and what Main tells foremen,
and flags the issues to Main.

## Where the work is

- Planned (F943, unbuilt): his cursor, `~/.cache/dcfs/main-review/cursor`, one
  offset per transcript path (a local file, not in the repository), and the
  trigger, a `review` set in `tools/agents/sweeps.py`.
- His flags to Main fit no category of
  [escalate to Main](/docs/rules/process/escalate-to-main.md) yet: row F943
  asks Main whether the rule gets a clause; until then he sends them as the
  answer to the request of Main's msg 775.
- Messages and escalation: `docs/rules/index-foreman.md`.
